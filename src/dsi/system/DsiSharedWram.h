#pragma once

#include <cstddef>

// Plain DS: the 32 KB of shared WRAM at 0x03000000. The DS builds link the
// ARM7 into its own 64 KB (arm7/Makefile), so all of it can be the ARM9's:
// blocks for buffers that live for the whole run, handed out in order and
// never given back. Elsewhere (the DSi build, the DS build started in DSi
// mode, or once the 32 KB are spent) the blocks come from the heap. Always
// zeroed; never null (a failed heap allocation throws std::bad_alloc).
void *dsiSharedWramTake(std::size_t bytes);

// For a buffer declared as a pointer to its rows, so that indexing it reads
// as it did when it was an array: T (*rows)[N] = dsiSharedWramRows<T, N>(count).
template <class T, std::size_t N>
T (*dsiSharedWramRows(std::size_t count))[N]
{
	return static_cast<T (*)[N]>(dsiSharedWramTake(sizeof(T) * N * count));
}

template <class T>
T *dsiSharedWramArray(std::size_t count)
{
	return static_cast<T *>(dsiSharedWramTake(sizeof(T) * count));
}
