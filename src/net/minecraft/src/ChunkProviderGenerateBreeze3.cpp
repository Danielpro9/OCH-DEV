// Breeze ("Brisa"), third form: terrain, caves and decoration written straight into
// the chunk's section layout. See dsi/world/DsiBreezeGen.h for the buffer and the
// notes the stages hand on; the import and the skylight are Chunk::importBreezeSections()
// and Chunk::breezeSkylight().
//
// Integers only: the DS and the DSi build the same chunk.

#include "platform/PlatformTuning.h"

#if PLATFORM_DSI && PLATFORM_USE_HEIGHTMAP_TERRAIN && !DSI_BREEZE_CLASSIC
#include "ChunkProviderGenerate.h"
#include "BiomeGenBase.h"
#include "Block.h"
#include "BlockGrass.h"
#include "BlockLeaves.h"
#include "BlockTallGrass.h"
#include "BlockDeadBush.h"
#include "BlockFlower.h"
#include "BlockVine.h"
#include "BlockMycelium.h"
#include "BlockLilyPad.h"
#include "Chunk.h"
#include "ExtendedBlockStorage.h"
#include "MapGenMineshaft.h"
#include "MapGenStronghold.h"
#include "MapGenStructure.h"
#include "MapGenVillage.h"
#include "NibbleArray.h"
#include "StructureBoundingBox.h"
#include "StructureMineshaftStart.h"
#include "World.h"
#include "WorldChunkManager.h"
#include "WorldGenProfile.h"
#include "WorldProvider.h"
#include "java/Arithmetic.h"
#include "dsi/world/DsiBreeze.h"
#include "dsi/world/DsiBreezeGen.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace DsiBreezeGen;

