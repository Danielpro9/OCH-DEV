#include "ComponentBreezeTemple.h"

#include <algorithm>
#include <cstdint>
#include <vector>

#include "BiomeGenBase.h"
#include "Block.h"
#include "Chunk.h"
#include "Item.h"
#include "ItemStack.h"
#include "StructureBoundingBox.h"
#include "StructurePieceTreasure.h"
#include "TileEntityDispenser.h"
#include "World.h"
#include "java/Random.h"

namespace
{
// One candidate chunk a kRegion x kRegion-chunk region (256 blocks), in its
// first kSpread x kSpread chunks, so two never stand closer than 4 chunks.
constexpr int_t kRegion = 16;
constexpr int_t kSpread = 12;
// Breeze fills water to y = 62 (ChunkProviderGenerateBreeze.cpp).
constexpr int_t kWaterTop = 62;

constexpr int_t kBiomeDesert = 2;
constexpr int_t kBiomeSwamp = 6;
constexpr int_t kBiomeIcePlains = 12;
constexpr int_t kBiomeJungle = 21;

// Wool and block variants (1.2.5 metadata).
constexpr int_t kWoolWhite = 0, kWoolOrange = 1, kWoolBlue = 11;
constexpr int_t kSandstoneChiseled = 1, kSandstoneSmooth = 2;
constexpr int_t kStoneBrickMossy = 1, kStoneBrickChiseled = 3;
constexpr int_t kPlanksSpruce = 1;
constexpr int_t kTorchStanding = 5;

int_t floorDiv(int_t a, int_t b)
{
	return a >= 0 ? a / b : -((-a + b - 1) / b);
}

const std::vector<StructurePieceTreasure> &templeLoot()
{
	static const std::vector<StructurePieceTreasure> loot = {
		StructurePieceTreasure(Item::diamond->shiftedIndex, 0, 1, 3, 3),
		StructurePieceTreasure(Item::ingotIron->shiftedIndex, 0, 1, 5, 10),
		StructurePieceTreasure(Item::ingotGold->shiftedIndex, 0, 2, 7, 15),
		StructurePieceTreasure(Item::bone->shiftedIndex, 0, 4, 6, 20),
		StructurePieceTreasure(Item::rottenFlesh->shiftedIndex, 0, 3, 7, 16),
		StructurePieceTreasure(Item::saddle->shiftedIndex, 0, 1, 1, 3),
		StructurePieceTreasure(Item::goldNugget->shiftedIndex, 0, 2, 8, 10),
	};
	return loot;
}
} // namespace

ComponentBreezeTemple::ComponentBreezeTemple(Kind kindValue, int_t mode, int_t minX, int_t minY, int_t minZ,
                                             int_t sizeX, int_t sizeY, int_t sizeZ)
	: StructureComponent(0), kind(kindValue)
{
	coordBaseMode = mode;
	const bool swap = (mode & 1) != 0;
	const int_t worldX = swap ? sizeZ : sizeX;
	const int_t worldZ = swap ? sizeX : sizeZ;
	boundingBox.reset(new StructureBoundingBox(minX, minY, minZ, minX + worldX - 1, minY + sizeY - 1,
	                                           minZ + worldZ - 1));
}

