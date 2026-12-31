#pragma once
// Emulator test builds only (DSI_EMU_TEST): see DsiEmuScenarios.cpp.
#if defined(DSI_EMU_TEST)
class Minecraft;
void dsiEmuScenarioFrame(Minecraft *mc, int playFrame, int hoverAt);
bool dsiEmuScenarioOwnsCamera(Minecraft *mc);
#endif
