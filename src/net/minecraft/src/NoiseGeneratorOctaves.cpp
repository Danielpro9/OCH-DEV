#include "NoiseGeneratorOctaves.h"

#include <cstring>

#include <algorithm>
#include <cstddef>
#include <stdexcept>

#include "MathHelper.h"
#include "NoiseGeneratorPerlin.h"
#include "java/Random.h"

NoiseGeneratorOctaves::NoiseGeneratorOctaves(Random &random, int_t octaveCount, int_t skipFineOctaves)
    : octaves(octaveCount)
    , firstOctave(std::max<int_t>(0, std::min(skipFineOctaves, octaveCount)))
{
    if (octaveCount < 0)
        throw std::invalid_argument("NoiseGeneratorOctaves: negative octave count");
    generatorCollection.reserve(static_cast<std::size_t>(octaves));
    for (int_t i = 0; i < octaves; ++i)
        generatorCollection.emplace_back(new NoiseGeneratorPerlin(random));

    // The skipped generators have already consumed their share of random; the
    // sampling loops below never reach them, so drop their permutation tables.
    for (int_t i = 0; i < firstOctave; ++i)
        generatorCollection[static_cast<std::size_t>(i)].reset();
}

static inline double skippedOctaveAmplitude(int_t firstOctave)
{
    double amplitude = 1.0;
    for (int_t i = 0; i < firstOctave; ++i)
        amplitude /= 2.0;
    return amplitude;
}

NoiseGeneratorOctaves::~NoiseGeneratorOctaves() = default;

TerrainNoiseBuffer &NoiseGeneratorOctaves::generateNoiseOctaves(
    TerrainNoiseBuffer &noise, double x, double y, double z,
    int_t sizeX, int_t sizeY, int_t sizeZ,
    double scaleX, double scaleY, double scaleZ)
{
#if PLATFORM_FLOAT_TERRAIN_NOISE
    return generateNoiseOctavesFloat(noise,
                                     static_cast<terrain_coord_real_t>(x),
                                     static_cast<terrain_coord_real_t>(y),
                                     static_cast<terrain_coord_real_t>(z),
                                     sizeX, sizeY, sizeZ,
                                     static_cast<terrain_coord_real_t>(scaleX),
                                     static_cast<terrain_coord_real_t>(scaleY),
                                     static_cast<terrain_coord_real_t>(scaleZ));
#else
    const std::size_t requiredSize = checkedNoiseVolumeSize(sizeX, sizeY, sizeZ);
    noise.resize(requiredSize);
    std::fill(noise.begin(), noise.end(), static_cast<terrain_noise_real_t>(0));
    double amplitude = skippedOctaveAmplitude(firstOctave);
    for (int_t i = firstOctave; i < octaves; ++i)
    {
        double octaveX = x * amplitude * scaleX;
        const double octaveY = y * amplitude * scaleY;
        double octaveZ = z * amplitude * scaleZ;
        long_t wrappedX = MathHelper::floor_double_long(octaveX);
        long_t wrappedZ = MathHelper::floor_double_long(octaveZ);
        octaveX -= static_cast<double>(wrappedX);
        octaveZ -= static_cast<double>(wrappedZ);
        wrappedX %= 16777216LL;
        wrappedZ %= 16777216LL;
        octaveX += static_cast<double>(wrappedX);
        octaveZ += static_cast<double>(wrappedZ);
        generatorCollection[i]->getCanSpawnHere(
            noise,
            static_cast<perlin_real_t>(octaveX),
            static_cast<perlin_real_t>(octaveY),
            static_cast<perlin_real_t>(octaveZ),
            sizeX, sizeY, sizeZ,
            static_cast<perlin_real_t>(scaleX * amplitude),
            static_cast<perlin_real_t>(scaleY * amplitude),
            static_cast<perlin_real_t>(scaleZ * amplitude),
            static_cast<perlin_real_t>(amplitude));
        amplitude /= 2.0;
    }
#endif
    return noise;
}


#if defined(DSI_PLATFORM)
void NoiseGeneratorOctaves::dsiAddDensityOctaves(std::int32_t *acc, int_t x0, int_t z0, int_t sizeX, int_t sizeY,
                                                 int_t sizeZ, std::uint32_t scaleXQ16, std::uint32_t scaleYQ16,
                                                 std::uint32_t scaleZQ16, int_t octaveBegin, int_t octaveEnd,
                                                 const std::uint64_t *mask) const
{
    if (octaveBegin < firstOctave)
        octaveBegin = firstOctave;
    if (octaveEnd > octaves)
        octaveEnd = octaves;
    for (int_t i = octaveBegin; i < octaveEnd; ++i)
        generatorCollection[i]->dsiAddDensityOctave(acc, x0, z0, sizeX, sizeY, sizeZ, scaleXQ16, scaleYQ16,
                                                    scaleZQ16, i, mask);
}
#endif