bool ComponentBreezeTemple::generateIfHere(World *world, int_t chunkX, int_t chunkZ, const BiomeGenBase *biome)
{
	if (world == nullptr || biome == nullptr)
		return false;
	Kind kind;
	int_t sizeX, sizeY, sizeZ;
	switch (biome->biomeID)
	{
	case kBiomeDesert: kind = kDesertTemple; sizeX = 15; sizeY = 14; sizeZ = 15; break;
	case kBiomeJungle: kind = kJungleTemple; sizeX = 11; sizeY = 11; sizeZ = 13; break;
	case kBiomeSwamp: kind = kSwampHut; sizeX = 7; sizeY = 6; sizeZ = 9; break;
	case kBiomeIcePlains: kind = kIgloo; sizeX = 9; sizeY = 5; sizeZ = 9; break;
	default: return false;
	}

	// The region's chunk, from the world seed alone (World::setRandomSeed's
	// mix, on a Random of its own so the world's stays where it was).
	const int_t regionX = floorDiv(chunkX, kRegion);
	const int_t regionZ = floorDiv(chunkZ, kRegion);
	const std::uint64_t regionSeed = static_cast<std::uint64_t>(world->getSeed()) +
		static_cast<std::uint64_t>(static_cast<std::int64_t>(regionX)) * 341873128712ull +
		static_cast<std::uint64_t>(static_cast<std::int64_t>(regionZ)) * 132897987541ull + 14357617ull;
	Random region(static_cast<long_t>(regionSeed));
	if (regionX * kRegion + region.nextInt(kSpread) != chunkX || regionZ * kRegion + region.nextInt(kSpread) != chunkZ)
		return false;
	const int_t mode = region.nextInt(4);

	// Centred in the 16 x 16 blocks this chunk decorates.
	const int_t areaX = chunkX * 16 + 8;
	const int_t areaZ = chunkZ * 16 + 8;
	const int_t worldSizeX = (mode & 1) != 0 ? sizeZ : sizeX;
	const int_t worldSizeZ = (mode & 1) != 0 ? sizeX : sizeZ;
	const int_t minX = areaX + (16 - worldSizeX) / 2;
	const int_t minZ = areaZ + (16 - worldSizeZ) / 2;

	// Ground: the first air above solid ground (water does not count), at the
	// corners, edge middles and centre of the footprint.
	int_t sum = 0, lowest = 1 << 20, highest = -1;
	for (int_t i = 0; i < 3; ++i)
	{
		for (int_t j = 0; j < 3; ++j)
		{
			const int_t x = minX + (worldSizeX - 1) * i / 2;
			const int_t z = minZ + (worldSizeZ - 1) * j / 2;
			const int_t y = world->getTopSolidOrLiquidBlock(x, z);
			if (y < 0)
				return false;
			sum += y;
			lowest = std::min(lowest, y);
			highest = std::max(highest, y);
		}
	}
	const int_t ground = sum / 9;
	if (highest - lowest > 12)
		return false; // a cliff: it would hang over half its width
	int_t baseY;
	if (kind == kSwampHut)
	{
		// On stilts, its floor two blocks over the water or one over the mud.
		baseY = std::max(ground, kWaterTop + 1) + 1;
	}
	else
	{
		if (ground <= kWaterTop + 1)
			return false; // under water
		baseY = ground - 1; // its floor takes the ground's top block
	}
	if (baseY - 16 < 4 || baseY + sizeY >= 128)
		return false;

	Random random(static_cast<long_t>(regionSeed * 31u + 7u));
	ComponentBreezeTemple temple(kind, mode, minX, baseY, minZ, sizeX, sizeY, sizeZ);
	const StructureBoundingBox area(areaX, 1, areaZ, areaX + 15, 127, areaZ + 15);
	return temple.addComponentParts(world, random, area);
}

bool ComponentBreezeTemple::addComponentParts(World *world, Random &random, const StructureBoundingBox &chunkBounds)
{
	switch (kind)
	{
	case kDesertTemple: buildDesertTemple(world, random, chunkBounds); break;
	case kJungleTemple: buildJungleTemple(world, random, chunkBounds); break;
	case kSwampHut: buildSwampHut(world, random, chunkBounds); break;
	case kIgloo: buildIgloo(world, random, chunkBounds); break;
	}
	return true;
}

// ------------------------------------------------------------------ helpers

