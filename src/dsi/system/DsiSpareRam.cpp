#include "dsi/system/DsiSpareRam.h"

#include <cstdint>
#include <cstring>
#include <new>

#include <nds.h>

#include "platform/Log.h"

#if defined(DSI_NTR_BUILD) && defined(DSI_SHARED_WRAM)
extern "C" char *fake_heap_end; // libnds's sbrk() limit

namespace
{
struct Zone
{
	std::uintptr_t next;
	std::uintptr_t end;
};

// Shared WRAM.
constexpr std::uintptr_t kWramBase = 0x03000000u;
constexpr std::size_t kWramBytes = 32u * 1024u;
Zone g_wram = {0, 0};
int g_wramState = 0; // 0 not looked at yet, 1 the ARM9's, -1 not usable

// Top of main RAM: libnds (DS mode) ends the heap at 0x023F4000, where a
// loader's bootstub goes (system.h: __system_bootstub, read through the
// uncached mirror 0x027F4000 since DTCM sits on 0x02FF4000). The last 8 KB
// stay untouched: 0x023FF000 up is the system area (IPC transfer region, the
// firmware's user settings, the cartridge header), and below it 4 KB more
// for anything a loader or the firmware leaves there.
constexpr std::uintptr_t kTopStart = 0x023F4000u;
constexpr std::uintptr_t kTopEnd = 0x023FE000u;
Zone g_top = {0, 0};
int g_topState = 0; // 0 not looked at yet, 1 heap raised, 2 zone above a bootstub, -1 not usable

volatile __bootstub *bootstub() { return reinterpret_cast<volatile __bootstub *>(0x027F4000u); }

void claimTop()
{
	if (g_topState != 0)
		return;
	g_topState = -1;
	if (isDSiMode())
		return;
	if (reinterpret_cast<std::uintptr_t>(fake_heap_end) != kTopStart)
	{
		MC_LOG_WARN("dsi", "top RAM: heap ends at %p, not where libnds puts it: not used\n", fake_heap_end);
		return;
	}
	if (bootstub()->bootsig != BOOTSIG)
	{
		fake_heap_end = reinterpret_cast<char *>(kTopEnd);
		g_topState = 1;
		MC_LOG_INFO("dsi", "top RAM: no loader bootstub, heap raised by %u KB\n",
			(unsigned)((kTopEnd - kTopStart) / 1024u));
		return;
	}
	// The bootstub's own code (a few hundred bytes; 4 KB kept) and then the
	// loader it copies in, bootsize bytes.
	const std::uint32_t loader = bootstub()->bootsize;
	const std::uintptr_t start = (kTopStart + 0x1000u + loader + 0x3ffu) & ~static_cast<std::uintptr_t>(0x3ffu);
	if (loader >= kTopEnd - kTopStart || start >= kTopEnd)
	{
		MC_LOG_INFO("dsi", "top RAM: loader bootstub of %lu bytes, nothing free above it\n", (unsigned long)loader);
		return;
	}
	g_top = {start, kTopEnd};
	g_topState = 2;
	std::memset(reinterpret_cast<void *>(start), 0, kTopEnd - start);
	MC_LOG_INFO("dsi", "top RAM: loader bootstub of %lu bytes, %u KB free above it\n", (unsigned long)loader,
		(unsigned)((kTopEnd - start) / 1024u));
}

bool wramReady()
{
	if (g_wramState != 0)
		return g_wramState > 0;
	g_wramState = -1;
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
	volatile std::uint32_t *probe = reinterpret_cast<volatile std::uint32_t *>(kWramBase);
	probe[0] = 0x5a3cc3a5u;
	probe[kWramBytes / 4u - 1u] = 0xa5c33c5au;
	if (probe[0] != 0x5a3cc3a5u || probe[kWramBytes / 4u - 1u] != 0xa5c33c5au)
	{
		CP15_SetRegion5(region5);
		MC_LOG_WARN("dsi", "shared WRAM: did not read back, not used\n");
		return false;
	}
	std::memset(reinterpret_cast<void *>(kWramBase), 0, kWramBytes);
	g_wram = {kWramBase, kWramBase + kWramBytes};
	g_wramState = 1;
	return true;
}

void *takeFrom(Zone &zone, std::size_t bytes, const char *name)
{
	if (bytes > zone.end - zone.next)
		return nullptr;
	void *p = reinterpret_cast<void *>(zone.next);
	zone.next += bytes;
	MC_LOG_INFO("dsi", "%s: %u bytes at %p (%u KB left)\n", name, (unsigned)bytes, p,
		(unsigned)((zone.end - zone.next) / 1024u));
	return p;
}
} // namespace

void dsiSpareRamClaimTop()
{
	claimTop();
}

void dsiSpareRamBeforeExit()
{
	if (g_topState == 1)
		bootstub()->bootsig = 0;
}

void *dsiSpareRamTake(std::size_t bytes)
{
	bytes = (bytes + 31u) & ~static_cast<std::size_t>(31u);
	claimTop();
	if (wramReady())
	{
		if (void *p = takeFrom(g_wram, bytes, "shared WRAM"))
			return p;
	}
	if (g_topState == 2)
	{
		if (void *p = takeFrom(g_top, bytes, "top RAM"))
			return p;
	}
	void *p = ::operator new(bytes);
	std::memset(p, 0, bytes);
	return p;
}

#else

void dsiSpareRamClaimTop() {}
void dsiSpareRamBeforeExit() {}

void *dsiSpareRamTake(std::size_t bytes)
{
	void *p = ::operator new(bytes);
	std::memset(p, 0, bytes);
	return p;
}

#endif
