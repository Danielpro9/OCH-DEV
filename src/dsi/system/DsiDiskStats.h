#pragma once

#include <cstdint>

// Plain DS: the card sector traffic of the FAT layer (BlocksDS FatFs's
// disk_read/disk_write, wrapped in DsiDiskStats.cpp), counted for the chunk
// save log. "Meta" sectors are the ones FatFs reads through its window (FAT
// and directory sectors): the only ones the read cache keeps.
struct DsiDiskStats
{
	std::uint32_t metaReads;  // metadata sectors read
	std::uint32_t metaMisses; // of those, read from the card (not in the read cache)
	std::uint32_t rereads;    // misses of a sector written shortly before
	std::uint32_t dataReads;  // file data sectors read (never cached)
	std::uint32_t writes;     // sectors written
	std::uint32_t kept;       // written sectors the read cache kept (updated, not dropped)
};

#if defined(DSI_NTR_BUILD)
extern DsiDiskStats g_dsiDiskStats;
#endif
