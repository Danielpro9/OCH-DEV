#pragma once

#include "LegacyOptionsScreen.h"

class GuiButton;
class LegacyOptionCheckbox;

// Video settings -> "More Options" (DS and DSi): the video options that do not
// fit on the first screen. For now the Shaders option.
class LegacyVideoMoreOptions : public LegacyOptionsScreen
{
public:
    LegacyVideoMoreOptions(GuiScreen *parent, GameSettings *settings,
        LegacyOptionsBackgroundMode backgroundMode = LegacyOptionsBackgroundMode::Panorama);
    void initGui() override;
    void drawScreen(int_t mouseX, int_t mouseY, float_t partialTick) override;

protected:
    void actionPerformed(GuiButton *button) override;

private:
    LegacyOptionCheckbox *shadersCheckbox = nullptr;
};
