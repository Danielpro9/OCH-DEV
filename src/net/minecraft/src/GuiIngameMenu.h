#pragma once

#include "GuiScreen.h"
#include <string>
#include "platform/PlatformConfig.h"

// net.minecraft.src.GuiIngameMenu
class GuiIngameMenu : public GuiScreen
{
public:
	GuiIngameMenu();

	void initGui() override;
	void onGuiClosed() override;
#if PLATFORM_DSI
	// Drops the pause flow's textures once no pause screen is open any more.
	static void dsiReleasePauseTextures(Minecraft *mc);
private:
	static bool s_pauseTexturesHeld;
public:
#endif

protected:
	void handleSpecializedMenuInput() override;
	bool usesSpecializedMenuNavigation() const override;
	void actionPerformed(GuiButton *button) override;
	void keyTyped(char_t c, int_t key) override;

public:
	void updateScreen() override;
	void drawScreen(int_t mouseX, int_t mouseY, float_t partialTick) override;

private:
	void syncLegacySelection();
	void moveLegacySelection(int_t direction);
	void activateLegacySelection();
	void closeLegacyPause();
	bool dsiLanButtonShown() const;
	std::string dsiLanButtonLabel() const;

	int_t updateCounter2;
	// DSi: still saving (the save runs a step a tick in updateScreen()).
	bool savePending = true;
	// DSi: when the next pause-menu save step may run (System::currentTimeMillis()).
	long_t dsiNextSaveMillis = 0;
	int_t updateCounter;
	int_t selectedControlIndex;
	int_t hoveredControlIndex;
#if PLATFORM_PS2 || PLATFORM_WII || PLATFORM_DSI
	long_t legacyPauseOpenedAtMillis;
#endif
#if PLATFORM_PS2
	bool ps2PauseStartReleaseLatch;
#endif
};
