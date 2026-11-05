#pragma once

// "Open to LAN" screens for the direct DS-to-DS wireless link (see
// DsiLocalLink.h). The host opens the first from the pause menu; the guest
// opens the second from the main menu's Multiplayer button.

#include "net/minecraft/src/GuiScreen.h"

#include <string>
#include <vector>

class GuiTextField;

// Shared by both screens: the chat-style log and the message field.
class GuiDsiLanBase : public GuiScreen
{
public:
    ~GuiDsiLanBase() override;
    void updateScreen() override;
    bool doesGuiPauseGame() override { return false; }

protected:
    void keyTyped(char_t c, int_t key) override;
    void createMessageField(int_t y);
    void drawLog(int_t topY, int_t lines);
    void addLogLine(const std::string &line);
    void pumpLink();
    void backToParent();

    GuiScreen *parent = nullptr;
    GuiTextField *messageField = nullptr;
    std::vector<std::string> log;
    const char *selfName = "You";
    const char *peerName = "Friend";
};

class GuiDsiLanHost : public GuiDsiLanBase
{
public:
    explicit GuiDsiLanHost(GuiScreen *parentScreen);
    void initGui() override;
    void drawScreen(int_t mouseX, int_t mouseY, float_t partialTick) override;

protected:
    void actionPerformed(GuiButton *button) override;
};

class GuiDsiLanJoin : public GuiDsiLanBase
{
public:
    explicit GuiDsiLanJoin(GuiScreen *parentScreen);
    void initGui() override;
    void updateScreen() override;
    void drawScreen(int_t mouseX, int_t mouseY, float_t partialTick) override;

protected:
    void actionPerformed(GuiButton *button) override;

private:
    static constexpr int kHostButtons = 4;
    GuiButton *hostButtons[kHostButtons] = {};
    GuiButton *cancelButton = nullptr;
};
