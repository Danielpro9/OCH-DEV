#include "GuiDsiLan.h"

#include "DsiLocalLink.h"

#include "net/minecraft/src/FontRenderer.h"
#include "net/minecraft/src/GuiButton.h"
#include "net/minecraft/src/GuiTextField.h"
#include "net/minecraft/src/Minecraft.h"
#include "pc/lwjgl/Keyboard.h"

#include <cstdio>

namespace
{
constexpr int kLogLines = 5;
}

GuiDsiLanBase::~GuiDsiLanBase()
{
    delete messageField;
}

void GuiDsiLanBase::createMessageField(int_t y)
{
    delete messageField;
    messageField = new GuiTextField(this, fontRenderer, 24, y, width - 48, 12, "");
    messageField->setMaxStringLength(DsiLocalLink::kMaxMessage);
    messageField->setEnableBackgroundDrawing(false);
    messageField->setFocused(true);
    messageField->setCanLoseFocus(false);
}

void GuiDsiLanBase::addLogLine(const std::string &line)
{
    log.push_back(line);
    if (log.size() > static_cast<std::size_t>(kLogLines))
        log.erase(log.begin());
}

void GuiDsiLanBase::pumpLink()
{
    char text[DsiLocalLink::kMaxMessage + 1];
    while (DsiLocalLink::popMessage(text, sizeof(text)))
        addLogLine(std::string("<") + peerName + "> " + text);
}

void GuiDsiLanBase::updateScreen()
{
    // The link itself is polled by Minecraft::runTick.
    pumpLink();
    if (messageField != nullptr)
        messageField->updateCursorCounter();
}

void GuiDsiLanBase::drawLog(int_t topY, int_t lines)
{
    int_t y = topY;
    const std::size_t first = log.size() > static_cast<std::size_t>(lines) ? log.size() - lines : 0;
    for (std::size_t i = first; i < log.size(); ++i, y += 10)
        drawString(fontRenderer, log[i], 8, y, 0xFFFFFF);
}

void GuiDsiLanBase::backToParent()
{
    mc->displayGuiScreen(parent);
}

void GuiDsiLanBase::keyTyped(char_t c, int_t key)
{
    if (key == lwjgl::Keyboard::KEY_ESCAPE)
    {
        backToParent();
        return;
    }
    if (key == lwjgl::Keyboard::KEY_RETURN)
    {
        if (messageField != nullptr && !messageField->getText().empty())
        {
            const std::string text = messageField->getText();
            if (DsiLocalLink::sendMessage(text.c_str()))
                addLogLine(std::string("<") + selfName + "> " + text);
            else
                addLogLine("(not sent: nobody is connected yet)");
            messageField->setText("");
        }
        return;
    }
    if (messageField != nullptr)
        messageField->textboxKeyTyped(c, key);
}

// ---------------------------------------------------------------- host

GuiDsiLanHost::GuiDsiLanHost(GuiScreen *parentScreen)
{
    parent = parentScreen;
    selfName = "Host";
    peerName = "Guest";
    DsiLocalLink::startHost(); // no-op when already hosting
}

void GuiDsiLanHost::initGui()
{
    controlList.clear();
    controlList.push_back(new GuiButton(1, width / 2 - 100, height - 50, 200, 20, "Back to game"));
    controlList.push_back(new GuiButton(0, width / 2 - 100, height - 26, 200, 20, "Stop hosting"));
    createMessageField(height - 70);
}

void GuiDsiLanHost::actionPerformed(GuiButton *button)
{
    if (button->id == 0)
    {
        DsiLocalLink::stop();
        mc->displayGuiScreen(nullptr);
        mc->setIngameFocus();
    }
    else if (button->id == 1)
    {
        // Hosting keeps running while the player goes back to the game.
        mc->displayGuiScreen(nullptr);
        mc->setIngameFocus();
    }
}

void GuiDsiLanHost::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
    drawDefaultBackground();
    drawCenteredString(fontRenderer, "Open to LAN", width / 2, 12, 0xFFFFFF);

    char line[64];
    switch (DsiLocalLink::state())
    {
    case DsiLocalLink::RadioStarting:
        drawCenteredString(fontRenderer, "Activating Wi-Fi chip module...", width / 2, 34, 0xFFFF55);
        break;
    case DsiLocalLink::HostStarting:
        drawCenteredString(fontRenderer, "Starting the room...", width / 2, 34, 0xFFFF55);
        break;
    case DsiLocalLink::Hosting:
        drawCenteredString(fontRenderer, "Room open - waiting for friends", width / 2, 34, 0x55FF55);
        std::snprintf(line, sizeof(line), "Players: %d / %d", 1 + DsiLocalLink::peerCount(),
            1 + DsiLocalLink::kMaxClients);
        drawCenteredString(fontRenderer, line, width / 2, 46, 0xFFFFFF);
        break;
    case DsiLocalLink::Failed:
        drawCenteredString(fontRenderer, DsiLocalLink::failureText(), width / 2, 34, 0xFF5555);
        drawCenteredString(fontRenderer, "Stop hosting and try again", width / 2, 46, 0xAAAAAA);
        break;
    default:
        break;
    }
    drawLog(64, kLogLines);
    drawRect(22, height - 72, width - 22, height - 58, 0x80000000);
    if (messageField != nullptr)
        messageField->drawTextBox();
    GuiScreen::drawScreen(mouseX, mouseY, partialTick);
}

