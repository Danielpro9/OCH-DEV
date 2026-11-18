#ifdef DSI_PLATFORM
#include "DsiHeapProfile.h"

#if DSI_HEAP_PROFILE

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>

#include "platform/Log.h"
#include "dsi/DsiEarlyInit.h"

namespace
{
#if defined(DSI_NTR_BUILD)
// Plain DS: only blocks of 1 KB and up, small tables (~8 KB of .bss against 60 KB
// before). The big consumers are what is hunted here, and every KB of the heap
// counts; the out-of-memory report with the caller stays.
constexpr std::size_t kMinBytes = 1024;
constexpr std::uint32_t kTableSize = 1024;
constexpr std::uint32_t kSiteCount = 512;
constexpr int kReportRanks = 32;
#else
constexpr std::size_t kMinBytes = 512; // the blocks that hold the megabytes; small ones pay nothing
constexpr std::uint32_t kTableSize = 8192;  // power of two
constexpr std::uint32_t kSiteCount = 2048;  // power of two (512 filled up: log f4939ed4 dropped 6492 blocks, half the heap unseen)
constexpr int kReportRanks = 16;
#endif
constexpr unsigned kStackWords = 96;

struct Site
{
	std::uint32_t chain[3];
	std::uint32_t bytes;
	std::uint32_t count;
};

void *g_keys[kTableSize];
std::uint32_t g_sizes[kTableSize];
std::uint16_t g_siteOf[kTableSize];
Site g_sites[kSiteCount];
std::uint32_t g_liveBytes = 0;
std::uint32_t g_liveCount = 0;
std::uint32_t g_dropped = 0;
std::uint32_t g_droppedSites = 0; // of those: no free call-site slot
bool g_busy = false;

inline std::uint32_t hashPointer(const void *p)
{
	return (static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(p)) >> 3) * 2654435761u >> 18;
}

// A word that is the address an earlier BL/BLX would return to: the halfword
// (Thumb, odd address) or word (ARM) just before it is a call instruction.
extern "C" char __text_start[];
extern "C" char __text_end[];
extern "C" char __dtcm_top[];

bool looksLikeReturnAddress(std::uint32_t w)
{
	const std::uint32_t lo = reinterpret_cast<std::uintptr_t>(__text_start) + 4u;
	const std::uint32_t hi = reinterpret_cast<std::uintptr_t>(__text_end);
	if (w >= lo && w < hi)
	{
		if (w & 1u)
		{
			const std::uint16_t before = *reinterpret_cast<const std::uint16_t *>(w - 3u);
			return (before & 0xF800u) == 0xF800u || (before & 0xF800u) == 0xE800u || (before & 0xFF87u) == 0x4780u;
		}
		if (w & 3u)
			return false;
		const std::uint32_t before = *reinterpret_cast<const std::uint32_t *>(w - 4u);
		return (before & 0x0F000000u) == 0x0B000000u || (before & 0x0FFFFFF0u) == 0x012FFF30u;
	}
	return false;
}

std::uint16_t siteFor(std::uint32_t first, const std::uint32_t *frame)
{
	std::uint32_t chain[3] = {first, 0, 0};
	unsigned found = 1;
	// Never read past the top of the stack (DTCM ends right after it).
	unsigned limit = kStackWords;
	const std::uintptr_t top = reinterpret_cast<std::uintptr_t>(__dtcm_top);
	const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(frame);
	if (at < top && (top - at) / 4u < limit)
		limit = static_cast<unsigned>((top - at) / 4u);
	else if (at >= top || at < top - 0x4000u)
		limit = 0; // not on the DTCM stack: keep only the direct caller
	for (unsigned i = 0; i < limit && found < 3; ++i)
	{
		const std::uint32_t w = frame[i];
		if (w != first && looksLikeReturnAddress(w))
			chain[found++] = w;
	}
	std::uint32_t h = (chain[0] * 2654435761u) ^ (chain[1] * 40503u) ^ (chain[2] * 2246822519u);
	for (std::uint32_t probe = 0; probe < kSiteCount; ++probe)
	{
		const std::uint32_t slot = (h + probe) & (kSiteCount - 1u);
		Site &s = g_sites[slot];
		if (s.chain[0] == 0)
		{
			s.chain[0] = chain[0];
			s.chain[1] = chain[1];
			s.chain[2] = chain[2];
			return static_cast<std::uint16_t>(slot);
		}
		if (s.chain[0] == chain[0] && s.chain[1] == chain[1] && s.chain[2] == chain[2])
			return static_cast<std::uint16_t>(slot);
	}
	return 0xffffu;
}

