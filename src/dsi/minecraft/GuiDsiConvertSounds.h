#pragma once
#ifdef DSI_PLATFORM

#include <vector>

#include "dsi/audio/DsiAudio.h"
#include "dsi/audio/DsiSoundConvert.h"
#include "net/minecraft/src/GuiScreen.h"

// "Convert Sounds" (Heritage options): converts every registered sound that
// has no converted file yet, up front, so none has to be converted in the
// background during play (see platform/audio/SoundManager_DSI.cpp). Effects
// first -- they are what is heard most and take a fraction of a second each
// -- then music and records, which take much longer. Leaving the screen stops
// it; whatever was finished stays converted, and the next run carries on
// with what is left.
class GuiDsiConvertSounds : public GuiScreen
{
public:
	explicit GuiDsiConvertSounds(GuiScreen *parent);
	~GuiDsiConvertSounds() override;

	void initGui() override;
	void updateScreen() override;
	void drawScreen(int_t mouseX, int_t mouseY, float_t partialTick) override;
	void onGuiClosed() override;
	bool doesGuiPauseGame() override { return true; }

protected:
	void keyTyped(char_t c, int_t key) override;
	void actionPerformed(GuiButton *button) override;
	bool allowsPlatformPointerInput() const override { return true; }

private:
	void leave();

	GuiScreen *parentScreen;
	std::vector<DsiSoundJob> jobs;
	std::size_t next;
	int total;
	int converted;
	int failed;
	bool listed;
	DsiSoundConverter converter;
	GuiButton *doneButton;
};

#endif // DSI_PLATFORM
