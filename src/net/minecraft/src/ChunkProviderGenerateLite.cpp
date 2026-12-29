// Lightweight 2D heightmap terrain generator for weak consoles (PS2 / EE).
#include "java/Arithmetic.h"
//
// The vanilla Beta generator (ChunkProviderGenerate::generateTerrain) builds a
// 5x17x5 3D *density* field and runs it through several 8/16-octave Perlin
// stacks, all in `double`.  The EE has no hardware double FPU, so every one of
// those octave sweeps is software-emulated (~10-20x slower than float) and is
// the dominant cost of the multi-second stall when crossing a chunk border.
//
// This path replaces the 3D density field with a single per-column height value
// produced by an all-`float` fractal Perlin noise.  No doubles are touched here,
// and one column is sampled instead of a 425-point field x16 octaves -- roughly
// an order of magnitude cheaper.  The trade-off is purely visual: no overhangs,
// no floating islands and no noise-carved caves (caves are below the visible
// vertical window on console anyway).  Surface blocks, bedrock, ores, trees and
// decoration are untouched: we hand the same stone/water column shape to the
// stock replaceBlocksForBiome() and populate() afterwards.
//
// The whole translation unit compiles to nothing on PC builds.

#include "platform/PlatformTuning.h"

#if PLATFORM_USE_HEIGHTMAP_TERRAIN

#include "ChunkProviderGenerate.h"
#include <type_traits>

#include "BiomeGenBase.h"
#include "LiteTerrainShape.h"
#include "World.h"
#include "WorldChunkManager.h"
#include "Block.h"
#include "java/Random.h"
#if PLATFORM_DSI
#include "java/System.h"
#include "platform/Log.h"
#include "platform/PlatformCompat.h"
#include "dsi/world/DsiHeightmapQ16.h"
#if PLATFORM_DSI
#include "MapGenCaves.h"
#endif
#include "WorldGenProfile.h"
#endif

#include <cstdint>
#include <cstring>

#if PLATFORM_DSI
// The ARM run-time ABI's fill of a word-aligned destination (libnds's ndsabi).
extern "C" void __aeabi_memset4(void *dest, std::size_t n, int c);
#endif

#if PLATFORM_DSI && !DSI_SIMPLIFIED_DROP_FINE_DETAIL && !DSI_SIMPLIFIED_DROP_FINEST_CONTINENTAL
#define Q16_PERLIN_PARTS 1
#else
#define Q16_PERLIN_PARTS 0
#endif

namespace
{
	// Gradient table for the 2D Perlin below, as coefficients rather than cases.
	//
	//   j     0     1     2     3     4     5     6     7
	//        x+z  -x+z   x-z  -x-z    x    -x     z    -z
	//
	// Every case is cx*x + cz*z with cx, cz drawn from {-1, 0, +1}, so the whole
	// eight-way switch collapses to two loads and a multiply-add. See grad2().
	constexpr float GRAD2_COEF_X[8] = { 1.0f, -1.0f,  1.0f, -1.0f,  1.0f, -1.0f,  0.0f,  0.0f };
	constexpr float GRAD2_COEF_Z[8] = { 1.0f,  1.0f, -1.0f, -1.0f,  0.0f,  0.0f,  1.0f, -1.0f };

	// --- All-float 2D Perlin noise -------------------------------------------
	// Self-contained so it never pulls in the shared double NoiseGeneratorPerlin.
	// Float keeps sub-block precision for world coords up to a few tens of
	// thousands of blocks, which is far past the console render/cache window.
	class LiteHeightNoise
	{
	public:
		long_t seed;

		explicit LiteHeightNoise(long_t worldSeed)
			: seed(worldSeed)
		{
			Random rand(worldSeed);
			for (int_t i = 0; i < 256; i++)
				perm[i] = (unsigned char)i;
			// Fisher-Yates with the project Random, same idiom as the vanilla
			// permutation table so the layout is deterministic per seed.
			for (int_t i = 0; i < 256; i++)
			{
				int_t j = rand.nextInt(256 - i) + i;
				unsigned char t = perm[i];
				perm[i] = perm[j];
				perm[j] = t;
			}
			for (int_t i = 0; i < 256; i++)
				perm[i + 256] = perm[i];

			// Random fractional offset so terrain is not mirror-symmetric about
			// the world origin.
			const int_t drawX = rand.nextInt(4096);
			const int_t drawZ = rand.nextInt(4096);
			offX = (float)drawX;
			offZ = (float)drawZ;
#if PLATFORM_DSI
			offXInt = drawX;
			offZInt = drawZ;
#endif
		}

#if PLATFORM_DSI
		// DSi: the same lattice preparation as prepareChunk() below, in integers
		// -- see dsi/world/DsiHeightmapQ16.h. Exact: the float path's coordinates
		// are integers scaled by powers of two.
		void prepareChunkQ16(int_t chunkBlockX, int_t chunkBlockZ)
		{
			for (int_t axis = 0; axis < 16; ++axis)
			{
				DsiHeightmap::prepareAxis(static_cast<std::int32_t>(JavaArithmetic::intAdd(chunkBlockX, axis) + offXInt),
					q16ContinentalX[axis], q16DetailX[axis]);
				DsiHeightmap::prepareAxis(static_cast<std::int32_t>(JavaArithmetic::intAdd(chunkBlockZ, axis) + offZInt),
					q16ContinentalZ[axis], q16DetailZ[axis]);
			}
#if Q16_PERLIN_PARTS
			// The z parts of every octave's gradients (see
			// DsiHeightmap::gradientPartsZ()), for the chunk's two x cells, as
			// addOctaveRows() takes them; and the coefficients of the x parts
			// (gradientPartsX()) of the two x cells against the chunk's first
			// z cell and the next.
			for (int_t octave = 0; octave < 6; ++octave)
			{
				OctaveParts &op = q16Octaves[octave];
				op.baseCellX = axisX(0, octave).cell;
				op.baseCellZ = axisZ(0, octave).cell;
				op.splitZ = 16;
				for (int_t z = 0; z < 16; ++z)
				{
					if (op.splitZ == 16 && axisZ(z, octave).cell != op.baseCellZ)
						op.splitZ = static_cast<std::uint8_t>(z);
					ZParts &parts = op.rows[z];
					for (int_t xi = 0; xi < 2; ++xi)
					{
						std::int32_t g[4];
						DsiHeightmap::gradientPartsZ(perm, (op.baseCellX + xi) & 255, axisZ(z, octave), g);
						parts.gradient[xi][0] = g[0];
						parts.gradient[xi][1] = g[1] - g[0];
						parts.gradient[xi][2] = g[2];
						parts.gradient[xi][3] = g[3] - g[2];
					}
					parts.fade = axisZ(z, octave).fade;
				}
				for (int_t xi = 0; xi < 2; ++xi)
				{
					const std::int32_t xCell = (op.baseCellX + xi) & 255;
					std::int32_t h[4], next[4];
					DsiHeightmap::cornerHashes(perm, xCell, op.baseCellZ, h);
					DsiHeightmap::cornerHashes(perm, xCell, (op.baseCellZ + 1) & 255, next);
					std::int8_t (&coef)[6] = op.coefX[xi];
					for (int_t corner = 0; corner < 4; ++corner)
						coef[corner] = DsiHeightmap::kCoefX[h[corner] & 7];
					coef[4] = DsiHeightmap::kCoefX[next[2] & 7];
					coef[5] = DsiHeightmap::kCoefX[next[3] & 7];
				}
			}
#endif
		}

