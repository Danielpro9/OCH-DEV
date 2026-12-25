#ifdef DSI_PLATFORM

#include "platform/Log.h"
#include "dsi/system/DsiEarlyMemory.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/system/DsiSpareRam.h"

#include <nds.h>
#include <malloc.h>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

extern "C" char __dtcm_start[]; // the main thread's stack: from __sp_usr down to here
extern "C" char __sp_usr[];

namespace
{
u32 g_heapCeiling = 0;
u8* g_heapStart = nullptr;

// The stack is the ~8 KB of DTCM below __sp_usr. Past them it goes on, without
// a fault, into the main RAM mirror right below, uncached and (on a plain DS)
// where the end of the heap is. The unused part is painted at start-up, so the
// log can tell how deep it really went (dsiGetStackDeepest()).
constexpr u32 kStackPaint = 0xc5a5c5a5u;

void paintStack()
{
	u32 here;
	for (u32 *w = reinterpret_cast<u32 *>(__dtcm_start); w < &here - 64; ++w)
		*const_cast<volatile u32 *>(w) = kStackPaint;
}
}

// -----------------------------------------------------------------------------
// The budget, enforced
// -----------------------------------------------------------------------------
// Confirmed against BlocksDS's own docs (docs/internal/memory_map.md section 4,
// docs/guides/usage_notes.md "ARM9 options"): a retail DSi's main RAM is a real,
// usable 16 MB once the ARM9 binary is built against dsi_arm9.specs (see
// src/dsi/Makefile) and the ROM is actually launched DSi-enhanced -- no
// SCFG_EXT register poking needed from game code, the crt0 that ships with that
// specs file does it. isDSiMode() below confirms it actually happened at boot,
// since that also depends on how the .nds is launched (DSi Menu / a loader
// that respects the DSi-enhanced header), not just on how it was compiled. So
// the full 16 MB genuinely is available -- this is a deliberate choice to use
// less of it, not a hardware/toolchain limit.
//
// Raised from an initial 8 MB (half of 16, mirroring the PS2 port's ~14-of-32)
// to 12 MB (three quarters) after discussion: a DSi-enhanced title fully owns
// the console the way most PS2 games do too -- there is no background menu it
// has to coexist with, a soft reset is the way out either way -- so there is
// less reason to hold back half of it than the original PS2-ratio guess
// assumed.
//
// Raised again, 12 -> 15 MB, once real hardware finally reported actual
// numbers: a debug.log heartbeat trace covering normal single-player
// exploration (chunk loads, a death/respawn cycle, several minutes of play)
// peaked at ~8059/12288 KB -- comfortably under the old ceiling the whole
// time, let alone the full 16 MB. That is exactly the "once a real run
// reports actual resident/committed numbers, move this" trigger the previous
// version of this comment was waiting for. 15 MB keeps a deliberate 1 MB
// margin rather than claiming the last byte: still a cushion against our own
// bugs (leaks, fragmentation, an unexpectedly large allocation), just a
// smaller one now that real usage data says the game is nowhere near the
// ceiling. Revisit downward if a future run shows instability near the new
// ceiling instead.
//
// reduceHeapSize() is libnds's tool for enforcing this: called here before
// anything has allocated, it shrinks the malloc ceiling by a fixed number of
// bytes, so whatever is held back is never handed out no matter what the game
// does later -- an enforced ceiling, not a number game code has to remember to
// respect.
//
// On a plain NDS-compatible build/launch (~3.5-4 MB natural ceiling) this is a
// no-op: the natural ceiling is already below the target, so there is nothing
// to trim.
constexpr u32 DSI_HEAP_BUDGET_TARGET_KB = 15 * 1024; // 15 of 16 MB, 1 MB safety margin