namespace
{
typedef std::uint32_t __attribute__((may_alias)) Word;

// Block flags of the generator (Tables::flags).
constexpr std::uint8_t kTick = 1;   // ticked at random (Block::tickOnLoad): a section's tick count
constexpr std::uint8_t kOpaque = 2; // stops light (Block::lightOpacity != 0): the height map
constexpr std::uint8_t kCarve = 4;  // a cave cuts it: stone, dirt, grass (as Java's caves)
constexpr std::uint8_t kDims = 8;   // stops some light, not all (lightOpacity 1..14): skyColumns()

struct Ids
{
	std::uint8_t stone, grass, dirt, sand, sandstone, gravel, clay, bedrock, water, lava, ice;
	std::uint8_t coal, iron, gold, redstone, diamond, lapis;
	std::uint8_t log, leaves, tallGrass, deadBush, yellow, red, brownMushroom, redMushroom;
	std::uint8_t cactus, reed, pumpkin, vine, lily;
};

// Ore shapes: offsets in the buffer's index (dy << 8 | dz << 4 | dx, each -2..2),
// eight shapes of each size, grown once by a fixed walk (the same on every console).
constexpr int kShapeKinds = 3;
constexpr int kShapeCells[kShapeKinds] = {4, 7, 14};
constexpr int kShapesPerKind = 8;

struct Tables
{
	Ids id;
	std::uint8_t flags[256];
	std::int16_t shapes[kShapeKinds][kShapesPerKind][14];
	bool ready = false;
};
Tables g_tables;

// 127 * sin(2 pi a / 256).
const std::int8_t kSin[256] = {
	0, 3, 6, 9, 12, 16, 19, 22, 25, 28, 31, 34, 37, 40, 43, 46, 49, 51, 54, 57, 60, 63, 65, 68, 71, 73, 76, 78,
	81, 83, 85, 88, 90, 92, 94, 96, 98, 100, 102, 104, 106, 107, 109, 111, 112, 113, 115, 116, 117, 118, 120, 121,
	122, 122, 123, 124, 125, 125, 126, 126, 126, 127, 127, 127, 127, 127, 127, 127, 126, 126, 126, 125, 125, 124,
	123, 122, 122, 121, 120, 118, 117, 116, 115, 113, 112, 111, 109, 107, 106, 104, 102, 100, 98, 96, 94, 92, 90,
	88, 85, 83, 81, 78, 76, 73, 71, 68, 65, 63, 60, 57, 54, 51, 49, 46, 43, 40, 37, 34, 31, 28, 25, 22, 19, 16,
	12, 9, 6, 3, 0, -3, -6, -9, -12, -16, -19, -22, -25, -28, -31, -34, -37, -40, -43, -46, -49, -51, -54, -57,
	-60, -63, -65, -68, -71, -73, -76, -78, -81, -83, -85, -88, -90, -92, -94, -96, -98, -100, -102, -104, -106,
	-107, -109, -111, -112, -113, -115, -116, -117, -118, -120, -121, -122, -122, -123, -124, -125, -125, -126,
	-126, -126, -127, -127, -127, -127, -127, -127, -127, -126, -126, -126, -125, -125, -124, -123, -122, -122,
	-121, -120, -118, -117, -116, -115, -113, -112, -111, -109, -107, -106, -104, -102, -100, -98, -96, -94, -92,
	-90, -88, -85, -83, -81, -78, -76, -73, -71, -68, -65, -63, -60, -57, -54, -51, -49, -46, -43, -40, -37, -34,
	-31, -28, -25, -22, -19, -16, -12, -9, -6, -3};
// 256 * sqrt(1 - t / 64): a sphere's half height at t / 64 of its squared radius.
const std::uint8_t kHalfChord[65] = {
	255, 254, 252, 250, 248, 246, 244, 242, 239, 237, 235, 233, 231, 229, 226, 224, 222, 219, 217, 215,
	212, 210, 207, 205, 202, 200, 197, 195, 192, 189, 187, 184, 181, 178, 175, 172, 169, 166, 163, 160,
	157, 153, 150, 147, 143, 139, 136, 132, 128, 124, 120, 115, 111, 106, 101, 96, 91, 85, 78, 72, 64,
	55, 45, 32, 0};

// (64 << 16) / (r * r), r in sixteenths of a block (16..80): a node's squared
// distance to kHalfChord's index without a division.
struct ChordScale
{
	std::uint32_t v[81];
	constexpr ChordScale() : v()
	{
		for (int r = 1; r < 81; ++r)
			v[r] = (64u << 16) / static_cast<std::uint32_t>(r * r);
	}
	constexpr std::uint32_t operator[](int r) const { return v[r]; }
};
constexpr ChordScale kChordScale;
// 32768 / n for a tunnel of n nodes (6..10): the node's place along it.
constexpr std::uint16_t kAlong[11] = {0, 0, 0, 0, 0, 0, 5461, 4681, 4096, 3641, 3277};

inline int sinA(int a) { return kSin[a & 255]; }
inline int cosA(int a) { return kSin[(a + 64) & 255]; }

inline std::uint32_t mix(std::uint32_t h)
{
	h ^= h >> 16;
	h *= 0x7FEB352Du;
	h ^= h >> 15;
	h *= 0x846CA68Bu;
	h ^= h >> 16;
	return h;
}
inline std::uint32_t seedAt(std::uint32_t key, std::int32_t x, std::int32_t z)
{
	return mix(key ^ static_cast<std::uint32_t>(x) * 0x9E3779B1u ^ static_cast<std::uint32_t>(z) * 0x85EBCA77u);
}

struct Rng
{
	std::uint32_t s;
	explicit Rng(std::uint32_t seed) : s(seed | 1u) {}
	std::uint32_t next()
	{
		s ^= s << 13;
		s ^= s >> 17;
		s ^= s << 5;
		return s;
	}
	// 0 .. n - 1 (n <= 65536)
	int below(int n) { return static_cast<int>(((next() >> 16) * static_cast<std::uint32_t>(n)) >> 16); }
};

// The keys of the generator's own randomness, from the world's Breeze keys.
// x % 14, x % 12 (any x) and x % 3 (x < 65536) by a multiply: the DS build's -Os
// makes a call to the library's division of each % by a constant (tens of
// instructions each, 48 calls a chunk). Checked against % for every 32-bit x.
inline std::uint32_t mod14(std::uint32_t x)
{
	return x - 14u * static_cast<std::uint32_t>((static_cast<std::uint64_t>(x >> 1) * 0x92492493u) >> 34);
}
inline std::uint32_t mod12(std::uint32_t x)
{
	return x - 12u * static_cast<std::uint32_t>((static_cast<std::uint64_t>(x >> 2) * 0x55555556u) >> 32);
}
inline std::uint32_t mod3Of16(std::uint32_t x)
{
	return x - 3u * ((x * 0xAAABu) >> 17);
}

inline std::uint32_t caveKey(const DsiBreeze::Keys &k) { return mix(k.column ^ 0x43617665u); }
inline std::uint32_t oreKey(const DsiBreeze::Keys &k) { return mix(k.column ^ 0x4F726573u); }
inline std::uint32_t plantKey(const DsiBreeze::Keys &k) { return mix(k.column ^ 0x506C6E74u); }
inline std::uint32_t mineKey(const DsiBreeze::Keys &k) { return mix(k.column ^ 0x4D696E65u); }
inline std::uint32_t villageKey(const DsiBreeze::Keys &k) { return mix(k.column ^ 0x56696C6Cu); }
inline std::uint32_t startKey(const DsiBreeze::Keys &k) { return mix(k.column ^ 0x53747274u); }

const Tables &tables()
{
	Tables &t = g_tables;
	if (t.ready)
		return t;
	Ids &i = t.id;
	auto idOf = [](const Block *block) { return static_cast<std::uint8_t>(block->blockID & 0xff); };
	i.stone = idOf(Block::stone);
	i.grass = idOf(Block::grass);
	i.dirt = idOf(Block::dirt);
	i.sand = idOf(Block::sand);
	i.sandstone = idOf(Block::sandStone);
	i.gravel = idOf(Block::gravel);
	i.clay = idOf(Block::blockClay);
	i.bedrock = idOf(Block::bedrock);
	i.water = idOf(Block::waterStill);
	i.lava = idOf(Block::lavaMoving);
	i.ice = idOf(Block::ice);
	i.coal = idOf(Block::oreCoal);
	i.iron = idOf(Block::oreIron);
	i.gold = idOf(Block::oreGold);
	i.redstone = idOf(Block::oreRedstone);
	i.diamond = idOf(Block::oreDiamond);
	i.lapis = idOf(Block::oreLapis);
	i.log = idOf(Block::wood);
	i.leaves = idOf(Block::leaves);
	i.tallGrass = idOf(Block::tallGrass);
	i.deadBush = idOf(Block::deadBush);
	i.yellow = idOf(Block::plantYellow);
	i.red = idOf(Block::plantRed);
	i.brownMushroom = idOf(Block::mushroomBrown);
	i.redMushroom = idOf(Block::mushroomRed);
	i.cactus = idOf(Block::cactus);
	i.reed = idOf(Block::reed);
	i.pumpkin = idOf(Block::pumpkin);
	i.vine = idOf(Block::vine);
	i.lily = idOf(Block::waterlily);
	for (int id = 0; id < 256; ++id)
	{
		std::uint8_t f = 0;
		if (id != 0 && id < Block::BLOCK_REGISTRY_SIZE && Block::blocksList[id] != nullptr)
		{
			if (Block::tickOnLoad[id])
				f |= kTick;
			if (Block::lightOpacity[id] != 0)
				f |= kOpaque;
			if (Block::lightOpacity[id] != 0 && Block::lightOpacity[id] < 15)
				f |= kDims;
		}
		t.flags[id] = f;
	}
	t.flags[i.stone] |= kCarve;
	t.flags[i.dirt] |= kCarve;
	t.flags[i.grass] |= kCarve;
	// The ore shapes: a walk from the centre that keeps every new cell.
	Rng walk(0x5EED0BEu);
	for (int kind = 0; kind < kShapeKinds; ++kind)
		for (int s = 0; s < kShapesPerKind; ++s)
		{
			std::int16_t *cells = t.shapes[kind][s];
			int n = 0, x = 0, y = 0, z = 0;
			cells[n++] = 0;
			while (n < kShapeCells[kind])
			{
				const int axis = walk.below(3), step = walk.below(2) * 2 - 1;
				int nx = x, ny = y, nz = z;
				(axis == 0 ? nx : axis == 1 ? ny : nz) += step;
				if (nx < -2 || nx > 2 || ny < -2 || ny > 2 || nz < -2 || nz > 2)
					continue;
				x = nx;
				y = ny;
				z = nz;
				const std::int16_t cell = static_cast<std::int16_t>(y * 256 + z * 16 + x);
				bool seen = false;
				for (int k = 0; k < n; ++k)
					seen |= cells[k] == cell;
				if (!seen)
					cells[n++] = cell;
			}
		}
	t.ready = true;
	return t;
}

// Biomes whose shore is sand: ocean, plains, desert, hills, forest and jungle.
constexpr std::uint32_t kSandShore = 0x20001Fu;
// A lattice point's surface: biome id, top block, filler block, flags
// (kTopTickFlag: the top block is ticked at random).
constexpr std::uint32_t kShoreFlag = 1u << 24, kColdFlag = 1u << 25, kTopTickFlag = 1u << 27;

// The `depth` cells (0..8) under `top` set to `filler`: a jump into the stores,
// not a loop, whose set-up cost more than its two or three stores.
DSI_BREEZE_ARM inline void fillUnder(std::uint8_t *top, std::uint8_t filler, int depth)
{
	switch (depth)
	{
	case 8: top[-8 * 256] = filler; [[fallthrough]];
	case 7: top[-7 * 256] = filler; [[fallthrough]];
	case 6: top[-6 * 256] = filler; [[fallthrough]];
	case 5: top[-5 * 256] = filler; [[fallthrough]];
	case 4: top[-4 * 256] = filler; [[fallthrough]];
	case 3: top[-3 * 256] = filler; [[fallthrough]];
	case 2: top[-2 * 256] = filler; [[fallthrough]];
	case 1: top[-256] = filler; [[fallthrough]];
	default: break;
	}
}

// ---- caves ----------------------------------------------------------------

// Every cell written by the caves and the decoration goes through here: the
// sections' counts follow the buffer.
struct Cells
{
	std::uint8_t *b;
	Notes &n;
	const std::uint8_t *flags;
	void set(int index, std::uint8_t id)
	{
		const std::uint8_t old = b[index];
		const int s = index >> 12;
		n.blocks[s] = static_cast<std::uint16_t>(n.blocks[s] + (id != 0) - (old != 0));
		n.ticks[s] = static_cast<std::uint16_t>(n.ticks[s] + (flags[id] & kTick) - (flags[old] & kTick));
		b[index] = id;
	}
};

// What the caves change, counted as they go and added to the sections'
// counts at the end: the cells cut to air, the ticked blocks cut (grass), the
// lava cells (they tick).
struct Carving
{
	std::uint8_t *b;
	const std::uint8_t *flags;
	const std::uint8_t *ceiling;
	std::uint8_t lava;
	std::int16_t air[kSections];
	std::int16_t ticks[kSections];
};

// One node: a sphere squashed to vr / r, centre (px, py, pz) in sixteenths of a
// block from the chunk's corner, radii in sixteenths. Columns are cut span by
// span, each no higher than its ceiling (ceiling[z << 4 | x]); only stone, dirt
// and grass, to lava below y = 10.
DSI_BREEZE_ARM void carveNode(Carving &k, int px, int py, int pz, int r, int vr)
{
	int x0 = (px - r) >> 4, x1 = (px + r) >> 4, z0 = (pz - r) >> 4, z1 = (pz + r) >> 4;
	if (x0 < 0)
		x0 = 0;
	if (z0 < 0)
		z0 = 0;
	if (x1 > 15)
		x1 = 15;
	if (z1 > 15)
		z1 = 15;
	if (x0 > x1 || z0 > z1)
		return;
	const int rr = r * r;
	const std::uint32_t scale = kChordScale[r];
	const std::uint8_t *const flags = k.flags;
	// A span is never taller than the node (kHalfChord < 256): when the node
	// lies in one section, wholly above the lava, its cut is counted once.
	const int lowest = (py - vr + 7) >> 4, highest = (py + vr - 8) >> 4;
	if (lowest >= kTreeTop)
		return; // over every column's ceiling
	if (lowest >= 10 && (lowest >> 4) == (highest >> 4))
	{
		int cut = 0, lost = 0;
		for (int z = z0; z <= z1; ++z)
		{
			const int dz = z * 16 + 8 - pz;
			const int dz2 = dz * dz;
			if (dz2 >= rr)
				continue;
			std::uint8_t *const row = k.b + (z << 4);
			const std::uint8_t *const ceiling = k.ceiling + (z << 4);
			for (int x = x0; x <= x1; ++x)
			{
				const int dx = x * 16 + 8 - px;
				const int d2 = dx * dx + dz2;
				if (d2 >= rr)
					continue;
				const int half = (vr * kHalfChord[(static_cast<std::uint32_t>(d2) * scale) >> 16]) >> 8;
				const int y = (py - half + 7) >> 4;
				int yhi = (py + half - 8) >> 4;
				if (yhi > ceiling[x])
					yhi = ceiling[x];
				if (y > yhi)
					continue;
				std::uint8_t *cell = row + x + (y << 8);
				std::uint8_t *const end = row + x + (yhi << 8);
				for (;; cell += 256)
				{
					const std::uint32_t f = flags[*cell];
					if ((f & kCarve) != 0)
					{
						*cell = 0;
						++cut;
						lost += static_cast<int>(f & kTick);
					}
					if (cell == end)
						break;
				}
			}
		}
		const int s = lowest >> 4;
		k.air[s] = static_cast<std::int16_t>(k.air[s] + cut);
		k.ticks[s] = static_cast<std::int16_t>(k.ticks[s] - lost);
		return;
	}
	for (int z = z0; z <= z1; ++z)
	{
		const int dz = z * 16 + 8 - pz;
		const int dz2 = dz * dz;
		if (dz2 >= rr)
			continue;
		std::uint8_t *const row = k.b + (z << 4);
		const std::uint8_t *const ceiling = k.ceiling + (z << 4);
		for (int x = x0; x <= x1; ++x)
		{
			const int dx = x * 16 + 8 - px;
			const int d2 = dx * dx + dz2;
			if (d2 >= rr)
				continue;
			const int half = (vr * kHalfChord[(static_cast<std::uint32_t>(d2) * scale) >> 16]) >> 8;
			int y = (py - half + 7) >> 4;
			int yhi = (py + half - 8) >> 4;
			if (y < 1)
				y = 1;
			if (yhi > ceiling[x])
				yhi = ceiling[x];
			if (y > yhi)
				continue;
			std::uint8_t *cell = row + x + (y << 8);
			if (y < 10)
			{
				// Lava: the cell's count stays, it ticks.
				const int end = yhi < 9 ? yhi : 9;
				const int lavaTicks = flags[k.lava] & kTick;
				int gained = 0;
				for (; y <= end; ++y, cell += 256)
				{
					const std::uint32_t f = flags[*cell];
					if ((f & kCarve) != 0)
					{
						*cell = k.lava;
						gained += lavaTicks - static_cast<int>(f & kTick);
					}
				}
				k.ticks[0] = static_cast<std::int16_t>(k.ticks[0] + gained);
			}
			// Air, section by section.
			while (y <= yhi)
			{
				const int s = y >> 4;
				const int end = yhi < (s << 4) + 15 ? yhi : (s << 4) + 15;
				int cut = 0, lost = 0;
				for (; y <= end; ++y, cell += 256)
				{
					const std::uint32_t f = flags[*cell];
					if ((f & kCarve) != 0)
					{
						*cell = 0;
						++cut;
						lost += static_cast<int>(f & kTick);
					}
				}
				k.air[s] = static_cast<std::int16_t>(k.air[s] + cut);
				k.ticks[s] = static_cast<std::int16_t>(k.ticks[s] - lost);
			}
		}
	}
}
} // namespace