		// The light variant's lattice (WorldGenProfile::kSimplified): the three
		// coarse continental octaves at the chunk's 5x5 points, every 4 blocks
		// (the last row/column is the next chunk's first: shared, so the
		// interpolated terrain meets across chunk edges).
		void prepareLatticeQ16(int_t chunkBlockX, int_t chunkBlockZ)
		{
			DsiHeightmap::Axis latticeX[5][4], latticeZ[5][4];
			DsiHeightmap::Axis detailX[5][2], detailZ[5][2];
			for (int_t point = 0; point < 5; ++point)
			{
				DsiHeightmap::prepareAxis(static_cast<std::int32_t>(JavaArithmetic::intAdd(chunkBlockX, point * 4) + offXInt),
					latticeX[point], detailX[point]);
				DsiHeightmap::prepareAxis(static_cast<std::int32_t>(JavaArithmetic::intAdd(chunkBlockZ, point * 4) + offZInt),
					latticeZ[point], detailZ[point]);
			}
			for (int_t a = 0; a < 5; ++a)
				for (int_t b = 0; b < 5; ++b)
					q16CoarseLattice[a][b] = DsiHeightmap::continentalCoarseQ16(perm, latticeX[a], latticeZ[b]);
		}

		std::int32_t surfaceYLightQ16(int_t localX, int_t localZ, const DsiHeightmap::Shape &s00, const DsiHeightmap::Shape &s10,
			const DsiHeightmap::Shape &s01, const DsiHeightmap::Shape &s11, std::int32_t fractionX, std::int32_t fractionZ,
			std::int32_t &detailOut) const
		{
			const int_t cellX = localX >> 2;
			const int_t cellZ = localZ >> 2;
			return DsiHeightmap::surfaceHeightLightQ16(perm,
				q16CoarseLattice[cellX][cellZ], q16CoarseLattice[cellX + 1][cellZ],
				q16CoarseLattice[cellX][cellZ + 1], q16CoarseLattice[cellX + 1][cellZ + 1],
				q16ContinentalX[localX][3], q16ContinentalZ[localZ][3], q16DetailX[localX], q16DetailZ[localZ],
				s00, s10, s01, s11, fractionX, fractionZ,
				PLATFORM_HEIGHTMAP_BASE_HEIGHT, PLATFORM_HEIGHTMAP_AMPLITUDE, detailOut);
		}

#if Q16_PERLIN_PARTS
		// The noise of surfaceHeightQ16() (light: surfaceHeightLightQ16()) for
		// the 16 rows of column `x`: the normalised continental and detail
		// sums, the very values those functions compute. One octave at a time
		// down the column, from the gradient parts (DsiHeightmap::
		// gradientPartsX/Z()): the same octave values, summed in the same
		// weights -- a column's six octaves at once kept the ARM9 spilling
		// most of its registers to the stack.
		// Out of line: inside heightmapColumns() the row loop had too few
		// registers left and reloaded two of its values every row.
		__attribute__((noinline)) void surfaceNoiseColumnQ16(int_t x, bool light, std::int32_t (&continental)[16],
			std::int32_t (&detail)[16]) const
		{
			std::int32_t sums[2][16];
			for (int_t z = 0; z < 16; ++z)
			{
				sums[0][z] = 0;
				sums[1][z] = 0;
			}
			// Octaves 0..3 continental (sum 0, weights 1, 1/2, 1/4, 1/8),
			// 4..5 detail (sum 1, weights 1, 1/2): sums[octave >> 2], shifted
			// by octave & 3.
			const int_t first = light ? 3 : 0;
			const OctaveParts *op = q16Octaves + first;
			const DsiHeightmap::Axis *ax = q16ContinentalX[x] + first;
#pragma GCC unroll 1
			for (int_t octave = first; octave < 6; ++octave, ++op, ++ax)
			{
				if (octave == 4)
					ax = q16DetailX[x];
				const int_t xi = (ax->cell - op->baseCellX) & 1;
				// gradientPartsX() against the first z cell: c0 f, c1 (f - 1),
				// c2 f, c3 (f - 1); against the second: c2 f, c3 (f - 1), c4 f,
				// c5 (f - 1) -- its first two corners are the first cell's last
				// two (perm[] repeats after 256).
				const std::int8_t *coef = op->coefX[xi];
				const std::int32_t f = ax->fraction, f1 = ax->fraction - 65536;
				const std::int32_t p0 = coef[0] * f, p1 = coef[1] * f1, p2 = coef[2] * f, p3 = coef[3] * f1;
				const std::int32_t p4 = coef[4] * f, p5 = coef[5] * f1;
				std::int32_t *sum = sums[octave >> 2];
				// perlin2PartsQ16() row by row (the same three lerps), the rows
				// before the octave's second z cell against its first.
				const int_t split = op->splitZ;
				addOctaveRows(sum, op->rows, 0, split, xi, p0, p1 - p0, p2, p3 - p2, ax->fade, octave & 3);
				addOctaveRows(sum, op->rows, split, 16, xi, p2, p3 - p2, p4, p5 - p4, ax->fade, octave & 3);
			}
			if (light)
			{
				const int_t cellX = x >> 2;
				const std::int32_t fractionX = (x & 3) * 16384;
				for (int_t z = 0; z < 16; ++z)
				{
					const int_t cellZ = z >> 2;
					const std::int32_t fractionZ = (z & 3) * 16384;
					const std::int32_t c00 = q16CoarseLattice[cellX][cellZ], c10 = q16CoarseLattice[cellX + 1][cellZ];
					const std::int32_t c01 = q16CoarseLattice[cellX][cellZ + 1], c11 = q16CoarseLattice[cellX + 1][cellZ + 1];
					const std::int32_t near = c00 + DsiHeightmap::mulQ16(fractionX, c10 - c00);
					const std::int32_t far = c01 + DsiHeightmap::mulQ16(fractionX, c11 - c01);
					const std::int32_t coarse = near + DsiHeightmap::mulQ16(fractionZ, far - near);
					continental[z] = DsiHeightmap::mulQ16(coarse + sums[0][z], 34953); // / 1.875
				}
			}
			else
			{
				for (int_t z = 0; z < 16; ++z)
					continental[z] = DsiHeightmap::mulQ16(sums[0][z], 34953); // / 1.875
			}
			for (int_t z = 0; z < 16; ++z)
				detail[z] = DsiHeightmap::mulQ16(sums[1][z], 43691); // / 1.5
		}
#endif

		std::int32_t surfaceYQ16(int_t localX, int_t localZ, const DsiHeightmap::Shape &s00, const DsiHeightmap::Shape &s10,
			const DsiHeightmap::Shape &s01, const DsiHeightmap::Shape &s11, std::int32_t fractionX, std::int32_t fractionZ,
			std::int32_t &detailOut) const
		{
			return DsiHeightmap::surfaceHeightQ16(perm, q16ContinentalX[localX], q16ContinentalZ[localZ],
				q16DetailX[localX], q16DetailZ[localZ], s00, s10, s01, s11, fractionX, fractionZ,
				PLATFORM_HEIGHTMAP_BASE_HEIGHT, PLATFORM_HEIGHTMAP_AMPLITUDE, detailOut);
		}
#endif

		struct AxisSample
		{
			int_t cell;
			float fraction;
			float fadeValue;
		};

#if !PLATFORM_DSI
		void prepareChunk(int_t chunkBlockX, int_t chunkBlockZ)
		{
			for (int_t axis = 0; axis < 16; ++axis)
			{
				prepareAxis((float)JavaArithmetic::intAdd(chunkBlockX, axis) + offX, continentalX[axis], detailX[axis]);
				prepareAxis((float)JavaArithmetic::intAdd(chunkBlockZ, axis) + offZ, continentalZ[axis], detailZ[axis]);
			}
		}