namespace DsiEarlyMemory
{

void captureInitialState()
{
	if (g_heapCeiling != 0)
		return;

	paintStack();
	dsiSpareRamClaimTop(); // plain DS: the bootstub's 40 KB to the heap when no loader left one
	g_heapStart = getHeapStart();
	u32 ceilingBytes = static_cast<u32>(getHeapLimit() - g_heapStart);

	const u32 targetBytes = DSI_HEAP_BUDGET_TARGET_KB * 1024u;
	if (ceilingBytes > targetBytes)
	{
		reduceHeapSize(ceilingBytes - targetBytes);
		ceilingBytes = static_cast<u32>(getHeapLimit() - g_heapStart);
	}
	g_heapCeiling = ceilingBytes;

	MC_LOG_INFO("dsi", "dsi mode (TWL): %s\n", isDSiMode() ? "yes" : "no");
	MC_LOG_INFO("dsi", "heap ceiling %u KB (budget %u KB)\n",
	       (unsigned)(g_heapCeiling / 1024u), (unsigned)DSI_HEAP_BUDGET_TARGET_KB);
}

} // namespace DsiEarlyMemory

u32 dsiGetHeapCeiling()
{
	DsiEarlyMemory::captureInitialState();
	return g_heapCeiling;
}

u32 dsiGetStackBytes()
{
	return static_cast<u32>(__sp_usr - __dtcm_start);
}

u32 dsiGetStackDeepest()
{
	const u32 *w = reinterpret_cast<const u32 *>(__dtcm_start);
	const u32 *const top = reinterpret_cast<const u32 *>(__sp_usr);
	while (w < top && *w == kStackPaint)
		++w;
	return static_cast<u32>(top - w) * sizeof(u32);
}

u32 dsiGetHeapCommitted()
{
	DsiEarlyMemory::captureInitialState();
	return static_cast<u32>(getHeapEnd() - g_heapStart);
}

// Weak: if this C library has no mallinfo() the address is null and these
// report 0 instead of failing the link. See dsiGetHeapInUse() (DsiEarlyInit.h).
#pragma weak mallinfo

namespace
{
bool dsiReadMallinfo(struct mallinfo &out)
{
	if (&mallinfo == nullptr)
		return false;
	out = mallinfo();
	return true;
}
}

u32 dsiGetHeapInUse()
{
	struct mallinfo mi;
	return dsiReadMallinfo(mi) ? static_cast<u32>(mi.uordblks) : 0u;
}

#if defined(DSI_NTR_BUILD)
// -----------------------------------------------------------------------------
// Bytes in use, kept as blocks come and go
// -----------------------------------------------------------------------------
// mallinfo() walks every chunk of the heap, live and free: ~4500 of them in
// play, ~3 ms on the plain DS (emulator flight U14r: "ram:read" 2881 us), and
// the RAM counter asked every 15 frames -- one frame in fifteen over the 60 FPS
// budget for as long as the counter is shown. The linker routes every call to
// the C allocator here instead (-Wl,--wrap=malloc,... in Makefile.game, plain
// DS only), and each block's chunk is added when handed out and taken off when
// given back: the same sum mallinfo() makes (uordblks: each in-use chunk's
// size, malloc_usable_size() plus the 4-byte size word), read in O(1).
// Calls the allocator makes to itself (realloc moving a block, memalign's
// trims) stay inside libnds's dlmalloc.c.o and are not seen here; their
// result is. The chunks it holds for itself (its state) are not counted: the
// first read takes the difference from one mallinfo() (dsiGetHeapInUse()).
namespace
{
std::uint32_t g_liveChunkBytes = 0;
inline std::uint32_t chunkBytes(void *p)
{
	return static_cast<std::uint32_t>(malloc_usable_size(p)) + 4u;
}
}

