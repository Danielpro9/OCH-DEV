#pragma once

#include <array>
#include <vector>

#include "MapGenStructure.h"
#include "WorldChunkManager.h"
#include "java/Random.h"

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
	std::uint32_t settledSourceRow(int_t sourceX, int_t minSourceZ, int_t count) override;
	// The three positions, a time slice at a time (budgetUs 0: to the end).
	// True once they are known. MapGenStronghold computes them ahead of need
	// this way (ChunkProviderGenerate's Structures stage), as they cost
	// 0.4-1.1 s in one go on the DSi.
	// world: the generator's own. Until a chunk's structures ran (or an eye
	// of ender asked) the generator has no world of its own yet, and a session
	// whose first generated chunk is 12+ chunks from the origin (a save
	// reloaded far out) asked for the slices before either: each one returned
	// at once, so that chunk's Structures stage, and every chunk queued after
	// it, never finished.
	bool stepStructureCoords(World *world, long long budgetUs);
	bool structureCoordsReady() const { return ranBiomeCheck; }
	// The three positions (chunks), once structureCoordsReady().
	const std::array<ChunkCoordIntPair *, 3> &strongholdChunks() const { return structureCoords; }

protected:
	bool canSpawnStructureAtCoords(int_t chunkX, int_t chunkZ) override;
	StructureStart *getStructureStart(int_t chunkX, int_t chunkZ) override;
	std::vector<ChunkPosition *> getStructureCoordinates() override;


private:
	void ensureStructureCoords();
	// The locator between slices: which stronghold, the ring's angle, its
	// Random, and the biome search of the current one.
	std::size_t locateIndex = 0;
	bool locateStarted = false, searchActive = false;
	double locateAngle = 0.0;
	Random locateRandom;
	int_t locateChunkX = 0, locateChunkZ = 0;
	WorldChunkManager::BiomeSearch locateSearch;

	std::vector<BiomeGenBase *> allowedBiomeGenBases;
	bool ranBiomeCheck;
	std::array<ChunkCoordIntPair *, 3> structureCoords;
};
