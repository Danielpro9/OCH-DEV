#pragma once

#include "platform/PlatformTuning.h"
#include "java/Type.h"

class WorldInfo;

// Which overworld terrain generator the world being played uses. Chosen when the
// world is created (GuiCreateWorld, "Terrain generation") and saved in its
// level.dat as "OptiCraftTerrainGen":
//
//   kSimplifiedLegacy  worlds made before the option existed: the console
//                      heightmap generator exactly as it was (no seams where old
//                      chunks meet new ones).
//   kJava              Java Edition 1.2.5's own generator: 3D density terrain
//                      with overhangs, vanilla biome layers (rivers, beaches),
//                      caves at the full radius, ravines, lakes, dungeons and
//                      the vanilla decoration counts.
//   kSimplified        the heightmap generator for new worlds: the same terrain
//                      family as kSimplifiedLegacy with a lighter column noise.
//
// Only the builds that have a simplified generator (the heightmap path,
// PLATFORM_USE_HEIGHTMAP_TERRAIN) can switch at runtime; on the DSi it is
// PLATFORM_RUNTIME_JAVA_TERRAIN. Everywhere else the generator is always Java's.
namespace WorldGenProfile
{
enum : int
{
	kSimplifiedLegacy = 0,
	kJava = 1,
	kSimplified = 2,
	// Beta 1.7.3's own generator (DSI_BETA_TERRAIN builds only): climate
	// biomes, 3D density terrain, caves, Beta's populate. Runs on the Java
	// pipeline (javaTerrain() is true for it too); betaTerrain() tells it apart.
	kBeta = 3,
	// "Breeze" ("Brisa"): the simplified generator rebuilt for load speed, the
	// same on the DS and the DSi -- the light column noise, caves from a
	// 2-chunk source radius (shorter tunnels) and ore veins carved from a
	// quarter of the spheres (the same envelope, sizes and counts).
	kBreeze = 4
};

#if PLATFORM_DSI && PLATFORM_USE_HEIGHTMAP_TERRAIN
#define PLATFORM_RUNTIME_JAVA_TERRAIN 1
#else
#define PLATFORM_RUNTIME_JAVA_TERRAIN 0
#endif

// The generator a new world gets when nothing is chosen.
inline int defaultForNewWorlds()
{
	return PLATFORM_RUNTIME_JAVA_TERRAIN ? kSimplified : kJava;
}

#if defined(DSI_NTR_BUILD)
// Plain DS: the simplified generator as it always was there (whatever a save
// says) or Breeze, so every `if (javaTerrain())` branch is dead code the
// compiler drops from the image.
extern bool g_ntrBreezeTerrain;
inline int terrainGenerator() { return g_ntrBreezeTerrain ? kBreeze : kSimplifiedLegacy; }
inline constexpr bool javaTerrain() { return false; }
inline constexpr bool betaTerrain() { return false; }
#else
int terrainGenerator();
bool javaTerrain();
#if defined(DSI_BETA_TERRAIN)
bool betaTerrain();
#else
inline constexpr bool betaTerrain() { return false; }
#endif
#endif
// Breeze worlds (identical on both consoles).
inline bool breezeTerrain() { return terrainGenerator() == kBreeze; }
// The generators made with the option on the DSi (kSimplified) and Breeze:
// the light column noise and the OptiCraft caves.
inline bool opticraftLightTerrain()
{
	const int generator = terrainGenerator();
	return generator == kSimplified || generator == kBreeze;
}
// Set from the world's level.dat before its biome source and chunk provider
// are built (World's constructors).
void setTerrainGenerator(int generator);
// dimension: the world's (WorldProvider::worldType). The Nether and the End
// of a Java 1.2.5 world generate as in a simplified one -- the Java settings
// (cave radius 8, decoration counts) are for the overworld only.
void applyWorldInfo(const WorldInfo *info, int_t dimension = 0);

// While a Java-generator chunk is generated or populated: MathHelper::sin/cos
// answer with Java's own 65536-entry table values instead of the small table
// the console build keeps for gameplay (caves, ravines and ore veins steer by
// them). Nests; free outside Java worlds.
class GenerationScope
{
public:
	GenerationScope();
	~GenerationScope();
	GenerationScope(const GenerationScope &) = delete;
	GenerationScope &operator=(const GenerationScope &) = delete;

private:
	bool active;
};
} // namespace WorldGenProfile
