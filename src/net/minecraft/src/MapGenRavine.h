#pragma once

#include <cstdint>
#include <vector>
// DSi (not the plain DS, whose generator has no ravines): each ravine's path
// is walked once and replayed per chunk (MapGenRavine.cpp).
#if defined(DSI_PLATFORM) && !defined(DSI_NTR_BUILD)
#define DSI_RAVINE_PATH_CACHE 1
#else
#define DSI_RAVINE_PATH_CACHE 0
#endif

#include "MapGenBase.h"
#include "platform/PlatformTuning.h"

#if PLATFORM_FLOAT_CAVE_GENERATION
using MapGenRavineReal = float;
#else
using MapGenRavineReal = double;
#endif

// net.minecraft.src.MapGenRavine
class MapGenRavine : public MapGenBase
{
public:
    MapGenRavine();

protected:
    void generateChunk(World *world, int_t sourceChunkX, int_t sourceChunkZ,
                       int_t targetChunkX, int_t targetChunkZ, byte_t blocks[]) override;

private:
    void generateRavine(long_t seed, int_t chunkX, int_t chunkZ, byte_t blocks[],
                        MapGenRavineReal x, MapGenRavineReal y, MapGenRavineReal z, float width,
                        float yaw, float pitch, int_t startStep, int_t endStep,
                        MapGenRavineReal verticalScale);

    float ravineShape[1024];

#if DSI_RAVINE_PATH_CACHE
    enum class RavineStepResult { Stop, Skip, Carved };
    struct RavinePathStep
    {
        MapGenRavineReal x, y, z, horizontalRadius, verticalRadius;
        std::int16_t step;
        bool skip;
    };
    struct RavinePath
    {
        bool valid = false;
        bool javaSin = false;
        bool singleBranch = false;
        unsigned lastUse = 0;
        long_t seed = 0;
        int_t range = 0;
        int_t inStartStep = 0, inEndStep = 0, endStep = 0;
        MapGenRavineReal x0 = 0, y0 = 0, z0 = 0, verticalScale = 0;
        float width = 0, yaw0 = 0, pitch0 = 0;
        float shape[128];
        std::vector<RavinePathStep> steps;
        // Where a step could pass the box test at all: the chunk centres for
        // which some non-skipped step has x within 16 + 2 * radius (and z),
        // widened by two blocks against rounding. A target outside them can
        // carve nothing, so its replay ends at once (same blocks either way).
        int_t carveMinX = 0, carveMaxX = -1, carveMinZ = 0, carveMaxZ = -1;
    };
    // A ravine within reach of a chunk is walked by each of the up to 17x17
    // chunks around its source; a handful are near the player at a time.
    static constexpr int kRavinePaths = 32;
    RavinePath ravinePaths[kRavinePaths];
    unsigned ravinePathClock = 0;
    const RavinePath &ravinePathFor(long_t seed, MapGenRavineReal x, MapGenRavineReal y, MapGenRavineReal z,
        float width, float yaw, float pitch, int_t startStep, int_t endStep, MapGenRavineReal verticalScale);
    RavineStepResult carveRavineStep(int_t chunkX, int_t chunkZ, byte_t blocks[],
        MapGenRavineReal x, MapGenRavineReal y, MapGenRavineReal z, MapGenRavineReal horizontalRadius,
        MapGenRavineReal verticalRadius, float width, int_t endStep, int_t startStep, const float *shape);
#endif
};
