#pragma once

#include <vector>

#include "MapGenBase.h"
#include "platform/PlatformTuning.h"

#if PLATFORM_FLOAT_CAVE_GENERATION
using MapGenCaveReal = float;
#else
using MapGenCaveReal = double;
#endif

// net.minecraft.src.MapGenCaves
class MapGenCaves : public MapGenBase
{
public:
    MapGenCaves();

    // Time-sliced sweep: the random draws that decide where caves start and
    // how they go are taken a few source columns at a time and turned into a
    // list of tunnel jobs; the jobs, which are where the milliseconds go (a
    // single call used to run 25-146ms on a DSi), are then carved one at a
    // time until about budgetUs has passed. The draws and the carving order
    // are exactly the ones generateRange() makes -- a tunnel only reads its
    // own Random(seed) and writes blocks[], never the shared rand -- so the
    // result is bit-identical. A call with cursor == 0 starts over.
    bool generateRangeTimed(World *world, int_t chunkX, int_t chunkZ, byte_t blocks[],
                            int_t &cursor, int_t sourceBudget, long long budgetUs) override;

protected:
    void generateChunk(World *world, int_t sourceChunkX, int_t sourceChunkZ,
                       int_t targetChunkX, int_t targetChunkZ, byte_t blocks[]) override;

private:
    struct CaveJob
    {
        long_t seed;
        MapGenCaveReal x, y, z;
        float width, yaw, pitch;
        int_t startStep, endStep;
        MapGenCaveReal verticalScale;
    };
    // While true, generateChunk() queues its tunnels in pendingJobs instead of
    // carving them (see generateRangeTimed()).
    bool planOnly = false;
    std::vector<CaveJob> pendingJobs;
    std::size_t nextJob = 0;

    void generateLargeCaveNode(long_t seed, int_t chunkX, int_t chunkZ, byte_t blocks[],
                               MapGenCaveReal x, MapGenCaveReal y, MapGenCaveReal z);
    void generateCaveNode(long_t seed, int_t chunkX, int_t chunkZ, byte_t blocks[],
                          MapGenCaveReal x, MapGenCaveReal y, MapGenCaveReal z,
                          float width, float yaw, float pitch, int_t startStep,
                          int_t endStep, MapGenCaveReal verticalScale);
};
