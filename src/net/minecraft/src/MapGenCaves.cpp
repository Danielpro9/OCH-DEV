#include "MapGenCaves.h"

#include "BiomeGenBase.h"
#include "Block.h"
#include "BlockGrass.h"
#include "MathHelper.h"
#include "World.h"
#include "WorldChunkManager.h"
#include "java/Arithmetic.h"
#include "platform/PlatformCompat.h"
#include "platform/PlatformTuning.h"

#include <cmath>

namespace
{
using CaveReal = MapGenCaveReal;
constexpr float PI_F = 3.14159265358979323846f;

#if PLATFORM_FLOAT_CAVE_GENERATION
static inline int_t caveFloor(CaveReal value)
{
    return MathHelper::floor_float(value);
}
#else
static inline int_t caveFloor(CaveReal value)
{
    return MathHelper::floor_double(value);
}
#endif

template <typename T>
static inline CaveReal caveReal(T value)
{
    return static_cast<CaveReal>(value);
}
}

MapGenCaves::MapGenCaves()
{
}

// One node's carve into the target chunk: the water scan of its box, then the
// ellipsoid. False when the box holds water (nothing carved), which the node
// loops treat as `continue`.
bool MapGenCaves::carveCaveNode(int_t chunkX, int_t chunkZ, byte_t blocks[], CaveReal x, CaveReal y,
                                CaveReal z, CaveReal horizontalRadius, CaveReal verticalRadius)
{
    const int_t chunkBlockX = JavaArithmetic::intMul(chunkX, 16);
    const int_t chunkBlockZ = JavaArithmetic::intMul(chunkZ, 16);
    int_t minX = JavaArithmetic::intSub(
        JavaArithmetic::intSub(caveFloor(x - horizontalRadius), chunkBlockX), 1);
    int_t maxX = JavaArithmetic::intAdd(
        JavaArithmetic::intSub(caveFloor(x + horizontalRadius), chunkBlockX), 1);
    int_t minY = JavaArithmetic::intSub(caveFloor(y - verticalRadius), 1);
    int_t maxY = JavaArithmetic::intAdd(caveFloor(y + verticalRadius), 1);
    int_t minZ = JavaArithmetic::intSub(
        JavaArithmetic::intSub(caveFloor(z - horizontalRadius), chunkBlockZ), 1);
    int_t maxZ = JavaArithmetic::intAdd(
        JavaArithmetic::intSub(caveFloor(z + horizontalRadius), chunkBlockZ), 1);

    if (minX < 0) minX = 0;
    if (maxX > 16) maxX = 16;
    if (minY < 1) minY = 1;
    if (maxY > 120) maxY = 120;
    if (minZ < 0) minZ = 0;
    if (maxZ > 16) maxZ = 16;

    bool hitWater = false;
    for (int_t localX = minX; !hitWater && localX < maxX; ++localX)
    {
        for (int_t localZ = minZ; !hitWater && localZ < maxZ; ++localZ)
        {
            for (int_t localY = maxY + 1; !hitWater && localY >= minY - 1; --localY)
            {
                const int_t index = (localX * 16 + localZ) * 128 + localY;
                if (localY >= 0 && localY < 128)
                {
                    if (blocks[index] == Block::waterMoving->blockID ||
                        blocks[index] == Block::waterStill->blockID)
                    {
                        hitWater = true;
                    }

                    if (localY != minY - 1 && localX != minX && localX != maxX - 1 &&
                        localZ != minZ && localZ != maxZ - 1)
                    {
                        localY = minY;
                    }
                }
            }
        }
    }

    if (hitWater)
        return false;

#if PLATFORM_DSI
    // Same voxels as the generic loop below, found with one sqrt per
    // (x, z) column instead of a division and three multiplications per
    // voxel -- soft-float on this CPU, which made one cave node 20-35 ms
    // (log e68b7599: "generation step (Caves)" 19 times, avg 26 ms).
    // For a column with x/z terms nx2/nz2, a voxel is inside when
    // (y' - y)^2 / verticalRadius^2 < 1 - nx2 - nz2 and y' - y > -0.7 *
    // verticalRadius (y' = the voxel centre), so the voxels of the column
    // are one contiguous run. Checked against the generic loop on 200k
    // random spheres over mixed stone/dirt/grass columns: identical
    // except for 6 voxels in 3 of them, all on the sphere's exact
    // boundary (float rounding of the same test).
    const CaveReal inverseHorizontalRadius = caveReal(1.0) / horizontalRadius;
    const CaveReal flatBottom = y - verticalRadius * caveReal(0.7);
    for (int_t localX = minX; localX < maxX; ++localX)
    {
        const CaveReal normalizedX =
            (caveReal(JavaArithmetic::intAdd(localX, chunkBlockX)) +
             caveReal(0.5) - x) * inverseHorizontalRadius;
        const CaveReal normalizedXSquared = normalizedX * normalizedX;

        for (int_t localZ = minZ; localZ < maxZ; ++localZ)
        {
            const CaveReal normalizedZ =
                (caveReal(JavaArithmetic::intAdd(localZ, chunkBlockZ)) +
                 caveReal(0.5) - z) * inverseHorizontalRadius;
            const CaveReal remaining = caveReal(1.0) - normalizedXSquared - normalizedZ * normalizedZ;
            if (remaining <= caveReal(0.0))
                continue;

            const CaveReal halfHeight = static_cast<CaveReal>(std::sqrt(static_cast<float>(remaining))) * verticalRadius;
            CaveReal bottom = y - halfHeight;
            if (bottom < flatBottom)
                bottom = flatBottom;
            int_t topY = caveFloor(y + halfHeight - caveReal(0.5));
            if (topY > maxY - 1)
                topY = maxY - 1;
            int_t bottomY = JavaArithmetic::intAdd(caveFloor(bottom - caveReal(0.5)), 1);
            if (bottomY < minY)
                bottomY = minY;
            if (topY < bottomY)
                continue;

            // The generic loop reads one block above the voxel it tests
            // (its index starts at maxY while localY starts at maxY - 1);
            // kept as it is so the carved shape does not move.
            int_t index = (localX * 16 + localZ) * 128 + topY + 1;
            bool removedGrass = false;
            for (int_t localY = topY; localY >= bottomY; --localY)
            {
                const byte_t blockId = blocks[index];
                if (blockId == Block::grass->blockID)
                    removedGrass = true;

                if (blockId == Block::stone->blockID || blockId == Block::dirt->blockID ||
                    blockId == Block::grass->blockID)
                {
                    if (localY < 10)
                    {
                        blocks[index] = static_cast<byte_t>(Block::lavaMoving->blockID);
                    }
                    else
                    {
                        blocks[index] = 0;
                        if (removedGrass && blocks[index - 1] == Block::dirt->blockID)
                        {
                            BiomeGenBase *biome = getWorldChunkManager()->getBiomeGenAt(
                                JavaArithmetic::intAdd(localX, chunkBlockX),
                                JavaArithmetic::intAdd(localZ, chunkBlockZ));
                            blocks[index - 1] = biome != nullptr ? biome->topBlock :
                                static_cast<byte_t>(Block::grass->blockID);
                        }
                    }
                }
                --index;
            }
        }
    }
#else
    for (int_t localX = minX; localX < maxX; ++localX)
    {
        const CaveReal normalizedX =
            (caveReal(JavaArithmetic::intAdd(localX, chunkBlockX)) +
             caveReal(0.5) - x) / horizontalRadius;
        const CaveReal normalizedXSquared = normalizedX * normalizedX;

        for (int_t localZ = minZ; localZ < maxZ; ++localZ)
        {
            const CaveReal normalizedZ =
                (caveReal(JavaArithmetic::intAdd(localZ, chunkBlockZ)) +
                 caveReal(0.5) - z) / horizontalRadius;
            const CaveReal normalizedZSquared = normalizedZ * normalizedZ;
            int_t index = (localX * 16 + localZ) * 128 + maxY;
            bool removedGrass = false;

            if (normalizedXSquared + normalizedZSquared >= caveReal(1.0))
                continue;

            for (int_t localY = maxY - 1; localY >= minY; --localY)
            {
                const CaveReal normalizedY = (caveReal(localY) + caveReal(0.5) - y) / verticalRadius;
                if (normalizedY > caveReal(-0.7) &&
                    normalizedXSquared + normalizedY * normalizedY +
                        normalizedZSquared < caveReal(1.0))
                {
                    const byte_t blockId = blocks[index];
                    if (blockId == Block::grass->blockID)
                        removedGrass = true;

                    if (blockId == Block::stone->blockID || blockId == Block::dirt->blockID ||
                        blockId == Block::grass->blockID)
                    {
                        if (localY < 10)
                        {
                            blocks[index] = static_cast<byte_t>(Block::lavaMoving->blockID);
                        }
                        else
                        {
                            blocks[index] = 0;
                            if (removedGrass && blocks[index - 1] == Block::dirt->blockID)
                            {
                                BiomeGenBase *biome = getWorldChunkManager()->getBiomeGenAt(
                                    JavaArithmetic::intAdd(localX, chunkBlockX),
                                    JavaArithmetic::intAdd(localZ, chunkBlockZ));
                                blocks[index - 1] = biome != nullptr ? biome->topBlock :
                                    static_cast<byte_t>(Block::grass->blockID);
                            }
                        }
                    }
                }
                --index;
            }
        }
    }

#endif
    return true;
}

