#pragma once

#include <cstdint>
#include <vector>

#include "java/Type.h"

class World;
class WorldChunkManager;

// OptiCraft ravines: the simplified generator's (new worlds, user request),
// the same blocks on the plain DS and the DSi. Java 1.2.5's ravine -- a source
// column in 50 starts one, a walk of a few dozen steps whose ellipses are 3
// times taller than wide, with a rough wall profile per height -- in Q16
// integers: no soft-float anywhere, and every quantity is an integer function
// of the world seed, so both consoles (and every chunk) agree.
//
// Shorter than Java's (60-80 steps over a 6-chunk source radius, Java: 84-112
// over 8): a third fewer source columns to look at per chunk.
//
// Each ravine's walk is done once and kept (a few kept, least recently used
// replaced): the chunks it crosses replay its steps. A chunk with no ravine
// near it costs the source-column draws and one bounding-box test each.
class DsiRavines
{
public:
	static constexpr int kSourceRadius = 6;

	// Carves into `blocks` (16 x 16 x 128, index (x * 16 + z) * 128 + y) the
	// ravines that reach chunk (chunkX, chunkZ). Resumable: `cursor` 0 starts a
	// chunk; true once done. budgetUs > 0 bounds one call (at least one source
	// column is handled per call).
	bool generateStep(World *world, WorldChunkManager *biomes, int_t chunkX, int_t chunkZ, byte_t *blocks,
	                  int_t &cursor, long long budgetUs);

private:
	struct Step
	{
		std::int32_t x, y, z;   // Q16, x/z relative to the source column's block origin
		std::int32_t hr, vr;    // horizontal and vertical radius, Q16
		std::int16_t remaining; // endStep - step
	};
	struct Path
	{
		bool valid = false;
		unsigned lastUse = 0;
		int_t sourceX = 0, sourceZ = 0;
		std::int32_t maxReachQ16 = 0;          // width + 18, Q16 (the walk's stop test)
		int_t minX = 0, maxX = -1, minZ = 0, maxZ = -1; // blocks any step can touch (absolute)
		std::uint32_t shapeQ16[128];           // the wall profile per height, Q16 (1 .. 4)
		std::vector<Step> steps;               // the steps that carve (not the skipped ones)
	};
	// A ravine's source column and the blocks its walk can touch, without its
	// steps: most chunks are answered from these alone.
	struct Bounds
	{
		int_t sourceX, sourceZ;
		int_t minX, maxX, minZ, maxZ; // minX > maxX: a walk with no carving step
		bool valid;
	};

	void prepareSeeds(World *world);
	long_t sourceSeed(int_t sourceX, int_t sourceZ) const;
	const Path *pathFor(int_t sourceX, int_t sourceZ);
	const Bounds *boundsFor(int_t sourceX, int_t sourceZ);
	bool walk(int_t sourceX, int_t sourceZ, Path &path);
	// Carves the path's steps from firstStep on into the chunk; past deadlineUs
	// (0: none) it stops between two steps and returns the next one, else -1.
	int_t carve(const Path &path, WorldChunkManager *biomes, int_t chunkX, int_t chunkZ, byte_t *blocks,
	            int_t firstStep, unsigned long long deadlineUs) const;

	bool seedsValid = false;
	long_t worldSeed = 0, xMultiplier = 0, zMultiplier = 0;
	unsigned clock = 0;
#if defined(DSI_NTR_BUILD)
	static constexpr int kPaths = 3;
	static constexpr int kBounds = 32;
#else
	static constexpr int kPaths = 8;
	static constexpr int kBounds = 64;
#endif
	Path paths[kPaths];
	Bounds bounds[kBounds] = {};
};