void record(void *p, std::size_t n, std::uint32_t lr, const std::uint32_t *frame)
{
	if (g_busy)
		return;
	g_busy = true;
	std::uint32_t i = hashPointer(p) & (kTableSize - 1u);
	std::uint32_t probes = 0;
	while (g_keys[i] != nullptr && probes < 64u)
	{
		i = (i + 1u) & (kTableSize - 1u);
		++probes;
	}
	const std::uint16_t site = siteFor(lr, frame);
	if (g_keys[i] != nullptr || site == 0xffffu)
	{
		++g_dropped;
		if (site == 0xffffu)
			++g_droppedSites;
		g_busy = false;
		return;
	}
	g_keys[i] = p;
	g_sizes[i] = static_cast<std::uint32_t>(n);
	g_siteOf[i] = site;
	g_sites[site].bytes += static_cast<std::uint32_t>(n);
	++g_sites[site].count;
	g_liveBytes += static_cast<std::uint32_t>(n);
	++g_liveCount;
	g_busy = false;
}

void forget(void *p)
{
	std::uint32_t i = hashPointer(p) & (kTableSize - 1u);
	bool found = false;
	for (std::uint32_t probes = 0; probes <= 64u; ++probes)
	{
		if (g_keys[i] == nullptr)
			return;
		if (g_keys[i] == p)
		{
			found = true;
			break;
		}
		i = (i + 1u) & (kTableSize - 1u);
	}
	if (!found)
		return;
	Site &s = g_sites[g_siteOf[i]];
	s.bytes -= g_sizes[i];
	--s.count;
	g_liveBytes -= g_sizes[i];
	--g_liveCount;
	// Backward-shift deletion keeps every probe chain unbroken.
	std::uint32_t hole = i;
	std::uint32_t j = i;
	for (;;)
	{
		j = (j + 1u) & (kTableSize - 1u);
		if (g_keys[j] == nullptr)
			break;
		const std::uint32_t home = hashPointer(g_keys[j]) & (kTableSize - 1u);
		// Move j into the hole if its home is cyclically not in (hole, j].
		const bool inRange = hole <= j ? (home > hole && home <= j) : (home > hole || home <= j);
		if (inRange)
			continue;
		g_keys[hole] = g_keys[j];
		g_sizes[hole] = g_sizes[j];
		g_siteOf[hole] = g_siteOf[j];
		hole = j;
	}
	g_keys[hole] = nullptr;
}