void MapGenCaves::generateLargeCaveNode(long_t seed, int_t chunkX, int_t chunkZ,
                                        byte_t blocks[], CaveReal x, CaveReal y, CaveReal z)
{
    generateCaveNode(seed, chunkX, chunkZ, blocks, x, y, z,
                     1.0f + rand.nextFloat() * 6.0f, 0.0f, 0.0f,
                     -1, -1, caveReal(0.5));
}

void MapGenCaves::generateCaveNode(long_t seed, int_t chunkX, int_t chunkZ,
                                   byte_t blocks[], CaveReal x, CaveReal y, CaveReal z,
                                   float width, float yaw, float pitch, int_t startStep,
                                   int_t endStep, CaveReal verticalScale)
{
    const int_t chunkBlockX = JavaArithmetic::intMul(chunkX, 16);
    const int_t chunkBlockZ = JavaArithmetic::intMul(chunkZ, 16);
    const CaveReal chunkCenterX = caveReal(JavaArithmetic::intAdd(chunkBlockX, 8));
    const CaveReal chunkCenterZ = caveReal(JavaArithmetic::intAdd(chunkBlockZ, 8));
    float yawVelocity = 0.0f;
    float pitchVelocity = 0.0f;
    Random nodeRandom(seed);

    if (endStep <= 0)
    {
        const int_t maxSteps = JavaArithmetic::intSub(JavaArithmetic::intMul(range, 16), 16);
        endStep = JavaArithmetic::intSub(maxSteps, nodeRandom.nextInt(maxSteps / 4));
    }

    bool isLargeNode = false;
    if (startStep == -1)
    {
        startStep = endStep / 2;
        isLargeNode = true;
    }

    const int_t branchStep = nodeRandom.nextInt(endStep / 2) + endStep / 4;
    const bool gentlePitch = nodeRandom.nextInt(6) == 0;

    for (; startStep < endStep; ++startStep)
    {
        const CaveReal horizontalRadius = caveReal(1.5) + caveReal(
            MathHelper::sin(static_cast<float>(startStep) * PI_F /
                            static_cast<float>(endStep)) * width);
        const CaveReal verticalRadius = horizontalRadius * verticalScale;
        const float cosPitch = MathHelper::cos(pitch);
        const float sinPitch = MathHelper::sin(pitch);
        x += caveReal(MathHelper::cos(yaw) * cosPitch);
        y += caveReal(sinPitch);
        z += caveReal(MathHelper::sin(yaw) * cosPitch);

        pitch *= gentlePitch ? 0.92f : 0.7f;
        pitch += pitchVelocity * 0.1f;
        yaw += yawVelocity * 0.1f;
        pitchVelocity *= 0.9f;
        yawVelocity *= 0.75f;
        pitchVelocity += nodeRandom.nextFloatDifferenceTimesNextFloat() * 2.0f;
        yawVelocity += nodeRandom.nextFloatDifferenceTimesNextFloat() * 4.0f;

        if (!isLargeNode && startStep == branchStep && width > 1.0f && endStep > 0)
        {
            const long_t leftSeed = nodeRandom.nextLong();
            const float leftWidth = nodeRandom.nextFloat() * 0.5f + 0.5f;
            generateCaveNode(leftSeed, chunkX, chunkZ, blocks, x, y, z,
                             leftWidth, yaw - PI_F * 0.5f, pitch / 3.0f,
                             startStep, endStep, caveReal(1.0));

            const long_t rightSeed = nodeRandom.nextLong();
            const float rightWidth = nodeRandom.nextFloat() * 0.5f + 0.5f;
            generateCaveNode(rightSeed, chunkX, chunkZ, blocks, x, y, z,
                             rightWidth, yaw + PI_F * 0.5f, pitch / 3.0f,
                             startStep, endStep, caveReal(1.0));
            return;
        }

        if (!isLargeNode && nodeRandom.nextInt(4) == 0)
            continue;

        const CaveReal dx = x - chunkCenterX;
        const CaveReal dz = z - chunkCenterZ;
        const CaveReal remaining = caveReal(endStep - startStep);
        const CaveReal maxDistance = caveReal(width + 2.0f + 16.0f);
        if (dx * dx + dz * dz - remaining * remaining > maxDistance * maxDistance)
            return;

        if (x < chunkCenterX - caveReal(16.0) - horizontalRadius * caveReal(2.0) ||
            z < chunkCenterZ - caveReal(16.0) - horizontalRadius * caveReal(2.0) ||
            x > chunkCenterX + caveReal(16.0) + horizontalRadius * caveReal(2.0) ||
            z > chunkCenterZ + caveReal(16.0) + horizontalRadius * caveReal(2.0))
            continue;

        if (!carveCaveNode(chunkX, chunkZ, blocks, x, y, z, horizontalRadius, verticalRadius))
            continue;

        if (isLargeNode)
            break;
    }
}