#if PLATFORM_FLOAT_TERRAIN_NOISE
#if defined(DSI_PLATFORM) && PLATFORM_FLOAT_TERRAIN_NOISE && !defined(DSI_FLOAT_PERLIN) && !defined(DSI_BENCH_NO_QSUM)
namespace
{
// static_cast<float>(q) * (1.0f / 65536.0f), bit for bit, without the two
// soft-float calls (int->float, multiply; ~45 instructions a sample on the
// FPU-less ARM9): below 2^24 in magnitude q is exact in a float, and the
// power-of-two scale only lowers the exponent (the result stays normal), so
// the value is q's bits under an exponent 16 lower. Larger magnitudes (none
// come from the octave sums) take the float path.
inline float q16ToFloatExact(std::int32_t q)
{
    const std::uint32_t sign = static_cast<std::uint32_t>(q) & 0x80000000u;
    const std::uint32_t magnitude = sign != 0u ? 0u - static_cast<std::uint32_t>(q) : static_cast<std::uint32_t>(q);
    if (magnitude == 0u || magnitude >= (1u << 24))
        return static_cast<float>(q) * (1.0f / 65536.0f);
    const int top = 31 - __builtin_clz(magnitude); // the leading bit, 0..23
    // The 23 bits below the leading one, as the float's mantissa field.
    const std::uint32_t mantissa = (magnitude << (23 - top)) & 0x7FFFFFu;
    const std::uint32_t bits = sign | static_cast<std::uint32_t>(top + 127 - 16) << 23 | mantissa;
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

#if !defined(DSI_NTR_BUILD)
// v / 65536 for a v of at most 24 significant bits (a float's sum on the
// 1/65536 grid, NoiseGeneratorPerlin::dsiAddFixedOctaveRounded()): exact, so
// the float is v's leading 24 bits under its exponent.
inline float gridToFloatExact(std::int64_t v)
{
    if (v == 0)
        return 0.0f;
    const std::uint32_t sign = v < 0 ? 0x80000000u : 0u;
    const std::uint64_t magnitude = v < 0 ? 0u - static_cast<std::uint64_t>(v) : static_cast<std::uint64_t>(v);
    const std::uint32_t hi = static_cast<std::uint32_t>(magnitude >> 32);
    const int top = hi != 0u ? 63 - __builtin_clz(hi) : 31 - __builtin_clz(static_cast<std::uint32_t>(magnitude));
    const std::uint32_t mantissa = (top >= 23 ? static_cast<std::uint32_t>(magnitude >> (top - 23))
                                              : static_cast<std::uint32_t>(magnitude) << (23 - top)) & 0x7FFFFFu;
    const std::uint32_t bits = sign | static_cast<std::uint32_t>(top + 127 - 16) << 23 | mantissa;
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}
#endif
}
#endif

TerrainNoiseBuffer &NoiseGeneratorOctaves::generateNoiseOctavesFloat(
    TerrainNoiseBuffer &noise, terrain_coord_real_t x, terrain_coord_real_t y, terrain_coord_real_t z,
    int_t sizeX, int_t sizeY, int_t sizeZ,
    terrain_coord_real_t scaleX, terrain_coord_real_t scaleY, terrain_coord_real_t scaleZ)
{
    const std::size_t requiredSize = checkedNoiseVolumeSize(sizeX, sizeY, sizeZ);
    noise.resize(requiredSize);
    std::fill(noise.begin(), noise.end(), static_cast<terrain_noise_real_t>(0));

#if defined(DSI_PLATFORM) && PLATFORM_FLOAT_TERRAIN_NOISE && !defined(DSI_FLOAT_PERLIN) && !defined(DSI_BENCH_NO_QSUM)
    // Up to 6 octaves (the Nether's soul sand, gravel and rock noise: 4), summed
    // in integers and turned into floats once a sample: the float path added
    // n * 2^octave / 65536 for every octave of every sample, three soft-float
    // calls each. Each of those terms is exact in a float (|n| < 2^18, a power
    // of two scale), and so is every partial sum (under 2^24 / 65536 in
    // magnitude, on the 1/65536 grid): the float path's rounding never comes
    // into it, and the result is the same value bit for bit.
    if (octaves - firstOctave >= 1 && octaves <= 6 && requiredSize <= 1024)
    {
        static std::int32_t acc[1024];
        std::memset(acc, 0, requiredSize * sizeof(std::int32_t));
        perlin_real_t octaveAmplitude = static_cast<perlin_real_t>(skippedOctaveAmplitude(firstOctave));
        for (int_t i = firstOctave; i < octaves; ++i)
        {
            perlin_real_t octaveX = static_cast<perlin_real_t>(x) * octaveAmplitude * static_cast<perlin_real_t>(scaleX);
            const perlin_real_t octaveY = static_cast<perlin_real_t>(y) * octaveAmplitude * static_cast<perlin_real_t>(scaleY);
            perlin_real_t octaveZ = static_cast<perlin_real_t>(z) * octaveAmplitude * static_cast<perlin_real_t>(scaleZ);
            long_t wrappedX = MathHelper::floor_double_long(static_cast<double>(octaveX));
            long_t wrappedZ = MathHelper::floor_double_long(static_cast<double>(octaveZ));
            octaveX -= static_cast<perlin_real_t>(wrappedX);
            octaveZ -= static_cast<perlin_real_t>(wrappedZ);
            wrappedX %= 16777216LL;
            wrappedZ %= 16777216LL;
            octaveX += static_cast<perlin_real_t>(wrappedX);
            octaveZ += static_cast<perlin_real_t>(wrappedZ);
            generatorCollection[i]->dsiAddFixedOctaveQ(acc, octaveX, octaveY, octaveZ, sizeX, sizeY, sizeZ,
                static_cast<perlin_real_t>(scaleX) * octaveAmplitude,
                static_cast<perlin_real_t>(scaleY) * octaveAmplitude,
                static_cast<perlin_real_t>(scaleZ) * octaveAmplitude, i);
            octaveAmplitude *= 0.5f;
        }
        terrain_noise_real_t *out = noise.data();
        for (std::size_t n = 0; n < requiredSize; ++n)
            out[n] = static_cast<terrain_noise_real_t>(q16ToFloatExact(acc[n]));
        return noise;
    }
    // More octaves, on few samples (the 2D depth and scale noise of Java,
    // Beta, the Nether and the End: 10 or 16 octaves on 3x3 or 5x5; the
    // one-column slices: 17 or 33): the partial sums outgrow a float's 24
    // bits, and the float path's rounding after each octave is part of the
    // value. Every partial sum is still on the 1/65536 grid -- exact below 2^8
    // in magnitude, and past that a float's step is 2^-15 or coarser -- so the
    // sums are kept on it in 64-bit integers, rounded after each octave as the
    // float addition rounds (24 significant bits, ties to even; no inf, NaN or
    // subnormal comes into it), and turned into floats at the end, where they
    // are exact. The float path's values bit for bit, without its three
    // soft-float calls (~100 instructions) a sample and octave.
    // DSi only: of the DS's generators only the Nether and the End take this
    // path, a handful of times a world (-0.005%), and it is 6 KB of code.
#if !defined(DSI_NTR_BUILD)
    constexpr std::size_t kRoundedSamples = 33;
    if (octaves - firstOctave >= 1 && octaves <= 24 && requiredSize <= kRoundedSamples)
    {
        std::int64_t acc[kRoundedSamples];
        for (std::size_t n = 0; n < requiredSize; ++n)
            acc[n] = 0;
        perlin_real_t octaveAmplitude = static_cast<perlin_real_t>(skippedOctaveAmplitude(firstOctave));
        for (int_t i = firstOctave; i < octaves; ++i)
        {
            perlin_real_t octaveX = static_cast<perlin_real_t>(x) * octaveAmplitude * static_cast<perlin_real_t>(scaleX);
            const perlin_real_t octaveY = static_cast<perlin_real_t>(y) * octaveAmplitude * static_cast<perlin_real_t>(scaleY);
            perlin_real_t octaveZ = static_cast<perlin_real_t>(z) * octaveAmplitude * static_cast<perlin_real_t>(scaleZ);
            long_t wrappedX = MathHelper::floor_double_long(static_cast<double>(octaveX));
            long_t wrappedZ = MathHelper::floor_double_long(static_cast<double>(octaveZ));
            octaveX -= static_cast<perlin_real_t>(wrappedX);
            octaveZ -= static_cast<perlin_real_t>(wrappedZ);
            wrappedX %= 16777216LL;
            wrappedZ %= 16777216LL;
            octaveX += static_cast<perlin_real_t>(wrappedX);
            octaveZ += static_cast<perlin_real_t>(wrappedZ);
            // The float path's term is n * (1 / amplitude) / 65536, and the
            // amplitude is 2^-i: n * 2^i on the grid.
            generatorCollection[i]->dsiAddFixedOctaveRounded(acc, octaveX, octaveY, octaveZ, sizeX, sizeY, sizeZ,
                static_cast<perlin_real_t>(scaleX) * octaveAmplitude,
                static_cast<perlin_real_t>(scaleY) * octaveAmplitude,
                static_cast<perlin_real_t>(scaleZ) * octaveAmplitude, i);
            octaveAmplitude *= 0.5f;
        }
        terrain_noise_real_t *out = noise.data();
        for (std::size_t n = 0; n < requiredSize; ++n)
            out[n] = static_cast<terrain_noise_real_t>(gridToFloatExact(acc[n]));
        return noise;
    }
#endif
#endif

    perlin_real_t amplitude = static_cast<perlin_real_t>(skippedOctaveAmplitude(firstOctave));
    for (int_t i = firstOctave; i < octaves; ++i)
    {
        perlin_real_t octaveX = static_cast<perlin_real_t>(x) * amplitude * static_cast<perlin_real_t>(scaleX);
        const perlin_real_t octaveY = static_cast<perlin_real_t>(y) * amplitude * static_cast<perlin_real_t>(scaleY);
        perlin_real_t octaveZ = static_cast<perlin_real_t>(z) * amplitude * static_cast<perlin_real_t>(scaleZ);

        long_t wrappedX = MathHelper::floor_double_long(static_cast<double>(octaveX));
        long_t wrappedZ = MathHelper::floor_double_long(static_cast<double>(octaveZ));
        octaveX -= static_cast<perlin_real_t>(wrappedX);
        octaveZ -= static_cast<perlin_real_t>(wrappedZ);
        wrappedX %= 16777216LL;
        wrappedZ %= 16777216LL;
        octaveX += static_cast<perlin_real_t>(wrappedX);
        octaveZ += static_cast<perlin_real_t>(wrappedZ);

        generatorCollection[i]->getCanSpawnHere(
            noise, octaveX, octaveY, octaveZ,
            sizeX, sizeY, sizeZ,
            static_cast<perlin_real_t>(scaleX) * amplitude,
            static_cast<perlin_real_t>(scaleY) * amplitude,
            static_cast<perlin_real_t>(scaleZ) * amplitude,
            amplitude);
        amplitude *= 0.5f;
    }
    return noise;
}
#endif

TerrainNoiseBuffer &NoiseGeneratorOctaves::getBiomeGenForCoords(
    TerrainNoiseBuffer &noise, int_t x, int_t z, int_t sizeX, int_t sizeZ,
    double scaleX, double scaleZ, double amplitudeScale)
{
    (void)amplitudeScale;
#if PLATFORM_FLOAT_TERRAIN_NOISE
    return getBiomeGenForCoordsFloat(noise, x, z, sizeX, sizeZ,
                                     static_cast<terrain_coord_real_t>(scaleX),
                                     static_cast<terrain_coord_real_t>(scaleZ),
                                     static_cast<terrain_coord_real_t>(amplitudeScale));
#else
    return generateNoiseOctaves(noise, static_cast<double>(x), 10.0, static_cast<double>(z),
                                sizeX, 1, sizeZ, scaleX, 1.0, scaleZ);
#endif
}

#if PLATFORM_FLOAT_TERRAIN_NOISE
TerrainNoiseBuffer &NoiseGeneratorOctaves::getBiomeGenForCoordsFloat(
    TerrainNoiseBuffer &noise, int_t x, int_t z, int_t sizeX, int_t sizeZ,
    terrain_coord_real_t scaleX, terrain_coord_real_t scaleZ, terrain_coord_real_t amplitudeScale)
{
    (void)amplitudeScale;
    return generateNoiseOctavesFloat(noise,
                                     static_cast<terrain_coord_real_t>(x),
                                     static_cast<terrain_coord_real_t>(10.0f),
                                     static_cast<terrain_coord_real_t>(z),
                                     sizeX, 1, sizeZ,
                                     scaleX, static_cast<terrain_coord_real_t>(1.0f), scaleZ);
}
#endif

#if defined(DSI_BETA_TERRAIN)
float NoiseGeneratorOctaves::betaNoise2D(float x, float z) const
{
    float sum = 0.0f;
    float frequency = 1.0f;
    for (int_t i = 0; i < octaves; ++i)
    {
        sum += static_cast<float>(generatorCollection[static_cast<std::size_t>(i)]->getDropItemId(
                   static_cast<perlin_real_t>(x * frequency), static_cast<perlin_real_t>(z * frequency))) / frequency;
        frequency *= 0.5f;
    }
    return sum;
}
#endif