		// detailOut receives the normalised detail octave sum (about -1..1) so
		// the caller can reuse it as the surface-depth noise instead of running
		// a separate 3D octave stack for the same column.
		float surfaceYPrepared(int_t localX, int_t localZ, const LiteTerrain::BiomeShape &biome,
			float &detailOut) const
		{
			const AxisSample *columnContinental = continentalX[localX];
			const AxisSample *rowContinental = continentalZ[localZ];
			const AxisSample *columnDetail = detailX[localX];
			const AxisSample *rowDetail = detailZ[localZ];
			const float continental = (perlin2Prepared(columnContinental[0], rowContinental[0])
				+ perlin2Prepared(columnContinental[1], rowContinental[1]) * 0.5f
				+ perlin2Prepared(columnContinental[2], rowContinental[2]) * 0.25f
				+ perlin2Prepared(columnContinental[3], rowContinental[3]) * 0.125f) / 1.875f;
			const float detail = (perlin2Prepared(columnDetail[0], rowDetail[0])
				+ perlin2Prepared(columnDetail[1], rowDetail[1]) * 0.5f) / 1.5f;
			detailOut = detail;

			const float base = (float)PLATFORM_HEIGHTMAP_BASE_HEIGHT;
			const float amp = (float)PLATFORM_HEIGHTMAP_AMPLITUDE;
			return LiteTerrain::surfaceHeight(base, amp, continental, detail, biome);
		}
#endif

	private:
		unsigned char perm[512];
		float offX;
		float offZ;
#if !PLATFORM_DSI
		// The float lattice: the DSi and DS use the Q16 one below only
		// (2.3 KB of the generator's state).
		AxisSample continentalX[16][4];
		AxisSample continentalZ[16][4];
		AxisSample detailX[16][2];
		AxisSample detailZ[16][2];
#endif
#if PLATFORM_DSI
		int_t offXInt = 0;
		int_t offZInt = 0;
		DsiHeightmap::Axis q16ContinentalX[16][4];
		DsiHeightmap::Axis q16ContinentalZ[16][4];
		DsiHeightmap::Axis q16DetailX[16][2];
		DsiHeightmap::Axis q16DetailZ[16][2];
		std::int32_t q16CoarseLattice[5][5] = {};
#if Q16_PERLIN_PARTS
		// Octave o: 0..3 continental, 4..5 detail.
		const DsiHeightmap::Axis &axisX(int_t x, int_t octave) const
		{
			return octave < 4 ? q16ContinentalX[x][octave] : q16DetailX[x][octave - 4];
		}
		const DsiHeightmap::Axis &axisZ(int_t z, int_t octave) const
		{
			return octave < 4 ? q16ContinentalZ[z][octave] : q16DetailZ[z][octave - 4];
		}
		// Per row: the z parts of the gradients for the chunk's two x cells,
		// as aa, ba - aa, ab, bb - ab, and the row's fade, read together down
		// a column.
		struct ZParts
		{
			std::int32_t gradient[2][4];
			std::int32_t fade;
		};
		// Per octave, what a column's pass over it reads, together.
		struct OctaveParts
		{
			ZParts rows[16];
			std::int32_t baseCellX;
			std::int32_t baseCellZ;
			// Per x cell: kCoefX of the corners aa, ba, ab, bb against the
			// chunk's first z cell, then ab, bb against the next.
			std::int8_t coefX[2][6];
			// The first row whose cell is the octave's second one (16: none).
			std::uint8_t splitZ;
		};
		OctaveParts q16Octaves[6] = {};
		// sum[z] += (octave value) >> shift for rows [from, to), one x part,
		// from the x parts aa, ba - aa (d1), ab, bb - ab (d2): with the rows'
		// z parts, the very corners of perlin2PartsQ16() (aa + gz[0], and
		// ba - aa = d1 + gz[1], ...) and its three lerps. (Called twice, for
		// the two z cells: as one loop switching its corners at the split
		// row, the ARM9 kept fewer of its values in registers.)
		static void addOctaveRows(std::int32_t *sum, const ZParts *rows, int_t from, int_t to, int_t xi,
			std::int32_t gaa, std::int32_t d1, std::int32_t gab, std::int32_t d2, std::int32_t fadeX, int_t shift)
		{
#pragma GCC unroll 1
			for (int_t z = from; z < to; ++z)
			{
				const std::int32_t *gz = rows[z].gradient[xi];
				const std::int32_t aa = gaa + gz[0];
				const std::int32_t x1 = aa + DsiHeightmap::mulQ16(fadeX, d1 + gz[1]);
				const std::int32_t ab = gab + gz[2];
				const std::int32_t x2 = ab + DsiHeightmap::mulQ16(fadeX, d2 + gz[3]);
				sum[z] += DsiHeightmap::lerpQ16(rows[z].fade, x1, x2) >> shift;
			}
		}
#endif
#endif

		static int_t ifloor(float v)
		{
			int_t i = (int_t)v;
			return v < (float)i ? i - 1 : i;
		}

		static float fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }
		static float lerpf(float t, float a, float b) { return a + t * (b - a); }

		// Runs 6144 times per chunk: 256 columns x 6 octaves x 4 cell corners,
		// on a hash that is unpredictable by construction. As an eight-way switch
		// that is a mispredicted branch each time, which the EE's in-order pipeline
		// pays for in full; as GRAD2_COEF_X/Z it is two loads and a multiply-add.
		//
		// One harmless difference from the switch, found by comparing all 8 cases
		// against it over 36864 operand pairs: a zero coefficient turns -0.0f into
		// +0.0f (j == 5 with x == 0.0f, j == 7 with z == 0.0f -- exactly on a
		// lattice line). The result feeds lerpf, a weighted sum and an integer
		// cast, and +0.0f and -0.0f are indistinguishable through all three, so no
		// generated block can differ.
		static float grad2(int_t hash, float x, float z)
		{
			const int_t j = hash & 7;
			return GRAD2_COEF_X[j] * x + GRAD2_COEF_Z[j] * z;
		}

		static AxisSample prepareAxisSample(float value)
		{
			const int_t cell = ifloor(value);
			const float fraction = value - (float)cell;
			return AxisSample{cell & 255, fraction, fade(fraction)};
		}

		static void prepareAxis(float coordinate, AxisSample (&continental)[4], AxisSample (&detail)[2])
		{
			float continentalCoordinate = coordinate * 0.0078125f;
			for (int_t octave = 0; octave < 4; ++octave)
			{
				continental[octave] = prepareAxisSample(continentalCoordinate);
				continentalCoordinate *= 2.0f;
			}

			float detailCoordinate = coordinate * 0.03125f + 100.0f;
			for (int_t octave = 0; octave < 2; ++octave)
			{
				detail[octave] = prepareAxisSample(detailCoordinate);
				detailCoordinate *= 2.0f;
			}
		}

		float perlin2Prepared(const AxisSample &x, const AxisSample &z) const
		{
			const int_t aa = perm[perm[x.cell] + z.cell];
			const int_t ab = perm[perm[x.cell] + z.cell + 1];
			const int_t ba = perm[perm[x.cell + 1] + z.cell];
			const int_t bb = perm[perm[x.cell + 1] + z.cell + 1];

			const float x1 = lerpf(x.fadeValue, grad2(aa, x.fraction, z.fraction),
				grad2(ba, x.fraction - 1.0f, z.fraction));
			const float x2 = lerpf(x.fadeValue, grad2(ab, x.fraction, z.fraction - 1.0f),
				grad2(bb, x.fraction - 1.0f, z.fraction - 1.0f));
			return lerpf(z.fadeValue, x1, x2);
		}
	};

	// One generator per world.  PS2 runs a single world at a time, so a lazily
	// (re)built instance keyed on the world seed is enough and avoids growing the
	// ChunkProviderGenerate layout / disturbing its RNG draw order.