int_t ComponentBreezeTemple::facing(LocalDir dir) const
{
	// Furnace / dispenser metadata: 2 north (-z), 3 south (+z), 4 west (-x), 5 east (+x).
	static const int_t kTable[4][4] = {
		{3, 2, 5, 4}, // mode 0: local +z south, +x east
		{4, 5, 3, 2}, // mode 1: local +z west, +x south
		{2, 3, 5, 4}, // mode 2: local +z north, +x east
		{5, 4, 3, 2}, // mode 3: local +z east, +x south
	};
	return kTable[coordBaseMode & 3][dir];
}

int_t ComponentBreezeTemple::bedDirection(LocalDir dir) const
{
	// Bed metadata: 0 south, 1 west, 2 north, 3 east.
	switch (facing(dir))
	{
	case 2: return 2;
	case 3: return 0;
	case 4: return 1;
	default: return 3;
	}
}

void ComponentBreezeTemple::set(World *world, const StructureBoundingBox &cb, int_t x, int_t y, int_t z, int_t id,
                                int_t meta) const
{
	placeBlockAtCurrentPosition(world, id, meta, x, y, z, cb);
}

void ComponentBreezeTemple::fill(World *world, const StructureBoundingBox &cb, int_t x1, int_t y1, int_t z1, int_t x2,
                                 int_t y2, int_t z2, int_t id, int_t meta) const
{
	for (int_t y = y1; y <= y2; ++y)
		for (int_t x = x1; x <= x2; ++x)
			for (int_t z = z1; z <= z2; ++z)
				placeBlockAtCurrentPosition(world, id, meta, x, y, z, cb);
}

// Column by column, the old ids read from the chunk itself: a read through
// World::getBlockId() was ~145 instructions, three times a write's share of
// a 15 x 13 x 15 desert temple.
void ComponentBreezeTemple::clear(World *world, const StructureBoundingBox &cb, int_t x1, int_t y1, int_t z1, int_t x2,
                                  int_t y2, int_t z2) const
{
	const int_t yLow = std::max(getYWithOffset(y1), std::max(cb.minY, 0));
	const int_t yHigh = std::min(getYWithOffset(y2), std::min(cb.maxY, 127));
	if (yLow > yHigh)
		return;
	const int_t base = boundingBox->minY;
	for (int_t x = x1; x <= x2; ++x)
		for (int_t z = z1; z <= z2; ++z)
		{
			const int_t worldX = getXWithOffset(x, z);
			const int_t worldZ = getZWithOffset(x, z);
			if (worldX < cb.minX || worldX > cb.maxX || worldZ < cb.minZ || worldZ > cb.maxZ)
				continue;
			Chunk *chunk = world->getChunkFromBlockCoords(worldX, worldZ);
			for (int_t y = yLow; y <= yHigh; ++y)
				if (chunk->getBlockID(worldX & 15, y, worldZ & 15) != 0)
					placeBlockAtCurrentPosition(world, 0, 0, x, y - base, z, cb);
		}
}

// A block whose onBlockAdded() picks its own facing from its neighbours (a
// dispenser, a furnace): the facing is written again after it.
void ComponentBreezeTemple::setFacing(World *world, const StructureBoundingBox &cb, int_t x, int_t y, int_t z, int_t id,
                                      int_t meta) const
{
	const int_t worldX = getXWithOffset(x, z);
	const int_t worldY = getYWithOffset(y);
	const int_t worldZ = getZWithOffset(x, z);
	if (!cb.isVecInside(worldX, worldY, worldZ))
		return;
	world->setBlockAndMetadata(worldX, worldY, worldZ, id, meta);
	world->setBlockMetadata(worldX, worldY, worldZ, meta);
}

