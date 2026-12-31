#pragma once
// Emulator test builds only (DSI_EMU_TEST): inclusive time of a scope, by
// name, logged with the entity tick lines (World.cpp) every 200 world ticks.
// Everywhere else DSI_EMU_SCOPE() is nothing.
#if defined(DSI_EMU_TEST) && !defined(DSI_EMU_NO_SCOPES)
#include <cstdint>
#include "platform/PlatformCompat.h"
struct DsiEmuScopeSlot
{
	const char *name;
	std::uint64_t us;
	unsigned calls;
	unsigned maxUs;
};
DsiEmuScopeSlot *dsiEmuScopeSlot(const char *name);
void dsiEmuScopeReport(unsigned ticks);
struct DsiEmuScope
{
	DsiEmuScopeSlot *slot;
	std::uint64_t startUs;
	explicit DsiEmuScope(DsiEmuScopeSlot *s) : slot(s), startUs(PlatformCompat::getMonotonicMicros()) {}
	~DsiEmuScope()
	{
		const unsigned us = static_cast<unsigned>(PlatformCompat::getMonotonicMicros() - startUs);
		slot->us += us;
		++slot->calls;
		if (us > slot->maxUs)
			slot->maxUs = us;
	}
};
#define DSI_EMU_SCOPE_CAT2(a, b) a##b
#define DSI_EMU_SCOPE_CAT(a, b) DSI_EMU_SCOPE_CAT2(a, b)
#define DSI_EMU_SCOPE(name) \
	static DsiEmuScopeSlot *const DSI_EMU_SCOPE_CAT(dsiEmuScopeSlot_, __LINE__) = dsiEmuScopeSlot(name); \
	DsiEmuScope DSI_EMU_SCOPE_CAT(dsiEmuScope_, __LINE__)(DSI_EMU_SCOPE_CAT(dsiEmuScopeSlot_, __LINE__))
// Calls of a few hot lookups by return address (DsiEmuAutopilot.cpp), and
// how many of them took the slower path (`flag`); logged and cleared with the
// frame phases. Only with DSI_EMU_CALL_SITES as well: at ~100 calls a frame
// the counting itself costs ~0.3 ms of emulated time a frame (U22x), which
// would skew every other measurement of the same run.
#if defined(DSI_EMU_CALL_SITES)
extern "C" void dsiEmuCountCall(unsigned kind, unsigned long site, unsigned flag);
#define DSI_EMU_COUNT_CALL(kind, flag) \
	dsiEmuCountCall((kind), reinterpret_cast<unsigned long>(__builtin_return_address(0)), (flag) ? 1u : 0u)
#else
#define DSI_EMU_COUNT_CALL(kind, flag) ((void)0)
#endif
#else
// DSI_EMU_NO_SCOPES (emulator profiling builds): no scope timers -- each one
// reads the clock twice, ~10% of a 16.78 MHz frame in a sampled run.
#define DSI_EMU_SCOPE(name) ((void)0)
#define DSI_EMU_COUNT_CALL(kind, flag) ((void)0)
#endif
