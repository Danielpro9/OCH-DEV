#if defined(DSI_PLATFORM) && defined(DSI_NTR_BUILD)

#include "dsi/system/DsiDiskStats.h"

#include <cstring>

// Plain DS: BlocksDS's FAT layer (libnds diskio.c, linked with
// --wrap=libnds_disk_read/libnds_disk_write, see Makefile.game) seen from the
// game.
//
// Its read cache keeps the FAT and directory sectors FatFs reads through its
// window, and a write DROPS the sectors it covers from it. A chunk save writes
// the same few sectors it then reads again: the area directory (the .TMP's
// entry made, then updated by the close, then searched by the remove and the
// rename), the FAT sectors of its clusters, the FS info sector -- each of those
// reads came back from the card once more, right after the write that had put
// it there (FatFs's window holds one sector, so it moves away and back between
// steps). A real card read is a card command and a 512-byte transfer over the
// slot bus, and the save's close and rename was 25-48 ms in one call on real
// hardware (log 4f1d9928).
//
// The cache now keeps a written sector it held, with the written bytes: the
// card has exactly them once the write succeeds, so a read of it returns what
// a read from the card would. Nothing else changes -- the same writes reach
// the card in the same order; the cache only stops forgetting what it knew.

extern "C"
{
int __real_libnds_disk_read(unsigned char pdrv, unsigned char *buff, std::uint32_t sector, unsigned count);
int __real_libnds_disk_write(unsigned char pdrv, const unsigned char *buff, std::uint32_t sector, unsigned count);
void *cache_sector_get(std::uint8_t pdrv, std::uint32_t sector);
void *cache_sector_add(std::uint8_t pdrv, std::uint32_t sector);
// 0 drops written sectors as libnds does (emulator A/B runs set it).
volatile int g_dsiDiskKeepWritten = 1;
}

DsiDiskStats g_dsiDiskStats = {};

namespace
{
constexpr unsigned kSectorBytes = 512u;
// The last sectors written (sector + 1; 0 = none), to count the re-reads.
std::uint32_t g_recentWrites[16];
unsigned g_recentNext = 0;

bool dsiRecentlyWritten(std::uint32_t sector)
{
	for (std::uint32_t w : g_recentWrites)
		if (w == sector + 1u)
			return true;
	return false;
}
}

extern "C" int __wrap_libnds_disk_read(unsigned char pdrv, unsigned char *buff, std::uint32_t sector, unsigned count)
{
	// FatFs marks its window reads (FAT, directories) with bit 7: the only
	// reads the cache keeps.
	if ((pdrv & 0x80u) != 0u)
	{
		g_dsiDiskStats.metaReads += count;
		for (unsigned i = 0; i < count; ++i)
			if (cache_sector_get(static_cast<std::uint8_t>(pdrv & 0x7Fu), sector + i) == nullptr)
			{
				++g_dsiDiskStats.metaMisses;
				if (dsiRecentlyWritten(sector + i))
					++g_dsiDiskStats.rereads;
			}
	}
	else
		g_dsiDiskStats.dataReads += count;
	return __real_libnds_disk_read(pdrv, buff, sector, count);
}

extern "C" int __wrap_libnds_disk_write(unsigned char pdrv, const unsigned char *buff, std::uint32_t sector, unsigned count)
{
	g_dsiDiskStats.writes += count;
	// Which of these sectors the cache holds now (the write drops them). FatFs
	// writes metadata one sector at a time; a longer write is file data, which
	// the cache never holds, so only its first 32 are looked at.
	std::uint32_t held = 0;
	if (g_dsiDiskKeepWritten != 0)
	{
		const unsigned n = count < 32u ? count : 32u;
		for (unsigned i = 0; i < n; ++i)
			if (cache_sector_get(pdrv, sector + i) != nullptr)
				held |= 1u << i;
	}
	for (unsigned i = 0; i < count && i < 4u; ++i)
		g_recentWrites[g_recentNext++ & 15u] = sector + i + 1u;
	const int result = __real_libnds_disk_write(pdrv, buff, sector, count);
	if (result == 0 && held != 0u)
	{
		// RES_OK: the card holds these bytes now.
		for (unsigned i = 0; held != 0u; ++i, held >>= 1)
		{
			if ((held & 1u) == 0u)
				continue;
			void *line = cache_sector_add(pdrv, sector + i);
			if (line != nullptr)
			{
				std::memcpy(line, buff + i * kSectorBytes, kSectorBytes);
				++g_dsiDiskStats.kept;
			}
		}
	}
	return result;
}

#endif
