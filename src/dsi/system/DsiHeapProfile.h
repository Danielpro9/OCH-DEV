#pragma once
#ifdef DSI_PLATFORM

// Live-allocation profile by call site, for finding what fills the heap in a
// long session. Replaces the global operator new/delete: every allocation of
// at least kDsiHeapProfileMinBytes is remembered (address -> size, site) until
// it is freed, where a site is the call chain of the allocation as up to
// three return addresses. dsiHeapProfileReport() logs the sites holding the
// most live bytes; the addresses are resolved offline against the ROM's symbol
// list (dist/dsi/OptiCraftDsi.sym.gz, written by CI).
//
// On for the RAM work: only blocks of 512 B or more are tracked (8192
// addresses, 512 sites) -- the ones that hold the megabytes; at 128 B its
// tables filled within a minute (9700 blocks dropped in log bfa85b8c) and
// every small allocation paid a stack scan.
//
// 0 removes it completely (no operator new replacement, nothing to link).
#ifndef DSI_HEAP_PROFILE
#define DSI_HEAP_PROFILE 1
#endif

#if DSI_HEAP_PROFILE
// Logs the biggest live sites and the tracked totals. Call it on a slow cadence.
void dsiHeapProfileReport();
#else
inline void dsiHeapProfileReport() {}
#endif

#endif // DSI_PLATFORM
