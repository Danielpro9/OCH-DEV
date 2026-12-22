#include "MapGenStronghold.h"
#include "platform/PlatformCompat.h"

#include <cmath>

#include "BiomeGenBase.h"
#include "ChunkCoordIntPair.h"
#include "ChunkPosition.h"
#include "ComponentStrongholdStairs2.h"
#include "StructureStart.h"
#include "StructureStrongholdStart.h"
#include "World.h"
#include "WorldChunkManager.h"
#include "java/Arithmetic.h"
#include "java/Math.h"
#include "java/Random.h"

namespace
{
int_t javaRoundToInt(double value)
{
	return JavaArithmetic::longToInt(JavaArithmetic::roundDouble(value));
}
} // namespace

MapGenStronghold::MapGenStronghold()
	: ranBiomeCheck(false), structureCoords{nullptr, nullptr, nullptr}
{
	allowedBiomeGenBases = {
		BiomeGenBase::desert,
		BiomeGenBase::forest,
		BiomeGenBase::extremeHills,
		BiomeGenBase::swampland,
		BiomeGenBase::taiga,
		BiomeGenBase::icePlains,
		BiomeGenBase::iceMountains,
		BiomeGenBase::desertHills,
		BiomeGenBase::forestHills,
		BiomeGenBase::extremeHillsEdge,
		BiomeGenBase::jungle,
		BiomeGenBase::jungleHills
	};
}

MapGenStronghold::~MapGenStronghold()
{
	for (ChunkCoordIntPair *coord : structureCoords)
		delete coord;
}

void MapGenStronghold::ensureStructureCoords()
{
	stepStructureCoords(worldObj, 0);
}

bool MapGenStronghold::stepStructureCoords(World *world, long long budgetUs)
{
	if (ranBiomeCheck)
		return true;
	if (world != nullptr)
		worldObj = world;
	if (worldObj == nullptr)
		return false;
	const unsigned long long startUs = PlatformCompat::getMonotonicMicros();
	if (!locateStarted)
	{
		locateRandom.setSeed(worldObj->getRandomSeed());
		locateAngle = locateRandom.nextDouble() * 3.14159265358979323846 * 2.0;
		locateIndex = 0;
		searchActive = false;
		locateStarted = true;
	}
	WorldChunkManager *manager = worldObj->getWorldChunkManager();
	while (locateIndex < structureCoords.size())
	{
		if (!searchActive)
		{
			const double distance = (1.25 + locateRandom.nextDouble()) * 32.0;
			locateChunkX = javaRoundToInt(JavaMath::cos(locateAngle) * distance);
			locateChunkZ = javaRoundToInt(JavaMath::sin(locateAngle) * distance);
			const int_t x = JavaArithmetic::intAdd(JavaArithmetic::intMul(locateChunkX, 16), 8);
			const int_t z = JavaArithmetic::intAdd(JavaArithmetic::intMul(locateChunkZ, 16), 8);
			if (!manager->biomeSearchSliceable())
			{
				// A biome source of its own: its findBiomePosition() in one go.
				ChunkPosition *position = manager->findBiomePosition(x, z, 112, allowedBiomeGenBases, locateRandom);
				locateSearch = WorldChunkManager::BiomeSearch{};
				if (position != nullptr)
				{
					locateSearch.found = true;
					locateSearch.blockX = position->x;
					locateSearch.blockZ = position->z;
					delete position;
				}
				locateSearch.row = locateSearch.height = 0;
			}
			else
				manager->beginBiomeSearch(locateSearch, x, z, 112);
			searchActive = true;
		}
		// Four rows of the 57-row area a slice (~20 ms of layers each on the DSi
		// would be too much; 4 rows is a few ms).
		while (!manager->continueBiomeSearch(locateSearch, allowedBiomeGenBases, locateRandom, 4))
		{
			if (budgetUs > 0 && static_cast<long long>(PlatformCompat::getMonotonicMicros() - startUs) >= budgetUs)
				return false;
		}
		int_t chunkX = locateChunkX, chunkZ = locateChunkZ;
		if (locateSearch.found)
		{
			chunkX = JavaArithmetic::intShr(locateSearch.blockX, 4);
			chunkZ = JavaArithmetic::intShr(locateSearch.blockZ, 4);
		}
		delete structureCoords[locateIndex];
		structureCoords[locateIndex] = new ChunkCoordIntPair(chunkX, chunkZ);
		locateAngle += 3.14159265358979323846 * 2.0 / static_cast<double>(structureCoords.size());
		++locateIndex;
		searchActive = false;
		if (budgetUs > 0 && locateIndex < structureCoords.size() &&
			static_cast<long long>(PlatformCompat::getMonotonicMicros() - startUs) >= budgetUs)
			return false;
	}
	ranBiomeCheck = true;
	return true;
}

