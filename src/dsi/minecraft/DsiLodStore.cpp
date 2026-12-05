#ifdef DSI_PLATFORM

#include "dsi/minecraft/DsiLodStore.h"

#include <cstring>
#include <memory>

#include "platform/PlatformTuning.h"
#include "platform/PlatformCompat.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/EntityPlayer.h"
#include "net/minecraft/src/World.h"

bool g_dsiLodPeek = false;

namespace
{
// Ring 4 of the 9 x 9 window is 32 chunks; room for those and a few the
// player walked away from.
constexpr int kSlots = 40;

struct Entry
{
	int x = 0, z = 0;
	bool used = false;
	DsiLodGrid grid;
};

std::unique_ptr<Entry[]> g_entries;
World *g_world = nullptr;
unsigned g_version = 1;

Entry *find(World *world, int x, int z)
{
	if (g_entries == nullptr || world != g_world)
		return nullptr;
	for (int i = 0; i < kSlots; ++i)
		if (g_entries[i].used && g_entries[i].x == x && g_entries[i].z == z)
			return &g_entries[i];
	return nullptr;
}

// The slot for a new summary: a free one, else the one farthest from the
// player (the summaries near the window are the ones that will be drawn).
Entry *slotFor(World *world, int x, int z)
{
	if (world != g_world)
	{
		g_entries.reset();
		g_world = world;
	}
	if (g_entries == nullptr)
	{
		g_entries.reset(new (std::nothrow) Entry[kSlots]);
		if (g_entries == nullptr)
			return nullptr;
	}
	if (Entry *e = find(world, x, z))
		return e;
	int px = x, pz = z;
	if (world != nullptr && !world->playerEntities.empty() && world->playerEntities[0] != nullptr)
	{
		px = static_cast<int>(world->playerEntities[0]->posX) >> 4;
		pz = static_cast<int>(world->playerEntities[0]->posZ) >> 4;
	}
	Entry *best = nullptr;
	int bestD = -1;
	for (int i = 0; i < kSlots; ++i)
	{
		Entry &e = g_entries[i];
		if (!e.used)
			return &e;
		const int dx = e.x - px, dz = e.z - pz;
		const int d = (dx < 0 ? -dx : dx) > (dz < 0 ? -dz : dz) ? (dx < 0 ? -dx : dx) : (dz < 0 ? -dz : dz);
		if (d > bestD)
		{
			bestD = d;
			best = &e;
		}
	}
	return best;
}

bool summariesWanted()
{
	return dsiLodSummaryFrom() > 0;
}

inline std::uint16_t rgb555(int argb)
{
	return static_cast<std::uint16_t>(((argb >> 19) & 31) | (((argb >> 11) & 31) << 5) | (((argb >> 3) & 31) << 10));
}
}

void dsiLodSummarize(Chunk *chunk, World *world, DsiLodGrid &out)
{
	const int baseX = chunk->xPosition * 16, baseZ = chunk->zPosition * 16;
	for (int cx = 0; cx < kDsiLodCells; ++cx)
		for (int cz = 0; cz < kDsiLodCells; ++cz)
		{
			DsiLodCell &cell = out[cx][cz];
			std::memset(&cell, 0, sizeof(cell));
			cell.top = 0xff;
			int top = -1, tlx = 0, tlz = 0;
			for (int a = 0; a < 2; ++a)
				for (int b = 0; b < 2; ++b)
				{
					const int lx = cx * 2 + a, lz = cz * 2 + b;
					const int h = chunk->getHeightValue(lx, lz) - 1;
					if (h > top)
					{
						top = h;
						tlx = lx;
						tlz = lz;
					}
				}
			if (top < 0)
				continue;
			int id = chunk->getBlockID(tlx, top, tlz);
			int meta = chunk->getBlockMetadata(tlx, top, tlz);
			int ground = top;
			// A snow layer (no opacity: the height map stops under it) is not
			// drawn: the block under it is (user request; snowy biomes showed
			// nothing but snow far away).
			if (id == 18)
			{
				// A crown: the trunk under it (a column of the cell where
				// leaves and air end on a log), and the ground the trunk stands on.
				ground = -1;
				for (int a = 0; a < 2 && !(cell.meta & 0x40); ++a)
					for (int b = 0; b < 2 && !(cell.meta & 0x40); ++b)
					{
						const int lx = cx * 2 + a, lz = cz * 2 + b;
						int y = chunk->getHeightValue(lx, lz) - 1;
						int below = y >= 0 ? chunk->getBlockID(lx, y, lz) : 0;
						while (y > 0 && (below == 18 || below == 0))
							below = chunk->getBlockID(lx, --y, lz);
						if (below == 17)
						{
							cell.meta = static_cast<std::uint8_t>(0x40 | (chunk->getBlockMetadata(lx, y, lz) & 3) << 4);
							cell.trunk = static_cast<std::uint8_t>(lx | lz << 4);
							while (y > 0 && chunk->getBlockID(lx, y, lz) == 17)
								--y;
							ground = y;
						}
						else if (y > ground)
							ground = y;
					}
				if (ground < 0)
					ground = top;
			}
			Block *block = id > 0 && id < 256 ? Block::blocksList[id] : nullptr;
			if (block == nullptr)
				continue;
			cell.top = static_cast<std::uint8_t>(top);
			cell.id = static_cast<std::uint8_t>(id);
			cell.meta = static_cast<std::uint8_t>((cell.meta & 0x70) | (meta & 15));
			cell.ground = static_cast<std::uint8_t>(ground);
			cell.tint = rgb555(world != nullptr ? block->colorMultiplier(world, baseX + tlx, top, baseZ + tlz) : 0xffffff);
		}
}