#if PLATFORM_PC_LEGACY
	thread_local LiteHeightNoise *g_liteNoise = nullptr;
#else
	LiteHeightNoise *g_liteNoise = nullptr;
#endif

	LiteHeightNoise *liteNoiseFor(long_t seed)
	{
		if (g_liteNoise == nullptr || g_liteNoise->seed != seed)
		{
			delete g_liteNoise;
			g_liteNoise = new LiteHeightNoise(seed);
		}
		return g_liteNoise;
	}
}

// The heightmap terrain generator, in three resumable pieces. Together they are
// the one 26ms call this used to be (real-hardware logs 511a7be5/49e943e9/
// ab9a0d9c: 158 "generation step (BaseTerrain)" lines at 26-28ms, each a whole
// frame's worth of CPU on top of a normal frame, i.e. a drop to 20 FPS every
// time a chunk was generated):
//   heightmapPrepareBiomes()  biome lookup, per-column temperatures      ~4.5ms
//   heightmapPrepareBlend()   lattice blend + noise preparation          ~4.3ms
//   heightmapColumns(l0, l1)  the column loop for local X in [l0, l1)    ~1.05ms per X
// The incremental generation task (ChunkProviderGenerate::advanceGenerationTask)
// runs them as separate steps; generateTerrainHeightmap() below runs them back to
// back for the synchronous path.
void ChunkProviderGenerate::heightmapPrepareBiomes(int_t i, int_t j)
{
	constexpr int_t biomeMargin = 3;
	constexpr int_t biomeStride = 16 + biomeMargin * 2;
	constexpr int_t chunkBiomeCount = 16 * 16;
	const int_t chunkBlockX = JavaArithmetic::intMul(i, 16);
	const int_t chunkBlockZ = JavaArithmetic::intMul(j, 16);
	const int_t biomeX = JavaArithmetic::intSub(chunkBlockX, biomeMargin);
	const int_t biomeZ = JavaArithmetic::intSub(chunkBlockZ, biomeMargin);

	generationWorldChunkManager()->loadBlockGeneratorData(
		liteBiomeHalo, biomeX, biomeZ, biomeStride, biomeStride);
	if (biomesForGeneration.size() < static_cast<std::size_t>(chunkBiomeCount))
		biomesForGeneration.resize(static_cast<std::size_t>(chunkBiomeCount));
	if (generatedTemperatures.size() < static_cast<std::size_t>(chunkBiomeCount))
		generatedTemperatures.resize(static_cast<std::size_t>(chunkBiomeCount));

	constexpr biome_noise_real_t inverseBiomeFixedPoint =
		static_cast<biome_noise_real_t>(1.0f / 65536.0f);
	// Both the temperature and the blend sample are functions of the biome
	// alone (its fixed fields), and a chunk's halo holds a few biomes at
	// most: each is worked out once per call instead of once per column or
	// halo cell (256 + 484 times, each with soft-float arithmetic).
	struct BiomeMemo
	{
		BiomeGenBase *biome;
		biome_noise_real_t temperature;
		bool cold;
		LiteTerrain::BiomeBlendSample sample;
	};
	BiomeMemo memo[6];
	int_t memoCount = 0;
	auto memoFor = [&memo, &memoCount, inverseBiomeFixedPoint](BiomeGenBase *biome) -> const BiomeMemo &
	{
		for (int_t m = 0; m < memoCount; ++m)
		{
			if (memo[m].biome == biome)
				return memo[m];
		}
		BiomeMemo fresh;
		fresh.biome = biome;
		biome_noise_real_t temperature =
			static_cast<biome_noise_real_t>(biome->getIntTemperature()) * inverseBiomeFixedPoint;
		if (temperature > static_cast<biome_noise_real_t>(1.0f))
			temperature = static_cast<biome_noise_real_t>(1.0f);
		fresh.temperature = temperature;
		fresh.cold = temperature < PLATFORM_HEIGHTMAP_FREEZE_TEMP;
		const LiteTerrain::BiomeShape shape{biome->minHeight, biome->maxHeight};
		fresh.sample = LiteTerrain::makeBiomeBlendSample(shape);
		if (memoCount < 6)
		{
			memo[memoCount] = fresh;
			return memo[memoCount++];
		}
		memo[5] = fresh;
		return memo[5];
	};
	const std::size_t biomeSampleCount = static_cast<std::size_t>(biomeStride * biomeStride);
	if (liteBiomeSamples.size() < biomeSampleCount)
		liteBiomeSamples.resize(biomeSampleCount);
	// One biome over the whole halo, most chunks: nothing depends on where a
	// column or a lattice point is.
	std::size_t same = 1;
	while (same < biomeSampleCount && liteBiomeHalo[same] == liteBiomeHalo[0])
		++same;
	liteOneBiome = same == biomeSampleCount;
	if (liteOneBiome)
	{
		const BiomeMemo &biomeMemo = memoFor(liteBiomeHalo[0]);
		for (int_t column = 0; column < chunkBiomeCount; ++column)
		{
			biomesForGeneration[column] = biomeMemo.biome;
			generatedTemperatures[column] = biomeMemo.temperature;
		}
		std::memset(liteColdColumn, biomeMemo.cold ? 1 : 0, sizeof(liteColdColumn));
		liteBiomeSamples[0] = biomeMemo.sample;
		return;
	}
	for (int_t localX = 0; localX < 16; ++localX)
	{
		for (int_t localZ = 0; localZ < 16; ++localZ)
		{
			// Keep the existing PS2 X-major consumer layout. GenLayer itself is
			// Z-major, so changing this index order would rotate existing worlds.
			const std::size_t chunkIndex = static_cast<std::size_t>(localX * 16 + localZ);
			const std::size_t haloIndex = static_cast<std::size_t>(
				(localZ + biomeMargin) * biomeStride + localX + biomeMargin);
			BiomeGenBase *biome = liteBiomeHalo[haloIndex];
			biomesForGeneration[chunkIndex] = biome;
			const BiomeMemo &biomeMemo = memoFor(biome);
			generatedTemperatures[chunkIndex] = biomeMemo.temperature;
			liteColdColumn[chunkIndex] = biomeMemo.cold ? 1 : 0;
		}
	}

	for (std::size_t index = 0; index < biomeSampleCount; ++index)
		liteBiomeSamples[index] = memoFor(liteBiomeHalo[index]).sample;
}

