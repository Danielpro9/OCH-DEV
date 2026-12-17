#include "WorldGenProfile.h"

#include "MathHelper.h"
#include "WorldInfo.h"
#include "platform/Log.h"

namespace
{
#if PLATFORM_RUNTIME_JAVA_TERRAIN
int g_terrainGenerator = WorldGenProfile::kSimplifiedLegacy;
#endif
int g_scopeDepth = 0;
} // namespace

namespace WorldGenProfile
{
#if defined(DSI_NTR_BUILD)
bool g_ntrBreezeTerrain = false;
#endif
#if !defined(DSI_NTR_BUILD)
int terrainGenerator()
{
#if PLATFORM_RUNTIME_JAVA_TERRAIN
	return g_terrainGenerator;
#else
	return PLATFORM_USE_HEIGHTMAP_TERRAIN ? kSimplifiedLegacy : kJava;
#endif
}

bool javaTerrain()
{
	const int generator = terrainGenerator();
	return generator == kJava
#if defined(DSI_BETA_TERRAIN)
		|| generator == kBeta
#endif
		;
}

#if defined(DSI_BETA_TERRAIN)
bool betaTerrain()
{
	return terrainGenerator() == kBeta;
}
#endif
#endif

void setTerrainGenerator(int generator)
{
#if defined(DSI_NTR_BUILD)
	// Plain DS: Breeze, or the simplified generator as it always was there
	// whatever else a save says (a Java world would otherwise build Java's
	// 256 KB sine table); see WorldGenProfile.h.
	const bool breeze = generator == kBreeze;
	if (breeze != g_ntrBreezeTerrain)
		MC_LOG_INFO("worldgen", "overworld generator: %s\n", breeze ? "Breeze" : "simplified");
	g_ntrBreezeTerrain = breeze;
#elif PLATFORM_RUNTIME_JAVA_TERRAIN
	if (generator != kJava && generator != kSimplified && generator != kBreeze
#if defined(DSI_BETA_TERRAIN)
		&& generator != kBeta
#endif
		)
		generator = kSimplifiedLegacy;
	if (generator != g_terrainGenerator)
		MC_LOG_INFO("worldgen", "overworld generator: %s\n",
			generator == kJava ? "Java 1.2.5" : (generator == kSimplified ? "simplified" :
			(generator == kSimplifiedLegacy ? "simplified (legacy)" : (generator == kBreeze ? "Breeze" : "Beta 1.7.3"))));
	g_terrainGenerator = generator;
	// Java and Beta worlds steer caves, ravines and ore veins by Java's sine
	// table; build it now, on the loading screen, rather than in the first
	// generation step.
	if (generator == kJava || generator == kBeta)
		MathHelper::prepareJavaSinTable();
#else
	(void)generator;
#endif
}

void applyWorldInfo(const WorldInfo *info, int_t dimension)
{
	if (info == nullptr)
		return;
	const int generator = info->getTerrainGenerator();
	setTerrainGenerator(dimension != 0 && (generator == kJava
#if defined(DSI_BETA_TERRAIN)
		|| generator == kBeta
#endif
		) ? kSimplified : generator);
}

GenerationScope::GenerationScope()
	: active(javaTerrain())
{
	if (active && g_scopeDepth++ == 0)
		MathHelper::setJavaSinTable(true);
}

GenerationScope::~GenerationScope()
{
	if (active && --g_scopeDepth == 0)
		MathHelper::setJavaSinTable(false);
}
} // namespace WorldGenProfile

#if PLATFORM_RUNTIME_JAVA_TERRAIN
// Read by the tuning macros (dsi/tuning/DsiWorldTuning.h) that differ between
// the two generators: populate counts, cave radius, ravines, lakes.
// Beta 1.7.3 worlds count as Java ones here: Java's cave radius, budgets,
// the 3x3 preload and the 30 FPS lock (no "Unlock 60 FPS").
extern "C" int dsiJavaTerrain(void)
{
	return (g_terrainGenerator == WorldGenProfile::kJava || g_terrainGenerator == WorldGenProfile::kBeta) ? 1 : 0;
}

// MapGenCaves: every world but the legacy simplified ones carves its caves in
// fixed point (faster, a block off Java's float shapes here and there).
// Breeze worlds: the cave source radius (DsiWorldTuning.h) and the ore veins.
extern "C" int dsiBreezeTerrain(void)
{
	return WorldGenProfile::breezeTerrain() ? 1 : 0;
}

extern "C" int dsiFixedCaves(void)
{
#if defined(DSI_NTR_BUILD)
	// The plain DS had no caves before: every world's are new, in integers.
	return 1;
#else
	return g_terrainGenerator != WorldGenProfile::kSimplifiedLegacy ? 1 : 0;
#endif
}
#endif