void MapGenCaves::generateChunk(World *, int_t sourceChunkX, int_t sourceChunkZ,
                                int_t targetChunkX, int_t targetChunkZ, byte_t blocks[])
{
    int_t caveCount = rand.nextInt(rand.nextInt(rand.nextInt(40) + 1) + 1);
    if (rand.nextInt(PLATFORM_CAVE_RARITY) != 0)
        caveCount = 0;

    for (int_t caveIndex = 0; caveIndex < caveCount; ++caveIndex)
    {
        const CaveReal x = caveReal(JavaArithmetic::intAdd(
            JavaArithmetic::intMul(sourceChunkX, 16), rand.nextInt(16)));
        const CaveReal y = caveReal(rand.nextInt(rand.nextInt(120) + 8));
        const CaveReal z = caveReal(JavaArithmetic::intAdd(
            JavaArithmetic::intMul(sourceChunkZ, 16), rand.nextInt(16)));

        int_t nodeCount = 1;
        if (rand.nextInt(4) == 0)
        {
            const long_t largeSeed = rand.nextLong();
            if (planOnly)
            {
                // generateLargeCaveNode()'s own argument draw, taken here in
                // the same place in the sequence.
                const float largeWidth = 1.0f + rand.nextFloat() * 6.0f;
                pendingJobs.push_back(CaveJob{largeSeed, x, y, z, largeWidth, 0.0f, 0.0f,
                                              -1, -1, caveReal(0.5)});
            }
            else
            {
                generateLargeCaveNode(largeSeed, targetChunkX, targetChunkZ, blocks, x, y, z);
            }
            nodeCount += rand.nextInt(4);
        }

        for (int_t node = 0; node < nodeCount; ++node)
        {
            const float yaw = rand.nextFloat() * PI_F * 2.0f;
            const float pitch = (rand.nextFloat() - 0.5f) * 2.0f / 8.0f;
			const float widthBase = rand.nextFloat();
			float width = widthBase * 2.0f + rand.nextFloat();
            if (rand.nextInt(10) == 0)
                width *= rand.nextFloat() * rand.nextFloat() * 3.0f + 1.0f;

            const long_t seed = rand.nextLong();
            if (planOnly)
            {
                pendingJobs.push_back(CaveJob{seed, x, y, z, width, yaw, pitch, 0, 0, caveReal(1.0)});
                continue;
            }
            generateCaveNode(seed, targetChunkX, targetChunkZ, blocks, x, y, z,
                             width, yaw, pitch, 0, 0, caveReal(1.0));
        }
    }
}