// ------------------------------------------------------------ desert temple
//
// A stepped sandstone pyramid on a 15 x 15 base: a hall under a hollow roof,
// doors on three sides, the orange and blue wool floor mark, and under it a
// shaft to the treasure room -- four chests in the walls and a pressure plate
// over five TNT, the plate under the shaft.
void ComponentBreezeTemple::buildDesertTemple(World *world, Random &random, const StructureBoundingBox &cb)
{
	const int_t sand = Block::sandStone->blockID;
	const int_t air = 0;
	clear(world, cb, 0, 1, 0, 14, 13, 14);
	for (int_t x = 0; x <= 14; ++x)
		for (int_t z = 0; z <= 14; ++z)
			clearCurrentPositionBlocksUpwards(world, x, 14, z, cb);

	// Foundation (whatever hollow lies under it) and hall floor.
	for (int_t x = 0; x <= 14; ++x)
		for (int_t z = 0; z <= 14; ++z)
			fillCurrentPositionBlocksDownwards(world, sand, 0, x, -1, z, cb);
	fill(world, cb, 0, 0, 0, 14, 0, 14, sand, kSandstoneSmooth);

	// Walls (y 1..5) and the stepped hollow roof (y 5..12): a ring a layer,
	// one block further in each time, closed by the last two.
	for (int_t k = 0; k <= 7; ++k)
	{
		const int_t y = 5 + k;
		if (k >= 6)
		{
			fill(world, cb, k, y, k, 14 - k, y, 14 - k, sand);
			continue;
		}
		fill(world, cb, k, y, k, 14 - k, y, k, sand);
		fill(world, cb, k, y, 14 - k, 14 - k, y, 14 - k, sand);
		fill(world, cb, k, y, k + 1, k, y, 13 - k, sand);
		fill(world, cb, 14 - k, y, k + 1, 14 - k, y, 13 - k, sand);
	}
	fill(world, cb, 0, 1, 0, 14, 4, 0, sand);
	fill(world, cb, 0, 1, 14, 14, 4, 14, sand);
	fill(world, cb, 0, 1, 0, 0, 4, 14, sand);
	fill(world, cb, 14, 1, 0, 14, 4, 14, sand);
	set(world, cb, 7, 12, 7, sand, kSandstoneChiseled);

	// Corner pillars and a band of orange wool with blue over the doors.
	for (int_t x : {0, 14})
		for (int_t z : {0, 14})
			fill(world, cb, x, 1, z, x, 6, z, sand, kSandstoneChiseled);
	for (int_t i = 2; i <= 12; i += 2)
	{
		set(world, cb, i, 3, 0, Block::cloth->blockID, kWoolOrange);
		set(world, cb, i, 3, 14, Block::cloth->blockID, kWoolOrange);
		set(world, cb, 0, 3, i, Block::cloth->blockID, kWoolOrange);
		set(world, cb, 14, 3, i, Block::cloth->blockID, kWoolOrange);
	}

	// Doors: the front (z 0) three wide, the sides one wide.
	fill(world, cb, 6, 1, 0, 8, 3, 0, air);
	set(world, cb, 7, 4, 0, Block::cloth->blockID, kWoolBlue);
	fill(world, cb, 0, 1, 7, 0, 2, 7, air);
	fill(world, cb, 14, 1, 7, 14, 2, 7, air);

	// Hall: four pillars and the floor mark.
	for (int_t x : {4, 10})
		for (int_t z : {4, 10})
			fill(world, cb, x, 1, z, x, 4, z, sand, kSandstoneChiseled);
	set(world, cb, 7, 0, 7, Block::cloth->blockID, kWoolBlue);
	static const int_t kMark[8][2] = {{7, 5}, {7, 9}, {5, 7}, {9, 7}, {6, 6}, {8, 8}, {6, 8}, {8, 6}};
	for (const auto &m : kMark)
		set(world, cb, m[0], 0, m[1], Block::cloth->blockID, kWoolOrange);

	// The shaft under the blue wool, lined so the sand around it stays put.
	for (int_t x = 6; x <= 8; ++x)
		for (int_t z = 6; z <= 8; ++z)
			if (x != 7 || z != 7)
				fill(world, cb, x, -8, z, x, -1, z, sand);
	fill(world, cb, 7, -9, 7, 7, -1, 7, air);

	// Treasure room: 5 x 5 x 3 inside (y -12 .. -10) in a sandstone shell.
	fill(world, cb, 4, -13, 4, 10, -13, 10, sand);
	fill(world, cb, 4, -9, 4, 10, -9, 10, sand);
	fill(world, cb, 4, -12, 4, 10, -10, 4, sand);
	fill(world, cb, 4, -12, 10, 10, -10, 10, sand);
	fill(world, cb, 4, -12, 5, 4, -10, 9, sand);
	fill(world, cb, 10, -12, 5, 10, -10, 9, sand);
	clear(world, cb, 5, -12, 5, 9, -10, 9);
	set(world, cb, 7, -9, 7, air);
	for (int_t i = 5; i <= 9; ++i)
	{
		set(world, cb, i, -10, 4, Block::cloth->blockID, kWoolOrange);
		set(world, cb, i, -10, 10, Block::cloth->blockID, kWoolOrange);
		set(world, cb, 4, -10, i, Block::cloth->blockID, kWoolOrange);
		set(world, cb, 10, -10, i, Block::cloth->blockID, kWoolOrange);
	}
	set(world, cb, 7, -13, 7, sand, kSandstoneChiseled);
	set(world, cb, 7, -12, 7, Block::pressurePlateStone->blockID, 0);
	set(world, cb, 7, -14, 7, Block::tnt->blockID, 0);
	set(world, cb, 6, -14, 7, Block::tnt->blockID, 0);
	set(world, cb, 8, -14, 7, Block::tnt->blockID, 0);
	set(world, cb, 7, -14, 6, Block::tnt->blockID, 0);
	set(world, cb, 7, -14, 8, Block::tnt->blockID, 0);
	static const int_t kChests[4][2] = {{7, 4}, {7, 10}, {4, 7}, {10, 7}};
	for (const auto &c : kChests)
		createTreasureChestAtCurrentPosition(world, cb, random, c[0], -12, c[1], templeLoot(), 2 + random.nextInt(5));
}

