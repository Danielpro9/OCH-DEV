#include "dsi/DsiEmuScope.h"
#include "BlockLeaves.h"
#include "Config.h"
#include "Material.h"
#include "ColorizerFoliage.h"
#include "IBlockAccess.h"
#include "WorldChunkManager.h"
#include "BiomeGenBase.h"
#include "World.h"
#include "Block.h"
#include "EntityPlayer.h"
#include "ItemStack.h"
#include "Item.h"
#include "StatList.h"
#include "Entity.h"
#include "java/Arithmetic.h"
#include <cstdint>

BlockLeaves::BlockLeaves(int_t i, int_t j) : BlockLeavesBase(i, j, Material::leaves, false)
{
	baseIndexInPNG = j;
	adjacentTreeBlocks = nullptr;
	setTickOnLoad(true);
}

BlockLeaves::~BlockLeaves()
{
	delete[] adjacentTreeBlocks;
}

int_t BlockLeaves::getBlockColor()
{
	return ColorizerFoliage::getFoliageColor(0.5, 1.0);
}

int_t BlockLeaves::getRenderColor(int_t i)
{
	if ((i & 3) == 1) return ColorizerFoliage::getFoliageColorPine();
	if ((i & 3) == 2) return ColorizerFoliage::getFoliageColorBirch();
	return ColorizerFoliage::getFoliageColorBasic();
}

int_t BlockLeaves::colorMultiplier(IBlockAccess *iblockaccess, int_t i, int_t j, int_t k)
{
	int_t metadata = iblockaccess->getBlockMetadata(i, j, k);
	if ((metadata & 3) == 1) return ColorizerFoliage::getFoliageColorPine();
	if ((metadata & 3) == 2) return ColorizerFoliage::getFoliageColorBirch();
	if (!Config::isSmoothBiomes())
		return iblockaccess->getBiomeGenForCoords(i, k)->getBiomeFoliageColor();
	int_t red = 0;
	int_t green = 0;
	int_t blue = 0;
	for (int_t dz = -1; dz <= 1; ++dz)
	{
		for (int_t dx = -1; dx <= 1; ++dx)
		{
			int_t color = iblockaccess->getBiomeGenForCoords(JavaArithmetic::intAdd(i, dx), JavaArithmetic::intAdd(k, dz))->getBiomeFoliageColor();
			red += color >> 16 & 255;
			green += color >> 8 & 255;
			blue += color & 255;
		}
	}
	return (red / 9 & 255) << 16 | (green / 9 & 255) << 8 | blue / 9 & 255;
}

void BlockLeaves::onBlockRemoval(World *world, int_t i, int_t j, int_t k)
{
	int_t l  = 1;
	int_t i1 = l + 1;
	if (world->checkChunksExist(JavaArithmetic::intSub(i, i1), JavaArithmetic::intSub(j, i1), JavaArithmetic::intSub(k, i1), JavaArithmetic::intAdd(i, i1), JavaArithmetic::intAdd(j, i1), JavaArithmetic::intAdd(k, i1)))
	{
		for (int_t j1 = -l; j1 <= l; j1++)
		{
			for (int_t k1 = -l; k1 <= l; k1++)
			{
				for (int_t l1 = -l; l1 <= l; l1++)
				{
					int_t i2 = world->getBlockId(JavaArithmetic::intAdd(i, j1), JavaArithmetic::intAdd(j, k1), JavaArithmetic::intAdd(k, l1));
					if (i2 == Block::leaves->blockID)
					{
						int_t j2 = world->getBlockMetadata(JavaArithmetic::intAdd(i, j1), JavaArithmetic::intAdd(j, k1), JavaArithmetic::intAdd(k, l1));
						world->setBlockMetadata(JavaArithmetic::intAdd(i, j1), JavaArithmetic::intAdd(j, k1), JavaArithmetic::intAdd(k, l1), j2 | 8);
					}
				}
			}
		}
	}
}

