#include "LegacyVideoMoreOptions.h"

#include "platform/PlatformConfig.h"

#if PLATFORM_DSI
#include "LegacyGuiButton.h"
#include "LegacyOptionCheckbox.h"
#include "net/minecraft/src/GameSettings.h"
#include "net/minecraft/src/GuiButton.h"

namespace
{
enum LegacyVideoMoreButtonId
{
    BUTTON_SHADERS = 330,
    BUTTON_DONE = 399
};
// The rows of the Video screen (LegacyVideoOptions::initGui()), so these are
// the same height; the two used rows sit at the top.
constexpr int_t kRowCount = 8;
}

LegacyVideoMoreOptions::LegacyVideoMoreOptions(GuiScreen *parent, GameSettings *settingsValue,
    LegacyOptionsBackgroundMode backgroundModeValue)
    : LegacyOptionsScreen(parent, settingsValue, backgroundModeValue)
{
}

void LegacyVideoMoreOptions::initGui()
{
    legacySetOptionsRowScale(115); // as the Video screen
    configureLegacyLayout(kRowCount, true, LegacyOptionsLayoutPreset::Compact);
    legacySetOptionsRowScale(100);
    const int_t x = legacyLayout.contentX;
    const int_t w = legacyLayout.contentWidth;
    const int_t h = legacyLayout.rowHeight;
    // Wind in plants and leaves, light colours, the sun's and the moon's glow
    // and glare (dsi/render/DsiShaders.cpp).
    shadersCheckbox = new LegacyOptionCheckbox(BUTTON_SHADERS, x, legacyLayout.rowY(0), w, h, "Shaders", settings->shaders);
    controlList.push_back(shadersCheckbox);
    controlList.push_back(new LegacyGuiButton(BUTTON_DONE, x, legacyLayout.rowY(kRowCount - 1), w, h, "Done"));
}

void LegacyVideoMoreOptions::actionPerformed(GuiButton *button)
{
    if (button == nullptr || !button->enabled)
        return;
    switch (button->id)
    {
    case BUTTON_SHADERS:
        // Applies at once: the light table is rebuilt at the next frame (the
        // meshes are recoloured in place) and the wind and the sun glare
        // follow the setting.
        settings->shaders = !settings->shaders;
        settings->saveOptions();
        shadersCheckbox->setChecked(settings->shaders);
        return;
    case BUTTON_DONE:
        returnToParent();
        return;
    default:
        return;
    }
}

void LegacyVideoMoreOptions::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
    drawLegacyBackground(partialTick);
    updateLegacyPointerHover(mouseX, mouseY);
    GuiScreen::drawScreen(mouseX, mouseY, partialTick);
}

#endif // PLATFORM_DSI