// ------------------------------------------------------------ jungle temple
//
// Two mossy storeys on an 11 x 13 base: a hall with a chest in the back
// corner and another behind a pressure plate a dispenser of arrows watches,
// steps up through the ceiling to the roof terrace, and the upper room with
// the third chest.
void ComponentBreezeTemple::buildJungleTemple(World *world, Random &random, const StructureBoundingBox &cb)
{
	const int_t cobble = Block::cobblestone->blockID;
	const int_t mossy = Block::cobblestoneMossy->blockID;
	const int_t brick = Block::stoneBrick->blockID;
	const int_t air = 0;
	clear(world, cb, 0, 1, 0, 10, 10, 12);
	for (int_t x = 0; x <= 10; ++x)
		for (int_t z = 0; z <= 12; ++z)
			clearCurrentPositionBlocksUpwards(world, x, 11, z, cb);

	// Every stone block of it: mossy two times in five.
	auto stone = [&](int_t x1, int_t y1, int_t z1, int_t x2, int_t y2, int_t z2) {
		for (int_t y = y1; y <= y2; ++y)
			for (int_t x = x1; x <= x2; ++x)
				for (int_t z = z1; z <= z2; ++z)
					set(world, cb, x, y, z, random.nextInt(5) < 2 ? mossy : cobble);
	};

	// Foundation, ground floor (y 0..5), upper storey (y 5..9).
	for (int_t x = 0; x <= 10; ++x)
		for (int_t z = 0; z <= 12; ++z)
			fillCurrentPositionBlocksDownwards(world, cobble, 0, x, -1, z, cb);
	stone(0, 0, 0, 10, 0, 12);
	stone(0, 1, 0, 10, 4, 0);
	stone(0, 1, 12, 10, 4, 12);
	stone(0, 1, 1, 0, 4, 11);
	stone(10, 1, 1, 10, 4, 11);
	stone(0, 5, 0, 10, 5, 12);
	stone(2, 6, 2, 8, 8, 2);
	stone(2, 6, 10, 8, 8, 10);
	stone(2, 6, 3, 2, 8, 9);
	stone(8, 6, 3, 8, 8, 9);
	stone(2, 9, 2, 8, 9, 10);
	stone(4, 10, 5, 6, 10, 7);
	for (int_t x : {0, 10})
		for (int_t z : {0, 12})
			fill(world, cb, x, 1, z, x, 6, z, brick, kStoneBrickChiseled);
	for (int_t x : {2, 8})
		for (int_t z : {2, 10})
			set(world, cb, x, 10, z, brick, kStoneBrickMossy);

	// Doorways: the front three wide, the upper room's back one.
	fill(world, cb, 4, 1, 0, 6, 3, 0, air);
	fill(world, cb, 5, 6, 10, 5, 7, 10, air);
	// Windows.
	for (int_t z : {4, 8})
	{
		set(world, cb, 0, 2, z, air);
		set(world, cb, 10, 2, z, air);
	}

	// Steps up the left wall and through the ceiling to the terrace.
	set(world, cb, 2, 1, 8, mossy);
	set(world, cb, 2, 2, 9, mossy);
	set(world, cb, 2, 3, 10, mossy);
	set(world, cb, 2, 4, 11, mossy);
	set(world, cb, 2, 5, 10, air);
	set(world, cb, 2, 5, 11, air);

	// Hall: torches, a chest in the back corner, a trapped one on the right.
	set(world, cb, 4, 1, 4, Block::torchWood->blockID, kTorchStanding);
	set(world, cb, 6, 1, 4, Block::torchWood->blockID, kTorchStanding);
	createTreasureChestAtCurrentPosition(world, cb, random, 1, 1, 11, templeLoot(), 2 + random.nextInt(5));
	createTreasureChestAtCurrentPosition(world, cb, random, 9, 1, 11, templeLoot(), 2 + random.nextInt(5));
	set(world, cb, 9, 1, 10, Block::pressurePlateStone->blockID, 0);
	setFacing(world, cb, 10, 1, 10, Block::dispenser->blockID, facing(kMinusX));
	{
		const int_t wx = getXWithOffset(10, 10), wy = getYWithOffset(1), wz = getZWithOffset(10, 10);
		if (cb.isVecInside(wx, wy, wz))
		{
			TileEntityDispenser *dispenser = dynamic_cast<TileEntityDispenser *>(world->getBlockTileEntity(wx, wy, wz));
			if (dispenser != nullptr)
				dispenser->setInventorySlotContents(random.nextInt(dispenser->getSizeInventory()),
				                                    new ItemStack(Item::arrow, 2 + random.nextInt(6)));
		}
	}

	// Upper room: the third chest.
	set(world, cb, 5, 6, 4, Block::torchWood->blockID, kTorchStanding);
	createTreasureChestAtCurrentPosition(world, cb, random, 5, 6, 3, templeLoot(), 2 + random.nextInt(4));
}

