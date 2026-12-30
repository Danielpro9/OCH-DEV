#pragma once

#include "GuiScreen.h"
#include "dsi/system/DsiMenuCode.h"
#include <string>

class GuiTextField;
class GuiButton;
class ISaveFormat;

// net.minecraft.src.GuiCreateWorld
class GuiCreateWorld : public GuiScreen
{
#if defined(DSI_NTR_BUILD)
	// Its code is lent to the world while no such screen exists (DsiMenuCode.h).
	DsiMenuCode::LiveScreen dsiLiveScreen;
#endif
public:
    GuiCreateWorld(GuiScreen *parent);
    ~GuiCreateWorld() override;

    void updateScreen() override;
    void initGui() override;
    void onGuiClosed() override;

    static std::string generateUnusedFolderName(ISaveFormat *fmt, const std::string &base);

protected:
    void actionPerformed(GuiButton *button) override;
    void keyTyped(char_t c, int_t key) override;
    void mouseClicked(int_t x, int_t y, int_t button) override;

public:
    void drawScreen(int_t mouseX, int_t mouseY, float_t partialTick) override;
    void selectNextField() override;

protected:
    void updateFolderName();
    void updateButtonText();

    GuiScreen *parentScreen;
    GuiTextField *textboxWorldName;
    GuiTextField *textboxSeed;
    std::string folderName;
    std::string gameMode;
    bool generateStructures;
    bool hardcore;
    bool createClicked;
    bool moreOptions;
    GuiButton *gameModeButton;
    GuiButton *moreWorldOptionsButton;
    GuiButton *generateStructuresButton;
    GuiButton *worldTypeButton;
    GuiButton *worldSizeButton;
    bool limitedWorld;
    // "Terrain generation": WorldGenProfile::kBreeze (first), kSimplified, kJava
    // or kBeta. Offered where the build has more than one (offersTerrainChoice()).
    GuiButton *terrainGeneratorButton;
    // The generator after `current` on the "Terrain" button.
    static int_t nextTerrainGenerator(int_t current);
    int_t terrainGenerator;
    static bool offersTerrainChoice();
    std::string gameModeDescriptionLine1;
    std::string gameModeDescriptionLine2;
    std::string seed;
    std::string localizedNewWorldText;
    int_t worldTypeIndex;
};
