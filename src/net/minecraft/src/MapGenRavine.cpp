#include <cstdint>
#include "MapGenRavine.h"

#include "BiomeGenBase.h"
#include "Block.h"
#include "BlockGrass.h"
#include "MathHelper.h"
#include "World.h"
#include "WorldChunkManager.h"
#include "java/Arithmetic.h"
#include "java/Random.h"
#include "platform/PlatformCompat.h"

#include <cmath>
#include <cstring>

namespace
{
using RavineReal = MapGenRavineReal;
constexpr float PI_F = 3.14159265358979323846f;

#if PLATFORM_FLOAT_CAVE_GENERATION
static inline int_t ravineFloor(RavineReal value)
{
    return MathHelper::floor_float(value);
}
#else
static inline int_t ravineFloor(RavineReal value)
{
    return MathHelper::floor_double(value);
}
#endif

template <typename T>
static inline RavineReal ravineReal(T value)
{
    return static_cast<RavineReal>(value);
}

// v < 1 for the carve tests, whose values are sums of squares and products
// of them with the (positive) shape: never negative, never NaN. As a float
// that is its bit pattern below 1.0f's -- no soft-float compare call for
// each of the thousands of cells a step tests. Same answers.
static inline bool ravineBelowOne(RavineReal value)
{
    if constexpr (sizeof(RavineReal) == sizeof(std::uint32_t))
    {
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        return bits < 0x3f800000u;
    }
    else
        return value < ravineReal(1.0);
}

#if DSI_RAVINE_PATH_CACHE
static inline float ravineBitsToFloat(std::uint32_t bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

// random.nextFloat() * 0.25f + 0.75f without the two soft-float calls. The
// draw n / 2^24 times 0.25f is n / 2^26, exact; adding 0.75f rounds it to the
// float grid of [0.5, 1), steps of 2^-24: n / 4 rounded to nearest even on
// top of 0.75f's bits (n = 2^24 - 1 rounds up to 1.0f, which the carry into
// the exponent gives). The same draw, the same float.
static inline float ravineQuarterDraw(Random &random)
{
    const std::uint32_t n = static_cast<std::uint32_t>(random.next(24));
    return ravineBitsToFloat(0x3F400000u + ((n + 1u + ((n >> 2) & 1u)) >> 2));
}

// v * 0.5f: one off the exponent while the result stays a normal float (the
// multiply rounds nothing then); zero, subnormal and the smallest normals take
// the multiply.
static inline float ravineHalve(float v)
{
    std::uint32_t bits;
    std::memcpy(&bits, &v, sizeof(bits));
    const std::uint32_t exponent = bits & 0x7f800000u;
    if (exponent <= 0x00800000u || exponent == 0x7f800000u)
        return v * 0.5f;
    return ravineBitsToFloat(bits - 0x00800000u);
}
#endif

// floor(f * 2^fracBits) for a finite float f >= 0 below 2^(39 - fracBits),
// from its bits: no soft-float call.
static inline std::uint64_t ravineFixedFloor(float f, int fracBits)
{
    std::uint32_t bits;
    std::memcpy(&bits, &f, sizeof(bits));
    const int exponent = static_cast<int>(bits >> 23);
    if (exponent == 0)
        return 0; // zero or below 2^-126: floors to 0 at any fracBits used here
    const std::uint64_t mantissa = (bits & 0x7fffffu) | 0x800000u;
    const int shift = exponent - 150 + fracBits;
    if (shift >= 0)
        return mantissa << shift;
    return shift > -64 ? mantissa >> -shift : 0u;
}

// One ravine cell row's float terms in fixed point, for ravineCellBelowOne().
struct RavineRowFixed
{
    std::uint32_t shapeQ28;    // shape, in [1, 4): exact (its ulp is at least 2^-23)
    std::uint32_t verticalQ32; // floor(vertical term * 2^32)
    std::uint8_t mode;         // 0 fixed test, 1 never below one, 2 float only
};

static inline RavineRowFixed ravineRowFixed(float shape, float verticalTerm)
{
    RavineRowFixed row{0u, 0u, 2u};
    std::uint32_t shapeBits, verticalBits;
    std::memcpy(&shapeBits, &shape, sizeof(shapeBits));
    std::memcpy(&verticalBits, &verticalTerm, sizeof(verticalBits));
    // Both are >= 0 and finite (a shape is (1 + a * b)^2, the vertical term
    // a square over 6); anything else keeps the float test.
    if ((shapeBits >> 31) != 0u || (verticalBits >> 31) != 0u || (verticalBits >> 23) == 0xffu)
        return row;
    if (verticalBits >= 0x3f800000u)
    {
        // Vertical term >= 1: the float sum of it and a product >= 0 is at
        // least 1 (rounding is monotonic), never below one.
        row.mode = 1u;
        return row;
    }
    if (shapeBits < 0x3f800000u || shapeBits >= 0x40800000u)
        return row; // shape outside [1, 4): keep the float test
    row.shapeQ28 = static_cast<std::uint32_t>(ravineFixedFloor(shape, 28));
    row.verticalQ32 = static_cast<std::uint32_t>(ravineFixedFloor(verticalTerm, 32));
    row.mode = 0u;
    return row;
}

// ravineBelowOne(h * shape + verticalTerm) for a column term h in [0, 1)
// (hQ32 = floor(h * 2^32)): decided in integers where the float answer is
// certain, else computed in float as before.
//
// P = h * shape + vertical (exact reals). The fixed value
// A = floor(hQ32 * shapeQ28 / 2^28) + verticalQ32 is below P * 2^32 by less
// than 6 units (h's truncation times shape < 4, the product's floor, the
// vertical term's floor). The float result F = fl(fl(h * shape) + vertical)
// is within 2^-24 * 4 + 2^-24 * 5 < 2^-20 of P (round to nearest: relative
// error at most 2^-24 per operation, values below 4 and 5). So
// A + 6 < 2^32 - 2^12 means F < 1, and A > 2^32 + 2^12 means F > 1.
static inline bool ravineCellBelowOne(std::uint32_t hQ32, const RavineRowFixed &row, float h, float shape,
                                      float verticalTerm)
{
    if (row.mode == 0u)
    {
        const std::uint64_t approx = ((static_cast<std::uint64_t>(hQ32) * row.shapeQ28) >> 28) + row.verticalQ32;
        if (approx + 6u < 0x100000000ull - 0x1000u)
            return true;
        if (approx > 0x100000000ull + 0x1000u)
            return false;
    }
    else if (row.mode == 1u)
        return false;
    return ravineBelowOne(h * shape + verticalTerm);
}
}

MapGenRavine::MapGenRavine()
{
    for (float &value : ravineShape)
        value = 1.0f;
}

#if DSI_RAVINE_PATH_CACHE
// One step of the walk below from the reach test on: what it does to the
// target chunk (stop the walk, skip the step, or carve).
MapGenRavine::RavineStepResult MapGenRavine::carveRavineStep(int_t chunkX, int_t chunkZ, byte_t blocks[],
    RavineReal x, RavineReal y, RavineReal z, RavineReal horizontalRadius, RavineReal verticalRadius,
    float width, int_t endStep, int_t startStep, const float *shape, int_t reachSquaredFloor)
{
    static_assert(sizeof(RavineReal) == sizeof(float), "ravineCellBelowOne() works on float terms");
    const int_t chunkBlockX = JavaArithmetic::intMul(chunkX, 16);
    const int_t chunkBlockZ = JavaArithmetic::intMul(chunkZ, 16);
    const int_t centerXi = JavaArithmetic::intAdd(chunkBlockX, 8);
    const int_t centerZi = JavaArithmetic::intAdd(chunkBlockZ, 8);
    const RavineReal centerX = ravineReal(centerXi);
    const RavineReal centerZ = ravineReal(centerZi);
        // The two early tests below, nearly always settled from the integer
        // parts of x, z and 2 * radius (7 of 10 calls end at one of them, ~20
        // soft-float calls each). Every float the expressions go through then
        // lies between two consecutive integers those give: each operation
        // rounds to nearest, which is monotonic, and the integers are exact
        // floats in this range. Where the bounds leave a test open (a step
        // right at the edge) it is the float expression, as before.
        int stop = -1, skip = -1;
        {
            const int_t a = JavaArithmetic::floorFloatBits(x) - centerXi;
            const int_t b = JavaArithmetic::floorFloatBits(z) - centerZi;
            const int_t s = endStep - startStep;
            std::uint32_t radiusBits;
            std::memcpy(&radiusBits, &horizontalRadius, sizeof(radiusBits));
            if (centerXi > -(1 << 22) && centerXi < (1 << 22) && centerZi > -(1 << 22) && centerZi < (1 << 22) &&
                a > -2048 && a < 2048 && b > -2048 && b < 2048 && s > -2048 && s < 2048 &&
                radiusBits >= 0x00800000u && radiusBits < 0x49000000u)
            {
                // dx = x - centre lies in [a, a + 1]: |dx| in [lo, hi].
                const int_t loX = a >= 0 ? a : -a - 1, hiX = a >= 0 ? a + 1 : -a;
                const int_t loZ = b >= 0 ? b : -b - 1, hiZ = b >= 0 ? b + 1 : -b;
                if (reachSquaredFloor >= 0)
                {
                    // dx*dx + dz*dz - s*s lies in [low, high]; > reach^2 is
                    // > its floor for an integer.
                    const int_t low = loX * loX + loZ * loZ - s * s;
                    const int_t high = hiX * hiX + hiZ * hiZ - s * s;
                    if (low > reachSquaredFloor)
                        stop = 1;
                    else if (high <= reachSquaredFloor)
                        stop = 0;
                }
                // centre -+ 16 -+ 2 * radius lies within one of the integers
                // around it (2 * radius: an exponent up, exact): with n = 16 +
                // floor(2 * radius), x < centre - 16 - 2r is certain for a <=
                // -n - 2 and impossible for a >= -n; x > centre + 16 + 2r is
                // certain for a >= n + 2 and impossible for a <= n - 1.
                const int_t n = 16 + JavaArithmetic::floorFloatBits(ravineBitsToFloat(radiusBits + 0x00800000u));
                const auto axis = [n](int_t d) -> int {
                    if (d <= -n - 2 || d >= n + 2)
                        return 1;
                    return (d >= -n && d <= n - 1) ? 0 : -1;
                };
                const int ax = axis(a), az = axis(b);
                skip = (ax == 1 || az == 1) ? 1 : (ax == 0 && az == 0) ? 0 : -1;
            }
        }
        if (stop < 0)
        {
            const RavineReal dx = x - centerX;
            const RavineReal dz = z - centerZ;
            const RavineReal stepsRemaining = ravineReal(endStep - startStep);
            const RavineReal maxReach = ravineReal(width + 2.0f + 16.0f);
            stop = dx * dx + dz * dz - stepsRemaining * stepsRemaining > maxReach * maxReach ? 1 : 0;
        }
        if (stop != 0)
            return RavineStepResult::Stop;

        if (skip < 0)
            skip = (x < centerX - ravineReal(16.0) - horizontalRadius * ravineReal(2.0) ||
                    z < centerZ - ravineReal(16.0) - horizontalRadius * ravineReal(2.0) ||
                    x > centerX + ravineReal(16.0) + horizontalRadius * ravineReal(2.0) ||
                    z > centerZ + ravineReal(16.0) + horizontalRadius * ravineReal(2.0)) ? 1 : 0;
        if (skip != 0)
            return RavineStepResult::Skip;

        int_t minX = JavaArithmetic::intSub(JavaArithmetic::intSub(ravineFloor(x - horizontalRadius), chunkBlockX), 1);
        int_t maxX = JavaArithmetic::intAdd(JavaArithmetic::intSub(ravineFloor(x + horizontalRadius), chunkBlockX), 1);
        int_t minY = JavaArithmetic::intSub(ravineFloor(y - verticalRadius), 1);
        int_t maxY = JavaArithmetic::intAdd(ravineFloor(y + verticalRadius), 1);
        int_t minZ = JavaArithmetic::intSub(JavaArithmetic::intSub(ravineFloor(z - horizontalRadius), chunkBlockZ), 1);
        int_t maxZ = JavaArithmetic::intAdd(JavaArithmetic::intSub(ravineFloor(z + horizontalRadius), chunkBlockZ), 1);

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
                        if (blocks[index] == static_cast<byte_t>(Block::waterMoving->blockID) ||
                            blocks[index] == static_cast<byte_t>(Block::waterStill->blockID))
                            hitWater = true;

                        if (localY != minY - 1 && localX != minX && localX != maxX - 1 &&
                            localZ != minZ && localZ != maxZ - 1)
                            localY = minY;
                    }
                }
            }
        }

        if (hitWater)
            return RavineStepResult::Skip;

        // The vertical term depends on y only, the z one on z only: worked out
        // once a step instead of once per cell or column (a soft-float divide
        // each; ravine steps of 70-163 ms in log 9025c4b6). Same operations,
        // same results.
        // Worked out on first use per row (the rows of a step that hold
        // stone, dirt or grass in a column within reach): the same expression.
        RavineReal verticalTermValue[128];
        RavineRowFixed rowFixed[128];
        std::uint32_t verticalTermReady[4] = {0u, 0u, 0u, 0u};
        auto verticalTermAt = [&](int_t localY) -> RavineReal
        {
            const std::uint32_t bit = 1u << (localY & 31);
            std::uint32_t &ready = verticalTermReady[localY >> 5];
            if ((ready & bit) == 0u)
            {
                const RavineReal normalizedY = (ravineReal(localY) + ravineReal(0.5) - y) / verticalRadius;
                verticalTermValue[localY] = normalizedY * normalizedY / ravineReal(6.0);
                rowFixed[localY] = ravineRowFixed(shape[localY], verticalTermValue[localY]);
                ready |= bit;
            }
            return verticalTermValue[localY];
        };
        RavineReal zSquared[16];
        for (int_t localZ = minZ; localZ < maxZ; ++localZ)
        {
            const RavineReal normalizedZ = (ravineReal(JavaArithmetic::intAdd(localZ, chunkBlockZ)) + ravineReal(0.5) - z) / horizontalRadius;
            zSquared[localZ] = normalizedZ * normalizedZ;
        }

        for (int_t localX = minX; localX < maxX; ++localX)
        {
            const RavineReal normalizedX = (ravineReal(JavaArithmetic::intAdd(localX, chunkBlockX)) + ravineReal(0.5) - x) / horizontalRadius;
            const RavineReal normalizedXSquared = normalizedX * normalizedX;
            for (int_t localZ = minZ; localZ < maxZ; ++localZ)
            {
                const RavineReal horizontalDistanceSquared =
                    normalizedXSquared + zSquared[localZ];
                int_t index = (localX * 16 + localZ) * 128 + maxY;
                bool removedGrass = false;

                if (!ravineBelowOne(horizontalDistanceSquared))
                    continue;
                const std::uint32_t horizontalQ32 =
                    static_cast<std::uint32_t>(ravineFixedFloor(horizontalDistanceSquared, 32));

                for (int_t localY = maxY - 1; localY >= minY; --localY)
                {
                    // Only stone, dirt and grass are touched (grass also marks
                    // removedGrass): any other block skips the soft-float cell
                    // test, whose answer would change nothing there.
                    const byte_t block = blocks[index];
                    if ((block == static_cast<byte_t>(Block::stone->blockID) ||
                         block == static_cast<byte_t>(Block::dirt->blockID) ||
                         block == static_cast<byte_t>(Block::grass->blockID)) &&
                        [&]() {
                            // The vertical term first, as the expression did
                            // (it also fills the row's fixed terms).
                            const RavineReal verticalTerm = verticalTermAt(localY);
                            return ravineCellBelowOne(horizontalQ32, rowFixed[localY], horizontalDistanceSquared,
                                                      shape[localY], verticalTerm);
                        }())
                    {
                        if (block == static_cast<byte_t>(Block::grass->blockID))
                            removedGrass = true;

                        {
                            if (localY < 10)
                                blocks[index] = static_cast<byte_t>(Block::lavaMoving->blockID);
                            else
                            {
                                blocks[index] = 0;
                                if (removedGrass && index > 0 && blocks[index - 1] == static_cast<byte_t>(Block::dirt->blockID))
                                {
                                    BiomeGenBase *biome = getWorldChunkManager()->getBiomeGenAt(
                                        JavaArithmetic::intAdd(localX, chunkBlockX), JavaArithmetic::intAdd(localZ, chunkBlockZ));
                                    blocks[index - 1] = biome->topBlock;
                                }
                            }
                        }
                    }
                    --index;
                }
            }
        }

        return RavineStepResult::Carved;
}

