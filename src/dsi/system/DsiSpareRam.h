#pragma once

#include <cstddef>

// Plain DS: memory outside the linked program and the heap, used for buffers
// that live for the whole run (system/DsiSpareRam.cpp):
//
//   - the 32 KB of shared WRAM at 0x03000000. The DS builds link the ARM7 into
//     its own 64 KB (arm7/Makefile), so all of it can be the ARM9's. Uncached:
//     for buffers that are not in a hot loop.
//   - the top of main RAM. libnds keeps the last 48 KB (0x023F4000) for a
//     loader's bootstub, the code that takes the console back to the menu the
//     game was started from. With no bootstub there, the heap is raised over
//     it (dsiSpareRamClaimTop(), +40 KB); with one, what lies above the loader
//     is handed out here.
//
// Blocks are handed out in order and never given back. Elsewhere (the DSi
// build, the DS build started in DSi mode, or once the spare memory is spent)
// they come from the heap. Always zeroed; never null (a failed heap
// allocation throws std::bad_alloc).
void *dsiSpareRamTake(std::size_t bytes);

// Called before the heap ceiling is first measured (system/DsiEarlyMemory.cpp).
void dsiSpareRamClaimTop();

// Right before exit(): when the heap was raised over the bootstub's place, a
// word there that happened to read "bootstub" would send exit() to it.
void dsiSpareRamBeforeExit();

// For a buffer declared as a pointer to its rows, so that indexing it reads
// as it did when it was an array: T (*rows)[N] = dsiSpareRamRows<T, N>(count).
template <class T, std::size_t N>
T (*dsiSpareRamRows(std::size_t count))[N]
{
	return static_cast<T (*)[N]>(dsiSpareRamTake(sizeof(T) * N * count));
}

template <class T>
T *dsiSpareRamArray(std::size_t count)
{
	return static_cast<T *>(dsiSpareRamTake(sizeof(T) * count));
}
