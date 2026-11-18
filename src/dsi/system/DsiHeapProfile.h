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
// Plain DS: small tables (~45 KB) and small blocks tracked too, to see where
// the first megabyte goes (log ee3b3c29: the menu alone took 815 of 1038 KB).
// Set DSI_NTR_HEAPDIAG to 0 for the release build.
#if defined(DSI_NTR_BUILD)
#ifndef DSI_NTR_HEAPDIAG
#define DSI_NTR_HEAPDIAG 1
#endif
#define DSI_HEAP_PROFILE DSI_NTR_HEAPDIAG
#else
#define DSI_HEAP_PROFILE 1
#endif
#endif

#if DSI_HEAP_PROFILE
// Logs the biggest live sites and the tracked totals. Call it on a slow cadence.
void dsiHeapProfileReport();
#else
inline void dsiHeapProfileReport() {}
#endif

#if DSI_HEAP_PROFILE && defined(DSI_NTR_BUILD)
// Plain DS: once the code in the "dsiboot" section (platform/BootCode.h) has run for the
// last time, turns its memory into a pool of 4 KB pages that 2-4 KB allocations (chunk
// section block ids) take first. Logs what it got. Call once, after startGame().
void dsiReclaimBootCode();
#else
inline void dsiReclaimBootCode() {}
#endif

#endif // DSI_PLATFORM