DSI_BREEZE_ARM void ChunkProviderGenerate::breezeV3Terrain(int_t chunkX, int_t chunkZ, byte_t *blocksIn,
	byte_t biomeIds[256])
{
	const Tables &t = tables();
	const Ids &id = t.id;
	std::uint8_t *const b = reinterpret_cast<std::uint8_t *>(blocksIn);
	const DsiBreeze::Keys &keys = generationWorldChunkManager()->breezeKeys();
	DsiBreeze::ChunkPlan plan;
	DsiBreeze::planChunk(keys, static_cast<std::int32_t>(chunkX), static_cast<std::int32_t>(chunkZ), plan);

	// Each lattice point's surface, [a][b] for a column's pick (a, b).
	std::uint32_t surface[5][8];
	for (int a = 0; a < 5; ++a)
		for (int c = 0; c < 5; ++c)
		{
			const std::uint32_t biomeId = plan.lattice[a][c];
			const BiomeGenBase *const biome = BiomeGenBase::biomeList[biomeId];
			surface[a][c] = biomeId | static_cast<std::uint32_t>(biome->topBlock & 0xff) << 8 |
				static_cast<std::uint32_t>(biome->fillerBlock & 0xff) << 16 |
				(((kSandShore >> biomeId) & 1u) != 0 ? kShoreFlag : 0u) | (DsiBreeze::cold(biomeId) ? kColdFlag : 0u) |
				((t.flags[biome->topBlock & 0xff] & kTick) != 0 ? kTopTickFlag : 0u);
		}

	// 1. Whole layers: bedrock at 0, stone up to the lowest a column can be (no
	// column is lower than the lowest lattice height), water to y = 62, air
	// above (to the trees' ceiling; the sections above are never copied).
	int lo = 255;
	for (int a = 0; a < 5; ++a)
		for (int c = 0; c < 5; ++c)
		{
			const int h = plan.height[a][c] >> 16;
			lo = h < lo ? h : lo;
			plan.detail[a][c] *= 85;
		}
	std::memset(b, id.bedrock, 256);
	std::memset(b + 256, id.stone, static_cast<std::size_t>(lo * 256));
	if (lo < 62)
		std::memset(b + (lo + 1) * 256, id.water, static_cast<std::size_t>((62 - lo) * 256));
	const int airFrom = lo + 1 > 63 ? lo + 1 : 63;
	std::memset(b + airFrom * 256, 0, static_cast<std::size_t>((kTreeTop + 1 - airFrom) * 256));

	// 2. Each column: its height (1..120) and fine noise, as Breeze's second
	// form (the lattice blended along x, then step by step along z); stone from
	// the layers' top to its own height; its biome's surface. form: the surface
	// depth in 16ths before the column's random (16..79) and, bit 7, sand at the
	// shore. DsiBreeze::columnHash(): its z terms ahead.
	std::uint32_t hashZ[16];
	for (int z = 0; z < 16; ++z)
		hashZ[z] = static_cast<std::uint32_t>(chunkZ * 16 + z) * 0x85EBCA77u;
	// The land's columns by height (h - 62): low half how many, high half how
	// many of them with a top ticked at random; the sea's columns (first air
	// at 63) counted apart. The sections' counts come from these at the end.
	std::uint32_t landTops[64] = {};
	int seaColumns = 0;
	std::uint16_t ticks[kSections] = {};
	std::uint8_t *const landTop = columns(b);
	const std::uint8_t sand = id.sand, stone = id.stone;
	const std::uint8_t *const flags = t.flags;
	const std::uint32_t sandTopCount = 1u + ((flags[sand] & kTick) != 0 ? 0x10000u : 0u);
	for (int x = 0; x < 16; ++x)
	{
		const int a = x >> 2, fx = x & 3;
		std::int32_t row[5], fine[5];
		for (int c = 0; c < 5; ++c)
		{
			row[c] = plan.height[a][c] * (4 - fx) + plan.height[a + 1][c] * fx;
			fine[c] = plan.detail[a][c] * (4 - fx) + plan.detail[a + 1][c] * fx;
		}
		const std::uint32_t hashX = (static_cast<std::uint32_t>(chunkX * 16 + x) * 0x9E3779B1u) ^ keys.column;
		// z by the lattice's cells: row[c] * 4 + (row[c + 1] - row[c]) * (z & 3)
		// stepped, the same values.
		std::int32_t at = 0, noise = 0, stepAt = 0, stepNoise = 0;
		for (int z = 0; z < 16; ++z, at += stepAt, noise += stepNoise)
		{
			if ((z & 3) == 0)
			{
				const int c = z >> 2;
				at = row[c] * 4;
				noise = fine[c] * 4;
				stepAt = row[c + 1] - row[c];
				stepNoise = fine[c + 1] - fine[c];
			}
			const int h = static_cast<int>(static_cast<std::uint32_t>(at) >> 20);
			const std::uint32_t form = static_cast<std::uint32_t>((noise + 0xC00000) >> 18) & 0x7Fu;
			const int column = z << 4 | x;
			std::uint32_t bits = hashX ^ hashZ[z];
			bits ^= bits >> 15;
			bits *= 0x2C1B3C6Du;
			bits ^= bits >> 13;
			const std::uint32_t pick = surface[DsiBreeze::pickX(bits, x)][DsiBreeze::pickZ(bits, z)];
			biomeIds[column] = static_cast<byte_t>(pick & 0xff);

			std::uint8_t top = static_cast<std::uint8_t>(pick >> 8), filler = static_cast<std::uint8_t>(pick >> 16);
			std::uint32_t topCount = 1u + ((pick >> 11) & 0x10000u); // kTopTickFlag to bit 16
			if (static_cast<std::uint32_t>(h - 59) <= 4u && (pick & kShoreFlag) != 0 && noise > -1536 * 85 * 16)
			{
				top = filler = sand;
				topCount = sandTopCount;
			}
			std::uint8_t *const p = b + column;
			int depth = static_cast<int>((form + ((bits >> 24) & 15u)) >> 4);
			if (depth > h - 1)
				depth = h - 1;
			if (h >= 62)
			{
				for (std::uint8_t *cell = p + (lo + 1) * 256, *const end = p + (h - depth) * 256; cell < end; cell += 256)
					*cell = stone;
				fillUnder(p + (h << 8), filler, depth);
				p[h << 8] = top;
				landTops[h - 62] += topCount;
			}
			else
			{
				// The sea floor: sand, gravel or a little clay where the fine noise says.
				std::uint8_t cap = filler;
				if (filler == id.dirt)
				{
					if (form >= 60)
						cap = filler = sand;
					else if (form < 28)
						cap = filler = id.gravel;
					else if (form - 44u < 3u && h >= 55)
						cap = id.clay;
				}
				for (std::uint8_t *cell = p + (lo + 1) * 256, *const end = p + (h - depth) * 256; cell < end; cell += 256)
					*cell = stone;
				fillUnder(p + (h << 8), filler, depth);
				p[h << 8] = cap;
				++seaColumns;
				if ((pick & kColdFlag) != 0)
				{
					p[62 << 8] = id.ice;
					if ((flags[id.ice] & kTick) != 0)
						++ticks[62 >> 4];
				}
			}
			if (filler == sand)
				for (int y = h - depth - 1, extra = static_cast<int>((bits >> 14) & 3u); y > 0 && extra-- > 0; --y)
					p[y << 8] = id.sandstone;
			landTop[column] = static_cast<std::uint8_t>(h);
		}
	}

	// 3. Bedrock over layers 1..4, thinner going up (3/4, 5/8, 3/8, 1/4 of the
	// cells), four columns a word: one random word gives each column's byte
	// eight bits.
	{
		Rng rng(seedAt(keys.column ^ 0x42656472u, static_cast<std::int32_t>(chunkX), static_cast<std::int32_t>(chunkZ)));
		const Word bed4 = static_cast<Word>(id.bedrock) * 0x01010101u;
		Word *const w = reinterpret_cast<Word *>(b);
		for (int i = 0; i < 64; ++i)
		{
			const Word r = rng.next();
			const Word m1 = ((r | r >> 1) & 0x01010101u) * 0xFFu;
			const Word m2 = ((r >> 2 | (r >> 3 & r >> 4)) & 0x01010101u) * 0xFFu;
			const Word m3 = ((r >> 5 & (r >> 6 | r >> 7)) & 0x01010101u) * 0xFFu;
			const Word m4 = ((r >> 1 & r >> 6) & 0x01010101u) * 0xFFu;
			w[64 + i] ^= (w[64 + i] ^ bed4) & m1;
			w[128 + i] ^= (w[128 + i] ^ bed4) & m2;
			w[192 + i] ^= (w[192 + i] ^ bed4) & m3;
			w[256 + i] ^= (w[256 + i] ^ bed4) & m4;
		}
	}
	// Every column is solid from 0 up to its first air: layers 0..62 whole,
	// then fewer columns layer by layer.
	Notes &n = notes(b);
	std::memset(&n, 0, sizeof(Notes));
	n.blocks[0] = n.blocks[1] = n.blocks[2] = 16 * 256;
	n.blocks[3] = 15 * 256;
	int alive = 256 - seaColumns;
	for (int y = 63; y < 127; ++y)
	{
		const std::uint32_t count = landTops[y - 63]; // land at y - 1
		alive -= static_cast<int>(count & 0xFFFFu);
		ticks[(y - 1) >> 4] = static_cast<std::uint16_t>(ticks[(y - 1) >> 4] + (count >> 16));
		n.blocks[y >> 4] = static_cast<std::uint16_t>(n.blocks[y >> 4] + alive);
	}
	n.blocks[7] = static_cast<std::uint16_t>(n.blocks[7] + alive); // layer 127
	for (int s = 0; s < kSections; ++s)
		n.ticks[s] = ticks[s];
}