// ---------------------------------------------------------------- swamp hut
//
// A spruce hut on four log stilts over the swamp water: a porch, a door, two
// fence windows, a crafting table and a cauldron, a flat roof overhanging it.
void ComponentBreezeTemple::buildSwampHut(World *world, Random &random, const StructureBoundingBox &cb)
{
	(void)random;
	const int_t planks = Block::planks->blockID;
	const int_t air = 0;
	clear(world, cb, 0, 1, 0, 6, 5, 8);
	for (int_t x = 0; x <= 6; ++x)
		for (int_t z = 0; z <= 8; ++z)
			clearCurrentPositionBlocksUpwards(world, x, 6, z, cb);

	for (int_t x : {1, 5})
		for (int_t z : {1, 7})
			fillCurrentPositionBlocksDownwards(world, Block::wood->blockID, 0, x, -1, z, cb);
	fill(world, cb, 1, 0, 1, 5, 0, 7, planks, kPlanksSpruce);
	fill(world, cb, 1, 1, 2, 5, 3, 2, planks, kPlanksSpruce);
	fill(world, cb, 1, 1, 7, 5, 3, 7, planks, kPlanksSpruce);
	fill(world, cb, 1, 1, 3, 1, 3, 6, planks, kPlanksSpruce);
	fill(world, cb, 5, 1, 3, 5, 3, 6, planks, kPlanksSpruce);
	for (int_t x : {1, 5})
		for (int_t z : {2, 7})
			fill(world, cb, x, 1, z, x, 3, z, Block::wood->blockID, 0);
	fill(world, cb, 3, 1, 2, 3, 2, 2, air);
	set(world, cb, 1, 2, 4, Block::fence->blockID);
	set(world, cb, 5, 2, 4, Block::fence->blockID);
	set(world, cb, 3, 2, 7, Block::fence->blockID);
	fill(world, cb, 1, 1, 1, 1, 3, 1, Block::fence->blockID);
	fill(world, cb, 5, 1, 1, 5, 3, 1, Block::fence->blockID);
	fill(world, cb, 0, 4, 0, 6, 4, 8, planks, kPlanksSpruce);

	set(world, cb, 4, 1, 6, Block::workbench->blockID);
	set(world, cb, 2, 1, 6, Block::cauldron->blockID, 0);
}

