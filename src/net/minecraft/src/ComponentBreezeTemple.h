#pragma once

#include "StructureComponent.h"
#include "java/Type.h"

class BiomeGenBase;
class Random;
class StructureBoundingBox;
class World;

// Breeze worlds (WorldGenProfile::kBreeze): the small biome structures --
// a desert temple, a jungle temple, a swamp hut, an igloo. At most one a
// 16x16-chunk region, in the chunk its seed picks and only in the biome it
// belongs to. Each one fits inside the 16x16 blocks its chunk decorates
// (blockX + 8 .. blockX + 23), so it is built whole by that chunk's populate,
// touches no chunk the populate has not loaded, and needs no structure start
// kept between chunks (unlike villages or mineshafts). It draws from its own
// Random: the rest of the decoration is the same with or without it.
class ComponentBreezeTemple : public StructureComponent
{
public:
	// Builds the region's structure if (chunkX, chunkZ) is its chunk and
	// `biome` (the populate biome, at blockX + 16, blockZ + 16) its biome.
	// Returns whether it built one.
	static bool generateIfHere(World *world, int_t chunkX, int_t chunkZ, const BiomeGenBase *biome);

	bool addComponentParts(World *world, Random &random, const StructureBoundingBox &chunkBounds) override;

private:
	enum Kind
	{
		kDesertTemple,
		kJungleTemple,
		kSwampHut,
		kIgloo
	};

	ComponentBreezeTemple(Kind kind, int_t mode, int_t minX, int_t minY, int_t minZ, int_t sizeX, int_t sizeY,
	                      int_t sizeZ);

	// Local directions (front = local z 0) as world facings (2 north .. 5 east)
	// and bed directions (0 south .. 3 east) under coordBaseMode.
	enum LocalDir
	{
		kPlusZ,
		kMinusZ,
		kPlusX,
		kMinusX
	};
	int_t facing(LocalDir dir) const;
	int_t bedDirection(LocalDir dir) const;

	void set(World *world, const StructureBoundingBox &cb, int_t x, int_t y, int_t z, int_t id, int_t meta = 0) const;
	void fill(World *world, const StructureBoundingBox &cb, int_t x1, int_t y1, int_t z1, int_t x2, int_t y2, int_t z2,
	          int_t id, int_t meta = 0) const;
	// Air where something stands (no write where it is air already).
	void clear(World *world, const StructureBoundingBox &cb, int_t x1, int_t y1, int_t z1, int_t x2, int_t y2,
	           int_t z2) const;
	void setFacing(World *world, const StructureBoundingBox &cb, int_t x, int_t y, int_t z, int_t id, int_t meta) const;

	void buildDesertTemple(World *world, Random &random, const StructureBoundingBox &cb);
	void buildJungleTemple(World *world, Random &random, const StructureBoundingBox &cb);
	void buildSwampHut(World *world, Random &random, const StructureBoundingBox &cb);
	void buildIgloo(World *world, Random &random, const StructureBoundingBox &cb);

	Kind kind;
};
