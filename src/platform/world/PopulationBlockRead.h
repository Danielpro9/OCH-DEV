#pragma once

#include "net/minecraft/src/World.h"
#include "platform/world/PopulationRegionAccessorInline.h"

// World::getBlockId() for a generator's many reads: a cell of the population
// pass's 2x2 chunks whose section the pass has looked up is decoded here
// (the same id from the same section); any other goes to getBlockId().
__attribute__((always_inline)) inline int_t dsiPopulationBlockId(World *world, int_t x, int_t y, int_t z)
{
#if PLATFORM_DSI && PLATFORM_POPULATION_BLOCK_WRITER
	const int_t id = world->dsiPopulationBlockIdInline(x, y, z);
	if (id >= 0)
		return id;
#endif
	return world->getBlockId(x, y, z);
}
