#pragma once

#include <array>
#include <vector>

#include "MapGenStructure.h"

class BiomeGenBase;
class ChunkCoordIntPair;
class ChunkPosition;
class StructureStart;

// net.minecraft.src.MapGenStronghold
class MapGenStronghold : public MapGenStructure
{
public:
	MapGenStronghold();
	~MapGenStronghold() override;
	// Only the three stronghold columns ever start one: the shared source
	// sweep (17x17 columns a generated chunk) skips the rest without asking
	// the structure caches. Same structures (each source is seeded on its own).
	bool sourceNeedsGeneration(int_t sourceChunkX, int_t sourceChunkZ) override;

protected:
	bool canSpawnStructureAtCoords(int_t chunkX, int_t chunkZ) override;
	StructureStart *getStructureStart(int_t chunkX, int_t chunkZ) override;
	std::vector<ChunkPosition *> getStructureCoordinates() override;

private:
	void ensureStructureCoords();

	std::vector<BiomeGenBase *> allowedBiomeGenBases;
	bool ranBiomeCheck;
	std::array<ChunkCoordIntPair *, 3> structureCoords;
};
