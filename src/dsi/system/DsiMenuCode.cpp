#include "DsiMenuCode.h"

#if defined(DSI_NTR_BUILD)

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <nds.h>

#include "dsi/DsiEarlyInit.h"
#include "dsi/system/DsiHeapProfile.h"
#include "platform/Log.h"
#include "platform/PlatformCompat.h"

extern "C" char __start_dsimenu[] __attribute__((weak));
extern "C" char __stop_dsimenu[] __attribute__((weak));
extern "C" char __stop_dsiboot[] __attribute__((weak));

namespace
{
enum class State
{
	Off,      // not lendable (no section, no file, or the file's bytes differ)
	Resident, // the code is in RAM
	Lent      // its RAM belongs to the running world
};

State g_state = State::Off;
int g_liveScreens = 0;
std::string g_romPath;
std::uint32_t g_fileOffset = 0;
std::uint32_t g_sum = 0;

unsigned char *g_arena = nullptr;
std::size_t g_arenaBytes = 0;
bool g_arenaTaken = false;
void (*g_revoke)(void *) = nullptr;
void *g_holder = nullptr;

unsigned char *sectionBegin() { return reinterpret_cast<unsigned char *>(__start_dsimenu); }
std::size_t sectionBytes()
{
	return __start_dsimenu != nullptr && __stop_dsimenu > __start_dsimenu
		? static_cast<std::size_t>(__stop_dsimenu - __start_dsimenu) : 0u;
}

std::uint32_t checksum(const unsigned char *p, std::size_t n)
{
	std::uint32_t h = 2166136261u;
	for (std::size_t i = 0; i < n; ++i)
		h = (h ^ p[i]) * 16777619u;
	return h;
}

std::uint32_t u32(const unsigned char *p)
{
	return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
		(static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

// Where the section's bytes are in an .nds file: the ARM9 binary is copied as it is
// (no compression) to its RAM address, so the offset follows from the header.
bool sectionOffsetIn(std::FILE *f, std::uint32_t &offset)
{
	unsigned char head[0x30];
	if (std::fseek(f, 0, SEEK_SET) != 0 || std::fread(head, 1, sizeof(head), f) != sizeof(head))
		return false;
	const std::uint32_t romOffset = u32(head + 0x20), ramAddress = u32(head + 0x28), size = u32(head + 0x2c);
	const std::uint32_t begin = reinterpret_cast<std::uintptr_t>(sectionBegin());
	if (begin < ramAddress || begin + sectionBytes() > ramAddress + size)
		return false;
	offset = romOffset + (begin - ramAddress);
	return true;
}

// The file holds this section, byte for byte (also how our own .nds is recognised).
bool sameAsRam(const std::string &path)
{
	std::FILE *f = std::fopen(path.c_str(), "rb");
	if (f == nullptr)
		return false;
	std::uint32_t offset = 0;
	bool same = sectionOffsetIn(f, offset) && std::fseek(f, static_cast<long>(offset), SEEK_SET) == 0;
	static unsigned char block[512];
	const unsigned char *ram = sectionBegin();
	for (std::size_t done = 0, total = sectionBytes(); same && done < total;)
	{
		const std::size_t n = total - done < sizeof(block) ? total - done : sizeof(block);
		same = std::fread(block, 1, n, f) == n && std::memcmp(block, ram + done, n) == 0;
		done += n;
	}
	std::fclose(f);
	if (same)
		g_fileOffset = offset;
	return same;
}

// The whole instruction cache (CP15 c7,c5,0). libnds's IC_InvalidateRange() would
// pull 44 bytes into the ITCM, which is full.
__attribute__((noinline, target("arm"))) void invalidateInstructionCache()
{
	asm volatile("mcr p15, 0, %0, c7, c5, 0" : : "r"(0) : "memory");
}

bool readBack()
{
	std::FILE *f = std::fopen(g_romPath.c_str(), "rb");
	if (f == nullptr)
		return false;
	const std::size_t n = sectionBytes();
	// Lines the world left dirty must not be written back over the code later (the
	// card driver may fill the buffer by DMA, behind the cache).
	DC_FlushRange(sectionBegin(), n);
	const bool ok = std::fseek(f, static_cast<long>(g_fileOffset), SEEK_SET) == 0 &&
		std::fread(sectionBegin(), 1, n, f) == n;
	std::fclose(f);
	// The bytes went through the data cache; the instruction cache may hold lines
	// of what was there before.
	DC_FlushRange(sectionBegin(), n);
	invalidateInstructionCache();
	return ok && checksum(sectionBegin(), n) == g_sum;
}
} // namespace

namespace DsiMenuCode
{
void boot()
{
	if (g_state != State::Off || sectionBytes() < 4096u)
		return;
	std::string path;
	if (!dsiFindOwnRomFile(sameAsRam, path))
	{
		MC_LOG_WARN("dsi", "menu code: own .nds not found, %u KB stay resident\n",
			(unsigned)(sectionBytes() / 1024u));
		return;
	}
	g_romPath = path;
	g_sum = checksum(sectionBegin(), sectionBytes());
	g_state = State::Resident;
	MC_LOG_INFO("dsi", "menu code: %u KB lent to worlds, read back from %s\n",
		(unsigned)(sectionBytes() / 1024u), g_romPath.c_str());
}

LiveScreen::LiveScreen()
{
	restore();
	++g_liveScreens;
}

LiveScreen::~LiveScreen()
{
	--g_liveScreens;
}

void reclaim()
{
	if (g_state != State::Resident || g_liveScreens != 0)
		return;
	// The start-up code ends where this section starts: its tail past the last
	// page of the boot pool is free too.
	unsigned char *first = sectionBegin();
	unsigned char *bootTail = static_cast<unsigned char *>(dsiBootCodeUnusedTail());
	if (bootTail != nullptr && __stop_dsiboot == __start_dsimenu && bootTail <= first)
		first = bootTail;
	const std::uintptr_t begin = (reinterpret_cast<std::uintptr_t>(first) + 31u) & ~std::uintptr_t(31u);
	const std::uintptr_t end = (reinterpret_cast<std::uintptr_t>(sectionBegin()) + sectionBytes()) & ~std::uintptr_t(31u);
	g_arena = reinterpret_cast<unsigned char *>(begin);
	g_arenaBytes = end > begin ? end - begin : 0u;
	g_arenaTaken = false;
	g_state = State::Lent;
}

void restore()
{
	if (g_state != State::Lent)
		return;
	if (g_arenaTaken && g_revoke != nullptr)
		g_revoke(g_holder);
	if (g_arenaTaken)
	{
		MC_LOG_ERROR("dsi", "menu code: lent RAM not given back\n");
		std::abort();
	}
	g_arena = nullptr;
	g_arenaBytes = 0;
	const std::uint64_t start = PlatformCompat::getMonotonicMicros();
	bool ok = readBack();
	if (!ok)
		ok = readBack();
	if (!ok)
	{
		MC_LOG_ERROR("dsi", "menu code: could not read it back from %s\n", g_romPath.c_str());
		std::abort();
	}
	g_state = State::Resident;
	MC_LOG_INFO("dsi", "menu code read back (%lu ms)\n",
		static_cast<unsigned long>((PlatformCompat::getMonotonicMicros() - start) / 1000u));
}

bool resident()
{
	return g_state != State::Lent;
}

void *takeArena(std::size_t bytes, void (*revoke)(void *), void *holder)
{
	if (g_state != State::Lent || g_arenaTaken || bytes > g_arenaBytes)
		return nullptr;
	g_arenaTaken = true;
	g_revoke = revoke;
	g_holder = holder;
	return g_arena;
}

void giveArena(void *p)
{
	if (p != nullptr && p == g_arena)
	{
		g_arenaTaken = false;
		g_revoke = nullptr;
		g_holder = nullptr;
	}
}
} // namespace DsiMenuCode

#endif
