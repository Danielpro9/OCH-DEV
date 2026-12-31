#ifdef DSI_PLATFORM

#include "dsi/system/DsiMeshArena.h"

#include <cstdint>
#include <cstdlib>
#include <new>

#include "platform/Log.h"

namespace
{
// Block header: the block's size in bytes, header included (a multiple of 8,
// bit 0 set while it is in use), and the previous block's size, so a freed
// block joins both of its free neighbours at once. A used header of size 0
// closes the arena.
struct Header
{
	std::uint32_t sizeUsed;
	std::uint32_t prevSize;
};
constexpr std::uint32_t kUsed = 1u;
constexpr std::size_t kHeader = sizeof(Header);
constexpr std::size_t kMinSplit = 64; // smaller remainders stay with the block

#if defined(DSI_NTR_BUILD)
// Plain DS: no arena. Reserved in .bss it took 224 KB off the heap ceiling
// (1915 -> 1693 KB, log 4036473a) while the meshes used 29-67 KB of it.
constexpr std::size_t kArenaBytes = 0;
std::uint8_t *g_storage = nullptr;
#elif defined(DSI_AB_LEGACY)
// A/B test build: no arena, as before it existed.
constexpr std::size_t kArenaBytes = 0;
std::uint8_t *g_storage = nullptr;
#else
// DSi: the meshes used up to 156 KB of the 1.5 MB first reserved (log f5b154b0).
constexpr std::size_t kArenaBytes = 512 * 1024;
std::uint8_t *g_storage = nullptr;
#endif

std::uint8_t *g_base = nullptr;
std::uint8_t *g_end = nullptr; // the closing header
std::size_t g_used = 0;
std::size_t g_total = 0;
bool g_tried = false;
// DSi: the start-up code's memory (dsiMeshArenaAdopt()), [g_base, g_bridge)
// in front of the heap block, then a header in use that spans the gap to it
// (g_bridge): the arena's blocks walk across it and never merge with it.
std::uint8_t *g_boot = nullptr;
std::size_t g_bootBytes = 0;
std::uint8_t *g_bridge = nullptr;

inline Header *at(std::uint8_t *p) { return reinterpret_cast<Header *>(p); }
inline std::uint32_t sizeOf(const Header *h) { return h->sizeUsed & ~kUsed; }

bool ready()
{
	if (g_base != nullptr)
		return true;
	if (g_tried || kArenaBytes == 0)
		return false;
	g_tried = true;
	// The start-up code's part, if there is one, is that much less to take
	// from the heap.
	const std::size_t boot = g_bootBytes;
	std::size_t bytes = kArenaBytes - boot;
#if !defined(DSI_NTR_BUILD)
	// DSi: taken once; a smaller one if the heap cannot give that much.
	while (g_storage == nullptr && bytes + boot >= 256 * 1024)
	{
		g_storage = static_cast<std::uint8_t *>(std::malloc(bytes));
		if (g_storage == nullptr)
			bytes /= 2;
	}
	if (g_storage == nullptr)
		return false;
#endif
	Header *first = at(g_storage);
	first->sizeUsed = static_cast<std::uint32_t>(bytes - kHeader);
	first->prevSize = 0;
	g_base = g_storage;
	if (boot != 0 && g_boot + boot <= g_storage)
	{
		// [start-up code block][bridge, in use, to the heap block][heap block].
		Header *bootBlock = at(g_boot);
		bootBlock->sizeUsed = static_cast<std::uint32_t>(boot - kHeader);
		bootBlock->prevSize = 0;
		g_bridge = g_boot + boot - kHeader;
		Header *bridge = at(g_bridge);
		bridge->sizeUsed = static_cast<std::uint32_t>(g_storage - g_bridge) | kUsed;
		bridge->prevSize = bootBlock->sizeUsed;
		first->prevSize = sizeOf(bridge);
		g_base = g_boot;
	}
	else
		g_bridge = nullptr;
	g_end = g_storage + bytes - kHeader;
	Header *last = at(g_end);
	last->sizeUsed = kUsed; // size 0, in use: the end
	last->prevSize = first->sizeUsed;
	g_total = bytes + (g_bridge != nullptr ? boot : 0);
	MC_LOG_INFO("dsi", "mesh arena: %u KB (%u KB of it the start-up code's)\n", static_cast<unsigned>(g_total / 1024),
		static_cast<unsigned>((g_bridge != nullptr ? boot : 0) / 1024));
	return true;
}

inline bool owns(const void *p)
{
	const std::uint8_t *b = static_cast<const std::uint8_t *>(p);
	if (g_base == nullptr)
		return false;
	if (g_bridge != nullptr && b < g_bridge)
		return b >= g_base;
	return b >= g_storage && b < g_end;
}
}

