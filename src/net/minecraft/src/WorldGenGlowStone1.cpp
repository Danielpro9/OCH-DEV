#include "WorldGenGlowStone1.h"

#include "java/Arithmetic.h"
#include "Block.h"
#include "World.h"
#include "platform/world/PopulationBlockRead.h"

bool WorldGenGlowStone1::generate(World *world, Random &random, int_t i, int_t j, int_t k)
{
	if (!world->isAirBlock(i, j, k))
		return false;
	if (world->getBlockId(i, JavaArithmetic::intAdd(j, 1), k) != Block::netherrack->blockID)
		return false;
	world->setBlockWithNotify(i, j, k, Block::glowStone->blockID);
	for (int_t l = 0; l < 1500; l++)
	{
		int_t i1 = random.nextIntOffset(i, 8);
		int_t j1 = JavaArithmetic::intSub(j, random.nextInt(12));
		int_t k1 = random.nextIntOffset(k, 8);
		if (dsiPopulationBlockId(world, i1, j1, k1) != 0)
			continue;
		// Placed next to exactly one glowstone: the count stops at two (the
		// reads change nothing).
		const int_t glow = Block::glowStone->blockID;
		int_t l1 = 0;
		if (dsiPopulationBlockId(world, JavaArithmetic::intSub(i1, 1), j1, k1) == glow) l1++;
		if (dsiPopulationBlockId(world, JavaArithmetic::intAdd(i1, 1), j1, k1) == glow) l1++;
		if (l1 < 2 && dsiPopulationBlockId(world, i1, JavaArithmetic::intSub(j1, 1), k1) == glow) l1++;
		if (l1 < 2 && dsiPopulationBlockId(world, i1, JavaArithmetic::intAdd(j1, 1), k1) == glow) l1++;
		if (l1 < 2 && dsiPopulationBlockId(world, i1, j1, JavaArithmetic::intSub(k1, 1)) == glow) l1++;
		if (l1 < 2 && dsiPopulationBlockId(world, i1, j1, JavaArithmetic::intAdd(k1, 1)) == glow) l1++;
		if (l1 == 1)
			world->setBlockWithNotify(i1, j1, k1, Block::glowStone->blockID);
	}
	return true;
}