#if PLATFORM_DSI
namespace
{
// Whether a log lies at most four steps from (i, j, k) along leaves: what the
// distance field of updateTick() below leaves in its centre cell. The field's
// pass d gives the leaves d steps from a log the value d, and a path of at
// most four steps from the centre never leaves the 9x9x9 box it is filled
// over, so a walk out from the centre answers the same question. It reads at
// most the 129 cells within four steps, each once (the field read all 729 and
// swept its box four times: ~2 ms a decaying leaf on the DS, 1.7 ms a tick
// with a forest burning), and needs no 32 KB field.
bool dsiLeavesReachLog(World *world, int_t i, int_t j, int_t k)
{
	// The 9x9x9 box around (i, j, k): x * 81 + y * 9 + z, offsets -4..4.
	constexpr int_t kCentre = 4 * 81 + 4 * 9 + 4;
	std::uint32_t seen[(729 + 31) / 32] = {};
	std::uint16_t queue[64];
	const int_t logId = Block::wood->blockID;
	const int_t leavesId = Block::leaves->blockID;
	seen[kCentre >> 5] |= 1u << (kCentre & 31);
	queue[0] = kCentre;
	int_t head = 0, tail = 1;
	// Cells 0-3 steps out along leaves: their neighbours are 1-4 steps out.
	for (int_t depth = 0; depth < 4 && head < tail; ++depth)
	{
		const int_t end = tail;
		for (; head < end; ++head)
		{
			const int_t cell = queue[head];
			const int_t cx = cell / 81, cy = (cell / 9) % 9, cz = cell % 9;
			static constexpr std::int8_t kStep[6][3] = {{-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}};
			for (int_t n = 0; n < 6; ++n)
			{
				const int_t nx = cx + kStep[n][0], ny = cy + kStep[n][1], nz = cz + kStep[n][2];
				const int_t next = nx * 81 + ny * 9 + nz;
				const std::uint32_t bit = 1u << (next & 31);
				if (seen[next >> 5] & bit)
					continue;
				seen[next >> 5] |= bit;
				const int_t id = world->getBlockId(i + nx - 4, j + ny - 4, k + nz - 4);
				if (id == logId)
					return true;
				if (id == leavesId && depth < 3)
					queue[tail++] = static_cast<std::uint16_t>(next);
			}
		}
	}
	return false;
}
}
#endif

void BlockLeaves::updateTick(World *world, int_t i, int_t j, int_t k, Random &random)
{
    DSI_EMU_SCOPE("BlockLeaves::updateTick");
	if (world->multiplayerWorld) return;
	int_t l = world->getBlockMetadata(i, j, k);
#if PLATFORM_DSI
	if ((l & 8) != 0 && (l & 4) == 0)
	{
		const int_t reach = 4 + 1;
		if (world->checkChunksExist(JavaArithmetic::intSub(i, reach), JavaArithmetic::intSub(j, reach), JavaArithmetic::intSub(k, reach),
			JavaArithmetic::intAdd(i, reach), JavaArithmetic::intAdd(j, reach), JavaArithmetic::intAdd(k, reach)))
			dsiLastCentreReached = dsiLeavesReachLog(world, i, j, k);
		if (dsiLastCentreReached)
			world->setBlockMetadata(i, j, k, l & -9);
		else
			removeLeaves(world, i, j, k);
	}
	return;
#endif
	if ((l & 8) != 0 && (l & 4) == 0)
	{
		byte_t byte0 = 4;
		int_t i1 = byte0 + 1;
		byte_t byte1 = 32;
		int_t j1 = byte1 * byte1;
		int_t k1 = byte1 / 2;
		if (adjacentTreeBlocks == nullptr)
		{
			adjacentTreeBlocks = new signed char[byte1 * byte1 * byte1]();
		}
		if (world->checkChunksExist(JavaArithmetic::intSub(i, i1), JavaArithmetic::intSub(j, i1), JavaArithmetic::intSub(k, i1), JavaArithmetic::intAdd(i, i1), JavaArithmetic::intAdd(j, i1), JavaArithmetic::intAdd(k, i1)))
		{
			for (int_t l1 = -byte0; l1 <= byte0; l1++)
			{
				for (int_t k2 = -byte0; k2 <= byte0; k2++)
				{
					for (int_t i3 = -byte0; i3 <= byte0; i3++)
					{
						int_t k3 = world->getBlockId(JavaArithmetic::intAdd(i, l1), JavaArithmetic::intAdd(j, k2), JavaArithmetic::intAdd(k, i3));
						if (k3 == Block::wood->blockID)
							adjacentTreeBlocks[(l1 + k1) * j1 + (k2 + k1) * byte1 + (i3 + k1)] = 0;
						else if (k3 == Block::leaves->blockID)
							adjacentTreeBlocks[(l1 + k1) * j1 + (k2 + k1) * byte1 + (i3 + k1)] = -2;
						else
							adjacentTreeBlocks[(l1 + k1) * j1 + (k2 + k1) * byte1 + (i3 + k1)] = -1;
					}
				}
			}
			for (int_t i2 = 1; i2 <= 4; i2++)
			{
				for (int_t l2 = -byte0; l2 <= byte0; l2++)
				{
					for (int_t j3 = -byte0; j3 <= byte0; j3++)
					{
						for (int_t l3 = -byte0; l3 <= byte0; l3++)
						{
							if (adjacentTreeBlocks[(l2 + k1) * j1 + (j3 + k1) * byte1 + (l3 + k1)] != i2 - 1) continue;
							if (adjacentTreeBlocks[((l2 + k1) - 1) * j1 + (j3 + k1) * byte1 + (l3 + k1)] == -2)
								adjacentTreeBlocks[((l2 + k1) - 1) * j1 + (j3 + k1) * byte1 + (l3 + k1)] = i2;
							if (adjacentTreeBlocks[(l2 + k1 + 1) * j1 + (j3 + k1) * byte1 + (l3 + k1)] == -2)
								adjacentTreeBlocks[(l2 + k1 + 1) * j1 + (j3 + k1) * byte1 + (l3 + k1)] = i2;
							if (adjacentTreeBlocks[(l2 + k1) * j1 + ((j3 + k1) - 1) * byte1 + (l3 + k1)] == -2)
								adjacentTreeBlocks[(l2 + k1) * j1 + ((j3 + k1) - 1) * byte1 + (l3 + k1)] = i2;
							if (adjacentTreeBlocks[(l2 + k1) * j1 + (j3 + k1 + 1) * byte1 + (l3 + k1)] == -2)
								adjacentTreeBlocks[(l2 + k1) * j1 + (j3 + k1 + 1) * byte1 + (l3 + k1)] = i2;
							if (adjacentTreeBlocks[(l2 + k1) * j1 + (j3 + k1) * byte1 + ((l3 + k1) - 1)] == -2)
								adjacentTreeBlocks[(l2 + k1) * j1 + (j3 + k1) * byte1 + ((l3 + k1) - 1)] = i2;
							if (adjacentTreeBlocks[(l2 + k1) * j1 + (j3 + k1) * byte1 + (l3 + k1 + 1)] == -2)
								adjacentTreeBlocks[(l2 + k1) * j1 + (j3 + k1) * byte1 + (l3 + k1 + 1)] = i2;
						}
					}
				}
			}
		}
		int_t j2 = adjacentTreeBlocks[k1 * j1 + k1 * byte1 + k1];
		if (j2 >= 0)
		{
			world->setBlockMetadata(i, j, k, l & -9);
		}
		else
		{
			removeLeaves(world, i, j, k);
		}
	}
}