// The walk of generateRavine() with every target-dependent part left out: the
// same draws, values and order, recorded per step. A ravine's path depends only
// on its seed and starting values (and on which sine table is active -- the
// Java one in Java worlds), never on the chunk it is carved into; every chunk
// within reach used to walk it again in soft float (Ravines: 7.1 s over a DSi
// Java session, single steps up to 93 ms, log 70b4d074).
const MapGenRavine::RavinePath &MapGenRavine::ravinePathFor(long_t seed, RavineReal x, RavineReal y, RavineReal z,
    float width, float yaw, float pitch, int_t startStep, int_t endStep, RavineReal verticalScale)
{
    const bool javaSin = MathHelper::javaSinTableActive();
    auto same = [](RavineReal a, RavineReal b) { return std::memcmp(&a, &b, sizeof(a)) == 0; };
    auto sameF = [](float a, float b) { return std::memcmp(&a, &b, sizeof(a)) == 0; };
    RavinePath *slot = nullptr;
    for (RavinePath &path : ravinePaths)
    {
        if (path.valid && path.seed == seed && path.javaSin == javaSin && path.range == range &&
            path.inStartStep == startStep && path.inEndStep == endStep &&
            same(path.x0, x) && same(path.y0, y) && same(path.z0, z) && same(path.verticalScale, verticalScale) &&
            sameF(path.width, width) && sameF(path.yaw0, yaw) && sameF(path.pitch0, pitch))
        {
            path.lastUse = ++ravinePathClock;
            return path;
        }
        if (slot == nullptr || !path.valid || (slot->valid && path.lastUse < slot->lastUse))
            slot = &path;
    }

    RavinePath &path = *slot;
    path.valid = true;
    path.lastUse = ++ravinePathClock;
    path.seed = seed;
    path.javaSin = javaSin;
    path.range = range;
    path.inStartStep = startStep;
    path.inEndStep = endStep;
    path.x0 = x; path.y0 = y; path.z0 = z;
    path.verticalScale = verticalScale;
    path.width = width; path.yaw0 = yaw; path.pitch0 = pitch;
    path.steps.clear();

    Random random(seed);
    float yawVelocity = 0.0f;
    float pitchVelocity = 0.0f;
    if (endStep <= 0)
    {
        const int_t maxSteps = JavaArithmetic::intSub(JavaArithmetic::intMul(range, 16), 16);
        endStep = maxSteps - random.nextInt(maxSteps / 4);
    }
    bool singleBranch = false;
    if (startStep == -1)
    {
        startStep = endStep / 2;
        singleBranch = true;
    }
    path.endStep = endStep;
    path.singleBranch = singleBranch;

    // The square is worked out when the shape changes (a third of the rows),
    // the product of the two draws rounded once as the float multiply does.
    float shapeSquared = 1.0f;
    for (int_t i = 0; i < 128; ++i)
    {
        if (i == 0 || random.nextInt(3) == 0)
        {
            const float shape = 1.0f + random.nextFloatProduct();
            shapeSquared = shape * shape;
        }
        path.shape[i] = shapeSquared;
    }
    {
        // carveRavineStep()'s reach test bound, floor((width + 2 + 16)^2) as
        // that expression rounds it; -1 when out of its integer range.
        const RavineReal maxReach = ravineReal(width + 2.0f + 16.0f);
        const RavineReal reachSquared = maxReach * maxReach;
        path.reachSquaredFloor = (reachSquared >= ravineReal(0.0) && reachSquared < ravineReal(4194304.0))
            ? ravineFloor(reachSquared) : -1;
    }

    if (endStep > startStep)
        path.steps.reserve(static_cast<std::size_t>(endStep - startStep));
    for (; startStep < endStep; ++startStep)
    {
        RavineReal horizontalRadius = ravineReal(1.5) + ravineReal(
            MathHelper::sin(static_cast<float>(startStep) * PI_F /
                            static_cast<float>(endStep)) * width);
        RavineReal verticalRadius = horizontalRadius * verticalScale;
        horizontalRadius *= ravineReal(ravineQuarterDraw(random));
        verticalRadius *= ravineReal(ravineQuarterDraw(random));

        // sin and cos of one angle share their table multiply; the halving and
        // the "* 2.0f" / "* 4.0f" of the velocity draws go into exponents.
        float sinPitch, cosPitch, sinYaw, cosYaw;
        MathHelper::sinCos(pitch, sinPitch, cosPitch);
        MathHelper::sinCos(yaw, sinYaw, cosYaw);
        x += ravineReal(cosYaw * cosPitch);
        y += ravineReal(sinPitch);
        z += ravineReal(sinYaw * cosPitch);
        pitch *= 0.7f;
        pitch += pitchVelocity * 0.05f;
        yaw += yawVelocity * 0.05f;
        pitchVelocity *= 0.8f;
        yawVelocity = ravineHalve(yawVelocity);
        pitchVelocity += random.nextFloatDifferenceTimesNextFloatPow2(1);
        yawVelocity += random.nextFloatDifferenceTimesNextFloatPow2(2);

        const bool skip = !singleBranch && random.nextInt(4) == 0;
        path.steps.push_back(RavinePathStep{x, y, z, horizontalRadius, verticalRadius,
            static_cast<std::int16_t>(startStep), skip});
    }

    bool any = false;
    for (const RavinePathStep &step : path.steps)
    {
        if (step.skip)
            continue;
        const int_t reach = ravineFloor(step.horizontalRadius * ravineReal(2.0)) + 16 + 2;
        const int_t lowX = ravineFloor(step.x) - reach, highX = ravineFloor(step.x) + reach + 1;
        const int_t lowZ = ravineFloor(step.z) - reach, highZ = ravineFloor(step.z) + reach + 1;
        if (!any || lowX < path.carveMinX) path.carveMinX = lowX;
        if (!any || highX > path.carveMaxX) path.carveMaxX = highX;
        if (!any || lowZ < path.carveMinZ) path.carveMinZ = lowZ;
        if (!any || highZ > path.carveMaxZ) path.carveMaxZ = highZ;
        any = true;
    }
    if (!any)
    {
        path.carveMinX = path.carveMinZ = 0;
        path.carveMaxX = path.carveMaxZ = -1;
    }
    return path;
}
#endif