void ChunkProviderGenerate::heightmapPrepareBlend(int_t i, int_t j)
{
	constexpr int_t biomeMargin = 3;
	constexpr int_t biomeStride = 16 + biomeMargin * 2;
	constexpr int_t latticeShift = 2;
	constexpr int_t latticeAxis = (16 >> latticeShift) + 1;
	const int_t chunkBlockX = JavaArithmetic::intMul(i, 16);
	const int_t chunkBlockZ = JavaArithmetic::intMul(j, 16);

	LiteHeightNoise *noise = liteNoiseFor(worldObj->getRandomSeed());

	// Blend once per lattice point instead of once per block: the biome field is
	// constant across each 4x4 cell, so the per-block kernel was re-evaluating
	// 6400 weighted samples for 36 distinct inputs. Columns interpolate between
	// the four surrounding lattice results (heightmapColumns()).
	if (liteOneBiome)
	{
		const LiteTerrain::BiomeShape shape = LiteTerrain::blendBiomeShape(0, 0,
			[this](int_t, int_t) -> const LiteTerrain::BiomeBlendSample & { return liteBiomeSamples[0]; });
		for (int_t latticeX = 0; latticeX < latticeAxis; ++latticeX)
			for (int_t latticeZ = 0; latticeZ < latticeAxis; ++latticeZ)
				liteLatticeShape[latticeX][latticeZ] = shape;
	}
	else
	for (int_t latticeX = 0; latticeX < latticeAxis; ++latticeX)
	{
		for (int_t latticeZ = 0; latticeZ < latticeAxis; ++latticeZ)
		{
			liteLatticeShape[latticeX][latticeZ] = LiteTerrain::blendBiomeShape(
				(latticeX << latticeShift) + biomeMargin,
				(latticeZ << latticeShift) + biomeMargin,
				[this, biomeStride](int_t x, int_t z) -> const LiteTerrain::BiomeBlendSample &
				{
					return liteBiomeSamples[static_cast<std::size_t>(z * biomeStride + x)];
				});
		}
	}
#if PLATFORM_DSI
	// heightmapColumns() runs four times a chunk on the same lattice: its
	// fixed-point form is made once, here (the same rounding as it used).
	for (int_t a = 0; a < 5; ++a)
		for (int_t b = 0; b < 5; ++b)
		{
			if (liteOneBiome && (a | b) != 0)
			{
				liteLatticeQ16[a][b][0] = liteLatticeQ16[0][0][0];
				liteLatticeQ16[a][b][1] = liteLatticeQ16[0][0][1];
				continue;
			}
			const float base = liteLatticeShape[a][b].baseHeight;
			const float variation = liteLatticeShape[a][b].heightVariation;
			liteLatticeQ16[a][b][0] = static_cast<std::int32_t>(base * 65536.0f + (base < 0.0f ? -0.5f : 0.5f));
			liteLatticeQ16[a][b][1] = static_cast<std::int32_t>(variation * 65536.0f + (variation < 0.0f ? -0.5f : 0.5f));
		}
#endif
#if PLATFORM_DSI
	noise->prepareChunkQ16(chunkBlockX, chunkBlockZ);
	if (WorldGenProfile::opticraftLightTerrain())
		noise->prepareLatticeQ16(chunkBlockX, chunkBlockZ);
#else
	noise->prepareChunk(chunkBlockX, chunkBlockZ);
#endif
}