DSI_BREEZE_ARM void ChunkProviderGenerate::breezeV3Caves(int_t chunkX, int_t chunkZ, byte_t *blocksIn)
{
	const Tables &t = tables();
	std::uint8_t *const b = reinterpret_cast<std::uint8_t *>(blocksIn);
	const std::uint8_t *const top = columns(b);
	// Each column's highest cell a cave may open: no cell beside or over the
	// sea's water (it would stand as a wall of water), and under the sea the
	// floor stays two blocks thick. Java checks its nodes for water the same
	// way, inside the chunk only.
	std::uint8_t ceiling[256];
	std::memcpy(ceiling, top, sizeof(ceiling)); // above the land: air already
	for (int column = 0; column < 256; ++column)
	{
		const int land = top[column];
		if (land >= 62)
			continue;
		const int x = column & 15, z = column >> 4;
		auto lower = [&](int c, int y) {
			if (y < ceiling[c])
				ceiling[c] = static_cast<std::uint8_t>(y < 0 ? 0 : y);
		};
		lower(column, land - 2);
		if (x > 0)
			lower(column - 1, land);
		if (x < 15)
			lower(column + 1, land);
		if (z > 0)
			lower(column - 16, land);
		if (z < 15)
			lower(column + 16, land);
	}
	Carving carving{b, t.flags, ceiling, t.id.lava, {}, {}};
	const std::uint32_t key = caveKey(generationWorldChunkManager()->breezeKeys());
	// Sources two chunks around: a tunnel reaches 31 blocks at most from its start,
	// so none from farther can touch this chunk.
	for (int sz = -2; sz <= 2; ++sz)
		for (int sx = -2; sx <= 2; ++sx)
		{
			const std::uint32_t h = seedAt(key, static_cast<std::int32_t>(chunkX) + sx, static_cast<std::int32_t>(chunkZ) + sz);
			const std::uint32_t pick = h >> 24;
			const int tunnels = pick < 150 ? 0 : pick < 208 ? 1 : pick < 242 ? 2 : 3;
			if (tunnels == 0)
				continue;
			Rng rng(h);
			// The system's start, in sixteenths from this chunk's corner.
			const int ox = sx * 256 + rng.below(16) * 16 + 8;
			const int oz = sz * 256 + rng.below(16) * 16 + 8;
			const int oy = rng.below(8 + rng.below(120)) * 16 + 8; // as Java's caves
			// How far the start is from this chunk (along x or z, whichever is
			// more): a tunnel that cannot cover it is not walked. Each tunnel has
			// randomness of its own, so the others are the same either way.
			const int awayX = ox < 0 ? -ox : ox > 255 ? ox - 255 : 0;
			const int awayZ = oz < 0 ? -oz : oz > 255 ? oz - 255 : 0;
			const int away = awayX > awayZ ? awayX : awayZ;
			if (away > 9 * 47 + 70)
				continue;
			const int room = (h & 0x300u) == 0 ? 40 + rng.below(32) : 0;
			if (room != 0 && away < room)
				carveNode(carving, ox, oy, oz, room, (room * 5) >> 3);
			for (int tunnel = 0; tunnel < tunnels; ++tunnel)
			{
				Rng trng(h + 0x9E3779B9u * static_cast<std::uint32_t>(tunnel + 1));
				// Three blocks a node, 18..27 blocks: with the widest end, 493
				// sixteenths at most from the start, short of the 528 from a source
				// three chunks away to this chunk's nearest cell.
				const std::uint32_t shape = trng.next();
				const int nodes = 6 + static_cast<int>(shape & 3u);
				const int width = 12 + static_cast<int>(((shape >> 2) & 0xFFu) * 33u >> 8);
				if (away > nodes * 47 + 26 + width)
					continue;
				int x = ox, y = oy, z = oz;
				int yaw = static_cast<int>(shape >> 24), pitch = static_cast<int>((shape >> 10) & 15u) - 8;
				int dyaw = 0, dpitch = 0;
				const int along = kAlong[nodes];
				Rng &rng = trng;
				for (int i = 0; i < nodes; ++i)
				{
					const int c = cosA(pitch);
					x += (cosA(yaw) * c * 3) >> 10;
					z += (sinA(yaw) * c * 3) >> 10;
					y += (sinA(pitch) * 3) >> 3;
					pitch = ((pitch * 7) >> 3) + dpitch;
					dpitch = ((dpitch * 3) >> 2) + rng.below(5) - 2;
					yaw += dyaw >> 1;
					dyaw = ((dyaw * 3) >> 2) + rng.below(9) - 4;
					// Thin at the ends, widest in the middle (half a turn of the sine along it).
					const int r = 26 + ((width * sinA(((2 * i + 1) * along) >> 9)) >> 7);
					const int awayX = x < 0 ? -x : x > 255 ? x - 255 : 0;
					const int awayZ = z < 0 ? -z : z > 255 ? z - 255 : 0;
					const int far = awayX > awayZ ? awayX : awayZ;
					if (far >= r)
					{
						// The nodes left move 47 sixteenths at most each (per axis), none
						// wider than 26 + width: past that, the rest stays off the chunk.
						if (far > (nodes - 1 - i) * 47 + 26 + width)
							break;
						continue;
					}
					carveNode(carving, x, y, z, r, (r * 7) >> 3);
				}
			}
		}
	Notes &n = notes(b);
	for (int s = 0; s < kSections; ++s)
	{
		n.blocks[s] = static_cast<std::uint16_t>(n.blocks[s] - carving.air[s]);
		n.ticks[s] = static_cast<std::uint16_t>(n.ticks[s] + carving.ticks[s]);
	}
}

namespace
{
// ---- decoration --------------------------------------------------------------

struct Decor
{
	Cells cells;
	std::uint8_t *meta;
	std::uint8_t *heightMap; // z << 4 | x: above the highest cell that stops light
	const Ids &id;
	const std::uint8_t *flags;
	std::uint8_t *through;   // skyColumns()
	int highest;             // of heightMap