void MapGenRavine::generateRavine(long_t seed, int_t chunkX, int_t chunkZ, byte_t blocks[],
                                   RavineReal x, RavineReal y, RavineReal z, float width,
                                   float yaw, float pitch, int_t startStep, int_t endStep,
                                   RavineReal verticalScale)
{
#if DSI_RAVINE_PATH_CACHE
    {
        const RavinePath &path = ravinePathFor(seed, x, y, z, width, yaw, pitch, startStep, endStep, verticalScale);
        const int_t centreX = JavaArithmetic::intAdd(JavaArithmetic::intMul(chunkX, 16), 8);
        const int_t centreZ = JavaArithmetic::intAdd(JavaArithmetic::intMul(chunkZ, 16), 8);
        if (centreX < path.carveMinX || centreX > path.carveMaxX ||
            centreZ < path.carveMinZ || centreZ > path.carveMaxZ)
            return;
        for (const RavinePathStep &step : path.steps)
        {
            if (step.skip)
                continue;
            const RavineStepResult result = carveRavineStep(chunkX, chunkZ, blocks, step.x, step.y, step.z,
                step.horizontalRadius, step.verticalRadius, width, path.endStep, step.step, path.shape,
                path.reachSquaredFloor);
            if (result == RavineStepResult::Stop)
                return;
            if (result == RavineStepResult::Carved && path.singleBranch)
                break;
        }
        return;
    }
#endif
    Random random(seed);
    const int_t chunkBlockX = JavaArithmetic::intMul(chunkX, 16);
    const int_t chunkBlockZ = JavaArithmetic::intMul(chunkZ, 16);
    const RavineReal centerX = ravineReal(JavaArithmetic::intAdd(chunkBlockX, 8));
    const RavineReal centerZ = ravineReal(JavaArithmetic::intAdd(chunkBlockZ, 8));
    float yawVelocity = 0.0f;
    float pitchVelocity = 0.0f;

    if (endStep <= 0)
    {
        const int_t maxSteps = JavaArithmetic::intSub(JavaArithmetic::intMul(range, 16), 16);
        endStep = maxSteps - random.nextInt(maxSteps / 4);
    }

    bool singleBranch = false;
    if (startStep == -1)
    {
        startStep = endStep / 2;
        singleBranch = true;
    }

    float shape = 1.0f;
    for (int_t i = 0; i < 128; ++i)
    {
        if (i == 0 || random.nextInt(3) == 0)
            shape = 1.0f + random.nextFloat() * random.nextFloat();
        ravineShape[i] = shape * shape;
    }

    for (; startStep < endStep; ++startStep)
    {
        RavineReal horizontalRadius = ravineReal(1.5) + ravineReal(
            MathHelper::sin(static_cast<float>(startStep) * PI_F /
                            static_cast<float>(endStep)) * width);
        RavineReal verticalRadius = horizontalRadius * verticalScale;
        horizontalRadius *= ravineReal(random.nextFloat()) * ravineReal(0.25) + ravineReal(0.75);
        verticalRadius *= ravineReal(random.nextFloat()) * ravineReal(0.25) + ravineReal(0.75);

        const float cosPitch = MathHelper::cos(pitch);
        const float sinPitch = MathHelper::sin(pitch);
        x += ravineReal(MathHelper::cos(yaw) * cosPitch);
        y += ravineReal(sinPitch);
        z += ravineReal(MathHelper::sin(yaw) * cosPitch);
        pitch *= 0.7f;
        pitch += pitchVelocity * 0.05f;
        yaw += yawVelocity * 0.05f;
        pitchVelocity *= 0.8f;
        yawVelocity *= 0.5f;
        pitchVelocity += random.nextFloatDifferenceTimesNextFloat() * 2.0f;
        yawVelocity += random.nextFloatDifferenceTimesNextFloat() * 4.0f;

        if (!singleBranch && random.nextInt(4) == 0)
            continue;

        const RavineReal dx = x - centerX;
        const RavineReal dz = z - centerZ;
        const RavineReal stepsRemaining = ravineReal(endStep - startStep);
        const RavineReal maxReach = ravineReal(width + 2.0f + 16.0f);
        if (dx * dx + dz * dz - stepsRemaining * stepsRemaining > maxReach * maxReach)
            return;

        if (x < centerX - ravineReal(16.0) - horizontalRadius * ravineReal(2.0) ||
            z < centerZ - ravineReal(16.0) - horizontalRadius * ravineReal(2.0) ||
            x > centerX + ravineReal(16.0) + horizontalRadius * ravineReal(2.0) ||
            z > centerZ + ravineReal(16.0) + horizontalRadius * ravineReal(2.0))
            continue;

        int_t minX = JavaArithmetic::intSub(JavaArithmetic::intSub(ravineFloor(x - horizontalRadius), chunkBlockX), 1);
        int_t maxX = JavaArithmetic::intAdd(JavaArithmetic::intSub(ravineFloor(x + horizontalRadius), chunkBlockX), 1);
        int_t minY = JavaArithmetic::intSub(ravineFloor(y - verticalRadius), 1);
        int_t maxY = JavaArithmetic::intAdd(ravineFloor(y + verticalRadius), 1);
        int_t minZ = JavaArithmetic::intSub(JavaArithmetic::intSub(ravineFloor(z - horizontalRadius), chunkBlockZ), 1);
        int_t maxZ = JavaArithmetic::intAdd(JavaArithmetic::intSub(ravineFloor(z + horizontalRadius), chunkBlockZ), 1);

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
                        if (blocks[index] == static_cast<byte_t>(Block::waterMoving->blockID) ||
                            blocks[index] == static_cast<byte_t>(Block::waterStill->blockID))
                            hitWater = true;

                        if (localY != minY - 1 && localX != minX && localX != maxX - 1 &&
                            localZ != minZ && localZ != maxZ - 1)
                            localY = minY;
                    }
                }
            }
        }

        if (hitWater)
            continue;

        // The vertical term depends on y only, the z one on z only: worked out
        // once a step instead of once per cell or column (a soft-float divide
        // each; ravine steps of 70-163 ms in log 9025c4b6). Same operations,
        // same results.
        // Worked out on first use per row (the rows of a step that hold
        // stone, dirt or grass in a column within reach): the same expression.
        RavineReal verticalTermValue[128];
        std::uint32_t verticalTermReady[4] = {0u, 0u, 0u, 0u};
        auto verticalTermAt = [&](int_t localY) -> RavineReal
        {
            const std::uint32_t bit = 1u << (localY & 31);
            std::uint32_t &ready = verticalTermReady[localY >> 5];
            if ((ready & bit) == 0u)
            {
                const RavineReal normalizedY = (ravineReal(localY) + ravineReal(0.5) - y) / verticalRadius;
                verticalTermValue[localY] = normalizedY * normalizedY / ravineReal(6.0);
                ready |= bit;
            }
            return verticalTermValue[localY];
        };
        RavineReal zSquared[16];
        for (int_t localZ = minZ; localZ < maxZ; ++localZ)
        {
            const RavineReal normalizedZ = (ravineReal(JavaArithmetic::intAdd(localZ, chunkBlockZ)) + ravineReal(0.5) - z) / horizontalRadius;
            zSquared[localZ] = normalizedZ * normalizedZ;
        }

        for (int_t localX = minX; localX < maxX; ++localX)
        {
            const RavineReal normalizedX = (ravineReal(JavaArithmetic::intAdd(localX, chunkBlockX)) + ravineReal(0.5) - x) / horizontalRadius;
            const RavineReal normalizedXSquared = normalizedX * normalizedX;
            for (int_t localZ = minZ; localZ < maxZ; ++localZ)
            {
                const RavineReal horizontalDistanceSquared =
                    normalizedXSquared + zSquared[localZ];
                int_t index = (localX * 16 + localZ) * 128 + maxY;
                bool removedGrass = false;

                if (!ravineBelowOne(horizontalDistanceSquared))
                    continue;

                for (int_t localY = maxY - 1; localY >= minY; --localY)
                {
                    // As in carveRavineStep(): only stone, dirt and grass get the test.
                    const byte_t block = blocks[index];
                    if ((block == static_cast<byte_t>(Block::stone->blockID) ||
                         block == static_cast<byte_t>(Block::dirt->blockID) ||
                         block == static_cast<byte_t>(Block::grass->blockID)) &&
                        horizontalDistanceSquared * ravineReal(ravineShape[localY]) +
                        verticalTermAt(localY) < ravineReal(1.0))
                    {
                        if (block == static_cast<byte_t>(Block::grass->blockID))
                            removedGrass = true;

                        {
                            if (localY < 10)
                                blocks[index] = static_cast<byte_t>(Block::lavaMoving->blockID);
                            else
                            {
                                blocks[index] = 0;
                                if (removedGrass && index > 0 && blocks[index - 1] == static_cast<byte_t>(Block::dirt->blockID))
                                {
                                    BiomeGenBase *biome = getWorldChunkManager()->getBiomeGenAt(
                                        JavaArithmetic::intAdd(localX, chunkBlockX), JavaArithmetic::intAdd(localZ, chunkBlockZ));
                                    blocks[index - 1] = biome->topBlock;
                                }
                            }
                        }
                    }
                    --index;
                }
            }
        }

        if (singleBranch)
            break;
    }
}