#if PLATFORM_DSI
// Same walk as generateCaveNode() below with every target-dependent step
// removed: no reach test, no node box test, no carve. Draws, values and the
// order of everything else are copied from it, so each node record holds the
// exact x/y/z/radii that call computes for that step.
std::uint32_t MapGenCaves::recordCaveNode(CaveSourceRecord &record, long_t seed,
                                          CaveReal x, CaveReal y, CaveReal z,
                                          float width, float yaw, float pitch, int_t startStep,
                                          int_t endStep, CaveReal verticalScale)
{
    float yawVelocity = 0.0f;
    float pitchVelocity = 0.0f;
    Random nodeRandom(seed);

    if (endStep <= 0)
    {
        const int_t maxSteps = JavaArithmetic::intSub(JavaArithmetic::intMul(range, 16), 16);
        endStep = JavaArithmetic::intSub(maxSteps, nodeRandom.nextInt(maxSteps / 4));
    }

    bool isLargeNode = false;
    if (startStep == -1)
    {
        startStep = endStep / 2;
        isLargeNode = true;
    }

    const int_t branchStep = nodeRandom.nextInt(endStep / 2) + endStep / 4;
    const bool gentlePitch = nodeRandom.nextInt(6) == 0;

    const std::uint32_t index = static_cast<std::uint32_t>(record.segments.size());
    CaveSegmentRecord segment{};
    segment.width = width;
    segment.largeNode = isLargeNode;
    segment.hasChildren = false;
    segment.firstNode = static_cast<std::uint32_t>(record.nodes.size());
    record.segments.push_back(segment);

    bool branched = false;
    long_t leftSeed = 0;
    long_t rightSeed = 0;
    float leftWidth = 0.0f;
    float rightWidth = 0.0f;
    for (; startStep < endStep; ++startStep)
    {
        const CaveReal horizontalRadius = caveReal(1.5) + caveReal(
            MathHelper::sin(static_cast<float>(startStep) * PI_F /
                            static_cast<float>(endStep)) * width);
        const CaveReal verticalRadius = horizontalRadius * verticalScale;
        const float cosPitch = MathHelper::cos(pitch);
        const float sinPitch = MathHelper::sin(pitch);
        x += caveReal(MathHelper::cos(yaw) * cosPitch);
        y += caveReal(sinPitch);
        z += caveReal(MathHelper::sin(yaw) * cosPitch);

        pitch *= gentlePitch ? 0.92f : 0.7f;
        pitch += pitchVelocity * 0.1f;
        yaw += yawVelocity * 0.1f;
        pitchVelocity *= 0.9f;
        yawVelocity *= 0.75f;
        pitchVelocity += nodeRandom.nextFloatDifferenceTimesNextFloat() * 2.0f;
        yawVelocity += nodeRandom.nextFloatDifferenceTimesNextFloat() * 4.0f;

        if (!isLargeNode && startStep == branchStep && width > 1.0f && endStep > 0)
        {
            leftSeed = nodeRandom.nextLong();
            leftWidth = nodeRandom.nextFloat() * 0.5f + 0.5f;
            rightSeed = nodeRandom.nextLong();
            rightWidth = nodeRandom.nextFloat() * 0.5f + 0.5f;
            branched = true;
            break;
        }

        if (!isLargeNode && nodeRandom.nextInt(4) == 0)
            continue;

        record.nodes.push_back(CaveNodeRecord{x, y, z, horizontalRadius, verticalRadius,
                                              JavaArithmetic::intSub(endStep, startStep)});
    }

    record.segments[index].nodeCount =
        static_cast<std::uint32_t>(record.nodes.size()) - record.segments[index].firstNode;
    if (branched)
    {
        record.segments[index].hasChildren = true;
        recordCaveNode(record, leftSeed, x, y, z, leftWidth, yaw - PI_F * 0.5f, pitch / 3.0f,
                       startStep, endStep, caveReal(1.0));
        recordCaveNode(record, rightSeed, x, y, z, rightWidth, yaw + PI_F * 0.5f, pitch / 3.0f,
                       startStep, endStep, caveReal(1.0));
    }
    record.segments[index].subtreeEnd = static_cast<std::uint32_t>(record.segments.size());
    return index;
}