extern "C"
{
void *__real_malloc(std::size_t n);
void __real_free(void *p);
void *__real_realloc(void *p, std::size_t n);
void *__real_calloc(std::size_t count, std::size_t n);
void *__real_memalign(std::size_t align, std::size_t n);
void *__real_aligned_alloc(std::size_t align, std::size_t n);

__attribute__((used)) void *__wrap_malloc(std::size_t n)
{
	void *p = __real_malloc(n);
	if (p != nullptr)
		g_liveChunkBytes += chunkBytes(p);
	return p;
}

__attribute__((used)) void __wrap_free(void *p)
{
	if (p == nullptr)
		return;
	g_liveChunkBytes -= chunkBytes(p);
	__real_free(p);
}

__attribute__((used)) void *__wrap_realloc(void *p, std::size_t n)
{
	const std::uint32_t before = p != nullptr ? chunkBytes(p) : 0u;
	void *q = __real_realloc(p, n);
	if (q != nullptr)
		g_liveChunkBytes += chunkBytes(q) - before;
	else if (p != nullptr && n == 0)
		g_liveChunkBytes -= before; // dlmalloc's realloc(p, 0) frees p
	return q;
}

__attribute__((used)) void *__wrap_calloc(std::size_t count, std::size_t n)
{
	void *p = __real_calloc(count, n);
	if (p != nullptr)
		g_liveChunkBytes += chunkBytes(p);
	return p;
}

__attribute__((used)) void *__wrap_memalign(std::size_t align, std::size_t n)
{
	void *p = __real_memalign(align, n);
	if (p != nullptr)
		g_liveChunkBytes += chunkBytes(p);
	return p;
}

__attribute__((used)) void *__wrap_aligned_alloc(std::size_t align, std::size_t n)
{
	void *p = __real_aligned_alloc(align, n);
	if (p != nullptr)
		g_liveChunkBytes += chunkBytes(p);
	return p;
}
}

u32 dsiGetHeapInUseFast()
{
	// What the allocator holds for itself, from one walk (the first read).
	static bool s_haveBase = false;
	static std::uint32_t s_base = 0;
	if (!s_haveBase)
	{
		struct mallinfo mi;
		if (!dsiReadMallinfo(mi))
			return 0u;
		s_base = static_cast<std::uint32_t>(mi.uordblks) - g_liveChunkBytes;
		s_haveBase = true;
	}
	const std::uint32_t inUse = g_liveChunkBytes + s_base;
#if defined(DSI_EMU_TEST)
	// Emulator test builds: one read in eight also walks the heap and compares.
	static unsigned s_reads = 0, s_mismatches = 0;
	if ((++s_reads & 7u) == 0u)
	{
		struct mallinfo mi;
		if (dsiReadMallinfo(mi) && static_cast<std::uint32_t>(mi.uordblks) != inUse && ++s_mismatches <= 8u)
			MC_LOG_INFO("dsi.perf", "heap in-use counter MISMATCH counted=%u mallinfo=%u\n", (unsigned)inUse,
				(unsigned)mi.uordblks);
		if ((s_reads & 255u) == 0u)
			MC_LOG_INFO("dsi.perf", "heap in-use counter checked=%u mismatches=%u\n", s_reads / 8u, s_mismatches);
	}
#endif
	return inUse;
}
#endif

u32 dsiGetHeapFreeInside()
{
	struct mallinfo mi;
	return dsiReadMallinfo(mi) ? static_cast<u32>(mi.fordblks) : 0u;
}

u32 dsiGetHeapFreeBlocks()
{
	struct mallinfo mi;
	return dsiReadMallinfo(mi) ? static_cast<u32>(mi.ordblks) : 0u;
}

u32 dsiLargestFreeBlock()
{
	// Binary search on real allocations, 4 KB granularity up to 2 MB.
	u32 lo = 0, hi = 512;
	while (lo < hi)
	{
		const u32 mid = (lo + hi + 1) / 2;
		void *p = std::malloc(static_cast<std::size_t>(mid) * 4096u);
		__asm__ __volatile__("" : "+r"(p) : : "memory");
		if (p != nullptr)
		{
			std::free(p);
			lo = mid;
		}
		else
			hi = mid - 1;
	}
	return lo * 4096u;
}

#endif // DSI_PLATFORM
