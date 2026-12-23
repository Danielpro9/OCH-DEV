#pragma once

#include <vector>

#include "MapGenStructure.h"

class BiomeGenBase;

// net.minecraft.src.MapGenVillage
class MapGenVillage : public MapGenStructure
{
public:
	explicit MapGenVillage(int_t terrainType);

	static std::vector<BiomeGenBase *> villageSpawnBiomes;

protected:
	bool projectDecorationReservationToAreaHeight() const override { return true; }
	bool canSpawnStructureAtCoords(int_t chunkX, int_t chunkZ) override;
	StructureStart *getStructureStart(int_t chunkX, int_t chunkZ) override;

private:
	const int_t terrainType;
#if defined(DSI_PLATFORM)
	// The region canSpawnStructureAtCoords() worked out last: its village
	// chunk and the state the world's Random was left in.
	struct RegionMemo
	{
		bool valid = false;
		int_t regionX = 0, regionZ = 0;
		int_t chunkX = 0, chunkZ = 0;
		long_t worldSeed = 0;
		long_t randState = 0;
	};
	RegionMemo regionMemo;
#endif
};