// --------------------------------------------------------------- guest

GuiDsiLanJoin::GuiDsiLanJoin(GuiScreen *parentScreen)
{
    parent = parentScreen;
    selfName = "Guest";
    peerName = "Host";
    DsiLocalLink::startGuest();
}

void GuiDsiLanJoin::initGui()
{
    controlList.clear();
    for (int i = 0; i < kHostButtons; ++i)
    {
        hostButtons[i] = new GuiButton(10 + i, width / 2 - 100, 44 + i * 22, 200, 20, "");
        hostButtons[i]->enabled2 = false;
        controlList.push_back(hostButtons[i]);
    }
    cancelButton = new GuiButton(0, width / 2 - 100, height - 26, 200, 20, "Cancel");
    controlList.push_back(cancelButton);
    createMessageField(height - 70);
}

void GuiDsiLanJoin::actionPerformed(GuiButton *button)
{
    if (button->id == 0)
    {
        DsiLocalLink::stop();
        backToParent();
    }
    else if (button->id >= 10 && button->id < 10 + kHostButtons)
    {
        DsiLocalLink::joinHost(button->id - 10);
    }
}

void GuiDsiLanJoin::updateScreen()
{
    GuiDsiLanBase::updateScreen();
    const bool scanning = DsiLocalLink::state() == DsiLocalLink::Scanning;
    for (int i = 0; i < kHostButtons; ++i)
    {
        DsiLocalLink::HostEntry entry;
        if (scanning && hostButtons[i] != nullptr && DsiLocalLink::hostEntryAt(i, entry))
        {
            char label[64];
            std::snprintf(label, sizeof(label), "%s  (%d/%d)", entry.name, entry.players, entry.maxPlayers);
            hostButtons[i]->displayString = label;
            hostButtons[i]->enabled = entry.open;
            hostButtons[i]->enabled2 = true;
        }
        else if (hostButtons[i] != nullptr)
            hostButtons[i]->enabled2 = false;
    }
}

void GuiDsiLanJoin::drawScreen(int_t mouseX, int_t mouseY, float_t partialTick)
{
    drawDefaultBackground();
    drawCenteredString(fontRenderer, "Join a nearby game", width / 2, 12, 0xFFFFFF);

    switch (DsiLocalLink::state())
    {
    case DsiLocalLink::RadioStarting:
    case DsiLocalLink::GuestStarting:
        drawCenteredString(fontRenderer, "Activating Wi-Fi chip module...", width / 2, 30, 0xFFFF55);
        break;
    case DsiLocalLink::Scanning:
        drawCenteredString(fontRenderer,
            DsiLocalLink::hostCount() > 0 ? "Tap a game to join" : "Looking for nearby games...",
            width / 2, 30, 0xFFFF55);
        break;
    case DsiLocalLink::Joining:
        drawCenteredString(fontRenderer, "Joining...", width / 2, 30, 0xFFFF55);
        break;
    case DsiLocalLink::Connected:
        drawCenteredString(fontRenderer, "Connected to the host", width / 2, 30, 0x55FF55);
        drawCenteredString(fontRenderer, "(world sharing comes next - chat for now)", width / 2, 42, 0xAAAAAA);
        break;
    case DsiLocalLink::Failed:
        drawCenteredString(fontRenderer, DsiLocalLink::failureText(), width / 2, 30, 0xFF5555);
        break;
    default:
        break;
    }
    if (DsiLocalLink::state() != DsiLocalLink::Failed && DsiLocalLink::failureText()[0] != '\0' &&
        DsiLocalLink::state() != DsiLocalLink::Connected)
        drawCenteredString(fontRenderer, DsiLocalLink::failureText(), width / 2, height - 90, 0xFF8888);

    if (DsiLocalLink::state() == DsiLocalLink::Connected)
    {
        drawLog(64, kLogLines);
        drawRect(22, height - 72, width - 22, height - 58, 0x80000000);
        if (messageField != nullptr)
            messageField->drawTextBox();
    }
    GuiScreen::drawScreen(mouseX, mouseY, partialTick);
}
