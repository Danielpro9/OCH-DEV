#include "dsi/system/DsiSharedWram.h"

#include <cstdint>
#include <cstring>
#include <new>

#include <nds.h>

#include "platform/Log.h"

namespace
{
#if defined(DSI_NTR_BUILD) && defined(DSI_SHARED_WRAM)
constexpr std::uintptr_t kBase = 0x03000000u;
constexpr std::size_t kBytes = 32u * 1024u;
std::size_t g_used = 0;
int g_state = 0; // 0 not looked at yet, 1 the ARM9's, -1 not usable

bool sharedWramReady()
{
	if (g_state != 0)
		return g_state > 0;
	g_state = -1;
	if (isDSiMode())
		return false; // DSi mode: 0x03000000 is the DSi's WRAM, laid out by libnds
	// All 32 KB to the ARM9 (WRAMCNT 0), at 0x03000000 and its mirrors.
	WRAM_CR = 0;
	// libnds's DS-mode MPU table covers 0x02000000-0x02FFFFFF with region 5
	// (main RAM's mirrors: uncached, read/write; region 6 is the cached 4 MB
	// on top). Twice that size takes in 0x03000000 too, with the same rights.
	const std::uint32_t region5 = CP15_GetRegion5();
	if (region5 != (0x02000000u | (23u << 1) | 1u))
	{
		MC_LOG_WARN("dsi", "shared WRAM: MPU region 5 is %08lx, not the expected one: not used\n",
			(unsigned long)region5);
		return false;
	}
	CP15_SetRegion5(0x02000000u | (24u << 1) | 1u);
	volatile std::uint32_t *probe = reinterpret_cast<volatile std::uint32_t *>(kBase);
	probe[0] = 0x5a3cc3a5u;
	probe[kBytes / 4u - 1u] = 0xa5c33c5au;
	if (probe[0] != 0x5a3cc3a5u || probe[kBytes / 4u - 1u] != 0xa5c33c5au)
	{
		CP15_SetRegion5(region5);
		MC_LOG_WARN("dsi", "shared WRAM: did not read back, not used\n");
		return false;
	}
	std::memset(reinterpret_cast<void *>(kBase), 0, kBytes);
	g_state = 1;
	return true;
}
#endif
} // namespace

void *dsiSharedWramTake(std::size_t bytes)
{
	bytes = (bytes + 31u) & ~static_cast<std::size_t>(31u);
#if defined(DSI_NTR_BUILD) && defined(DSI_SHARED_WRAM)
	if (sharedWramReady() && bytes <= kBytes - g_used)
	{
		void *p = reinterpret_cast<void *>(kBase + g_used);
		g_used += bytes;
		MC_LOG_INFO("dsi", "shared WRAM: %u bytes at %p (%u of %u KB used)\n", (unsigned)bytes, p,
			(unsigned)((g_used + 1023u) / 1024u), (unsigned)(kBytes / 1024u));
		return p;
	}
#endif
	void *p = ::operator new(bytes);
	std::memset(p, 0, bytes);
	return p;
}