int MapGenCaves::sourceRecordFor(World *world, int_t sourceX, int_t sourceZ, long_t worldSeed)
{
    ++recordClock;
    int victim = -1;
    for (int i = 0; i < kCaveSourceRecords; ++i)
    {
        CaveSourceRecord &record = sourceRecords[i];
        if (record.valid && record.sourceX == sourceX && record.sourceZ == sourceZ)
        {
            record.lastUse = recordClock;
            record.sweep = sweepId;
            return i;
        }
    }
    // A free slot, else the least recently used one this sweep has not
    // planned from (its jobs may still be waiting to be replayed).
    for (int i = 0; i < kCaveSourceRecords; ++i)
    {
        const CaveSourceRecord &record = sourceRecords[i];
        if (!record.valid)
        {
            victim = i;
            break;
        }
        if (record.sweep == sweepId)
            continue;
        if (victim < 0 || record.lastUse < sourceRecords[victim].lastUse)
            victim = i;
    }

    CaveSourceRecord &record = sourceRecords[victim];
    record.segments.clear();
    record.nodes.clear();
    record.roots.clear();
    record.sourceX = sourceX;
    record.sourceZ = sourceZ;
    record.valid = true;
    record.lastUse = recordClock;
    record.sweep = sweepId;

    // The column's draws, exactly as a sweep takes them (generateChunk() in
    // plan mode only queues its tunnels).
    pendingJobs.clear();
    planOnly = true;
    rand.setSeed(sourceSeed(sourceX, sourceZ, worldSeed));
    generateChunk(world, sourceX, sourceZ, sourceX, sourceZ, nullptr);
    planOnly = false;
    for (const CaveJob &job : pendingJobs)
    {
        record.roots.push_back(recordCaveNode(record, job.seed, job.x, job.y, job.z, job.width,
                                              job.yaw, job.pitch, job.startStep, job.endStep,
                                              job.verticalScale));
    }
    pendingJobs.clear();

    // Subtree bounds, children (stored after their parent) first.
    const CaveReal margin = caveReal(8.0);
    for (std::size_t i = record.segments.size(); i-- > 0;)
    {
        CaveSegmentRecord &segment = record.segments[i];
        CaveReal minX = caveReal(1.0e30);
        CaveReal maxX = caveReal(-1.0e30);
        CaveReal minZ = caveReal(1.0e30);
        CaveReal maxZ = caveReal(-1.0e30);
        for (std::uint32_t n = 0; n < segment.nodeCount; ++n)
        {
            const CaveNodeRecord &node = record.nodes[segment.firstNode + n];
            const CaveReal reach = node.horizontalRadius * caveReal(2.0) + margin;
            if (node.x - reach < minX) minX = node.x - reach;
            if (node.x + reach > maxX) maxX = node.x + reach;
            if (node.z - reach < minZ) minZ = node.z - reach;
            if (node.z + reach > maxZ) maxZ = node.z + reach;
        }
        if (segment.hasChildren)
        {
            const std::uint32_t children[2] = {static_cast<std::uint32_t>(i + 1),
                                               record.segments[i + 1].subtreeEnd};
            for (std::uint32_t child : children)
            {
                const CaveSegmentRecord &c = record.segments[child];
                if (c.minX < minX) minX = c.minX;
                if (c.maxX > maxX) maxX = c.maxX;
                if (c.minZ < minZ) minZ = c.minZ;
                if (c.maxZ > maxZ) maxZ = c.maxZ;
            }
        }
        segment.minX = minX;
        segment.maxX = maxX;
        segment.minZ = minZ;
        segment.maxZ = maxZ;
    }
    return victim;
}

