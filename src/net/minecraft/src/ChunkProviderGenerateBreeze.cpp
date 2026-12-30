// Breeze ("Brisa") terrain: a chunk's land, sea, surface, bedrock and biomes from
// the plan dsi/world/DsiBreeze.h works out (climate, biomes and heights at the 5 x 5
// lattice), in three passes over its columns: heights, the stone/water/air fill
// (ARM, dsi/system/DsiBreezeKernel.s), then each column's biome, surface and
// bedrock. Integers only: the DS and the DSi build the same chunk.

#include "platform/PlatformTuning.h"

// Kept for DSI_BREEZE_CLASSIC builds (DsiWorldTuning.h); the third form is
// ChunkProviderGenerateBreeze3.cpp.
#if PLATFORM_DSI && PLATFORM_USE_HEIGHTMAP_TERRAIN && DSI_BREEZE_CLASSIC
#include "ChunkProviderGenerate.h"
#include "BiomeGenBase.h"
#include "Block.h"
#include "MapGenCaves.h"
#include "WorldChunkManager.h"
#include "platform/PlatformCompat.h"
#include "dsi/world/DsiBreeze.h"

#include <cstdint>
#include <cstring>

extern "C" void dsiBreezeFill(std::uint32_t *blocks, const std::uint8_t *heights, std::uint32_t stone, std::uint32_t water);

namespace
{
typedef std::uint32_t __attribute__((may_alias)) Word;

// Biomes whose shore is sand: ocean, plains, desert, hills, forest and jungle.
constexpr std::uint32_t kSandShore = 0x20001Fu;
// A lattice point's surface: biome id, top block, filler block, flags.
constexpr std::uint32_t kShoreFlag = 1u << 24, kColdFlag = 1u << 25;
// Bedrock: y = 0 always; y = 1, 2, 3 by 4 bits of the column (12, 9 and 6 of
// their 16 values: bits 0, 1, 2 here), y = 4 by 4 more (3 of 16).
constexpr std::uint8_t kBedrockRows[16] = {0, 3, 5, 7, 0, 3, 3, 7, 2, 1, 5, 3, 4, 7, 1, 3};
}

