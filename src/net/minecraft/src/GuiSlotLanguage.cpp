#include "GuiSlotLanguage.h"

#include "FontRenderer.h"
#include "GameSettings.h"
#include "GuiLanguage.h"
#include "GuiSmallButton.h"
#include "Minecraft.h"
#include "StringTranslate.h"
#ifdef DSI_PLATFORM
#include <cstring>
#include "ChatAllowedCharacters.h"
#include "java/String.h"
#endif

GuiSlotLanguage::GuiSlotLanguage(GuiLanguage *languageGuiIn)
    : GuiSlot(languageGuiIn->mc, languageGuiIn->width, languageGuiIn->height,
              32, languageGuiIn->height - 61, 18)
    , languageGui(languageGuiIn)
    , languages(StringTranslate::getInstance()->getLanguageList())
{
    for (const auto &entry : languages)
        languageCodes.push_back(entry.first);
}

#ifdef DSI_PLATFORM
// The DS font has only its one page of glyphs (no Unicode pages: 256 KB each), so
// "Čeština" drew as "etina" and Cyrillic, Greek, CJK... names as blanks. Letters of
// Latin Extended-A lose their marks (Č -> C); a name with other letters it cannot
// draw is shown by its English name and region ("Bulgarian (BG)").
std::string GuiSlotLanguage::dsiLanguageLabel(const std::string &code, const std::string &name)
{
    // U+0100-U+017F, each letter without its mark.
    static const char kFold[] = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlLlLl"
                                "NnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
    static_assert(sizeof(kFold) == 129, "one letter for each of U+0100-U+017F");
    const std::vector<char_t> units = String::toUtf16(jstring(name));
    std::vector<char_t> out;
    out.reserve(units.size());
    bool missing = false;
    for (char_t unit : units)
    {
        if (ChatAllowedCharacters::indexOfAllowedCharacter(unit) >= 0)
            out.push_back(unit);
        else if (unit >= 0x100u && unit < 0x180u)
            out.push_back(static_cast<char_t>(kFold[unit - 0x100u]));
        else
            missing = true;
    }
    if (!missing)
        return String::fromUtf16(out);
    // Languages written in scripts the font lacks: "xx" code and English name.
    static const char kNames[] = "arArabic|bgBulgarian|elGreek|faPersian|heHebrew|hiHindi|hyArmenian|jaJapanese|"
                                 "kaGeorgian|koKorean|mkMacedonian|ruRussian|srSerbian|thThai|ukUkrainian|"
                                 "viVietnamese|zhChinese|";
    std::string label = code;
    for (const char *entry = kNames; *entry != 0;)
    {
        const char *end = std::strchr(entry, '|');
        if (end == nullptr)
            break;
        if (code.size() >= 2 && code[0] == entry[0] && code[1] == entry[1] && (code.size() == 2 || code[2] == '_'))
        {
            label.assign(entry + 2, end);
            break;
        }
        entry = end + 1;
    }
    const std::size_t underscore = code.find('_');
    if (underscore != std::string::npos && label != code)
        label += " (" + code.substr(underscore + 1) + ")";
    return label;
}
#endif

int_t GuiSlotLanguage::getSize()
{
    return (int_t)languageCodes.size();
}

void GuiSlotLanguage::elementClicked(int_t index, bool)
{
    if (index < 0 || index >= (int_t)languageCodes.size())
        return;

    const std::string &code = languageCodes[index];
    StringTranslate *translate = StringTranslate::getInstance();
    translate->setLanguage(code);
    languageGui->mc->fontRenderer->setUnicodeFlag(translate->isUnicode());
    languageGui->settings->language = code;
    languageGui->fontRenderer->setBidiFlag(StringTranslate::isBidirectional(code));
    if (languageGui->doneButton != nullptr)
        languageGui->doneButton->displayString = translate->translateKey("gui.done");
}

bool GuiSlotLanguage::isSelected(int_t index)
{
    return index >= 0 && index < (int_t)languageCodes.size()
        && languageCodes[index] == StringTranslate::getInstance()->getCurrentLanguage();
}

int_t GuiSlotLanguage::getContentHeight()
{
    return getSize() * 18;
}

void GuiSlotLanguage::drawBackground()
{
    languageGui->drawDefaultBackground();
}

void GuiSlotLanguage::drawSlot(int_t index, int_t, int_t y, int_t, Tessellator *)
{
    if (index < 0 || index >= (int_t)languageCodes.size())
        return;

    const std::string &code = languageCodes[index];
    auto it = languages.find(code);
#ifdef DSI_PLATFORM
    const std::string display = dsiLanguageLabel(code, it != languages.end() ? it->second : code);
#else
    const std::string &display = it != languages.end() ? it->second : code;
#endif
    languageGui->fontRenderer->setBidiFlag(true);
    languageGui->drawCenteredString(languageGui->fontRenderer, display, languageGui->width / 2, y + 1, 0xffffff);
    languageGui->fontRenderer->setBidiFlag(StringTranslate::isBidirectional(languageGui->settings->language));
}