inline void *allocate(std::size_t n, bool mayThrow, std::uint32_t lr, const std::uint32_t *frame)
{
	void *p = std::malloc(n != 0 ? n : 1);
	if (p == nullptr)
	{
		if (mayThrow)
		{
			// The throw usually cannot be caught on the plain DS: most
			// translation units there are built without unwind tables, so it
			// ends in abort() and the console powers off (log 27e5ebef). Leave
			// the evidence in the log first.
			static unsigned reports = 0;
			if (reports < 16u)
			{
				// Who asked: the direct caller and up to two more return addresses
				// found on the stack (same scheme as siteFor()), for the ROM's symbols.
				std::uint32_t chain[3] = {lr, 0, 0};
				unsigned found = 1;
				{
					unsigned limit = kStackWords;
					const std::uintptr_t top = reinterpret_cast<std::uintptr_t>(__dtcm_top);
					const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(frame);
					if (at < top && (top - at) / 4u < limit)
						limit = static_cast<unsigned>((top - at) / 4u);
					else if (at >= top || at < top - 0x4000u)
						limit = 0;
					for (unsigned i = 0; i < limit && found < 3; ++i)
					{
						const std::uint32_t w = frame[i];
						if (w != lr && looksLikeReturnAddress(w))
							chain[found++] = w;
					}
				}
				MC_LOG_ERROR("dsi", "out of memory: operator new(%u) failed, heap inUse=%u KB freeInside=%u KB, caller %08x %08x %08x\n",
					(unsigned)n, (unsigned)(dsiGetHeapInUse() / 1024u), (unsigned)(dsiGetHeapFreeInside() / 1024u),
					(unsigned)chain[0], (unsigned)chain[1], (unsigned)chain[2]);
				if (reports++ == 0u)
					dsiHeapProfileReport();
			}
			throw std::bad_alloc();
		}
		return nullptr;
	}
	if (n >= kMinBytes)
		record(p, n, lr, frame);
	return p;
}
} // namespace

void *operator new(std::size_t n)
{
	return allocate(n, true, reinterpret_cast<std::uint32_t>(__builtin_return_address(0)),
		static_cast<const std::uint32_t *>(__builtin_frame_address(0)));
}

void *operator new[](std::size_t n)
{
	return allocate(n, true, reinterpret_cast<std::uint32_t>(__builtin_return_address(0)),
		static_cast<const std::uint32_t *>(__builtin_frame_address(0)));
}

void *operator new(std::size_t n, const std::nothrow_t &) noexcept
{
	return allocate(n, false, reinterpret_cast<std::uint32_t>(__builtin_return_address(0)),
		static_cast<const std::uint32_t *>(__builtin_frame_address(0)));
}

void *operator new[](std::size_t n, const std::nothrow_t &) noexcept
{
	return allocate(n, false, reinterpret_cast<std::uint32_t>(__builtin_return_address(0)),
		static_cast<const std::uint32_t *>(__builtin_frame_address(0)));
}

void operator delete(void *p) noexcept
{
	if (p == nullptr)
		return;
	forget(p);
	std::free(p);
}

void operator delete[](void *p) noexcept
{
	operator delete(p);
}

void operator delete(void *p, const std::nothrow_t &) noexcept
{
	operator delete(p);
}

void operator delete[](void *p, const std::nothrow_t &) noexcept
{
	operator delete(p);
}

void operator delete(void *p, std::size_t) noexcept
{
	operator delete(p);
}

void operator delete[](void *p, std::size_t) noexcept
{
	operator delete(p);
}

void dsiHeapProfileReport()
{
	MC_LOG_INFO("dsi", "heapprof tracked=%uKB in %u blocks (>=%u B) untracked-blocks-dropped=%u (no site slot: %u)\n",
		(unsigned)(g_liveBytes / 1024u), (unsigned)g_liveCount, (unsigned)kMinBytes, (unsigned)g_dropped,
		(unsigned)g_droppedSites);
	// Static: the 16 KB DTCM stack has no room for 2 KB of flags.
	static bool printed[kSiteCount];
	std::memset(printed, 0, sizeof(printed));
	for (int rank = 0; rank < kReportRanks; ++rank)
	{
		int best = -1;
		for (std::uint32_t i = 0; i < kSiteCount; ++i)
			if (!printed[i] && g_sites[i].chain[0] != 0 && g_sites[i].bytes != 0 &&
				(best < 0 || g_sites[i].bytes > g_sites[best].bytes))
				best = static_cast<int>(i);
		if (best < 0)
			break;
		printed[best] = true;
		const Site &s = g_sites[best];
		MC_LOG_INFO("dsi", "heapsite %uB x%u %08x %08x %08x\n", (unsigned)s.bytes, (unsigned)s.count,
			(unsigned)s.chain[0], (unsigned)s.chain[1], (unsigned)s.chain[2]);
	}
}

#endif // DSI_HEAP_PROFILE
#endif // DSI_PLATFORM
