#include "MapGenVillage.h"

#include "BiomeGenBase.h"
#include "StructureVillageStart.h"
#include "World.h"
#include "WorldChunkManager.h"
#include "java/Random.h"
#include "java/Arithmetic.h"

std::vector<BiomeGenBase *> MapGenVillage::villageSpawnBiomes;

MapGenVillage::MapGenVillage(int_t terrainTypeValue)
	: terrainType(terrainTypeValue)
{
	if (villageSpawnBiomes.empty())
	{
		villageSpawnBiomes.push_back(BiomeGenBase::plains);
		villageSpawnBiomes.push_back(BiomeGenBase::desert);
	}
}

bool MapGenVillage::canSpawnStructureAtCoords(int_t chunkX, int_t chunkZ)
{
	static constexpr int_t spacing = 32;
	static constexpr int_t separation = 8;
	const int_t originalX = chunkX;
	const int_t originalZ = chunkZ;
	if (chunkX < 0)
		chunkX = JavaArithmetic::intSub(chunkX, spacing - 1);
	if (chunkZ < 0)
		chunkZ = JavaArithmetic::intSub(chunkZ, spacing - 1);

	int_t regionX = chunkX / spacing;
	int_t regionZ = chunkZ / spacing;
#if defined(DSI_PLATFORM)
	// A source sweep asks about the 17 x 17 sources around each chunk, nearly
	// all of them in the region it asked about last. That region's village
	// chunk and the state the world's Random is left in (seeded for the
	// region, two draws taken) are kept: asking again sets that same state
	// instead of seeding and drawing again. Same answer, same Random after.
	const long_t worldSeed = worldObj->getRandomSeed();
	RegionMemo &memo = regionMemo;
	if (memo.valid && memo.regionX == regionX && memo.regionZ == regionZ && memo.worldSeed == worldSeed)
		worldObj->rand.restoreSeededState(memo.randState);
	else
	{
		Random &random = worldObj->setRandomSeed(regionX, regionZ, 10387312);
		int_t villageX = JavaArithmetic::intMul(regionX, spacing);
		int_t villageZ = JavaArithmetic::intMul(regionZ, spacing);
		villageX = JavaArithmetic::intAdd(villageX, random.nextInt(spacing - separation));
		villageZ = JavaArithmetic::intAdd(villageZ, random.nextInt(spacing - separation));
		memo.valid = true;
		memo.regionX = regionX;
		memo.regionZ = regionZ;
		memo.chunkX = villageX;
		memo.chunkZ = villageZ;
		memo.worldSeed = worldSeed;
		memo.randState = random.currentState();
	}
	regionX = memo.chunkX;
	regionZ = memo.chunkZ;
#else
	Random &random = worldObj->setRandomSeed(regionX, regionZ, 10387312);
	regionX = JavaArithmetic::intMul(regionX, spacing);
	regionZ = JavaArithmetic::intMul(regionZ, spacing);
	regionX = JavaArithmetic::intAdd(regionX, random.nextInt(spacing - separation));
	regionZ = JavaArithmetic::intAdd(regionZ, random.nextInt(spacing - separation));
#endif
	if (originalX != regionX || originalZ != regionZ)
		return false;

	return worldObj->getWorldChunkManager()->areBiomesViable(
		JavaArithmetic::intAdd(JavaArithmetic::intMul(originalX, 16), 8),
		JavaArithmetic::intAdd(JavaArithmetic::intMul(originalZ, 16), 8), 0, villageSpawnBiomes);
}

StructureStart *MapGenVillage::getStructureStart(int_t chunkX, int_t chunkZ)
{
	return new StructureVillageStart(worldObj, rand, chunkX, chunkZ, terrainType);
}