	// The height map and skyColumns() after `block` is put at `index`.
	void light(int index, std::uint8_t block)
	{
		if (flags[block] & kOpaque)
		{
			const int column = index & 255, above = (index >> 8) + 1;
			if (above >= heightMap[column])
			{
				heightMap[column] = static_cast<std::uint8_t>(above);
				highest = above > highest ? above : highest;
				const std::uint8_t bit = static_cast<std::uint8_t>(1u << (column & 7));
				if (Block::lightOpacity[block] < 15)
					through[column >> 3] = static_cast<std::uint8_t>(through[column >> 3] | bit);
				else
					through[column >> 3] = static_cast<std::uint8_t>(through[column >> 3] & ~bit);
			}
		}
	}
	void set(int index, std::uint8_t block)
	{
		cells.set(index, block);
		light(index, block);
	}
	// set() where the caller has seen air (flags[0] is 0): the counts only go up.
	void setOnAir(int index, std::uint8_t block)
	{
		const int s = index >> 12;
		Notes &n = cells.n;
		n.blocks[s] = static_cast<std::uint16_t>(n.blocks[s] + 1);
		n.ticks[s] = static_cast<std::uint16_t>(n.ticks[s] + (flags[block] & kTick));
		cells.b[index] = block;
		light(index, block);
	}
	void setMeta(int index, int value)
	{
		const int s = index >> 12;
		Notes &n = cells.n;
		if ((n.metaSections & (1u << s)) == 0)
		{
			std::memset(meta + (s << 11), 0, 2048);
			n.metaSections = static_cast<std::uint8_t>(n.metaSections | (1u << s));
		}
		std::uint8_t &cell = meta[index >> 1];
		cell = (index & 1) ? static_cast<std::uint8_t>((cell & 0x0F) | value << 4)
		                   : static_cast<std::uint8_t>((cell & 0xF0) | value);
	}
	void set(int index, std::uint8_t block, int value)
	{
		set(index, block);
		if (value != 0)
			setMeta(index, value);
	}
	bool air(int index) const { return cells.b[index] == 0; }
	std::uint8_t at(int index) const { return cells.b[index]; }
};

// A leaf where there is air (not over a trunk or a plant).
inline void leaf(Decor &d, int index, std::uint8_t leaves, int kind)
{
	if (d.air(index))
	{
		d.setOnAir(index, leaves);
		if (kind != 0)
			d.setMeta(index, kind);
	}
}

// The layers of a round crown: radius by layer from the top down, corners kept
// one time in two (never on the top layer), as Java's small trees.
DSI_BREEZE_ARM void crown(Decor &d, Rng &rng, int column, int topY, const std::int8_t *radii, int layers, int kind)
{
	const int x = column & 15, z = column >> 4;
	for (int k = 0; k < layers; ++k)
	{
		const int r = radii[k], y = topY - k;
		for (int dz = -r; dz <= r; ++dz)
			for (int dx = -r; dx <= r; ++dx)
			{
				if (r > 0 && (dx == r || dx == -r) && (dz == r || dz == -r) && (k == 0 || (rng.next() & 0x10000u) != 0))
					continue;
				if (static_cast<unsigned>(x + dx) > 15u || static_cast<unsigned>(z + dz) > 15u)
					continue; // a swamp oak's widest layer, by the chunk's side
				leaf(d, y << 8 | (z + dz) << 4 | (x + dx), d.id.leaves, kind);
			}
	}
}

// Vines down from the crown's outer leaves, on their outer faces.
DSI_BREEZE_ARM void vines(Decor &d, Rng &rng, int column, int topY, int layers, int r, int chance)
{
	const int x = column & 15, z = column >> 4;
	static const std::int8_t kSide[4][3] = {{-1, 0, 8}, {1, 0, 2}, {0, -1, 1}, {0, 1, 4}};
	for (int k = 0; k < layers; ++k)
	{
		const int y = topY - k;
		for (int side = 0; side < 4; ++side)
			for (int along = -r + 1; along <= r - 1; ++along)
			{
				if (rng.below(chance) != 0)
					continue;
				const int lx = x + (kSide[side][0] != 0 ? kSide[side][0] * r : along);
				const int lz = z + (kSide[side][1] != 0 ? kSide[side][1] * r : along);
				const int vx = lx + kSide[side][0], vz = lz + kSide[side][1];
				if (static_cast<unsigned>(vx) > 15u || static_cast<unsigned>(vz) > 15u)
					continue;
				if (d.at(y << 8 | lz << 4 | lx) != d.id.leaves)
					continue;
				int length = 1 + rng.below(4);
				for (int vy = y; length-- > 0 && vy > 1; --vy)
				{
					const int index = vy << 8 | vz << 4 | vx;
					if (!d.air(index))
						break;
					d.setOnAir(index, d.id.vine);
					d.setMeta(index, kSide[side][2]);
				}
			}
	}
}

enum Tree : int
{
	kOak,
	kBirch,
	kSpruce,
	kPine,
	kJungle,
	kBush,
	kSwampOak
};

// A tree on the land at `column` (x, z in 2..13: the crown stays in the chunk).
DSI_BREEZE_ARM bool growTree(Decor &d, Rng &rng, int column, int ground, Tree kind)
{
	const int base = ground + 1;
	int height = 0;
	switch (kind)
	{
	case kOak: height = 4 + rng.below(3); break;
	case kBirch: height = 5 + rng.below(3); break;
	case kSpruce: height = 6 + rng.below(4); break;
	case kPine: height = 7 + rng.below(4); break;
	case kJungle: height = 6 + rng.below(5); break;
	case kBush: height = 1; break;
	case kSwampOak: height = 5 + rng.below(3); break;
	}
	if (base + height + 2 > kTreeTop)
		return false;
	// Room for the trunk.
	for (int y = base; y < base + height; ++y)
		if (!d.air(y << 8 | column))
			return false;
	const int woodKind = kind == kBirch ? 2 : (kind == kSpruce || kind == kPine) ? 1 : (kind == kJungle || kind == kBush) ? 3 : 0;
	const int leafKind = kind == kBush ? 0 : woodKind;
	d.set((ground << 8) | column, d.id.dirt);
	for (int y = base; y < base + height; ++y)
	{
		d.setOnAir(y << 8 | column, d.id.log); // the room checked above
		if (woodKind != 0)
			d.setMeta(y << 8 | column, woodKind);
	}
	const int top = base + height; // the layer over the trunk
	switch (kind)
	{
	case kOak:
	case kBirch:
	case kJungle:
	{
		static const std::int8_t kRound[4] = {1, 1, 2, 2};
		crown(d, rng, column, top, kRound, 4, leafKind);
		if (kind == kJungle)
		{
			vines(d, rng, column, top - 2, 2, 2, 3);
			// and up the trunk
			static const std::int8_t kSide[4][3] = {{-1, 0, 8}, {1, 0, 2}, {0, -1, 1}, {0, 1, 4}};
			const int x = column & 15, z = column >> 4;
			for (int y = base + 1; y < top - 2; ++y)
				for (int side = 0; side < 4; ++side)
					if (rng.below(3) == 0)
					{
						const int index = y << 8 | (z + kSide[side][1]) << 4 | (x + kSide[side][0]);
						if (d.air(index))
						{
							d.setOnAir(index, d.id.vine);
							d.setMeta(index, kSide[side][2]);
						}
					}
		}
		break;
	}
	case kSwampOak:
	{
		static const std::int8_t kWide[4] = {2, 2, 3, 3};
		crown(d, rng, column, top, kWide, 4, 0);
		vines(d, rng, column, top - 2, 2, 3, 2);
		break;
	}
	case kSpruce:
	{
		// A cap, then layers of 1 and 2 to a third of the trunk.
		leaf(d, top << 8 | column, d.id.leaves, 1);
		static const std::int8_t kCone[8] = {1, 1, 2, 1, 2, 1, 2, 1};
		int layers = height - 2;
		if (layers > 8)
			layers = 8;
		const int x = column & 15, z = column >> 4;
		for (int k = 0; k < layers; ++k)
		{
			const int r = kCone[k], y = top - 1 - k;
			for (int dz = -r; dz <= r; ++dz)
				for (int dx = -r; dx <= r; ++dx)
					if (!((dx == r || dx == -r) && (dz == r || dz == -r)))
						leaf(d, y << 8 | (z + dz) << 4 | (x + dx), d.id.leaves, 1);
		}
		break;
	}
	case kPine:
	{
		// A bare trunk and a small crown at the top.
		leaf(d, top << 8 | column, d.id.leaves, 1);
		static const std::int8_t kSmall[3] = {1, 1, 1};
		crown(d, rng, column, top - 1, kSmall, 3, 1);
		break;
	}
	case kBush:
	{
		static const std::int8_t kBlob[3] = {0, 1, 2};
		crown(d, rng, column, base + 2, kBlob, 3, 0);
		break;
	}
	}
	return true;
}

// Per biome: trees tried per chunk and how many of 16 take, plants tried and
// what they are.
struct BiomeDecor
{
	std::uint8_t treeTries, treeTake; // of 16
	std::uint8_t grass, flowers, mushrooms, deadBushes, cacti, lilies; // of 64 per try
};
const BiomeDecor &decorOf(int biome)
{
	static const BiomeDecor kNone = {0, 0, 0, 0, 0, 0, 0, 0};
	static const BiomeDecor kPlains = {2, 1, 22, 7, 0, 0, 0, 0};
	static const BiomeDecor kForest = {9, 12, 12, 4, 1, 0, 0, 0};
	static const BiomeDecor kTaiga = {8, 11, 8, 0, 2, 0, 0, 0};
	static const BiomeDecor kJungle = {12, 14, 22, 3, 0, 0, 0, 0};
	static const BiomeDecor kSwamp = {4, 9, 8, 0, 4, 0, 0, 10};
	static const BiomeDecor kDesert = {0, 0, 0, 0, 0, 3, 7, 0};
	static const BiomeDecor kHills = {2, 2, 10, 4, 0, 0, 0, 0};
	static const BiomeDecor kIce = {2, 1, 2, 0, 0, 0, 0, 0};
	static const BiomeDecor kMushroom = {0, 0, 0, 0, 6, 0, 0, 0};
	switch (biome)
	{
	case DsiBreeze::kPlains: return kPlains;
	case DsiBreeze::kForest: return kForest;
	case DsiBreeze::kTaiga: return kTaiga;
	case DsiBreeze::kJungle: return kJungle;
	case DsiBreeze::kSwamp: return kSwamp;
	case DsiBreeze::kDesert: return kDesert;
	case DsiBreeze::kHills: return kHills;
	case DsiBreeze::kIcePlains: return kIce;
	case DsiBreeze::kMushroom: return kMushroom;
	default: return kNone;
	}
}

Tree treeOf(int biome, Rng &rng)
{
	switch (biome)
	{
	case DsiBreeze::kForest: return rng.below(5) == 0 ? kBirch : kOak;
	case DsiBreeze::kTaiga:
	case DsiBreeze::kIcePlains: return rng.below(3) == 0 ? kPine : kSpruce;
	case DsiBreeze::kJungle: return rng.below(2) == 0 ? kBush : kJungle;
	case DsiBreeze::kSwamp: return kSwampOak;
	default: return kOak;
	}
}
} // namespace