// generateCaveNode()'s target-dependent half, over a recorded segment: the
// same reach test (stop, children included), node box test (skip), carve
// (skip on water) and large-node stop, in the same order on the same values.
void MapGenCaves::replayCaveSegment(const CaveSourceRecord &record, std::uint32_t segmentIndex,
                                    int_t chunkX, int_t chunkZ, byte_t blocks[])
{
    const CaveSegmentRecord &segment = record.segments[segmentIndex];
    const int_t chunkBlockX = JavaArithmetic::intMul(chunkX, 16);
    const int_t chunkBlockZ = JavaArithmetic::intMul(chunkZ, 16);
    const CaveReal chunkCenterX = caveReal(JavaArithmetic::intAdd(chunkBlockX, 8));
    const CaveReal chunkCenterZ = caveReal(JavaArithmetic::intAdd(chunkBlockZ, 8));

    // No node of this subtree can pass the box test below for this target, so
    // none carves; what it would stop or skip does not matter.
    if (segment.maxX < chunkCenterX - caveReal(16.0) || segment.minX > chunkCenterX + caveReal(16.0) ||
        segment.maxZ < chunkCenterZ - caveReal(16.0) || segment.minZ > chunkCenterZ + caveReal(16.0))
        return;

    const CaveReal maxDistance = caveReal(segment.width + 2.0f + 16.0f);
    for (std::uint32_t n = 0; n < segment.nodeCount; ++n)
    {
        const CaveNodeRecord &node = record.nodes[segment.firstNode + n];
        const CaveReal x = node.x;
        const CaveReal z = node.z;
        const CaveReal horizontalRadius = node.horizontalRadius;

        const CaveReal dx = x - chunkCenterX;
        const CaveReal dz = z - chunkCenterZ;
        const CaveReal remaining = caveReal(node.remaining);
        if (dx * dx + dz * dz - remaining * remaining > maxDistance * maxDistance)
            return;

        if (x < chunkCenterX - caveReal(16.0) - horizontalRadius * caveReal(2.0) ||
            z < chunkCenterZ - caveReal(16.0) - horizontalRadius * caveReal(2.0) ||
            x > chunkCenterX + caveReal(16.0) + horizontalRadius * caveReal(2.0) ||
            z > chunkCenterZ + caveReal(16.0) + horizontalRadius * caveReal(2.0))
            continue;

        if (!carveCaveNode(chunkX, chunkZ, blocks, x, node.y, z, horizontalRadius, node.verticalRadius))
            continue;

        if (segment.largeNode)
            return;
    }

    if (segment.hasChildren)
    {
        replayCaveSegment(record, segmentIndex + 1, chunkX, chunkZ, blocks);
        replayCaveSegment(record, record.segments[segmentIndex + 1].subtreeEnd, chunkX, chunkZ, blocks);
    }
}

