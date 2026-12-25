#pragma once
// Plain DS code cache (DSI_CODE_CACHE): most of the game's code is read from the
// .nds into a RAM arena when it is called. See DsiCodeCache.cpp and
// scripts/ds_codecache.pl.
#if defined(DSI_CODE_CACHE)
#include <cstdint>

namespace DsiCodeCache
{
// One log line: arena use, loads, drops.
void logStats();
// For crash reports: an address inside a loaded module as the linker placed it
// (what the build's symbols say); any other address unchanged.
std::uint32_t linkAddress(std::uint32_t addr);
#if defined(DSI_CC_PROFILE)
// Profiling builds: from now on calls are recorded under this phase.
void setPhase(unsigned phase);
#endif
#if defined(DSI_EMU_TEST)
// Emulator test builds, once a frame: with trace, the modules the frame enters
// are recorded (g_ccTrace, DsiCodeCache.cpp).
void emuFrame(bool trace, bool screenOpen);
// Emulator test builds: modules read so far, and the microseconds that took.
void emuLoadTotals(std::uint32_t &loads, std::uint32_t &micros);
#endif
}
#endif