void ChunkProviderGenerate::heightmapColumns(byte_t *abyte0, int_t l0, int_t l1)
{
	constexpr int_t latticeShift = 2;
	constexpr float latticeInverseStep = 1.0f / (float)(1 << latticeShift);
	const int_t seaLevel   = PLATFORM_HEIGHTMAP_SEA_LEVEL;
	const byte_t stoneId   = (byte_t)Block::stone->blockID;
	const byte_t waterId   = (byte_t)Block::waterStill->blockID;
	const byte_t iceId     = (byte_t)Block::ice->blockID;

	LiteHeightNoise *noise = liteNoiseFor(worldObj->getRandomSeed());

	// Surface-depth noise scale. replaceBlocksForBiome() computes
	// depth = stoneNoise / 3 + 3 + rand * 0.25, and the detail octaves land in
	// about -1..1, so 6 keeps the vanilla 1..5 block spread of dirt over stone.
	constexpr float detailToStoneNoise = 6.0f;

	// abyte0 is a fresh 32768-zero buffer, so air (0) above the terrain needs no
	// writes.  Block index layout matches replaceBlocksForBiome():
	//   index = (l*16 + k)*128 + y , worldX = i*16 + l , worldZ = j*16 + k
#if PLATFORM_DSI
	// DSi: the whole column computation in 16.16 fixed point (see
	// dsi/world/DsiHeightmapQ16.h). Host check against the float loop below on
	// 102 400 random columns: 69 heights differ by exactly one block, max error
	// 0.005 blocks. The lattice shapes are converted once per call.
	DsiHeightmap::Shape latticeQ16[5][5];
	for (int_t a = 0; a < 5; ++a)
		for (int_t b = 0; b < 5; ++b)
		{
			latticeQ16[a][b].baseHeight = liteLatticeQ16[a][b][0];
			latticeQ16[a][b].heightVariation = liteLatticeQ16[a][b][1];
		}
	constexpr float kQ16ToStoneNoise = detailToStoneNoise / 65536.0f;
	static_assert(kQ16ToStoneNoise == 6.0f / 65536.0f, "replaceBlocksForBiomeHeightmap() rebuilds stoneNoise with it");
	// Worlds made with the option take the lighter column noise (the coarse
	// continental octaves interpolated from the lattice); older worlds keep the
	// per-column one they were generated with.
	const bool lightNoise = WorldGenProfile::opticraftLightTerrain();
	const bool wordAligned = (reinterpret_cast<std::uintptr_t>(abyte0) & 3u) == 0u;
#if Q16_PERLIN_PARTS
	static_assert(latticeShift == 2, "columnShapeLatticeQ16() takes quarter fractions");
	bool latticeFits = true;
	for (int_t a = 0; a < 5; ++a)
		for (int_t b = 0; b < 5; ++b)
			latticeFits = latticeFits && DsiHeightmap::shapeFitsLattice(latticeQ16[a][b]);
#endif
#if Q16_PERLIN_PARTS
	// Per lattice x (four columns: one stepped call): which of its four cells
	// have one shape at all four corners, and that shape's ColumnShape.
	int_t cellsLatticeX = -1;
	bool cellUniform[4] = {};
	DsiHeightmap::ColumnShape cellShape[4];
#endif
	for (int_t l = l0; l < l1; l++)
	{
		const int_t latticeX = l >> latticeShift;
		const std::int32_t fractionXQ16 = (l & ((1 << latticeShift) - 1)) * 16384;
#if Q16_PERLIN_PARTS
		std::int32_t columnContinental[16], columnDetail[16];
		DsiHeightmap::ColumnShape columnShapes[16];
		if (latticeFits)
		{
			noise->surfaceNoiseColumnQ16(l, lightNoise, columnContinental, columnDetail);
			// The lattice part of the surface formula for the column's 16
			// rows, a 4-row cell at a time. Where the cell's four corner
			// shapes are one shape (one biome around: most cells), the
			// bilinear sum is 16 times it and >> 4 gives it back exactly, so
			// every row of the cell -- and of the cell in the lattice x's
			// other columns -- has that shape's ColumnShape: worked out once
			// for the four columns instead of sixteen times, the same values.
			if (latticeX != cellsLatticeX)
			{
				cellsLatticeX = latticeX;
				for (int_t cellZ = 0; cellZ < 4; ++cellZ)
				{
					const DsiHeightmap::Shape &s00 = latticeQ16[latticeX][cellZ];
					const DsiHeightmap::Shape &s10 = latticeQ16[latticeX + 1][cellZ];
					const DsiHeightmap::Shape &s01 = latticeQ16[latticeX][cellZ + 1];
					const DsiHeightmap::Shape &s11 = latticeQ16[latticeX + 1][cellZ + 1];
					cellUniform[cellZ] = ((s00.baseHeight ^ s10.baseHeight) | (s00.baseHeight ^ s01.baseHeight) |
						(s00.baseHeight ^ s11.baseHeight) | (s00.heightVariation ^ s10.heightVariation) |
						(s00.heightVariation ^ s01.heightVariation) | (s00.heightVariation ^ s11.heightVariation)) == 0;
					if (cellUniform[cellZ])
						cellShape[cellZ] = DsiHeightmap::columnShapeLatticeQ16(s00, s10, s01, s11, l & 3, 0,
							PLATFORM_HEIGHTMAP_BASE_HEIGHT, PLATFORM_HEIGHTMAP_AMPLITUDE);
				}
			}
			for (int_t cellZ = 0; cellZ < 4; ++cellZ)
			{
				DsiHeightmap::ColumnShape *cell = columnShapes + cellZ * 4;
				if (cellUniform[cellZ])
				{
					cell[0] = cellShape[cellZ];
					cell[1] = cellShape[cellZ];
					cell[2] = cellShape[cellZ];
					cell[3] = cellShape[cellZ];
					continue;
				}
				const DsiHeightmap::Shape &s00 = latticeQ16[latticeX][cellZ];
				const DsiHeightmap::Shape &s10 = latticeQ16[latticeX + 1][cellZ];
				const DsiHeightmap::Shape &s01 = latticeQ16[latticeX][cellZ + 1];
				const DsiHeightmap::Shape &s11 = latticeQ16[latticeX + 1][cellZ + 1];
#pragma GCC unroll 1
				for (int_t row = 0; row < 4; ++row)
					cell[row] = DsiHeightmap::columnShapeLatticeQ16(s00, s10, s01, s11, l & 3, row,
						PLATFORM_HEIGHTMAP_BASE_HEIGHT, PLATFORM_HEIGHTMAP_AMPLITUDE);
			}
		}
#endif
		// The column's heights, then the member arrays, then the fills, each
		// a loop of its own: one loop around everything (the fills are calls,
		// the fallback takes many values) kept the ARM9 reloading its counters
		// and pointers from the stack every column.
		std::int32_t heightsQ16[16], fallbackDetails[16];
		const std::int32_t *details = fallbackDetails;
#if Q16_PERLIN_PARTS
		if (latticeFits)
		{
			// The same heights as below: the lattice part of the surface
			// formula in 32-bit products (above), the noise from gradient
			// parts.
			for (int_t k = 0; k < 16; k++)
				heightsQ16[k] = DsiHeightmap::surfaceFromShapeQ16(columnContinental[k], columnDetail[k], columnShapes[k],
					PLATFORM_HEIGHTMAP_AMPLITUDE);
			details = columnDetail;
		}
		else
#endif
		{
			for (int_t k = 0; k < 16; k++)
			{
				const int_t latticeZ = k >> latticeShift;
				const std::int32_t fractionZQ16 = (k & ((1 << latticeShift) - 1)) * 16384;
				std::int32_t detailQ16 = 0;
				heightsQ16[k] = lightNoise
					? noise->surfaceYLightQ16(l, k,
						latticeQ16[latticeX][latticeZ], latticeQ16[latticeX + 1][latticeZ],
						latticeQ16[latticeX][latticeZ + 1], latticeQ16[latticeX + 1][latticeZ + 1],
						fractionXQ16, fractionZQ16, detailQ16)
					: noise->surfaceYQ16(l, k,
						latticeQ16[latticeX][latticeZ], latticeQ16[latticeX + 1][latticeZ],
						latticeQ16[latticeX][latticeZ + 1], latticeQ16[latticeX + 1][latticeZ + 1],
						fractionXQ16, fractionZQ16, detailQ16);
				fallbackDetails[k] = detailQ16;
			}
		}
		std::int32_t heights[16];
		for (int_t k = 0; k < 16; k++)
		{
			int_t h = static_cast<int_t>(heightsQ16[k] >> 16);
			if (h < 1)   h = 1;
			if (h > 120) h = 120;

			const int_t col = l * 16 + k;
			liteColumnTop[col] = static_cast<byte_t>(h < seaLevel ? seaLevel - 1 : h);
			liteTerrainHeight[col] = static_cast<byte_t>(h);
			// stoneNoise (detailQ16 * kQ16ToStoneNoise) is only read where
			// replaceBlocksForBiomeHeightmap() falls back to the float depth;
			// it works it out from liteDetailQ16 there.
			liteDetailQ16[col] = details[k];
			heights[k] = h;
		}
		byte_t *column = abyte0 + l * 16 * 128;
		for (int_t k = 0; k < 16; ++k, column += 128)
		{
			const int_t h = heights[k];
			if (wordAligned)
			{
				// Both fills from a word boundary: the water from the word
				// holding y = h + 1 (its bytes up to h are the stone's next),
				// the stone from y = 0, which replaceBlocksForBiomeHeightmap()
				// always makes bedrock (its y = 0 draw cannot fail) and nothing
				// reads before. The same column as the fills from y = 1 and
				// y = h + 1, without memset()'s unaligned start.
				if (h < seaLevel - 1)
				{
					const int_t waterFrom = (h + 1) & ~3;
					__aeabi_memset4(column + waterFrom, static_cast<std::size_t>(seaLevel - waterFrom), waterId);
				}
				__aeabi_memset4(column, static_cast<std::size_t>(h + 1), stoneId);
			}
			else
			{
				std::memset(column + 1, stoneId, static_cast<std::size_t>(h));
				if (h < seaLevel - 1)
					std::memset(column + h + 1, waterId, static_cast<std::size_t>(seaLevel - h - 1));
			}
			if (h < seaLevel - 1 && liteColdColumn[l * 16 + k] != 0)
				column[seaLevel - 1] = iceId;
		}
	}
	(void)latticeInverseStep;
	(void)detailToStoneNoise;
#else
	for (int_t l = l0; l < l1; l++)
	{
		const int_t latticeX = l >> latticeShift;
		const float fractionX = (float)(l & ((1 << latticeShift) - 1)) * latticeInverseStep;
		for (int_t k = 0; k < 16; k++)
		{
			const int_t latticeZ = k >> latticeShift;
			const float fractionZ = (float)(k & ((1 << latticeShift) - 1)) * latticeInverseStep;
			const LiteTerrain::BiomeShape &shape00 = liteLatticeShape[latticeX][latticeZ];
			const LiteTerrain::BiomeShape &shape10 = liteLatticeShape[latticeX + 1][latticeZ];
			const LiteTerrain::BiomeShape &shape01 = liteLatticeShape[latticeX][latticeZ + 1];
			const LiteTerrain::BiomeShape &shape11 = liteLatticeShape[latticeX + 1][latticeZ + 1];
			const LiteTerrain::BiomeShape biome = LiteTerrain::bilinearBiomeShape(
				shape00, shape10, shape01, shape11, fractionX, fractionZ);

			float detail = 0.0f;
			int_t h = (int_t)noise->surfaceYPrepared(l, k, biome, detail);
			if (h < 1)   h = 1;
			if (h > 120) h = 120;

			const int_t col = l * 16 + k;
			const int_t base = col * 128;
			liteColumnTop[col] = static_cast<byte_t>(h < seaLevel ? seaLevel - 1 : h);
			liteTerrainHeight[col] = static_cast<byte_t>(h);
			stoneNoise[col] = static_cast<terrain_noise_real_t>(detail * detailToStoneNoise);

			// Cold columns freeze the very top water block, mirroring the ice
			// rule the 3D generator applied at sea level - 1. Threshold is tunable
			// (PLATFORM_HEIGHTMAP_FREEZE_TEMP) so float biome noise does not sprinkle
			// ice onto temperate beaches.
			const bool cold = generatedTemperatures[col] < PLATFORM_HEIGHTMAP_FREEZE_TEMP;

			std::memset(abyte0 + base + 1, stoneId, static_cast<std::size_t>(h));

			if (h < seaLevel)
			{
				const int_t waterCount = seaLevel - h - 1;
				if (waterCount > 0)
					std::memset(abyte0 + base + h + 1, waterId, static_cast<std::size_t>(waterCount));
				if (cold && h < seaLevel - 1)
					abyte0[base + (seaLevel - 1)] = iceId;
			}
		}
	}
#endif
}

