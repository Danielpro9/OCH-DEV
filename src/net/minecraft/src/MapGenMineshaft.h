#pragma once

#include "MapGenStructure.h"

class MineSurface;

// net.minecraft.src.MapGenMineshaft
class MapGenMineshaft : public MapGenStructure
{
public:
	// Breeze worlds: set while ChunkProviderGenerate::breezeV3Structures()
	// makes the starts, which then get a tunnel up to the surface.
	MineSurface *surface = nullptr;

protected:
	bool canSpawnStructureAtCoords(int_t chunkX, int_t chunkZ) override;
	StructureStart *getStructureStart(int_t chunkX, int_t chunkZ) override;
};