bool MapGenCaves::generateRangeTimed(World *world, int_t chunkX, int_t chunkZ, byte_t blocks[],
                                     int_t &cursor, int_t sourceBudget, long long budgetUs)
{
    const long_t worldSeed = prepareSourceSeeding(world);
    if (!recordsSeedValid || recordsSeed != worldSeed)
    {
        for (CaveSourceRecord &record : sourceRecords)
        {
            record.valid = false;
            record.segments.clear();
            record.nodes.clear();
            record.roots.clear();
        }
        recordsSeedValid = true;
        recordsSeed = worldSeed;
    }

    const int_t axis = JavaArithmetic::intAdd(JavaArithmetic::intMul(sourceRange, 2), 1);
    const int_t columnCount = JavaArithmetic::intMul(axis, axis);
    const int_t minSourceX = JavaArithmetic::intSub(chunkX, sourceRange);
    const int_t minSourceZ = JavaArithmetic::intSub(chunkZ, sourceRange);

    if (cursor <= 0)
    {
        // A fresh sweep (also a restarted one): drop any jobs of an abandoned one.
        cursor = 0;
        replayJobs.clear();
        nextJob = 0;
        ++sweepId;
    }

    while (nextJob >= replayJobs.size() && cursor < columnCount)
    {
        replayJobs.clear();
        nextJob = 0;
        int_t planned = 0;
        while (cursor < columnCount && (sourceBudget <= 0 || planned < sourceBudget))
        {
            const int_t sourceX = JavaArithmetic::intAdd(minSourceX, cursor / axis);
            const int_t sourceZ = JavaArithmetic::intAdd(minSourceZ, cursor % axis);
            const int source = sourceRecordFor(world, sourceX, sourceZ, worldSeed);
            for (std::uint32_t root : sourceRecords[source].roots)
                replayJobs.push_back(CaveReplayJob{static_cast<std::uint16_t>(source), root});
            cursor = JavaArithmetic::intAdd(cursor, 1);
            planned = JavaArithmetic::intAdd(planned, 1);
        }
    }

    // Replay jobs in order until the budget is spent; always at least one.
    const unsigned long long startUs = PlatformCompat::getMonotonicMicros();
    while (nextJob < replayJobs.size())
    {
        const CaveReplayJob &job = replayJobs[nextJob++];
        replayCaveSegment(sourceRecords[job.source], job.root, chunkX, chunkZ, blocks);
        if (budgetUs > 0 &&
            static_cast<long long>(PlatformCompat::getMonotonicMicros() - startUs) >= budgetUs)
            break;
    }

    const bool done = cursor >= columnCount && nextJob >= replayJobs.size();
    if (done)
    {
        replayJobs.clear();
        nextJob = 0;
    }
    return done;
}
#else
bool MapGenCaves::generateRangeTimed(World *world, int_t chunkX, int_t chunkZ, byte_t blocks[],
                                     int_t &cursor, int_t sourceBudget, long long budgetUs)
{
    const long_t worldSeed = prepareSourceSeeding(world);
    const int_t axis = JavaArithmetic::intAdd(JavaArithmetic::intMul(sourceRange, 2), 1);
    const int_t columnCount = JavaArithmetic::intMul(axis, axis);
    const int_t minSourceX = JavaArithmetic::intSub(chunkX, sourceRange);
    const int_t minSourceZ = JavaArithmetic::intSub(chunkZ, sourceRange);

    if (cursor <= 0)
    {
        // A fresh sweep (also a restarted one): drop any jobs of an abandoned one.
        cursor = 0;
        pendingJobs.clear();
        nextJob = 0;
    }

    // Plan source columns until there is something to carve. Planning is only
    // the random draws -- microseconds -- so a column without caves (most of
    // them) costs nothing worth yielding for.
    while (nextJob >= pendingJobs.size() && cursor < columnCount)
    {
        pendingJobs.clear();
        nextJob = 0;
        planOnly = true;
        int_t planned = 0;
        while (cursor < columnCount && (sourceBudget <= 0 || planned < sourceBudget))
        {
            const int_t sourceX = JavaArithmetic::intAdd(minSourceX, cursor / axis);
            const int_t sourceZ = JavaArithmetic::intAdd(minSourceZ, cursor % axis);
            rand.setSeed(sourceSeed(sourceX, sourceZ, worldSeed));
            generateChunk(world, sourceX, sourceZ, chunkX, chunkZ, blocks);
            cursor = JavaArithmetic::intAdd(cursor, 1);
            planned = JavaArithmetic::intAdd(planned, 1);
        }
        planOnly = false;
    }

    // Carve jobs in order until the budget is spent; always at least one.
    const unsigned long long startUs = PlatformCompat::getMonotonicMicros();
    while (nextJob < pendingJobs.size())
    {
        const CaveJob &job = pendingJobs[nextJob++];
        generateCaveNode(job.seed, chunkX, chunkZ, blocks, job.x, job.y, job.z, job.width,
                         job.yaw, job.pitch, job.startStep, job.endStep, job.verticalScale);
        if (budgetUs > 0 &&
            static_cast<long long>(PlatformCompat::getMonotonicMicros() - startUs) >= budgetUs)
            break;
    }

    const bool done = cursor >= columnCount && nextJob >= pendingJobs.size();
    if (done)
    {
        pendingJobs.clear();
        nextJob = 0;
    }
    return done;
}
#endif