void ChunkProviderGenerate::generateTerrainHeightmap(int_t i, int_t j, byte_t *abyte0)
{
#if PLATFORM_DSI
	const long_t dsiHmStartNs = System::nanoTime();
#endif
	heightmapPrepareBiomes(i, j);
#if PLATFORM_DSI
	const long_t dsiHmBiomesNs = System::nanoTime();
#endif
	heightmapPrepareBlend(i, j);
#if PLATFORM_DSI
	const long_t dsiHmBlendNs = System::nanoTime();
#endif
	heightmapColumns(abyte0, 0, 16);
#if PLATFORM_DSI
	{
		const long_t dsiHmEndNs = System::nanoTime();
		const long_t dsiHmTotalUs = (dsiHmEndNs - dsiHmStartNs) / 1000;
		if (dsiHmTotalUs >= 20000)
			MC_LOG_INFO("dsi", "heightmap %d,%d took %lldus (one call): biomes=%lld blend+prep=%lld columns=%lld us\n",
				(int)i, (int)j, (long long)dsiHmTotalUs,
				(long long)((dsiHmBiomesNs - dsiHmStartNs) / 1000),
				(long long)((dsiHmBlendNs - dsiHmBiomesNs) / 1000),
				(long long)((dsiHmEndNs - dsiHmBlendNs) / 1000));
	}
#endif
}


#if PLATFORM_DSI
void ChunkProviderGenerate::dsiProbeTerrainHeights(int_t chunkX, int_t chunkZ, byte_t *scratch, byte_t heights[256])
{
#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
	// The pass works in the members a stepped task keeps its first stages'
	// results in: a task caught between them starts its chunk again.
	if (generationTask.active)
		generationSharedStateClobbered = true;
#endif
	// generateTerrainHeightmap()'s three pieces, without its slow-call log
	// (a land search runs dozens of them on purpose).
	heightmapPrepareBiomes(chunkX, chunkZ);
	heightmapPrepareBlend(chunkX, chunkZ);
	heightmapColumns(scratch, 0, 16);
	for (int_t x = 0; x < 16; ++x)
		for (int_t z = 0; z < 16; ++z)
			heights[z * 16 + x] = liteTerrainHeight[x * 16 + z];
}
#endif

#if PLATFORM_DSI
namespace
{
	typedef std::uint32_t __attribute__((__may_alias__)) LiteColumnWord;

	// No biome tops or fills a column with water (grass, dirt, sand, mycelium):
	// the surface pass then writes water only as the y = 62 top of a depth-0
	// column at h = 62. Asked once; the biome list does not change.
	bool biomesPutNoWater()
	{
		static int answer = -1;
		if (answer < 0)
		{
			const int moving = Block::waterMoving->blockID, still = Block::waterStill->blockID;
			answer = 1;
			for (const BiomeGenBase *biome : BiomeGenBase::biomeList)
			{
				if (biome == nullptr)
					continue;
				const int top = static_cast<std::uint8_t>(biome->topBlock);
				const int filler = static_cast<std::uint8_t>(biome->fillerBlock);
				if (top == moving || top == still || filler == moving || filler == still)
					answer = 0;
			}
		}
		return answer != 0;
	}
}

// The caves' water test answers from where the water is (MapGenCaves.h), as
// for Breeze: heightmapColumns() filled y = h + 1 .. 62 with water (h < 62)
// and froze y = 62 of a cold column, and the surface pass added it only at
// y = 62 of a column with h = 62 (read back here). Its bedrock at y <= 4 could
// break the water of a column with h < 4: then no summary, and the caves read
// the blocks. Four columns a word: h <= 120, so no byte carries into the next.
void ChunkProviderGenerate::caveWaterSummary(int_t chunkX, int_t chunkZ, const byte_t *blocks)
{
	CaveWaterColumns &water = g_caveWaterColumns;
	water.blocks = nullptr;
	const std::uint8_t waterMoving = static_cast<std::uint8_t>(Block::waterMoving->blockID);
	const std::uint8_t waterStill = static_cast<std::uint8_t>(Block::waterStill->blockID);
	const LiteColumnWord *heights = reinterpret_cast<const LiteColumnWord *>(liteTerrainHeight);
	const LiteColumnWord *colds = reinterpret_cast<const LiteColumnWord *>(liteColdColumn);
	LiteColumnWord *out = reinterpret_cast<LiteColumnWord *>(water.column);
	std::uint32_t minLanes = 0x7F7F7F7Fu; // per byte: the lowest h seen
	bool topWater = false;                // a column whose only water is y = 62
	for (int_t i = 0; i < 64; ++i)
	{
		const std::uint32_t h = heights[i];
		const std::uint32_t dryMask = (((h + 0x42424242u) & 0x80808080u) >> 7) * 0xFFu; // h >= 62
		std::uint32_t low = ((h + 0x01010101u) | (colds[i] << 6)) & ~dryMask;
		const std::uint32_t at62 = h ^ 0x3E3E3E3Eu;
		if (((at62 - 0x01010101u) & ~at62 & 0x80808080u) != 0u)
		{
			for (int_t b = 0; b < 4; ++b)
			{
				const std::uint8_t id = static_cast<std::uint8_t>(blocks[(i * 4 + b) * 128 + 62]);
				if (((h >> (8 * b)) & 0xFFu) == 62u && (id == waterStill || id == waterMoving))
				{
					low |= 62u << (8 * b);
					topWater = true;
				}
			}
		}
		out[i] = low;
		// Byte-wise minimum: 128 + min - h has bit 7 set where min >= h.
		const std::uint32_t takeMask = ((((minLanes | 0x80808080u) - h) & 0x80808080u) >> 7) * 0xFFu;
		minLanes = (h & takeMask) | (minLanes & ~takeMask);
	}
	std::uint32_t minHeight = 127;
	for (int_t b = 0; b < 4; ++b)
	{
		const std::uint32_t lane = (minLanes >> (8 * b)) & 0xFFu;
		if (lane < minHeight)
			minHeight = lane;
	}
	if (minHeight < 4 || !biomesPutNoWater())
		return;
	// The lowest water: above the lowest column under the sea, else the y = 62 tops.
	water.lowest = static_cast<std::uint8_t>(minHeight < 62 ? minHeight + 1 : (topWater ? 62 : 0));
	water.chunkX = chunkX;
	water.chunkZ = chunkZ;
	water.blocks = blocks;
}
#endif

