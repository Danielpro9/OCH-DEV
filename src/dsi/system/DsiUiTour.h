#pragma once
// Emulator test builds only (DSI_EMU_TEST): the menu tour, see DsiUiTour.cpp.
#if defined(DSI_EMU_TEST)
#include <cstdint>
struct touchPosition;
// The buttons the input code reads: the autopilot's (DsiEmuAutopilot.cpp) and
// the tour's on top of the real ones.
std::uint32_t dsiUiTourKeysHeld();
std::uint32_t dsiUiTourKeysDown();
std::uint32_t dsiUiTourKeysUp();
// The touch screen: where the tour taps, else the real one.
void dsiUiTourTouchRead(touchPosition *touch);
// A shot of the bottom screen now (the debugger's breakpoint dumps it).
void dsiEmuShotReady(int id);
#endif