// The buffer (32768 bytes, column (x * 16 + z) * 128 + y) is written whole: no
// clearing first. biomeIds: index z * 16 + x.
DSI_BREEZE_ARM void ChunkProviderGenerate::breezeTerrain(int_t chunkX, int_t chunkZ, byte_t *blocks,
	byte_t biomeIds[256])
{
	const DsiBreeze::Keys &keys = generationWorldChunkManager()->breezeKeys();
	DsiBreeze::ChunkPlan plan;
	DsiBreeze::planChunk(keys, static_cast<std::int32_t>(chunkX), static_cast<std::int32_t>(chunkZ), plan);

	const std::uint8_t sandId = static_cast<std::uint8_t>(Block::sand->blockID);
	const std::uint8_t sandstoneId = static_cast<std::uint8_t>(Block::sandStone->blockID);
	const std::uint8_t iceId = static_cast<std::uint8_t>(Block::ice->blockID);
	const Word stone = static_cast<Word>(Block::stone->blockID & 0xff) * 0x01010101u;
	const Word water = static_cast<Word>(Block::waterStill->blockID & 0xff) * 0x01010101u;
	const Word bedrock = static_cast<Word>(Block::bedrock->blockID & 0xff) * 0x01010101u;
	const std::uint8_t bedrockId = static_cast<std::uint8_t>(bedrock);

	// Each lattice point's surface, [a][b] for a column's pick (a, b).
	std::uint32_t surface[5][8];
	for (int_t a = 0; a < 5; ++a)
		for (int_t b = 0; b < 5; ++b)
		{
			const std::uint32_t id = plan.lattice[a][b];
			const BiomeGenBase *const biome = BiomeGenBase::biomeList[id];
			surface[a][b] = id | static_cast<std::uint32_t>(biome->topBlock & 0xff) << 8 |
				static_cast<std::uint32_t>(biome->fillerBlock & 0xff) << 16 | (((kSandShore >> id) & 1u) != 0 ? kShoreFlag : 0u) |
				(DsiBreeze::cold(id) ? kColdFlag : 0u);
		}
	// 1. The columns' heights (1..120) and fine noise: the lattice blended
	// along x, then exactly (row[b] * (4 - fz) + row[b + 1] * fz) step by step
	// along z. shape: the surface depth in 16ths before the column's random
	// (16..79: (noise + 1.5) * 2, 6.6 bits of noise) and, bit 7, the fine noise
	// above -0.375 (sand at the shore).
	alignas(4) std::uint8_t heights[256];
	std::uint8_t shape[256];
	for (int_t a = 0; a < 5; ++a)
		for (int_t b = 0; b < 5; ++b)
			plan.detail[a][b] *= 85;
	for (int_t x = 0; x < 16; ++x)
	{
		const int_t a = x >> 2, fx = x & 3;
		std::int32_t row[5], fine[5];
		for (int_t b = 0; b < 5; ++b)
		{
			row[b] = plan.height[a][b] * (4 - fx) + plan.height[a + 1][b] * fx;
			fine[b] = plan.detail[a][b] * (4 - fx) + plan.detail[a + 1][b] * fx;
		}
		std::uint8_t *height = heights + x * 16, *columnShape = shape + x * 16;
		std::uint8_t *columnTop = reinterpret_cast<std::uint8_t *>(liteColumnTop) + x * 16;
		for (int_t b = 0; b < 4; ++b)
		{
			std::int32_t at = row[b] * 4, noise = fine[b] * 4;
			const std::int32_t step = row[b + 1] - row[b], noiseStep = fine[b + 1] - fine[b];
			for (int_t fz = 0; fz < 4; ++fz, at += step, noise += noiseStep)
			{
				const std::uint32_t h = static_cast<std::uint32_t>(at) >> 20;
				*height++ = static_cast<std::uint8_t>(h);
				*columnTop++ = static_cast<std::uint8_t>(h < 62u ? 62u : h);
				*columnShape++ = static_cast<std::uint8_t>(((noise + 0xC00000) >> 18) | (noise > -1536 * 85 * 16 ? 0x80 : 0));
			}
		}
	}

	// 2. Stone to h, water to y = 62, air: every word of the buffer once
	// (dsi/system/DsiBreezeKernel.s).
	dsiBreezeFill(reinterpret_cast<std::uint32_t *>(blocks), heights, stone, water);

	// 3. Each column's biome, surface and bedrock. DsiBreeze::columnHash():
	// its z terms, and the bedrock words, ahead.
	std::uint32_t hashZ[16];
	for (int_t z = 0; z < 16; ++z)
		hashZ[z] = static_cast<std::uint32_t>(chunkZ * 16 + z) * 0x85EBCA77u;
	Word bedrockWords[16];
	for (int_t i = 0; i < 16; ++i)
	{
		const std::uint32_t rows = static_cast<std::uint32_t>(kBedrockRows[i]) << 1 | 1u;
		Word mask = 0;
		for (int_t y = 0; y < 4; ++y)
			if ((rows >> y) & 1u)
				mask |= 0xFFu << (8 * y);
		bedrockWords[i] = stone ^ (mask & (stone ^ bedrock));
	}
	std::uint8_t *bytes = reinterpret_cast<std::uint8_t *>(blocks);
	const std::uint8_t *height = heights, *columnShape = shape;
	// Where the water is, for the caves (MapGenCaves.h).
	CaveWaterColumns &waterColumns = g_caveWaterColumns;
	waterColumns.blocks = nullptr;
	std::uint8_t *waterColumn = waterColumns.column;
	std::uint32_t lowestWater = 63;
	for (int_t x = 0; x < 16; ++x)
	{
		const std::uint32_t hashX = (static_cast<std::uint32_t>(chunkX * 16 + x) * 0x9E3779B1u) ^ keys.column;
		std::uint8_t *ids = reinterpret_cast<std::uint8_t *>(biomeIds) + x;
		for (int_t z = 0; z < 16; ++z, bytes += 128, ids += 16)
		{
			const int_t h = *height++;
			const std::uint32_t form = *columnShape++;
			std::uint32_t bits = hashX ^ hashZ[z];
			bits ^= bits >> 15;
			bits *= 0x2C1B3C6Du;
			bits ^= bits >> 13;
			const std::uint32_t at = surface[DsiBreeze::pickX(bits, x)][DsiBreeze::pickZ(bits, z)];
			*ids = static_cast<std::uint8_t>(at);

			// The biome's top and filler (sand at the shore), filler `depth`
			// deep, sandstone under sand.
			std::uint32_t top = at >> 8, filler = at >> 16;
			if (static_cast<std::uint32_t>(h - 59) <= 4u && (at & kShoreFlag) != 0 && (form & 0x80u) != 0)
				top = filler = sandId;
			bytes[h] = static_cast<std::uint8_t>(h < 62 ? filler : top);
			// Plus a quarter of the column's random: 1..5.
			int_t depth = static_cast<int_t>(((form & 0x7Fu) + ((bits >> 24) & 15u)) >> 4);
			if (depth > h - 1)
				depth = h - 1;
			std::uint8_t *const under = bytes + h;
			switch (depth)
			{
			case 5: under[-5] = static_cast<std::uint8_t>(filler); [[fallthrough]];
			case 4: under[-4] = static_cast<std::uint8_t>(filler); [[fallthrough]];
			case 3: under[-3] = static_cast<std::uint8_t>(filler); [[fallthrough]];
			case 2: under[-2] = static_cast<std::uint8_t>(filler); [[fallthrough]];
			case 1: under[-1] = static_cast<std::uint8_t>(filler); [[fallthrough]];
			default: break;
			}
			if (static_cast<std::uint8_t>(filler) == sandId)
				for (int_t y = h - depth - 1, extra = static_cast<int_t>((bits >> 14) & 3u); y > 0 && extra-- > 0; --y)
					bytes[y] = sandstoneId;
			if (h < 62 && (at & kColdFlag) != 0)
				bytes[62] = iceId;

			*reinterpret_cast<Word *>(bytes) = bedrockWords[bits & 15u];
			const bool bedrock4 = (bits & 0xF0u) < 0x30u;
			if (bedrock4)
				bytes[4] = bedrockId;

			// Water from h + 1 (above the bedrock) to 62 (61 under ice).
			std::uint32_t low = 0;
			if (h < 62)
			{
				low = static_cast<std::uint32_t>(h + 1);
				if (low < 4u)
					low = 4u;
				if (low == 4u && bedrock4)
					low = 5u;
				if (low < lowestWater)
					lowestWater = low;
				if ((at & kColdFlag) != 0)
					low |= 64u;
			}
			*waterColumn++ = static_cast<std::uint8_t>(low);
		}
	}
	waterColumns.lowest = static_cast<std::uint8_t>(lowestWater == 63 ? 0 : lowestWater);
	waterColumns.chunkX = chunkX;
	waterColumns.chunkZ = chunkZ;
	waterColumns.blocks = blocks;
}
#endif