void ChunkProviderGenerate::replaceBlocksForBiomeHeightmap(int_t chunkX, int_t chunkZ, byte_t *blocks,
	BiomeGenBase **biomes)
{
	constexpr int_t seaLevel = 63;
	const byte_t stoneId = static_cast<byte_t>(Block::stone->blockID);
	const byte_t bedrockId = static_cast<byte_t>(Block::bedrock->blockID);
	const byte_t iceId = static_cast<byte_t>(Block::ice->blockID);
	const byte_t waterId = static_cast<byte_t>(Block::waterStill->blockID);
	const byte_t sandId = static_cast<byte_t>(Block::sand->blockID);
	const byte_t sandstoneId = static_cast<byte_t>(Block::sandStone->blockID);

#if defined(DSI_PLATFORM)
	// The same draws in the same order as the loop in the #else branch, on a
	// copy of the state held in registers: the byte stores may alias the
	// member, which made the compiler load and store it around every draw
	// (the five bedrock draws a column were 41% of this pass on the DS).
	// Written back at the end.
	Random draws = rand;
	for (int_t localX = 0; localX < 16; ++localX)
	{
		for (int_t localZ = 0; localZ < 16; ++localZ)
		{
			const BiomeGenBase *biome = biomes[localZ + localX * 16];
			const int_t columnIndex = localZ * 16 + localX;
			const int_t base = columnIndex * 128;
			const int_t surfaceY = liteTerrainHeight[columnIndex] & 0xff;

			// depthRandom = nextDoubleFloat(): its two draws here, its float only
			// where the integer depth below cannot decide (taken again from the
			// state before them).
			const ulong_t depthState = draws.rawState();
			const std::uint32_t drawHigh = static_cast<std::uint32_t>(draws.nextInline(26));
			const std::uint32_t drawLow = static_cast<std::uint32_t>(draws.nextInline(27));
			int_t depth = 0;
			bool depthDone = false;
			// stoneNoise is exactly 3d / 32768 (d: liteDetailQ16, 3d within 24
			// bits), so the float path's / 3 and + 3 are exact: b = (d + 98304)
			// / 32768. Only + depthRandom / 4 rounds, and it can only change the
			// truncated result when the sum lies within half an ulp below an
			// integer: there (a 2^-19 margin) the float expression decides.
			// Five soft-float operations a column otherwise.
			if (std::is_same<terrain_noise_real_t, float>::value)
			{
				const std::int32_t d = liteDetailQ16[columnIndex];
				if (d > -98304 && d < 163840) // 0 < b < 8: an ulp of the sum is at most 2^-21
				{
					const std::uint32_t b = static_cast<std::uint32_t>(d + 98304);
					const std::uint32_t whole = b >> 15, frac15 = b & 32767u;
					// depthRandom / 4 in Q32 from the draws' 53-bit fraction f:
					// floor(f / 2^23), within 33 of floor(float(f / 2^53) * 2^30)
					// (the float keeps 24 bits: off by at most 2^7 in Q32), so
					// with 64 more margin on both sides the sum lands on the
					// same side as the exact test (< 2^32 - 2^13, >= 2^32).
					// Host check against the float expression: 24 million
					// decided columns, 5 million at the margins, all the same.
					const std::uint32_t rQ30 = (drawHigh << 4) | (drawLow >> 23);
					const std::uint64_t fracQ32 = (static_cast<std::uint64_t>(frac15) << 17) + rQ30;
					const std::uint64_t one = 1ull << 32;
					if (fracQ32 < one - (1u << 13) - 64u || fracQ32 >= one + 64u)
					{
						depth = static_cast<int_t>(whole + (fracQ32 >= one ? 1u : 0u));
						depthDone = true;
					}
				}
			}
			if (!depthDone)
			{
				Random again = draws;
				again.restoreRawState(depthState);
				const terrain_noise_real_t depthRandom = static_cast<terrain_noise_real_t>(again.nextDoubleFloat());
				stoneNoise[columnIndex] = static_cast<terrain_noise_real_t>(
					static_cast<float>(liteDetailQ16[columnIndex]) * (6.0f / 65536.0f));
				depth = JavaArithmetic::floatToInt(
					stoneNoise[columnIndex] / static_cast<terrain_noise_real_t>(3.0f)
					+ static_cast<terrain_noise_real_t>(3.0f)
					+ depthRandom * static_cast<terrain_noise_real_t>(0.25f));
			}

			byte_t topBlock = biome->topBlock;
			byte_t fillerBlock = biome->fillerBlock;

			if (surfaceY >= 1 && blocks[base + surfaceY] == stoneId)
			{
				if (depth <= 0)
				{
					topBlock = 0;
					fillerBlock = stoneId;
				}

				if (surfaceY < seaLevel && topBlock == 0)
					topBlock = biome->getFloatTemperature() < 0.15f ? iceId : waterId;

				blocks[base + surfaceY] = surfaceY >= seaLevel - 1 ? topBlock : fillerBlock;

				// The filler, `depth` blocks down from the top (as far as y = 1),
				// a run at a time; where it ran out as sand, nextInt(4) more of
				// sandstone (next(31) >> 29) -- drawn even with no room left.
				int_t room = surfaceY - 1;
				if (depth > 0 && room >= 1)
				{
					byte_t *at = blocks + base + room;
					const int_t run = depth < room ? depth : room;
					for (int_t i = 0; i < run; ++i)
						*at-- = fillerBlock;
					room -= run;
					if (run == depth && fillerBlock == sandId)
					{
						const int_t extra = static_cast<int_t>(static_cast<std::uint32_t>(draws.nextInline(31)) >> 29);
						const int_t sandstoneRun = extra < room ? extra : room;
						for (int_t i = 0; i < sandstoneRun; ++i)
							*at-- = sandstoneId;
					}
				}
			}

			// Bedrock at y = 4 down to 0 where y <= nextInt(5). At y = 0 that
			// always holds: its draw needs only nextInt()'s rejection loop
			// (u - u % 5 + 4 overflows exactly for u >= 2^31 - 3).
			for (int_t y = 4; y >= 1; --y)
			{
				if (y <= draws.nextInt5Inline())
					blocks[base + y] = bedrockId;
			}
			while (static_cast<std::uint32_t>(draws.nextInline(31)) >= 0x7ffffffdu)
			{
			}
			blocks[base] = bedrockId;
		}
	}
	rand = draws;
#else
	for (int_t localX = 0; localX < 16; ++localX)
	{
		for (int_t localZ = 0; localZ < 16; ++localZ)
		{
			BiomeGenBase *biome = biomes[localZ + localX * 16];
			const float temperature = biome->getFloatTemperature();
			const int_t columnIndex = localZ * 16 + localX;
			const int_t base = columnIndex * 128;
			const int_t surfaceY = liteTerrainHeight[columnIndex] & 0xff;

			terrain_noise_real_t depthRandom = static_cast<terrain_noise_real_t>(0.0f);
			int_t depth;
			depthRandom = static_cast<terrain_noise_real_t>(rand.nextDoubleFloat());
			depth = JavaArithmetic::floatToInt(
				stoneNoise[columnIndex] / static_cast<terrain_noise_real_t>(3.0f)
				+ static_cast<terrain_noise_real_t>(3.0f)
				+ depthRandom * static_cast<terrain_noise_real_t>(0.25f));

			byte_t topBlock = biome->topBlock;
			byte_t fillerBlock = biome->fillerBlock;
			int_t remainingDepth = depth;

			if (surfaceY >= 1 && blocks[base + surfaceY] == stoneId)
			{
				if (depth <= 0)
				{
					topBlock = 0;
					fillerBlock = stoneId;
				}
				else if (surfaceY >= seaLevel - 4 && surfaceY <= seaLevel + 1)
				{
					topBlock = biome->topBlock;
					fillerBlock = biome->fillerBlock;
				}

				if (surfaceY < seaLevel && topBlock == 0)
					topBlock = temperature < 0.15f ? iceId : waterId;

				blocks[base + surfaceY] = surfaceY >= seaLevel - 1 ? topBlock : fillerBlock;

				for (int_t y = surfaceY - 1; y >= 1 && remainingDepth > 0; --y)
				{
					--remainingDepth;
					blocks[base + y] = fillerBlock;
					if (remainingDepth == 0 && fillerBlock == sandId)
					{
						remainingDepth = rand.nextInt(4);
						fillerBlock = sandstoneId;
					}
				}
			}

			for (int_t y = 4; y >= 0; --y)
			{
				if (y <= rand.nextInt5Inline())
					blocks[base + y] = bedrockId;
			}
		}
	}
#endif
#if PLATFORM_DSI
	caveWaterSummary(chunkX, chunkZ, blocks);
#else
	(void)chunkX;
	(void)chunkZ;
#endif
}

#endif // PLATFORM_USE_HEIGHTMAP_TERRAIN