DSI_BREEZE_ARM void ChunkProviderGenerate::breezeV3Decorate(int_t chunkX, int_t chunkZ, byte_t *blocksIn,
	byte_t *metadata, const byte_t biomeIds[256])
{
	const Tables &t = tables();
	const Ids &id = t.id;
	std::uint8_t *const b = reinterpret_cast<std::uint8_t *>(blocksIn);
	Notes &n = notes(b);
	std::uint8_t *const top = columns(b);
	const DsiBreeze::Keys &keys = generationWorldChunkManager()->breezeKeys();

	// 1. Each column's land after the caves, and the height map: water (and ice)
	// stops light at 62, the land at its top.
	// For the skylight, the height map's range and (skyColumns()) the columns
	// whose highest light-dimming cell lets some light through: the sea's.
	std::uint8_t land[256], heightMap[256];
	std::uint8_t *const through = skyColumns(b);
	std::memset(through, 0, 32);
	const int_t *const opacity = Block::lightOpacity;
	int lowest = 255, highest = 0;
	for (int column = 0; column < 256; ++column)
	{
		int y = top[column];
		if (y < 62)
		{
			land[column] = static_cast<std::uint8_t>(y);
			heightMap[column] = 63;
			through[column >> 3] = static_cast<std::uint8_t>(through[column >> 3] | 1u << (column & 7));
			lowest = 63 < lowest ? 63 : lowest;
			highest = 63 > highest ? 63 : highest;
			continue;
		}
		// Most columns: the land's top still there (no cave opened it) and
		// stopping the light -- the two walks below would end where they start.
		const std::uint32_t topFlags = t.flags[b[y << 8 | column]];
		if ((topFlags & kOpaque) != 0)
		{
			land[column] = static_cast<std::uint8_t>(y);
			heightMap[column] = static_cast<std::uint8_t>(y + 1);
			if ((topFlags & kDims) != 0)
				through[column >> 3] = static_cast<std::uint8_t>(through[column >> 3] | 1u << (column & 7));
			lowest = y + 1 < lowest ? y + 1 : lowest;
			highest = y + 1 > highest ? y + 1 : highest;
			continue;
		}
		while (y > 0 && b[y << 8 | column] == 0)
			--y;
		land[column] = static_cast<std::uint8_t>(y);
		int lit = y + 1;
		while (lit > 1 && (t.flags[b[(lit - 1) << 8 | column]] & kOpaque) == 0)
			--lit;
		heightMap[column] = static_cast<std::uint8_t>(lit);
		if (lit > 1 && opacity[b[(lit - 1) << 8 | column]] < 15)
			through[column >> 3] = static_cast<std::uint8_t>(through[column >> 3] | 1u << (column & 7));
		lowest = lit < lowest ? lit : lowest;
		highest = lit > highest ? lit : highest;
	}
	Decor d{Cells{b, n, t.flags}, reinterpret_cast<std::uint8_t *>(metadata), heightMap, id, t.flags, through, highest};

	// The columns a structure's pieces will stand on (villages): no plant, no tree.
	std::uint16_t reserved[16] = {};
	if (mapFeaturesEnabled)
	{
		const int_t minX = chunkX * 16, minZ = chunkZ * 16;
		std::vector<StructureBoundingBox> boxes;
		const StructureBoundingBox chunkBounds(minX, 0, minZ, minX + 15, 127, minZ + 15);
		MapGenStructure *generators[3];
		const int_t count = structureGenerators(generators);
		for (int_t index = 0; index < count; ++index)
			generators[index]->appendIntersectingComponentBounds(chunkBounds, boxes, 1, 50);
		for (const StructureBoundingBox &box : boxes)
		{
			int x0 = box.minX - minX, x1 = box.maxX - minX, z0 = box.minZ - minZ, z1 = box.maxZ - minZ;
			x0 = x0 < 0 ? 0 : x0;
			z0 = z0 < 0 ? 0 : z0;
			x1 = x1 > 15 ? 15 : x1;
			z1 = z1 > 15 ? 15 : z1;
			if (x0 > x1 || z0 > z1)
				continue;
			const std::uint16_t bits = static_cast<std::uint16_t>(((2u << x1) - 1u) & ~((1u << x0) - 1u));
			for (int z = z0; z <= z1; ++z)
				reserved[z] = static_cast<std::uint16_t>(reserved[z] | bits);
		}
	}
	auto open = [&](int column) { return ((reserved[column >> 4] >> (column & 15)) & 1u) == 0; };

	// 2. Ores and the dirt and gravel pockets, into stone. Centres two cells in
	// from the chunk's sides so that a shape never wraps.
	{
		Rng rng(seedAt(oreKey(keys), static_cast<std::int32_t>(chunkX), static_cast<std::int32_t>(chunkZ)));
		struct Vein
		{
			std::uint8_t count, kind, minY, rangeY;
			std::uint8_t Ids::*block;
		};
		static const Vein kVeins[] = {
			{14, 1, 4, 72, &Ids::coal},     {18, 0, 2, 62, &Ids::iron},   {2, 0, 2, 30, &Ids::gold},
			{7, 0, 2, 14, &Ids::redstone},  {1, 0, 2, 14, &Ids::diamond}, {1, 0, 8, 17, &Ids::lapis},
			{6, 2, 2, 100, &Ids::dirt},     {3, 2, 2, 100, &Ids::gravel},
		};
		const std::uint8_t stone = id.stone;
		for (const Vein &vein : kVeins)
		{
			const std::uint8_t block = id.*(vein.block);
			const int cellsOf = kShapeCells[vein.kind];
			for (int k = 0; k < vein.count; ++k)
			{
				const int x = 2 + rng.below(12), z = 2 + rng.below(12);
				const int y = vein.minY + rng.below(vein.rangeY);
				const std::int16_t *shape = t.shapes[vein.kind][rng.below(kShapesPerKind)];
				const int centre = y << 8 | z << 4 | x;
				for (int c = 0; c < cellsOf; ++c)
				{
					const int index = centre + shape[c];
					if (b[index] == stone)
						b[index] = block; // stone to stone-like: the counts hold
				}
			}
		}
	}

	// 3. Plants: tries at random columns of the chunk, each by its own biome.
	Rng rng(seedAt(plantKey(keys), static_cast<std::int32_t>(chunkX), static_cast<std::int32_t>(chunkZ)));
	for (int tryIndex = 0; tryIndex < 12; ++tryIndex)
	{
		const std::uint32_t bits = rng.next();
		const int column = static_cast<int>(bits & 255u);
		if (!open(column))
			continue;
		const int ground = land[column];
		const BiomeDecor &decor = decorOf(biomeIds[(column >> 4) * 16 + (column & 15)] & 0xff);
		const int roll = static_cast<int>((bits >> 8) & 63u);
		const int above = (ground + 1) << 8 | column;
		if (ground < 62)
		{
			// Lily pads on the water.
			if (roll < decor.lilies && ground >= 58 && b[62 << 8 | column] == id.water && b[63 << 8 | column] == 0)
				d.setOnAir(63 << 8 | column, id.lily);
			continue;
		}
		if (!d.air(above))
			continue;
		const std::uint8_t soil = b[ground << 8 | column];
		// The one-cell plants: which (0 none) and its value, put in one place.
		std::uint8_t plant = 0;
		int value = 0;
		int threshold = decor.grass;
		if (roll < threshold)
		{
			if (soil == id.grass)
			{
				plant = id.tallGrass;
				value = (biomeIds[(column >> 4) * 16 + (column & 15)] == DsiBreeze::kJungle && (bits & 0x40000u)) ? 2 : 1;
			}
		}
		else if (roll < (threshold += decor.flowers))
		{
			if (soil == id.grass)
				plant = (bits & 0x30000u) == 0 ? id.red : id.yellow;
		}
		else if (roll < (threshold += decor.mushrooms))
		{
			if (soil == id.grass || soil == id.dirt || soil == static_cast<std::uint8_t>(Block::mycelium->blockID))
				plant = (bits & 0x10000u) ? id.brownMushroom : id.redMushroom;
		}
		else if (roll < (threshold += decor.deadBushes))
		{
			if (soil == id.sand) // the only block it stands on
				plant = id.deadBush;
		}
		if (plant != 0)
		{
			d.setOnAir(above, plant);
			if (value != 0)
				d.setMeta(above, value);
			continue;
		}
		if (roll >= threshold && roll < (threshold += decor.cacti))
		{
			// On sand, with air on all four sides at each of its 1..3 cells.
			const int x = column & 15, z = column >> 4;
			if (soil != id.sand || x == 0 || x == 15 || z == 0 || z == 15)
				continue;
			const int tall = 1 + static_cast<int>(mod3Of16(bits >> 16));
			for (int k = 0; k < tall; ++k)
			{
				const int index = above + (k << 8);
				if (!d.air(index) || !d.air(index - 1) || !d.air(index + 1) || !d.air(index - 16) || !d.air(index + 16))
					break;
				d.setOnAir(index, id.cactus);
			}
		}
	}
	// Reeds: on land at the sea's level, beside water.
	for (int tryIndex = 0; tryIndex < 10; ++tryIndex)
	{
		const std::uint32_t bits = rng.next();
		const int x = 1 + static_cast<int>(mod14(bits)), z = 1 + static_cast<int>(mod14(bits >> 8));
		const int column = z << 4 | x;
		if (land[column] != 62 || !open(column))
			continue;
		const std::uint8_t soil = b[62 << 8 | column];
		if (soil != id.grass && soil != id.sand && soil != id.dirt)
			continue;
		const std::uint8_t *const sea = b + (62 << 8);
		if (sea[column - 1] != id.water && sea[column + 1] != id.water && sea[column - 16] != id.water &&
			sea[column + 16] != id.water)
			continue;
		for (int k = 0, tall = 2 + static_cast<int>(mod3Of16(bits >> 16)); k < tall; ++k)
		{
			const int index = (63 + k) << 8 | column;
			if (!d.air(index))
				break;
			d.setOnAir(index, id.reed);
		}
	}
	// Pumpkins: one chunk in 32, a few on grass.
	if ((rng.next() & 31u) == 0)
		for (int k = 0; k < 6; ++k)
		{
			const std::uint32_t bits = rng.next();
			const int column = static_cast<int>(bits & 255u);
			const int ground = land[column];
			if (ground < 62 || !open(column) || b[ground << 8 | column] != id.grass || !d.air((ground + 1) << 8 | column))
				continue;
			d.set((ground + 1) << 8 | column, id.pumpkin, static_cast<int>((bits >> 8) & 3u));
		}

	// 4. Trees: tries at columns two cells in from the sides; each takes by the
	// biome there, on grass or dirt with room.
	for (int tryIndex = 0; tryIndex < 14; ++tryIndex)
	{
		const std::uint32_t bits = rng.next();
		const int x = 2 + static_cast<int>(mod12(bits)), z = 2 + static_cast<int>(mod12(bits >> 8));
		const int column = z << 4 | x;
		const int biome = biomeIds[z * 16 + x] & 0xff;
		const BiomeDecor &decor = decorOf(biome);
		if (tryIndex >= decor.treeTries || static_cast<int>((bits >> 16) & 15u) >= decor.treeTake)
			continue;
		const int ground = land[column];
		if (ground < 62)
			continue;
		const std::uint8_t soil = b[ground << 8 | column];
		if (soil != id.grass && soil != id.dirt)
			continue;
		// The crown's footprint free of structures.
		bool clear = true;
		for (int dz = -2; dz <= 2 && clear; dz += 2)
			for (int dx = -2; dx <= 2; dx += 2)
				if (!open((z + dz) << 4 | (x + dx)))
				{
					clear = false;
					break;
				}
		if (!clear)
			continue;
		growTree(d, rng, column, ground, treeOf(biome, rng));
	}

	// 5. The height map for the import. Its least height is the one before the
	// trees (which only raise columns): no more than the least after them, as
	// the skylight wants.
	std::memcpy(top, heightMap, 256);
	n.lowest = static_cast<std::uint8_t>(lowest);
	n.highest = static_cast<std::uint8_t>(d.highest);
	n.decorated = 1;
}

// ---- structure starts --------------------------------------------------------
//
// The sources within 8 chunks, as the classic sweep, but which of them start a
// structure is a hash of the source, not a Random seeded and drawn for each one
// of the 17x17 (three generators, ~1300 instructions a new source): a
// mineshaft at 1 source in 100, Java's rate (Java has fewer within 80 chunks
// of the origin; Breeze not, user request: the mines were hard to find), each
// with a tunnel up to the surface where one fits (ComponentMineshaftEntrance);
// a village at one chunk of each 32x32 region, where its biomes allow it; the
// three strongholds where their search put them. Each start is made once, on a
// Random seeded from its source, and made again if it was let go and its
// source comes back within reach (trimStructureStarts()).

namespace
{
// floor(v / 2^shift)
inline std::int32_t floorShift(std::int32_t v, int shift) { return v >> shift; }

inline long_t startSeed(std::uint32_t key, std::int32_t x, std::int32_t z)
{
	const std::uint32_t a = seedAt(key, x, z), b = mix(a ^ 0x2545F491u);
	return static_cast<long_t>(static_cast<std::uint64_t>(a) << 32 | b);
}

// The mineshafts' surface (ComponentMineshaftEntrance): breezeV3Terrain()'s
// column height -- the plan's lattice heights blended along x, then along z,
// the same integers -- from the plans of the last 4 chunks asked about (a
// tunnel's columns cross 4 or 5 chunks, in order; a row across it stays in
// one chunk: the room and its walls lie 1..15 blocks into theirs).
class BreezeMineSurface final : public MineSurface
{
public:
	explicit BreezeMineSurface(const DsiBreeze::Keys &k) : keys(k) {}

