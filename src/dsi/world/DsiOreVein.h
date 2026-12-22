#pragma once

#include <cstddef>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <type_traits>

// Ore veins in 16.16 fixed point, for WorldGenMinable. The vein's shape is the
// float loop's with coordinates relative to its origin, the sine and the l / n
// fraction from tables built once per vein size with the loop's own
// expressions, and the spheres carved by dsi/system/DsiVeinKernel.s.
namespace DsiOreVein
{
using std::int32_t;
using std::int64_t;
using std::uint32_t;

constexpr int kMaxBlocks = 40;

struct SizeTables
{
    int blocks = 0;
    int32_t fraction[kMaxBlocks + 1];   // l / n, Q16
    int32_t sine[kMaxBlocks + 1];       // sin(l * pi / n), Q16
    // LCG jump over the 2 * (n + 1) draws carve() makes (a vein that cannot
    // touch any stone only has to consume them): seed' = seed * jumpMul + jumpAdd.
    uint64_t jumpMul = 1;
    uint64_t jumpAdd = 0;
};

// One table per distinct vein size (clay 32, dirt 32, gravel 32, coal 16, iron
// 8, gold 8, redstone 7, diamond 7, lapis 6 ... a dozen at most). Built with
// the float expressions of the generic loop, through `sineOf` so a caller can
// pass MathHelper::sin and get the same values.
template <class SineFn>
const SizeTables *tablesFor(int blocks, SineFn sineOf)
{
    static SizeTables cache[8];
    static int used = 0;
    static int next = 0;
    for (int i = 0; i < used; ++i)
    {
        if (cache[i].blocks == blocks)
            return &cache[i];
    }
    if (blocks <= 0 || blocks > kMaxBlocks)
        return nullptr;
    SizeTables &slot = cache[used < 8 ? used++ : (next = (next + 1) & 7)];
    slot.blocks = blocks;
    {
        const uint64_t mask = (1ULL << 48) - 1ULL;
        uint64_t a = 1, c = 0;
        for (int i = 0; i < 2 * (blocks + 1); ++i)
        {
            a = (a * 0x5DEECE66DULL) & mask;
            c = (c * 0x5DEECE66DULL + 0xBULL) & mask;
        }
        slot.jumpMul = a;
        slot.jumpAdd = c;
    }
    const float inverseCount = 1.0f / static_cast<float>(blocks);
    for (int l = 0; l <= blocks; ++l)
    {
        slot.fraction[l] = static_cast<int32_t>(static_cast<float>(l) * inverseCount * 65536.0f + 0.5f);
        const float sine = sineOf((static_cast<float>(l) * 3.1415927f) / static_cast<float>(blocks));
        slot.sine[l] = static_cast<int32_t>(sine * 65536.0f + (sine < 0.0f ? -0.5f : 0.5f));
    }
    return &slot;
}

inline int32_t toQ16(float v)
{
    // static_cast<int32_t>(v * 65536.0f + (v < 0.0f ? -0.5f : 0.5f)), four
    // soft-float operations on the ARM9, from the float's bits for |v| < 128
    // (every vein end point): |v| * 65536 + 0.5 = (m + 2^(k-1)) * 2^-k with
    // v = m * 2^(ex - 150), k = 134 - ex, rounded to the float's 24 bits
    // (nearest, ties to even: the sum has at most 25) and truncated. Checked
    // against the float expression for all 2 248 146 944 floats it covers.
    std::uint32_t bits;
    std::memcpy(&bits, &v, sizeof(bits));
    const std::uint32_t ex = (bits >> 23) & 255u;
    if (ex < 134u)
    {
        if (ex <= 108u)
            return 0; // |v * 65536| < 0.25
        const std::uint32_t k = 134u - ex;
        std::uint32_t sum = ((bits & 0x7FFFFFu) | 0x800000u) + (1u << (k - 1u));
        if (sum >= (1u << 24))
        {
            if ((sum & 3u) == 3u)
                sum += 1u;
            sum &= ~1u;
        }
        const int32_t magnitude = static_cast<int32_t>(sum >> k);
        return (bits >> 31) != 0u ? -magnitude : magnitude;
    }
    return static_cast<int32_t>(v * 65536.0f + (v < 0.0f ? -0.5f : 0.5f));
}

// Breeze worlds carve every stride-th sphere of a vein: consecutive spheres
// of the big veins overlap almost wholly (dirt: 33 spheres of radius up to 2.5
// along at most 8 blocks), so a quarter of them make nearly the same blob.
inline int veinStride(int numberOfBlocks)
{
    return numberOfBlocks >= 32 ? 8 : (numberOfBlocks >= 16 ? 4 : (numberOfBlocks >= 8 ? 2 : 1));
}
// The spheres a vein of numberOfBlocks carves at that stride.
inline int veinSteps(int numberOfBlocks, int stride)
{
    return numberOfBlocks / stride + 1;
}

constexpr int kWin = 12, kSide = 2 * kWin + 1; // x and z within +-12 of the vein's origin
constexpr int kList = 128;

// dsi/system/DsiVeinKernel.s, which reads these offsets.
struct Kernel
{
    uint32_t stateLow, stateHigh;
    int32_t sphere, lastSphere, step;
    int32_t line[3], direction11[3];
    int32_t blocks12;
    const int32_t *fraction, *sine;
    int32_t clip[4];
    uint32_t *list, *listEnd;
    uint32_t *rowOrigin;
    int32_t squares[7 + 7 + 9];
};
static_assert(offsetof(Kernel, line) == 20 && offsetof(Kernel, blocks12) == 44 && offsetof(Kernel, clip) == 56 &&
              offsetof(Kernel, list) == 72 && offsetof(Kernel, rowOrigin) == 80 && offsetof(Kernel, squares) == 84 &&
              sizeof(void *) == 4, "DsiVeinKernel.s reads these offsets");
extern "C" void dsiVeinSpheres(Kernel *kernel);
extern "C" void dsiVeinFill(uint32_t (*row)[16], int count, uint32_t value);

// Where dsiVeinStore() writes a vein's runs: up to 2 x 2 x 2 sections.
struct Store
{
    const uint32_t *next;
    uint32_t firstRow;
    int32_t yBias, zBias;
    uint32_t ore, tell;
    int32_t told[3];
    uint32_t toldCells;
    uint32_t pad[2];
    struct Section
    {
        uint8_t *ids; // plain, metadata 0; noSection(); or null: the caller writes there
        uint32_t changedX, changedY, changedZ;
    } sections[8];
};
inline uint8_t *noSection() { return reinterpret_cast<uint8_t *>(1); }
static_assert(offsetof(Store, told) == 24 && offsetof(Store, sections) == 48 && sizeof(Store::Section) == 16,
              "DsiVeinKernel.s reads these offsets");
extern "C" int dsiVeinStore(Store *store);
// A Put of carveVein() that takes the runs a list at a time instead:
// takeRuns(list, firstRow, yBase), the list ended by a 0.
struct RunSink
{
};
struct Run
{
    int x, y, z;
    uint32_t cells;
    Run(uint32_t entry, uint32_t firstRow, int yBase)
    {
        const uint32_t row = (((entry >> 16) - firstRow) & 0xffffu) >> 2;
        x = static_cast<int>(row >> 4) - kWin;
        y = static_cast<int>(row & 15u) + yBase;
        z = static_cast<int>((entry >> 8) & 31u) - kWin;
        cells = entry & 63u;
    }
};

// The cells a vein may write, relative to its origin (y absolute), inclusive.
struct Clip
{
    int xFrom, xTo, yFrom, yTo, zFrom, zTo;
};

// The vein between (X0, d4, Z0) and (X1, d5, Z1), Q16 and relative to its
// origin in x and z (at most kMaxBlocks / 8 away from it). state: the
// Random's, two draws taken for each stride-th sphere of 0..numberOfBlocks.
// put(x, y, z, cells) gets the cells inside the vein a run along z at a time
// -- (x, y, z + n) for each bit n, at most 6 -- every cell once, in the order
// the spheres reach them; the "replace stone" test is put's.
template <class SineFn, class Put>
bool carveVein(uint64_t &state, int numberOfBlocks, int32_t X0, int32_t X1, int32_t Z0, int32_t Z1, int d4, int d5,
               SineFn sineOf, const Clip &clip, int stride, Put &&put)
{
    const SizeTables *tables = tablesFor(numberOfBlocks, sineOf);
    if (tables == nullptr)
        return false;
    // A sphere's radius is under 1/2 + numberOfBlocks / 16 blocks.
    const int reach = (numberOfBlocks + 8 + 15) >> 4;
    const int yBase = (d4 < d5 ? d4 : d5) - reach;
    const int ySpan = (d4 < d5 ? d5 - d4 : d4 - d5) + 2 * reach + 1; // at most 2 + 6 + 1
    const int xLeft = ((X0 < X1 ? X0 : X1) >> 16) - reach, xRight = ((X0 < X1 ? X1 : X0) >> 16) + reach;

    // [x + kWin][y - yBase], bit z + kWin: a cell the vein has or may not take.
    uint32_t rows[kSide][16];
    const uint32_t zAll = (1u << kSide) - 1u;
    const int zLow = clip.zFrom + kWin, zHigh = clip.zTo + kWin;
    uint32_t zTaken = zLow > 0 ? (1u << (zLow < kSide ? zLow : kSide)) - 1u : 0u;
    if (zHigh < kSide - 1)
        zTaken |= zHigh < 0 ? zAll : zAll & ~((2u << zHigh) - 1u);
    const int xIn = clip.xFrom > xLeft ? clip.xFrom : xLeft, xOut = clip.xTo < xRight ? clip.xTo : xRight;
    if (xIn > xLeft || xOut < xRight)
        dsiVeinFill(rows + xLeft + kWin, xRight - xLeft + 1, zAll);
    if (xIn <= xOut)
    {
        dsiVeinFill(rows + xIn + kWin, xOut - xIn + 1, zTaken);
        for (int n = 0; n < clip.yFrom - yBase && n < ySpan; ++n)
            for (int x = xIn; x <= xOut; ++x)
                rows[x + kWin][n] = zAll;
        for (int n = ySpan - 1; n > clip.yTo - yBase && n >= 0; --n)
            for (int x = xIn; x <= xOut; ++x)
                rows[x + kWin][n] = zAll;
    }

    uint32_t list[kList + 1];
    Kernel k;
    k.stateLow = static_cast<uint32_t>(state);
    k.stateHigh = static_cast<uint32_t>(state >> 32);
    k.sphere = 0;
    k.lastSphere = numberOfBlocks;
    k.step = stride;
    k.line[0] = X0;
    k.line[1] = d4 * 65536;
    k.line[2] = Z0;
    k.direction11[0] = (X1 - X0) * 2048;
    k.direction11[1] = (d5 - d4) * (65536 * 2048);
    k.direction11[2] = (Z1 - Z0) * 2048;
    k.blocks12 = numberOfBlocks << 12;
    k.fraction = tables->fraction;
    k.sine = tables->sine;
    k.clip[0] = clip.xFrom * 65536;
    k.clip[1] = (clip.xTo + 1) * 65536;
    k.clip[2] = clip.zFrom * 65536;
    k.clip[3] = (clip.zTo + 1) * 65536;
    k.listEnd = list + kList - 36;
    k.rowOrigin = &rows[kWin][0] - yBase;
    const uint32_t firstRow = static_cast<uint32_t>(reinterpret_cast<std::uintptr_t>(&rows[0][1]));
    do
    {
        k.list = list;
        dsiVeinSpheres(&k);
        if constexpr (std::is_base_of<RunSink, typename std::remove_reference<Put>::type>::value)
        {
            *k.list = 0u;
            put.takeRuns(list, firstRow, yBase);
        }
        else
        {
            for (const uint32_t *entry = list; entry != k.list; ++entry)
            {
                const Run run(*entry, firstRow, yBase);
                put(run.x, run.y, run.z, run.cells);
            }
        }
    } while (k.sphere <= numberOfBlocks);
    state = (static_cast<uint64_t>(k.stateHigh & 0xffffu) << 32) | k.stateLow;
    return true;
}

// sin(index * 2pi / 65536) in Q16, all integer (Breeze veins' angle): a
// quarter-wave table of 257 entries built once, linearly interpolated.
inline int32_t veinSinQ16(uint32_t index)
{
    static int32_t table[257];
    static bool ready = false;
    if (!ready)
    {
        for (int i = 0; i <= 256; ++i)
            table[i] = static_cast<int32_t>(std::sin(i * (3.14159265358979323846 / 512.0)) * 65536.0 + 0.5);
        ready = true;
    }
    index &= 0xffffu;
    const uint32_t quadrant = index >> 14;
    uint32_t j = index & 0x3fffu;
    if (quadrant & 1u)
        j = 0x4000u - j;
    const uint32_t k = j >> 6;
    const int32_t a = table[k];
    const int32_t v = a + (((table[k + 1] - a) * static_cast<int32_t>(j & 63u)) >> 6);
    return quadrant >= 2u ? -v : v;
}
} // namespace DsiOreVein
