#include "WorldGenLakes.h"
#include <cstdint>
#include "dsi/DsiEarlyInit.h"

#include "Block.h"
#include "BlockGrass.h"
#include "BlockMycelium.h"
#include "BiomeGenBase.h"
#include "EnumSkyBlock.h"
#include "Material.h"
#include "World.h"
#include "java/Arithmetic.h"
#include "platform/PlatformTuning.h"


#if PLATFORM_FLOAT_FEATURE_GENERATION
using LakeGenReal = float;
#define LAKE_R(v) static_cast<LakeGenReal>(v##f)
#else
using LakeGenReal = double;
#define LAKE_R(v) static_cast<LakeGenReal>(v)
#endif

WorldGenLakes::WorldGenLakes(int_t i)
{
	field_15235_a = i;
}

bool WorldGenLakes::generate(World *world, Random &random, int_t i, int_t j, int_t k)
{
	i = JavaArithmetic::intSub(i, 8);
	k = JavaArithmetic::intSub(k, 8);
	for (; j > 5 && world->isAirBlock(i, j, k); j = JavaArithmetic::intSub(j, 1))
	{
	}
	if (j <= 4)
		return false;
	j = JavaArithmetic::intSub(j, 4);
	// The lake's cells, a byte per column (bit y): [x << 4 | z]. 256 bytes
	// (one per cell, on the DSi's 16 KB DTCM stack, overflowed it: log
	// ed893918).
#if PLATFORM_DSI
	dsiNoteStackDepth("lake");
#endif
	std::uint8_t cells[256] = {};
	int_t l = random.nextInt(4) + 4;
#if PLATFORM_FLOAT_FEATURE_GENERATION
	auto nextLakeReal = [&random]() -> LakeGenReal { return random.nextDoubleFloat(); };
#else
	auto nextLakeReal = [&random]() -> LakeGenReal { return random.nextDouble(); };
#endif
	for (int_t i1 = 0; i1 < l; i1++)
	{
		LakeGenReal d = nextLakeReal() * LAKE_R(6.0) + LAKE_R(3.0);
		LakeGenReal d1 = nextLakeReal() * LAKE_R(4.0) + LAKE_R(2.0);
		LakeGenReal d2 = nextLakeReal() * LAKE_R(6.0) + LAKE_R(3.0);
		LakeGenReal d3 = nextLakeReal() * (LAKE_R(16.0) - d - LAKE_R(2.0)) + LAKE_R(1.0) + d / LAKE_R(2.0);
		LakeGenReal d4 = nextLakeReal() * (LAKE_R(8.0) - d1 - LAKE_R(4.0)) + LAKE_R(2.0) + d1 / LAKE_R(2.0);
		LakeGenReal d5 = nextLakeReal() * (LAKE_R(16.0) - d2 - LAKE_R(2.0)) + LAKE_R(1.0) + d2 / LAKE_R(2.0);
		// Each squared term depends on one axis only: the same divisions and
		// products, taken once per axis value instead of per cell (1176 cells
		// a sphere, all soft-float), then summed in the original order.
		LakeGenReal sqX[15], sqY[7], sqZ[15];
		for (int_t a = 1; a < 15; a++)
		{
			const LakeGenReal d6 = (static_cast<LakeGenReal>(a) - d3) / (d / LAKE_R(2.0));
			const LakeGenReal d8 = (static_cast<LakeGenReal>(a) - d5) / (d2 / LAKE_R(2.0));
			sqX[a] = d6 * d6;
			sqZ[a] = d8 * d8;
		}
		for (int_t a = 1; a < 7; a++)
		{
			const LakeGenReal d7 = (static_cast<LakeGenReal>(a) - d4) / (d1 / LAKE_R(2.0));
			sqY[a] = d7 * d7;
		}
		// The three terms are squares (never negative), and a sum of them
		// is at least each one (round-to-nearest is monotonic): a layer or a
		// row whose own terms reach 1 has no cell inside. Along z the last
		// term only falls and then only rises, so the cells inside are one
		// run, found from both ends.
		int_t firstZ = 1, lastZ = 14;
		while (firstZ <= lastZ && !(sqZ[firstZ] < LAKE_R(1.0)))
			firstZ++;
		while (lastZ >= firstZ && !(sqZ[lastZ] < LAKE_R(1.0)))
			lastZ--;
		for (int_t j4 = 1; j4 < 15; j4++)
		{
			if (!(sqX[j4] < LAKE_R(1.0)))
				continue;
			for (int_t l4 = 1; l4 < 7; l4++)
			{
				const LakeGenReal sum = sqX[j4] + sqY[l4];
				if (!(sum < LAKE_R(1.0)))
					continue;
				int_t from = firstZ, to = lastZ;
				while (from <= to && !(sum + sqZ[from] < LAKE_R(1.0)))
					from++;
				if (from > to)
					continue;
				while (!(sum + sqZ[to] < LAKE_R(1.0)))
					to--;
				for (int_t k4 = from; k4 <= to; k4++)
					cells[j4 << 4 | k4] |= static_cast<std::uint8_t>(1u << l4);
			}
		}
	}
	// The cells of a column beside the lake's: not one of them, next to one.
	auto shore = [&cells](int_t x, int_t z) -> std::uint32_t
	{
		const int_t at = x << 4 | z;
		const std::uint32_t own = cells[at];
		std::uint32_t near = own << 1 | own >> 1;
		if (x < 15)
			near |= cells[at + 16];
		if (x > 0)
			near |= cells[at - 16];
		if (z < 15)
			near |= cells[at + 1];
		if (z > 0)
			near |= cells[at - 1];
		return near & ~own & 0xffu;
	};
	for (int_t j1 = 0; j1 < 16; j1++)
	{
		for (int_t j2 = 0; j2 < 16; j2++)
		{
			for (std::uint32_t todo = shore(j1, j2); todo != 0u; todo &= todo - 1u)
			{
				const int_t j3 = __builtin_ctz(todo);
				Material *material = world->getBlockMaterial(JavaArithmetic::intAdd(i, j1), JavaArithmetic::intAdd(j, j3), JavaArithmetic::intAdd(k, j2));
				if (j3 >= 4 && material->getIsLiquid())
					return false;
				if (j3 < 4 && !material->isSolid() && world->getBlockId(JavaArithmetic::intAdd(i, j1), JavaArithmetic::intAdd(j, j3), JavaArithmetic::intAdd(k, j2)) != field_15235_a)
					return false;
			}
		}
	}
	for (int_t k1 = 0; k1 < 16; k1++)
	{
		for (int_t k2 = 0; k2 < 16; k2++)
		{
			for (std::uint32_t todo = cells[k1 << 4 | k2]; todo != 0u; todo &= todo - 1u)
			{
				const int_t k3 = __builtin_ctz(todo);
				world->setBlock(JavaArithmetic::intAdd(i, k1), JavaArithmetic::intAdd(j, k3), JavaArithmetic::intAdd(k, k2), k3 < 4 ? field_15235_a : 0);
			}
		}
	}
	for (int_t l1 = 0; l1 < 16; l1++)
	{
		for (int_t l2 = 0; l2 < 16; l2++)
		{
			for (std::uint32_t todo = cells[l1 << 4 | l2] & 0xf0u; todo != 0u; todo &= todo - 1u)
			{
				const int_t l3 = __builtin_ctz(todo);
				if (world->getBlockId(JavaArithmetic::intAdd(i, l1), JavaArithmetic::intSub(JavaArithmetic::intAdd(j, l3), 1), JavaArithmetic::intAdd(k, l2)) == Block::dirt->blockID && world->getSavedLightValue(EnumSkyBlock::Sky, JavaArithmetic::intAdd(i, l1), JavaArithmetic::intAdd(j, l3), JavaArithmetic::intAdd(k, l2)) > 0)
				{
					BiomeGenBase *biome = world->getBiomeGenForCoords(JavaArithmetic::intAdd(i, l1), JavaArithmetic::intAdd(k, l2));
					if (biome != nullptr && biome->topBlock == Block::mycelium->blockID)
						world->setBlock(JavaArithmetic::intAdd(i, l1), JavaArithmetic::intSub(JavaArithmetic::intAdd(j, l3), 1), JavaArithmetic::intAdd(k, l2), Block::mycelium->blockID);
					else
						world->setBlock(JavaArithmetic::intAdd(i, l1), JavaArithmetic::intSub(JavaArithmetic::intAdd(j, l3), 1), JavaArithmetic::intAdd(k, l2), Block::grass->blockID);
				}
			}
		}
	}
	if (Block::blocksList[field_15235_a]->blockMaterial == Material::lava)
	{
		for (int_t i2 = 0; i2 < 16; i2++)
		{
			for (int_t i3 = 0; i3 < 16; i3++)
			{
				for (std::uint32_t todo = shore(i2, i3); todo != 0u; todo &= todo - 1u)
				{
					const int_t i4 = __builtin_ctz(todo);
					if ((i4 < 4 || random.nextInt(2) != 0) && world->getBlockMaterial(JavaArithmetic::intAdd(i, i2), JavaArithmetic::intAdd(j, i4), JavaArithmetic::intAdd(k, i3))->isSolid())
						world->setBlock(JavaArithmetic::intAdd(i, i2), JavaArithmetic::intAdd(j, i4), JavaArithmetic::intAdd(k, i3), Block::stone->blockID);
				}
			}
		}
	}
	if (Block::blocksList[field_15235_a]->blockMaterial == Material::water)
	{
		for (int_t x = 0; x < 16; ++x)
		{
			for (int_t z = 0; z < 16; ++z)
			{
				const int_t surfaceY = 4;
				if (world->isBlockHydratedDirectly(JavaArithmetic::intAdd(i, x), JavaArithmetic::intAdd(j, surfaceY), JavaArithmetic::intAdd(k, z)))
					world->setBlock(JavaArithmetic::intAdd(i, x), JavaArithmetic::intAdd(j, surfaceY), JavaArithmetic::intAdd(k, z), Block::ice->blockID);
			}
		}
	}
	return true;
}
