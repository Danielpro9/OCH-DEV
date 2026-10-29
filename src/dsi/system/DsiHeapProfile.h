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