#if DSI_RAVINE_PATH_CACHE
bool MapGenRavine::generateRangeTimed(World *world, int_t chunkX, int_t chunkZ, byte_t blocks[],
                                      int_t &cursor, int_t sourceBudget, long long budgetUs)
{
    const long_t worldSeed = prepareSourceSeeding(world);
    const int_t axis = JavaArithmetic::intAdd(JavaArithmetic::intMul(sourceRange, 2), 1);
    const int_t columnCount = JavaArithmetic::intMul(axis, axis);
    const int_t minSourceX = JavaArithmetic::intSub(chunkX, sourceRange);
    const int_t minSourceZ = JavaArithmetic::intSub(chunkZ, sourceRange);
    if (cursor <= 0)
    {
        cursor = 0;
        ravineJob.active = false;
    }
    if (ravineJob.active && (ravineJob.chunkX != chunkX || ravineJob.chunkZ != chunkZ || ravineJob.cursor != cursor))
        ravineJob.active = false;

    const unsigned long long startUs = PlatformCompat::getMonotonicMicros();
    auto expired = [&]() {
        return budgetUs > 0 &&
            PlatformCompat::getMonotonicMicros() - startUs >= static_cast<unsigned long long>(budgetUs);
    };
    const int_t centreX = JavaArithmetic::intAdd(JavaArithmetic::intMul(chunkX, 16), 8);
    const int_t centreZ = JavaArithmetic::intAdd(JavaArithmetic::intMul(chunkZ, 16), 8);
    int_t generated = 0;
    // cursor / axis and cursor % axis as running counters (a library division
    // a column on the ARM9); cursor only ever moves on by one below.
    int_t cursorRow = cursor / axis;
    int_t cursorColumn = cursor - cursorRow * axis;
    auto advanceCursor = [&]() {
        cursor = JavaArithmetic::intAdd(cursor, 1);
        generated = JavaArithmetic::intAdd(generated, 1);
        if (++cursorColumn == axis)
        {
            cursorColumn = 0;
            ++cursorRow;
        }
    };
    while (cursor < columnCount)
    {
        if (!ravineJob.active)
        {
            if (sourceBudget > 0 && generated >= sourceBudget)
                break;
            // generateRange() + generateChunk(): the same draws in the same order.
            const int_t sourceX = JavaArithmetic::intAdd(minSourceX, cursorRow);
            const int_t sourceZ = JavaArithmetic::intAdd(minSourceZ, cursorColumn);
            rand.setSeed(sourceSeed(sourceX, sourceZ, worldSeed));
            if (rand.nextInt(50) != 0)
            {
                advanceCursor();
                continue;
            }
            RavineJob &job = ravineJob;
            job.x = ravineReal(JavaArithmetic::intAdd(JavaArithmetic::intMul(sourceX, 16), rand.nextInt(16)));
            job.y = ravineReal(rand.nextInt(rand.nextInt(40) + 8) + 20);
            job.z = ravineReal(JavaArithmetic::intAdd(JavaArithmetic::intMul(sourceZ, 16), rand.nextInt(16)));
            job.yaw = rand.nextFloat() * PI_F * 2.0f;
            job.pitch = (rand.nextFloat() - 0.5f) * 2.0f / 8.0f;
            const float widthBase = rand.nextFloat();
            job.width = (widthBase * 2.0f + rand.nextFloat()) * 2.0f;
            job.seed = rand.nextLong();
            job.chunkX = chunkX;
            job.chunkZ = chunkZ;
            job.cursor = cursor;
            job.nextStep = 0;
            job.active = true;
        }

        // generateRavine()'s replay, from job.nextStep.
        const RavinePath &path = ravinePathFor(ravineJob.seed, ravineJob.x, ravineJob.y, ravineJob.z, ravineJob.width,
            ravineJob.yaw, ravineJob.pitch, 0, 0, ravineReal(3.0));
        if (centreX >= path.carveMinX && centreX <= path.carveMaxX &&
            centreZ >= path.carveMinZ && centreZ <= path.carveMaxZ)
        {
            const std::size_t count = path.steps.size();
            std::size_t index = ravineJob.nextStep;
            for (; index < count; ++index)
            {
                if (index > ravineJob.nextStep && expired())
                {
                    ravineJob.nextStep = index; // go on from here next call
                    return false;
                }
                const RavinePathStep &step = path.steps[index];
                if (step.skip)
                    continue;
                const RavineStepResult result = carveRavineStep(chunkX, chunkZ, blocks, step.x, step.y, step.z,
                    step.horizontalRadius, step.verticalRadius, ravineJob.width, path.endStep, step.step, path.shape,
                    path.reachSquaredFloor);
                if (result == RavineStepResult::Stop)
                    break;
                if (result == RavineStepResult::Carved && path.singleBranch)
                    break;
            }
        }
        ravineJob.active = false;
        advanceCursor();
        if (expired())
            break;
    }
    return cursor >= columnCount;
}
#endif

void MapGenRavine::generateChunk(World *world, int_t sourceChunkX, int_t sourceChunkZ,
                                  int_t targetChunkX, int_t targetChunkZ, byte_t blocks[])
{
    if (rand.nextInt(50) != 0)
        return;

    const RavineReal x = ravineReal(JavaArithmetic::intAdd(JavaArithmetic::intMul(sourceChunkX, 16), rand.nextInt(16)));
    const RavineReal y = ravineReal(rand.nextInt(rand.nextInt(40) + 8) + 20);
    const RavineReal z = ravineReal(JavaArithmetic::intAdd(JavaArithmetic::intMul(sourceChunkZ, 16), rand.nextInt(16)));

    const float yaw = rand.nextFloat() * PI_F * 2.0f;
    const float pitch = (rand.nextFloat() - 0.5f) * 2.0f / 8.0f;
	const float widthBase = rand.nextFloat();
	const float width = (widthBase * 2.0f + rand.nextFloat()) * 2.0f;
    generateRavine(rand.nextLong(), targetChunkX, targetChunkZ, blocks,
                   x, y, z, width, yaw, pitch, 0, 0, ravineReal(3.0));
}