void BlockLeaves::removeLeaves(World *world, int_t i, int_t j, int_t k)
{
	dropBlockAsItem(world, i, j, k, world->getBlockMetadata(i, j, k));
	world->setBlockWithNotify(i, j, k, 0);
}

int_t BlockLeaves::quantityDropped(Random &random)
{
	return random.nextInt(20) != 0 ? 0 : 1;
}

int_t BlockLeaves::idDropped(int_t i, Random &random, int_t fortune)
{
	return Block::sapling->blockID;
}

void BlockLeaves::dropBlockAsItemWithChance(World *world, int_t i, int_t j, int_t k, int_t l, float f, int_t fortune)
{
	if (world->multiplayerWorld)
		return;
	int_t chance = (l & 3) == 3 ? 40 : 20;
	if (world->rand.nextInt(chance) == 0)
	{
		int_t droppedId = idDropped(l, world->rand, fortune);
		dropBlockAsItem_do(world, i, j, k, new ItemStack(droppedId, 1, damageDropped(l)));
	}
	if ((l & 3) == 0 && world->rand.nextInt(200) == 0)
		dropBlockAsItem_do(world, i, j, k, new ItemStack(Item::appleRed, 1, 0));
}

void BlockLeaves::harvestBlock(World *world, EntityPlayer *entityplayer, int_t i, int_t j, int_t k, int_t l)
{
	if (!world->multiplayerWorld && entityplayer->getCurrentEquippedItem() != nullptr &&
	    entityplayer->getCurrentEquippedItem()->itemID == Item::shears->shiftedIndex)
	{
		entityplayer->addStat(StatList::mineBlockStat(blockID), 1);
		dropBlockAsItem_do(world, i, j, k, new ItemStack(Block::leaves->blockID, 1, l & 3));
	}
	else
	{
		BlockLeavesBase::harvestBlock(world, entityplayer, i, j, k, l);
	}
}

int_t BlockLeaves::damageDropped(int_t i) { return i & 3; }

bool BlockLeaves::isOpaqueCube() { return !graphicsLevel; }

int_t BlockLeaves::getBlockTextureFromSideAndMetadata(int_t i, int_t j)
{
	if ((j & 3) == 1) return blockIndexInTexture + 80;
	if ((j & 3) == 3) return blockIndexInTexture + 144;
	return blockIndexInTexture;
}

void BlockLeaves::setGraphicsLevel(bool flag)
{
	graphicsLevel = flag;
	blockIndexInTexture = baseIndexInPNG + (flag ? 0 : 1);
}

void BlockLeaves::onEntityWalking(World *world, int_t i, int_t j, int_t k, Entity *entity)
{
	BlockLeavesBase::onEntityWalking(world, i, j, k, entity);
}