// -------------------------------------------------------------------- igloo
//
// A snow dome on a 9 x 9 base: a 5 x 5 room under it (3 high in the middle)
// with a bed, a furnace, a crafting table, a redstone torch, ice windows and a
// short entrance tunnel.
void ComponentBreezeTemple::buildIgloo(World *world, Random &random, const StructureBoundingBox &cb)
{
	(void)random;
	const int_t snow = Block::blockSnow->blockID;
	const int_t air = 0;
	clear(world, cb, 0, 1, 0, 8, 4, 8);

	for (int_t x = 0; x <= 8; ++x)
	{
		for (int_t z = 0; z <= 8; ++z)
		{
			const int_t dx = x - 4, dz = z - 4;
			const int_t d2 = dx * dx + dz * dz;
			if (d2 > 13)
				continue;
			fillCurrentPositionBlocksDownwards(world, snow, 0, x, -1, z, cb);
			set(world, cb, x, 0, z, d2 <= 8 ? Block::cloth->blockID : snow, kWoolWhite);
			if (d2 >= 9)
				fill(world, cb, x, 1, z, x, 2, z, snow); // wall, 2 high
			if (d2 >= 4 && d2 <= 8)
				set(world, cb, x, 3, z, snow); // roof ring
			if (d2 <= 2)
				set(world, cb, x, 4, z, snow); // cap
		}
	}
	// Ice windows on the two sides.
	set(world, cb, 0 + 1, 2, 4, Block::ice->blockID);
	set(world, cb, 8 - 1, 2, 4, Block::ice->blockID);

	// Entrance tunnel at the front.
	set(world, cb, 4, 0, 0, snow);
	fill(world, cb, 3, 1, 0, 3, 2, 0, snow);
	fill(world, cb, 5, 1, 0, 5, 2, 0, snow);
	set(world, cb, 4, 3, 0, snow);
	fill(world, cb, 4, 1, 0, 4, 2, 1, air);

	// Inside: bed along the right wall (foot at the front), furnace and table.
	const int_t bed = bedDirection(kPlusZ);
	set(world, cb, 6, 1, 4, Block::blockBed->blockID, bed);
	set(world, cb, 6, 1, 5, Block::blockBed->blockID, bed | 8);
	setFacing(world, cb, 2, 1, 5, Block::stoneOvenIdle->blockID, facing(kPlusX));
	set(world, cb, 2, 1, 4, Block::workbench->blockID);
	set(world, cb, 3, 1, 6, Block::torchRedstoneActive->blockID, kTorchStanding);
}
