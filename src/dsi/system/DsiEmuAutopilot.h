#pragma once
// Emulator test builds only (DSI_EMU_TEST): see DsiEmuAutopilot.cpp.
#if defined(DSI_EMU_TEST)
#include <cstdint>
void dsiEmuAutopilotFrame();
std::uint32_t dsiEmuKeysHeld();
std::uint32_t dsiEmuKeysDown();
#endif
