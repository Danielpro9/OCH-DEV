#include "WorldGenReed.h"

#include "Block.h"
#include "Material.h"
#include "World.h"
#include "WorldGenProfile.h"
#include "platform/world/ChunkLocalDecorationTarget.h"
#include "java/Arithmetic.h"
#include "platform/PlatformTuning.h"

#if PLATFORM_DSI
namespace
{
// The 20 tries' draws when none can place anything: nextIntOffset(.., 4) is
// two nextInt(4), one LCG step each -- 80 steps, one jump.
void skipReedTries(Random &random)
{
	static ulong_t s_mul = 0, s_add = 0;
	if (s_mul == 0)
		Random::lcgJump(80, s_mul, s_add);
	random.advance(s_mul, s_add);
}
}
#endif

bool WorldGenReed::generate(World *world, Random &random, int_t i, int_t j, int_t k)
{
#if PLATFORM_DSI
	// Decorating one chunk's buffer: a try places reed only next to water one
	// block down, and the buffer's water lies at or below its highest block,
	// highestNonAirY() (everything outside the buffer reads as air). Above it
	// no try can place anything: the 20 tries' draws -- nextIntOffset(.., 4)
	// is two nextInt(4), one step each -- are one LCG jump of 80 steps.
	// (populationFootprintTopY() below only knows the world's chunks.)
	if (const ChunkLocalDecorationTarget *target = world->chunkLocalDecorationTarget())
	{
		if (JavaArithmetic::intSub(j, 1) > target->highestNonAirY())
		{
			skipReedTries(random);
			return true;
		}
		// Breeze: the buffer's only water while it is decorated is the sea
		// the heightmap filled (up to PLATFORM_HEIGHTMAP_SEA_LEVEL - 1; the
		// springs come later in the decoration, lakes at populate, caves do
		// not open into water, and outside the buffer reads as air). Water
		// with air above it is then only at the sea level's top: a try at any
		// other height cannot place reed.
		if (WorldGenProfile::breezeTerrain() && j != PLATFORM_HEIGHTMAP_SEA_LEVEL)
		{
			skipReedTries(random);
			return true;
		}
	}
	// Above all the terrain of the decoration's chunks (populationFootprintTopY():
	// every try lands within 3 blocks of the chunk's centre, inside them), the
	// block under each try is air, never water: no try places anything. Only
	// its draws are taken, two each, as the loop below would (half the
	// decoration's tries pick such a height; each paid five block lookups).
	if (JavaArithmetic::intSub(j, 1) > world->populationFootprintTopY())
	{
		skipReedTries(random);
		return true;
	}
#endif
	for (int_t l = 0; l < 20; l++)
	{
		int_t i1 = random.nextIntOffset(i, 4);
		int_t j1 = j;
		int_t k1 = random.nextIntOffset(k, 4);
		const int_t belowY = JavaArithmetic::intSub(j1, 1);
		if (!world->isAirBlock(i1, j1, k1) ||
		    world->getBlockMaterial(JavaArithmetic::intSub(i1, 1), belowY, k1) != Material::water &&
		    world->getBlockMaterial(JavaArithmetic::intAdd(i1, 1), belowY, k1) != Material::water &&
		    world->getBlockMaterial(i1, belowY, JavaArithmetic::intSub(k1, 1)) != Material::water &&
		    world->getBlockMaterial(i1, belowY, JavaArithmetic::intAdd(k1, 1)) != Material::water)
			continue;
		int_t l1 = 2 + random.nextInt(random.nextInt(3) + 1);
		for (int_t i2 = 0; i2 < l1; i2++)
		{
			const int_t blockY = JavaArithmetic::intAdd(j1, i2);
			if (Block::reed->canBlockStay(world, i1, blockY, k1))
				world->setBlock(i1, blockY, k1, Block::reed->blockID);
		}
	}
	return true;
}