const DsiLodGrid *dsiLodGridFor(World *world, int chunkX, int chunkZ, DsiLodGrid &scratch)
{
#if defined(DSI_NTR_BUILD)
	// Plain DS draws no far terrain: the cache below (6 KB of .bss) stays out.
	(void)world;
	(void)chunkX;
	(void)chunkZ;
	(void)scratch;
	return nullptr;
#else
	if (world == nullptr)
		return nullptr;
	Chunk *chunk = world->getChunkIfExists(chunkX, chunkZ);
	if (chunk != nullptr && !chunk->isEmptyChunk())
	{
		// Kept 2 s: each LOD section summarised its chunk and four
		// neighbours (64 biome tints each), twice a column.
		struct Recent
		{
			Chunk *chunk = nullptr;
			World *world = nullptr;
			int x = 0, z = 0;
			std::uint64_t whenUs = 0;
			DsiLodGrid grid;
		};
		constexpr int kRecent = 12;
		static Recent s_recent[kRecent];
		const std::uint64_t nowUs = PlatformCompat::getMonotonicMicros();
		Recent *slot = &s_recent[0];
		for (int i = 0; i < kRecent; ++i)
		{
			Recent &r = s_recent[i];
			if (r.chunk == chunk && r.world == world && r.x == chunkX && r.z == chunkZ && r.whenUs != 0 &&
				nowUs - r.whenUs < 2000000u)
			{
				std::memcpy(&scratch, &r.grid, sizeof(DsiLodGrid));
				return &scratch;
			}
			if (r.whenUs < slot->whenUs)
				slot = &r;
		}
		dsiLodSummarize(chunk, world, scratch);
		slot->chunk = chunk;
		slot->world = world;
		slot->x = chunkX;
		slot->z = chunkZ;
		slot->whenUs = nowUs;
		std::memcpy(&slot->grid, &scratch, sizeof(DsiLodGrid));
		return &scratch;
	}
	Entry *e = find(world, chunkX, chunkZ);
	return e != nullptr ? &e->grid : nullptr;
#endif
}

void dsiLodCapture(Chunk *chunk)
{
	if (chunk == nullptr || chunk->worldObj == nullptr || chunk->isEmptyChunk() || !summariesWanted())
		return;
	Entry *e = slotFor(chunk->worldObj, chunk->xPosition, chunk->zPosition);
	if (e == nullptr)
		return;
	dsiLodSummarize(chunk, chunk->worldObj, e->grid);
	e->x = chunk->xPosition;
	e->z = chunk->zPosition;
	e->used = true;
	++g_version;
}

void dsiLodStoreFresh(Chunk *chunk, World *world)
{
	Entry *e = slotFor(world, chunk->xPosition, chunk->zPosition);
	if (e == nullptr)
		return;
	dsiLodSummarize(chunk, world, e->grid);
	e->x = chunk->xPosition;
	e->z = chunk->zPosition;
	e->used = true;
	++g_version;
	// This chunk's sections and the neighbours' walls toward it.
	world->markBlocksDirty(chunk->xPosition * 16 - 1, 0, chunk->zPosition * 16 - 1,
		chunk->xPosition * 16 + 16, 127, chunk->zPosition * 16 + 16);
}

void dsiLodStoreMissing(World *world, int chunkX, int chunkZ)
{
	Entry *e = slotFor(world, chunkX, chunkZ);
	if (e == nullptr)
		return;
	for (int cx = 0; cx < kDsiLodCells; ++cx)
		for (int cz = 0; cz < kDsiLodCells; ++cz)
		{
			std::memset(&e->grid[cx][cz], 0, sizeof(DsiLodCell));
			e->grid[cx][cz].top = 0xff;
		}
	e->x = chunkX;
	e->z = chunkZ;
	e->used = true;
	++g_version;
}

bool dsiLodHas(World *world, int chunkX, int chunkZ)
{
	return find(world, chunkX, chunkZ) != nullptr;
}

void dsiLodReset()
{
	g_entries.reset();
	g_world = nullptr;
	++g_version;
}

unsigned dsiLodVersion()
{
	return g_version;
}

#endif