	void tops(int_t x, int_t z, int_t dx, int_t dz, int_t n, int_t *out) override
	{
		const Plan *p = nullptr;
		for (int_t k = 0; k < n; ++k, x += dx, z += dz)
		{
			const std::int32_t cx = x >> 4, cz = z >> 4;
			if (p == nullptr || p->cx != cx || p->cz != cz)
				p = &planOf(cx, cz);
			const int lx = x & 15, lz = z & 15, a = lx >> 2, fx = lx & 3, c = lz >> 2, fz = lz & 3;
			const std::int32_t row0 = p->height[a][c] * (4 - fx) + p->height[a + 1][c] * fx;
			const std::int32_t row1 = p->height[a][c + 1] * (4 - fx) + p->height[a + 1][c + 1] * fx;
			out[k] = static_cast<int_t>(static_cast<std::uint32_t>(row0 * (4 - fz) + row1 * fz) >> 20);
		}
	}

private:
	static constexpr unsigned kPlans = 4;
	struct Plan
	{
		std::int32_t cx = 0, cz = 0;
		bool valid = false;
		std::int32_t height[5][5];
	};
	const Plan &planOf(std::int32_t cx, std::int32_t cz)
	{
		Plan *p = plans;
		while (p != plans + kPlans && !(p->valid && p->cx == cx && p->cz == cz))
			++p;
		if (p == plans + kPlans)
		{
			p = plans + next;
			next = (next + 1) & (kPlans - 1);
			DsiBreeze::ChunkPlan plan;
			DsiBreeze::planChunk(keys, cx, cz, plan);
			std::memcpy(p->height, plan.height, sizeof p->height);
			p->cx = cx;
			p->cz = cz;
			p->valid = true;
		}
		return *p;
	}

	const DsiBreeze::Keys &keys;
	Plan plans[kPlans];
	unsigned next = 0;
};
} // namespace

DSI_BREEZE_ARM bool ChunkProviderGenerate::breezeV3Structures(int_t chunkX, int_t chunkZ, bool sliced)
{
	// (Called only with structures on: DSI_STRUCTURES_ON.)
	const long_t dx = chunkX, dz = chunkZ;
	// Strongholds: the positions (a biome search) from 12 chunks out, ahead of
	// need: none lies within 29 chunks of the origin, so within 20 this chunk's
	// sources cannot hold one.
	if (strongholdGenerator != nullptr && !strongholdGenerator->structureCoordsReady())
	{
		if (sliced && dx * dx + dz * dz >= 12LL * 12LL)
		{
			strongholdGenerator->stepStructureCoords(worldObj, 2000);
			return false;
		}
		if (!sliced && dx * dx + dz * dz >= 20LL * 20LL)
			strongholdGenerator->stepStructureCoords(worldObj, 0);
	}

	const DsiBreeze::Keys &keys = generationWorldChunkManager()->breezeKeys();
	const std::uint32_t seedKey = startKey(keys);
	const std::int32_t minX = static_cast<std::int32_t>(chunkX) - 8, maxX = static_cast<std::int32_t>(chunkX) + 8;
	const std::int32_t minZ = static_cast<std::int32_t>(chunkZ) - 8, maxZ = static_cast<std::int32_t>(chunkZ) + 8;
	auto inside = [&](std::int32_t x, std::int32_t z) { return x >= minX && x <= maxX && z >= minZ && z <= maxZ; };

	if (mineshaftGenerator != nullptr)
	{
		const std::uint32_t key = mineKey(keys);
		BreezeMineSurface surface(keys);
		mineshaftGenerator->surface = &surface;
		for (std::int32_t rz = floorShift(minZ, 4); rz <= floorShift(maxZ, 4); ++rz)
			for (std::int32_t rx = floorShift(minX, 4); rx <= floorShift(maxX, 4); ++rx)
			{
				BreezeMineRegion &region = breezeMineRegions[(rx & 1) | (rz & 1) << 1];
				if (!region.valid || region.x != rx || region.z != rz || region.key != key)
				{
					region.x = rx;
					region.z = rz;
					region.key = key;
					region.valid = 1;
					region.count = 0;
					// seedAt() of each source, its x and z terms added up as it goes.
					std::uint32_t zTerm = static_cast<std::uint32_t>(rz * 16) * 0x85EBCA77u;
					for (int z = 0; z < 16; ++z, zTerm += 0x85EBCA77u)
					{
						const std::uint32_t row = key ^ zTerm;
						std::uint32_t xTerm = static_cast<std::uint32_t>(rx * 16) * 0x9E3779B1u;
						for (int x = 0; x < 16; ++x, xTerm += 0x9E3779B1u)
						{
							const std::uint32_t h = mix(row ^ xTerm);
							if ((h >> 16) >= 656u) // 1 in 100
								continue;
							if (region.count < sizeof(region.at))
								region.at[region.count++] = static_cast<std::uint8_t>(z << 4 | x);
						}
					}
				}
				for (int i = 0; i < region.count; ++i)
				{
					const std::int32_t sx = rx * 16 + (region.at[i] & 15), sz = rz * 16 + (region.at[i] >> 4);
					if (inside(sx, sz))
						mineshaftGenerator->ensureStartAt(worldObj, sx, sz, startSeed(seedKey, sx, sz));
				}
			}
		mineshaftGenerator->surface = nullptr;
	}

	if (villageGenerator != nullptr)
	{
		const std::uint32_t key = villageKey(keys);
		for (std::int32_t rz = floorShift(minZ, 5); rz <= floorShift(maxZ, 5); ++rz)
			for (std::int32_t rx = floorShift(minX, 5); rx <= floorShift(maxX, 5); ++rx)
			{
				BreezeVillageRegion &region = breezeVillageRegions[(rx & 1) | (rz & 1) << 1];
				if (!region.valid || region.x != rx || region.z != rz || region.key != key)
				{
					const std::uint32_t h = seedAt(key, rx, rz);
					region.x = rx;
					region.z = rz;
					region.key = key;
					region.valid = 1;
					region.viable = 0;
					// Java's spacing: 24 of the region's 32 chunks a side.
					region.chunkX = rx * 32 + static_cast<std::int32_t>(((h & 0xFFFFu) * 24u) >> 16);
					region.chunkZ = rz * 32 + static_cast<std::int32_t>(((h >> 16) * 24u) >> 16);
				}
				if (!inside(region.chunkX, region.chunkZ))
					continue;
				if (region.viable == 0)
					region.viable = generationWorldChunkManager()->areBiomesViable(region.chunkX * 16 + 8,
						region.chunkZ * 16 + 8, 0, MapGenVillage::villageSpawnBiomes) ? 1 : 2;
				if (region.viable == 1)
					villageGenerator->ensureStartAt(worldObj, region.chunkX, region.chunkZ,
						startSeed(seedKey ^ 0x1u, region.chunkX, region.chunkZ));
			}
	}

	if (strongholdGenerator != nullptr && strongholdGenerator->structureCoordsReady())
		for (ChunkCoordIntPair *at : strongholdGenerator->strongholdChunks())
			if (at != nullptr && inside(at->chunkXPos, at->chunkZPos))
				strongholdGenerator->ensureStartAt(worldObj, at->chunkXPos, at->chunkZPos,
					startSeed(seedKey ^ 0x2u, at->chunkXPos, at->chunkZPos));
	return true;
}

Chunk *ChunkProviderGenerate::breezeV3Chunk(int_t chunkX, int_t chunkZ, const byte_t biomeIds[256],
	const byte_t *blocks, const byte_t *metadata)
{
	Chunk *chunk = new Chunk(worldObj, chunkX, chunkZ);
	std::vector<byte_t> &biomeArray = chunk->getBiomeArray();
	std::memcpy(biomeArray.data(), biomeIds, std::min<std::size_t>(biomeArray.size(), 256));
	chunk->importBreezeSections(blocks, metadata);
	chunk->breezeSkylight(blocks);
	return chunk;
}

// ---- the chunk ---------------------------------------------------------------

DSI_BREEZE_ARM void Chunk::importBreezeSections(const byte_t *blocksIn, const byte_t *metadata)
{
	const std::uint8_t *const blocks = reinterpret_cast<const std::uint8_t *>(blocksIn);
	const Notes &n = notes(const_cast<std::uint8_t *>(blocks));
	for (int_t s = 0; s < kSections; ++s)
	{
		if (n.blocks[s] == 0)
			continue;
		// Section 7's two top layers are the buffer's notes: never blocks.
		const byte_t *const from = blocksIn + s * 4096;
		const std::size_t length = s == kSections - 1 ? 14 * 256 : 4096;
		const bool hasMeta = ((n.metaSections >> s) & 1u) != 0;
		ExtendedBlockStorage *storage = storageArrays[s];
		if (storage == nullptr)
		{
			// A new section made from the buffer's bytes (not zeroed first and
			// then copied over).
			std::vector<byte_t> ids(from, from + length);
			ids.resize(4096, 0);
			NibbleArray meta = hasMeta
				? NibbleArray(std::vector<byte_t>(metadata + s * 2048, metadata + s * 2048 + 2048),
					ExtendedBlockStorage::NIBBLE_DEPTH_BITS)
				: NibbleArray::uniform(ExtendedBlockStorage::BLOCK_COUNT, ExtendedBlockStorage::NIBBLE_DEPTH_BITS, 0);
			storage = new ExtendedBlockStorage(s << 4, std::move(ids), nullptr, std::move(meta),
				NibbleArray::uniform(ExtendedBlockStorage::BLOCK_COUNT, ExtendedBlockStorage::NIBBLE_DEPTH_BITS, 0),
				NibbleArray::uniform(ExtendedBlockStorage::BLOCK_COUNT, ExtendedBlockStorage::NIBBLE_DEPTH_BITS, 0));
			storageArrays[s] = storage;
			++g_chunkSectionLayoutSerial;
		}
		else
		{
			std::memcpy(storage->func_48692_g().data(), from, length);
			if (hasMeta)
				std::memcpy(storage->func_48697_j().data.data(), metadata + s * 2048, 2048);
		}
		storage->setBulkBlockCounts(n.blocks[s], n.ticks[s]);
	}
	const std::uint8_t *const heights = columns(const_cast<std::uint8_t *>(blocks));
	for (int_t column = 0; column < 256; ++column)
		heightMap[column] = heights[column];
	initialHeightMapReady = true;
}