bool MapGenStronghold::sourceNeedsGeneration(int_t sourceChunkX, int_t sourceChunkZ)
{
	// canSpawnStructureAtCoords() draws nothing from the source's Random: a
	// column it refuses would only have been added to the negative cache.
	if (!canSpawnStructureAtCoords(sourceChunkX, sourceChunkZ))
		return false;
	return MapGenStructure::sourceNeedsGeneration(sourceChunkX, sourceChunkZ);
}

std::uint32_t MapGenStronghold::settledSourceRow(int_t sourceX, int_t minSourceZ, int_t count)
{
	// What sourceNeedsGeneration() answers for each source of the row, without
	// asking per source: canSpawnStructureAtCoords() is false except at the
	// three stronghold columns, and those fall back to the start cache.
	if (count <= 0 || count > 32)
		return 0u;
	const std::uint32_t full = count == 32 ? 0xffffffffu : ((1u << count) - 1u);
	if (!ranBiomeCheck)
	{
		// Before the biome search, canSpawnStructureAtCoords() refuses every
		// source within 28 chunks of the origin without starting it.
		bool beyond = false;
		for (int_t i = 0; i < count && !beyond; ++i)
		{
			const long_t dx = sourceX, dz = JavaArithmetic::intAdd(minSourceZ, i);
			beyond = dx * dx + dz * dz >= 28LL * 28LL;
		}
		if (!beyond)
			return full;
	}
	// The three columns (never within 28 chunks of the origin, so the test
	// above refuses none of them).
	ensureStructureCoords();
	std::uint32_t candidates = 0u;
	for (ChunkCoordIntPair *coord : structureCoords)
	{
		if (coord == nullptr || coord->chunkXPos != sourceX)
			continue;
		const int_t offset = coord->chunkZPos - minSourceZ;
		if (offset >= 0 && offset < count)
			candidates |= 1u << offset;
	}
	if (candidates == 0u)
		return full;
	return (full & ~candidates) | (MapGenStructure::settledSourceRow(sourceX, minSourceZ, count) & candidates);
}

bool MapGenStronghold::canSpawnStructureAtCoords(int_t chunkX, int_t chunkZ)
{
	// Every stronghold lands at least ~29 chunks from the origin: the ring
	// starts at round((1.25 + [0,1)) * 32) >= 39.3 chunks and
	// findBiomePosition() moves it at most 112 blocks (7 chunks) per axis.
	// Answering "no" closer in skips the three 225x225-block biome searches
	// (~2.3 s on the DSi at world creation) until a chunk near one is made.
	if (!ranBiomeCheck)
	{
		const long_t dx = chunkX, dz = chunkZ;
		if (dx * dx + dz * dz < 28LL * 28LL)
			return false;
	}
	ensureStructureCoords();
	for (ChunkCoordIntPair *coord : structureCoords)
	{
		if (coord != nullptr && coord->chunkXPos == chunkX && coord->chunkZPos == chunkZ)
			return true;
	}
	return false;
}

std::vector<ChunkPosition *> MapGenStronghold::getStructureCoordinates()
{
	ensureStructureCoords();
	std::vector<ChunkPosition *> result;
	result.reserve(structureCoords.size());
	for (ChunkCoordIntPair *coord : structureCoords)
	{
		if (coord != nullptr)
			result.push_back(new ChunkPosition(JavaArithmetic::intAdd(JavaArithmetic::intShl(coord->chunkXPos, 4), 8), 64, JavaArithmetic::intAdd(JavaArithmetic::intShl(coord->chunkZPos, 4), 8)));
	}
	return result;
}

StructureStart *MapGenStronghold::getStructureStart(int_t chunkX, int_t chunkZ)
{
	for (;;)
	{
		StructureStrongholdStart *start = new StructureStrongholdStart(worldObj, rand, chunkX, chunkZ);
		const std::vector<StructureComponent *> &components = start->getComponents();
		if (!components.empty())
		{
			ComponentStrongholdStairs2 *stairs = static_cast<ComponentStrongholdStairs2 *>(components.front());
			if (stairs != nullptr && stairs->portalRoom != nullptr)
				return start;
		}
		delete start;
	}
}
