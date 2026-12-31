#pragma once

#include "StructureStart.h"

class Random;
class World;

// Breeze worlds: the y of the terrain's top block at columns, worked out
// from the seed (the terrain's plan), not read from chunks, which need not
// exist yet. Below 62 the column is sea, its water up to y = 62.
class MineSurface
{
public:
	// The n columns (x, z), (x + dx, z + dz), ... into out[0..n-1].
	virtual void tops(int_t x, int_t z, int_t dx, int_t dz, int_t n, int_t *out) = 0;

protected:
	~MineSurface() = default;
};

// net.minecraft.src.StructureMineshaftStart
class StructureMineshaftStart : public StructureStart
{
public:
	// surface: Breeze worlds only, for the tunnel up to the surface
	// (ComponentMineshaftEntrance).
	StructureMineshaftStart(World *world, Random &random, int_t chunkX, int_t chunkZ,
	                        MineSurface *surface = nullptr);
};