void *dsiMeshArenaAlloc(std::size_t bytes)
{
	if (bytes == 0 || bytes > kArenaBytes || !ready())
		return nullptr;
	const std::uint32_t need = static_cast<std::uint32_t>((bytes + kHeader + 7) & ~std::size_t(7));
	for (std::uint8_t *p = g_base; p < g_end;)
	{
		Header *h = at(p);
		const std::uint32_t size = sizeOf(h);
		if (!(h->sizeUsed & kUsed) && size >= need)
		{
			if (size - need >= kMinSplit)
			{
				Header *rest = at(p + need);
				rest->sizeUsed = size - need;
				rest->prevSize = need;
				at(p + size)->prevSize = size - need;
				h->sizeUsed = need | kUsed;
			}
			else
				h->sizeUsed = size | kUsed;
			g_used += sizeOf(h);
			return p + kHeader;
		}
		p += size;
	}
	return nullptr;
}

bool dsiMeshArenaFree(void *ptr)
{
	if (ptr == nullptr || !owns(ptr))
		return false;
	std::uint8_t *p = static_cast<std::uint8_t *>(ptr) - kHeader;
	Header *h = at(p);
	std::uint32_t size = sizeOf(h);
	g_used -= size;
	// Join the next block, then the previous one, when free.
	Header *next = at(p + size);
	if (!(next->sizeUsed & kUsed))
		size += sizeOf(next);
	if (h->prevSize != 0)
	{
		Header *prev = at(p - h->prevSize);
		if (!(prev->sizeUsed & kUsed))
		{
			size += sizeOf(prev);
			p -= h->prevSize;
			h = prev;
		}
	}
	h->sizeUsed = size;
	at(p + size)->prevSize = size;
	return true;
}

bool dsiMeshArenaCanTake(std::size_t bytes)
{
	if (!ready())
		return false;
	const std::uint32_t need = static_cast<std::uint32_t>((bytes + kHeader + 7) & ~std::size_t(7));
	for (std::uint8_t *p = g_base; p < g_end;)
	{
		const Header *h = at(p);
		if (!(h->sizeUsed & kUsed) && sizeOf(h) >= need)
			return true;
		p += sizeOf(h);
	}
	return false;
}

std::size_t dsiMeshArenaUsedBytes() { return g_used; }
std::size_t dsiMeshArenaSizeBytes()
{
	return g_base != nullptr ? g_total : 0;
}

#if !defined(DSI_NTR_BUILD) && !defined(DSI_AB_LEGACY)
bool dsiMeshArenaAdopt(void *begin, void *end)
{
	std::uintptr_t b = (reinterpret_cast<std::uintptr_t>(begin) + 7u) & ~static_cast<std::uintptr_t>(7u);
	const std::uintptr_t e = reinterpret_cast<std::uintptr_t>(end) & ~static_cast<std::uintptr_t>(7u);
	if (g_boot != nullptr || e <= b || e - b < 4096 || e - b >= kArenaBytes / 2)
		return false;
	if (g_base != nullptr)
	{
		// Built already (a mesh before the start-up ended): built again with
		// this part while nothing is in it; otherwise left as it is.
		if (g_used != 0)
		{
			MC_LOG_INFO("dsi", "mesh arena in use: start-up code not taken\n");
			return false;
		}
		std::free(g_storage);
		g_storage = nullptr;
		g_base = g_end = g_bridge = nullptr;
		g_total = 0;
	}
	g_tried = false;
	g_boot = reinterpret_cast<std::uint8_t *>(b);
	g_bootBytes = e - b;
	return true;
}

extern "C" char __dsiboot_start[] __attribute__((weak));
extern "C" char __dsiboot_end[] __attribute__((weak));

void dsiReclaimBootCode()
{
	if (__dsiboot_start == nullptr || __dsiboot_end == nullptr)
		return;
	const bool taken = dsiMeshArenaAdopt(__dsiboot_start, __dsiboot_end);
	MC_LOG_INFO("dsi", "boot code reclaimed: %u KB of start-up code %s\n",
		static_cast<unsigned>((__dsiboot_end - __dsiboot_start) / 1024), taken ? "-> mesh arena" : "kept (not taken)");
}
#endif

#endif