DSI_BREEZE_ARM void Chunk::breezeSkylight(const byte_t *buffer)
{
	const int_t topSection = getTopFilledSegment() >> 4;
	const int_t scanTop = std::min(getTopFilledSegment() + 15, WORLD_HEIGHT - 1);
	const bool hasSky = worldObj != nullptr && worldObj->worldProvider != nullptr && !worldObj->worldProvider->hasNoSky;
	// The fast path's terms: generateSkylightMap()'s own pass otherwise (the
	// same result by its longer way).
	bool fast = hasSky && scanTop > 0 && initialHeightMapReady;
	const byte_t *ids[kSections] = {};
	// Every section up to the top one: a Breeze chunk is solid from bedrock to
	// each column's land, and its plants and trees stand on it.
	for (int_t s = 0; fast && s <= topSection; ++s)
	{
		ExtendedBlockStorage *section = storageArrays[s];
		if (section == nullptr)
		{
			fast = false;
			break;
		}
		const NibbleArray &light = section->skylightNibbles();
		ids[s] = section->plainBlockIds();
		fast = ids[s] != nullptr && light.isUniform() && light.uniformValue() == 0;
	}
	// Under a cell that dims the light at scanTop the column starts below 15
	// (and the light there is taken off twice): that pass's rare case.
	int_t lowest = 255, highest = 0;
	// The columns to follow under their height (all of them, without notes).
	std::uint8_t allColumns[32];
	const std::uint8_t *through = allColumns;
	if (fast)
	{
		const byte_t *const topLayer = ids[topSection] + ((scanTop & 15) << 8);
		const Word *const words = reinterpret_cast<const Word *>(topLayer);
		Word any = 0;
		for (int_t w = 0; w < 64; ++w)
			any |= words[w];
		if (any != 0) // some block up there: only those that let all light through
			for (int_t column = 0; column < 256; ++column)
				fast &= Block::lightOpacity[static_cast<std::uint8_t>(topLayer[column])] == 0;
		std::uint8_t *const notesOf = const_cast<std::uint8_t *>(reinterpret_cast<const std::uint8_t *>(buffer));
		if (buffer != nullptr && notes(notesOf).decorated)
		{
			lowest = notes(notesOf).lowest;
			highest = notes(notesOf).highest;
			through = skyColumns(notesOf);
		}
		else
		{
			for (int_t column = 0; column < 256; ++column)
			{
				const int_t h = heightMap[column];
				lowest = h < lowest ? h : lowest;
				highest = h > highest ? h : highest;
			}
			std::memset(allColumns, 0xFF, sizeof(allColumns));
		}
	}
	if (!fast)
	{
		generateSkylightMap(nullptr, true, false);
		return;
	}

	// Each column: 15 from scanTop down to its height, then less each cell's
	// opacity until nothing is left; y = 0 never. Sections wholly at or above
	// every column's height are 15 throughout: kept as such, without bytes
	// (what compactSectionNibbles() makes of them when the chunk is published).
	std::uint8_t *sky[kSections] = {};
	bool dirty[kSections] = {};
	// A section under the lowest column gets bytes only if the light reaches
	// into it (under water or leaves): otherwise it stays 0 without them.
	auto bytesOf = [&](int_t s) -> std::uint8_t * {
		if (sky[s] == nullptr)
			sky[s] = reinterpret_cast<std::uint8_t *>(storageArrays[s]->getSkylightArray().data.data());
		return sky[s];
	};
	for (int_t s = lowest >> 4; s <= topSection; ++s)
	{
		ExtendedBlockStorage *section = storageArrays[s];
		if (section == nullptr)
			continue;
		if (s << 4 >= highest)
		{
			section->setSkylightArray(NibbleArray::uniform(ExtendedBlockStorage::BLOCK_COUNT,
				ExtendedBlockStorage::NIBBLE_DEPTH_BITS, 15));
			dirty[s] = true;
			continue;
		}
		sky[s] = reinterpret_cast<std::uint8_t *>(section->getSkylightArray().data.data());
		const int_t from = std::max<int_t>(highest, s << 4), to = std::min<int_t>(scanTop, (s << 4) + 15);
		if (from <= to)
		{
			std::memset(sky[s] + ((from & 15) << 7), 0xFF, static_cast<std::size_t>((to - from + 1) << 7));
			dirty[s] = true;
		}
	}
	// Between the lowest and the highest column, a pair of columns (one byte)
	// at a time: 15 in each from its height up. Then each column's light under
	// its height, less each cell's opacity, down to where it is gone.
	for (int_t s = lowest >> 4; s <= (highest - 1) >> 4; ++s)
	{
		std::uint8_t *const bytes = sky[s];
		if (bytes == nullptr)
			continue;
		const int_t base = s << 4, end = std::min<int_t>(highest, base + 16);
		const std::int16_t *heights = heightMap;
		bool wrote = false;
		for (int_t pair = 0; pair < 128; ++pair, heights += 2)
		{
			int_t one = heights[0], both = heights[1];
			std::uint8_t lit = 0x0F;
			if (both < one)
			{
				const int_t t = one;
				one = both;
				both = t;
				lit = 0xF0;
			}
			one = one < base ? base : one;
			both = both < base ? base : both > end ? end : both;
			if (one >= end)
				continue;
			wrote = true;
			std::uint8_t *cell = bytes + ((one - base) << 7) + pair;
			for (int_t n = both - one; n > 0; --n, cell += 128)
				*cell = lit;
			for (int_t n = end - both; n > 0; --n, cell += 128)
				*cell = 0xFF;
		}
		dirty[s] = dirty[s] || wrote;
	}
	const int_t *const opacity = Block::lightOpacity;
	// Eight columns of open sea (a word of light bytes): water from 58 to 62,
	// or ice at 62, under nothing else. Each gets 12, 9, 6, 3 from 62 down
	// and nothing at 58, what the walk below works out a column at a time.
	const Ids &blockIds = tables().id;
	const Word water4 = static_cast<Word>(blockIds.water) * 0x01010101u;
	const bool seaWords = topSection >= 3 && ids[3] != nullptr && opacity[blockIds.water] == 3 &&
		opacity[blockIds.ice] == 3 && (reinterpret_cast<std::uintptr_t>(heightMap) & 3) == 0;
	auto surfaceOf = [&](Word cells) {
		if (cells == water4)
			return true;
		for (int_t k = 0; k < 32; k += 8)
		{
			const std::uint8_t cell = static_cast<std::uint8_t>(cells >> k);
			if (cell != blockIds.water && cell != blockIds.ice)
				return false;
		}
		return true;
	};
	for (int_t w = 0; w < 32; ++w)
	{
		std::uint32_t bits = through[w];
		if (bits == 0xFF && seaWords)
		{
			const Word *const heights = reinterpret_cast<const Word *>(heightMap + (w << 3));
			const Word *const cells = reinterpret_cast<const Word *>(ids[3] + (10 << 8)) + 2 * w; // y = 58
			if (((heights[0] ^ 0x003F003Fu) | (heights[1] ^ 0x003F003Fu) | (heights[2] ^ 0x003F003Fu) |
				(heights[3] ^ 0x003F003Fu)) == 0 &&
				((cells[0] ^ water4) | (cells[1] ^ water4) | (cells[64] ^ water4) | (cells[65] ^ water4) |
				(cells[128] ^ water4) | (cells[129] ^ water4) | (cells[192] ^ water4) | (cells[193] ^ water4)) == 0 &&
				surfaceOf(cells[256]) && surfaceOf(cells[257]))
			{
				Word *const out = reinterpret_cast<Word *>(bytesOf(3) + (11 << 7)) + w; // y = 59
				out[0] = 0x33333333u;
				out[32] = 0x66666666u;
				out[64] = 0x99999999u;
				out[96] = 0xCCCCCCCCu;
				dirty[3] = true;
				continue;
			}
		}
		for (; bits != 0; bits &= bits - 1)
		{
			const int_t column = w << 3 | __builtin_ctz(bits);
			const int_t top = heightMap[column] - 1;
			if (top <= 0)
				continue;
			int_t y = top & 15, s = top >> 4;
			const std::uint8_t *id = reinterpret_cast<const std::uint8_t *>(ids[s]) + (y << 8) + column;
			int_t light = 15 - opacity[*id];
			if (light <= 0)
				continue;
			const int_t shift = (column & 1) << 2;
			const std::uint8_t keep = static_cast<std::uint8_t>(~(0xF << shift));
			std::uint8_t *cell = bytesOf(s) + (y << 7) + (column >> 1);
			dirty[s] = true;
			// y = 0 is never lit: in section 0 the walk stops at 1.
			int_t bottom = s == 0 ? 1 : 0;
			for (;;)
			{
				*cell = static_cast<std::uint8_t>((*cell & keep) | light << shift);
				if (--y < bottom)
				{
					if (s == 0)
						break;
					--s;
					y = 15;
					bottom = s == 0 ? 1 : 0;
					id = reinterpret_cast<const std::uint8_t *>(ids[s]) + (15 << 8) + column;
					light -= opacity[*id];
					if (light <= 0)
						break;
					cell = bytesOf(s) + (15 << 7) + (column >> 1);
					dirty[s] = true;
					continue;
				}
				id -= 256;
				cell -= 128;
				light -= opacity[*id];
				if (light <= 0)
					break;
			}
		}
	}
	if ((reinterpret_cast<std::uintptr_t>(precipitationHeightMap) & 3) == 0)
	{
		// -999 in both halves of each word.
		Word *const words = reinterpret_cast<Word *>(precipitationHeightMap);
		for (int_t w = 0; w < 128; w += 4)
			words[w] = words[w + 1] = words[w + 2] = words[w + 3] = 0xFC19FC19u;
	}
	else
		std::fill_n(precipitationHeightMap, 256, -999);

	if (worldObj != nullptr)
	{
		const int_t worldX0 = JavaArithmetic::intShl(xPosition, 4);
		const int_t worldZ0 = JavaArithmetic::intShl(zPosition, 4);
		for (int_t s = 0; s < SECTION_COUNT; ++s)
			if (s < kSections && dirty[s])
				worldObj->markBlocksDirty(worldX0, s << 4, worldZ0, worldX0 + 15, (s << 4) + 15, worldZ0 + 15);
	}
	initialHeightMapReady = false;
	isModified = true;
#if PLATFORM_SEED_GAP_LIGHTING_ON_RELIGHT || PLATFORM_RUNTIME_JAVA_TERRAIN
	if (PLATFORM_SEED_GAP_LIGHTING_ON_RELIGHT || WorldGenProfile::javaTerrain())
	{
		std::fill(updateSkylightColumnBits, updateSkylightColumnBits + 8, 0xFFFFFFFFu);
		isGapLightingUpdated = true;
	}
#endif
}

#endif
