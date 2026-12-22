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
#include "WorldGenProfile.h"
#endif

#include <cstdint>
#include <cstring>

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
			// DsiHeightmap::gradientPartsZ()), for the chunk's two x cells.
			for (int_t octave = 0; octave < 6; ++octave)
			{
				q16BaseCellX[octave] = axisX(0, octave).cell;
				q16BaseCellZ[octave] = axisZ(0, octave).cell;
				q16SplitZ[octave] = 16;
				for (int_t z = 0; z < 16; ++z)
				{
					if (q16SplitZ[octave] == 16 && axisZ(z, octave).cell != q16BaseCellZ[octave])
						q16SplitZ[octave] = static_cast<std::uint8_t>(z);
					ZParts &parts = q16ZParts[octave][z];
					for (int_t xi = 0; xi < 2; ++xi)
						DsiHeightmap::gradientPartsZ(perm, (q16BaseCellX[octave] + xi) & 255, axisZ(z, octave),
							parts.gradient[xi]);
					parts.fade = axisZ(z, octave).fade;
				}
			}
#endif
		}

		// The light variant's lattice (WorldGenProfile::kSimplified): the three
		// coarse continental octaves at the chunk's 5x5 points, every 4 blocks
		// (the last row/column is the next chunk's first: shared, so the
		// interpolated terrain meets across chunk edges).
		// full (Breeze): the whole surface noise at the lattice -- the finest
		// continental octave and both detail octaves too (q16BreezeContinental/
		// Detail, normalised), so a column is a bilinear blend of four points
		// and needs no noise of its own (see heightmapColumns()).
		void prepareLatticeQ16(int_t chunkBlockX, int_t chunkBlockZ, bool full = false)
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
				{
					q16CoarseLattice[a][b] = DsiHeightmap::continentalCoarseQ16(perm, latticeX[a], latticeZ[b]);
					if (!full)
						continue;
					const std::int32_t c3 = DsiHeightmap::perlin2Q16(perm, latticeX[a][3], latticeZ[b][3]);
					q16BreezeContinental[a][b] = DsiHeightmap::mulQ16(q16CoarseLattice[a][b] + (c3 >> 3), 34953); // / 1.875
					q16BreezeDetail[a][b] = DsiHeightmap::detailQ16(perm, detailX[a], detailZ[b]);
				}
		}

		// Breeze: the lattice point's continental and detail sums.
		void breezeLattice(int_t a, int_t b, std::int32_t &continental, std::int32_t &detail) const
		{
			continental = q16BreezeContinental[a][b];
			detail = q16BreezeDetail[a][b];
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
		void surfaceNoiseColumnQ16(int_t x, bool light, std::int32_t (&continental)[16], std::int32_t (&detail)[16]) const
		{
			std::int32_t sums[2][16];
			for (int_t z = 0; z < 16; ++z)
			{
				sums[0][z] = 0;
				sums[1][z] = 0;
			}
#pragma GCC unroll 1
			for (int_t octave = light ? 3 : 0; octave < 6; ++octave)
			{
				const DsiHeightmap::Axis &ax = axisX(x, octave);
				std::int32_t gx[2][4];
				DsiHeightmap::gradientPartsX(perm, ax, q16BaseCellZ[octave], gx[0]);
				DsiHeightmap::gradientPartsX(perm, ax, (q16BaseCellZ[octave] + 1) & 255, gx[1]);
				const int_t xi = (ax.cell - q16BaseCellX[octave]) & 1;
				const std::int32_t fadeX = ax.fade;
				const int_t shift = octave < 4 ? octave : octave - 4;
				std::int32_t *sum = sums[octave < 4 ? 0 : 1];
				// perlin2PartsQ16() row by row (the same three lerps), the rows
				// before the octave's second z cell against its first.
				const int_t split = q16SplitZ[octave];
				addOctaveRows(sum, q16ZParts[octave], 0, split, xi, gx[0], fadeX, shift);
				addOctaveRows(sum, q16ZParts[octave], split, 16, xi, gx[1], fadeX, shift);
			}
			for (int_t z = 0; z < 16; ++z)
			{
				if (light)
				{
					const int_t cellX = x >> 2;
					const int_t cellZ = z >> 2;
					const std::int32_t fractionX = (x & 3) * 16384;
					const std::int32_t fractionZ = (z & 3) * 16384;
					const std::int32_t c00 = q16CoarseLattice[cellX][cellZ], c10 = q16CoarseLattice[cellX + 1][cellZ];
					const std::int32_t c01 = q16CoarseLattice[cellX][cellZ + 1], c11 = q16CoarseLattice[cellX + 1][cellZ + 1];
					const std::int32_t near = c00 + DsiHeightmap::mulQ16(fractionX, c10 - c00);
					const std::int32_t far = c01 + DsiHeightmap::mulQ16(fractionX, c11 - c01);
					const std::int32_t coarse = near + DsiHeightmap::mulQ16(fractionZ, far - near);
					continental[z] = DsiHeightmap::mulQ16(coarse + sums[0][z], 34953); // / 1.875
				}
				else
				{
					continental[z] = DsiHeightmap::mulQ16(sums[0][z], 34953); // / 1.875
				}
				detail[z] = DsiHeightmap::mulQ16(sums[1][z], 43691); // / 1.5
			}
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
		std::int32_t q16BreezeContinental[5][5] = {};
		std::int32_t q16BreezeDetail[5][5] = {};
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
		std::int32_t q16BaseCellX[6] = {};
		std::int32_t q16BaseCellZ[6] = {};
		// Per octave and row: the z parts of the gradients for the chunk's two
		// x cells, and the row's fade, read together down a column.
		struct ZParts
		{
			std::int32_t gradient[2][4];
			std::int32_t fade;
		};
		ZParts q16ZParts[6][16] = {};
		// sum[z] += (octave value) >> shift for rows [from, to), one x part.
		static void addOctaveRows(std::int32_t *sum, const ZParts *rows, int_t from, int_t to, int_t xi,
			const std::int32_t (&gx)[4], std::int32_t fadeX, int_t shift)
		{
			const std::int32_t gaa = gx[0], gba = gx[1], gab = gx[2], gbb = gx[3];
#pragma GCC unroll 1
			for (int_t z = from; z < to; ++z)
			{
				const std::int32_t *gz = rows[z].gradient[xi];
				const std::int32_t aa = gaa + gz[0];
				const std::int32_t ba = gba + gz[1];
				const std::int32_t ab = gab + gz[2];
				const std::int32_t bb = gbb + gz[3];
				const std::int32_t x1 = DsiHeightmap::lerpQ16(fadeX, aa, ba);
				const std::int32_t x2 = DsiHeightmap::lerpQ16(fadeX, ab, bb);
				sum[z] += DsiHeightmap::lerpQ16(rows[z].fade, x1, x2) >> shift;
			}
		}
		// The first row whose cell is the octave's second one (16: none).
		std::uint8_t q16SplitZ[6] = {};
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
	if (WorldGenProfile::breezeTerrain())
	{
		// Breeze: every octave at the 25 lattice points, no per-column axes
		// (heightmapColumns() blends the lattice).
		noise->prepareLatticeQ16(chunkBlockX, chunkBlockZ, true);
		return;
	}
	noise->prepareChunkQ16(chunkBlockX, chunkBlockZ);
	if (WorldGenProfile::opticraftLightTerrain())
		noise->prepareLatticeQ16(chunkBlockX, chunkBlockZ);
#else
	noise->prepareChunk(chunkBlockX, chunkBlockZ);
#endif
}

#if PLATFORM_DSI && Q16_PERLIN_PARTS
// Breeze: the surface height and detail at the lattice points, from each
// point's own biome shape; a column blends its cell's four (weights
// (4 - a)(4 - b), a(4 - b), (4 - a)b, ab over 16, stepped along b). No noise
// and no biome shape per column.
PLATFORM_NTR_ARM_CODE void ChunkProviderGenerate::breezeColumns(byte_t *blocks, int_t l0, int_t l1)
{
	typedef std::uint32_t __attribute__((may_alias)) ColumnWord;
	constexpr int_t seaLevel = PLATFORM_HEIGHTMAP_SEA_LEVEL;
	static_assert(seaLevel == 63, "the water ends in the last word below y = 64");
	const std::uint32_t stone = static_cast<std::uint32_t>(Block::stone->blockID) * 0x01010101u;
	const std::uint32_t water = static_cast<std::uint32_t>(Block::waterStill->blockID) * 0x01010101u;
	const byte_t iceId = static_cast<byte_t>(Block::ice->blockID);
	LiteHeightNoise *noise = liteNoiseFor(worldObj->getRandomSeed());

	std::int32_t height[5][5], detail[5][5];
	for (int_t a = l0 >> 2; a <= ((l1 - 1) >> 2) + 1; ++a)
		for (int_t b = 0; b < 5; ++b)
		{
			std::int32_t continental;
			noise->breezeLattice(a, b, continental, detail[a][b]);
			height[a][b] = DsiHeightmap::surfaceFromShapeQ16(continental, detail[a][b],
				DsiHeightmap::columnShapeFromBiomeQ16(liteLatticeQ16[a][b][0], liteLatticeQ16[a][b][1],
					PLATFORM_HEIGHTMAP_BASE_HEIGHT, PLATFORM_HEIGHTMAP_AMPLITUDE), PLATFORM_HEIGHTMAP_AMPLITUDE);
		}

	for (int_t l = l0; l < l1; ++l)
	{
		const int_t cell = l >> 2, a = l & 3;
		int_t col = l * 16;
		std::int32_t height0 = height[cell][0] * (4 - a) + height[cell + 1][0] * a;
		std::int32_t detail0 = detail[cell][0] * (4 - a) + detail[cell + 1][0] * a;
		for (int_t cellZ = 1; cellZ < 5; ++cellZ)
		{
			const std::int32_t height1 = height[cell][cellZ] * (4 - a) + height[cell + 1][cellZ] * a;
			const std::int32_t detail1 = detail[cell][cellZ] * (4 - a) + detail[cell + 1][cellZ] * a;
			std::int32_t heightQ20 = height0 * 4, detailQ20 = detail0 * 4;
			const int_t cellEnd = col + 4;
			for (; col < cellEnd; ++col)
			{
				int_t h = heightQ20 >> 20;
				heightQ20 += height1 - height0;
				if (h < 1)
					h = 1;
				if (h > 120)
					h = 120;
				liteDetailQ16[col] = detailQ20 >> 4;
				detailQ20 += detail1 - detail0;
				liteTerrainHeight[col] = static_cast<byte_t>(h);
				liteColumnTop[col] = static_cast<byte_t>(h < seaLevel ? seaLevel - 1 : h);

				// Stone up to h (y = 0 too: its bedrock comes with the surface),
				// then water below sea level; the buffer is air.
				ColumnWord *word = reinterpret_cast<ColumnWord *>(blocks + col * 128);
				for (int_t rows = h >> 4; rows > 0; --rows, word += 4)
				{
					word[0] = stone;
					word[1] = stone;
					word[2] = stone;
					word[3] = stone;
				}
				for (int_t words = (h >> 2) & 3; words > 0; --words)
					*word++ = stone;
				const std::uint32_t stoneBytes = 0xFFFFFFFFu >> (24 - ((h & 3) << 3));
				if (h >= seaLevel)
				{
					*word = stone & stoneBytes;
					continue;
				}
				*word = (stone & stoneBytes) | (water & ~stoneBytes);
				ColumnWord *const surface = reinterpret_cast<ColumnWord *>(blocks + col * 128 + 60);
				while (word < surface)
					*++word = water;
				*surface &= 0x00FFFFFFu;
				if (liteColdColumn[col] != 0 && h < seaLevel - 1)
					blocks[col * 128 + seaLevel - 1] = iceId;
			}
			height0 = height1;
			detail0 = detail1;
		}
	}
}

// Breeze's surface and bedrock, for columns still as breezeColumns() left
// them: one 32-bit draw a column, the depth in integers from its top 16 bits
// and the bedrock layers 1-4 from four 4-bit rolls (each layer present with
// 12/16, 9/16, 6/16, 3/16; 4/5 ... 1/5 in classic worlds). The same on both
// consoles.
PLATFORM_NTR_ARM_CODE void ChunkProviderGenerate::breezeSurface(byte_t *blocks, BiomeGenBase **biomes)
{
	constexpr int_t seaLevel = 63;
	const byte_t stoneId = static_cast<byte_t>(Block::stone->blockID);
	const byte_t bedrockId = static_cast<byte_t>(Block::bedrock->blockID);
	const byte_t sandId = static_cast<byte_t>(Block::sand->blockID);
	const byte_t sandstoneId = static_cast<byte_t>(Block::sandStone->blockID);
	const std::uint64_t seed = static_cast<std::uint64_t>(rand.currentState());
	std::uint32_t low = static_cast<std::uint32_t>(seed), high = static_cast<std::uint32_t>(seed >> 32);
	// java.util.Random's step; the high word's top half is left as it comes.
	auto step = [&low, &high]() __attribute__((always_inline))
	{
		const std::uint64_t product = static_cast<std::uint64_t>(low) * 0xDEECE66Du + 0xBu;
		high = static_cast<std::uint32_t>(product >> 32) + high * 0xDEECE66Du + low * 5u;
		low = static_cast<std::uint32_t>(product);
	};
	for (int_t localX = 0; localX < 16; ++localX)
	{
		for (int_t localZ = 0; localZ < 16; ++localZ)
		{
			const BiomeGenBase *const biome = biomes[localZ + localX * 16];
			const int_t columnIndex = localZ * 16 + localX;
			byte_t *const column = blocks + columnIndex * 128;
			const int_t surfaceY = liteTerrainHeight[columnIndex] & 0xff;
			step();
			const std::uint32_t bits = high << 16 | low >> 16; // nextInt()
			// stoneNoise / 3 + 3 = (detail + 98304) / 32768; + r / 4 with r = the top 16 bits / 65536.
			int_t depth = ((liteDetailQ16[columnIndex] + 98304) * 8 + static_cast<std::int32_t>(bits >> 16)) >> 18;

			byte_t filler = biome->fillerBlock;
			byte_t *cell = column + surfaceY;
			if (surfaceY >= seaLevel - 1)
			{
				byte_t top = depth > 0 ? biome->topBlock : static_cast<byte_t>(0);
				if (surfaceY < seaLevel && top == 0)
					top = static_cast<byte_t>(biome->getFloatTemperature() < 0.15f ? Block::ice->blockID : Block::waterStill->blockID);
				*cell = top;
			}
			else
				*cell = depth > 0 ? filler : stoneId;
			while (--cell > column && depth > 0)
			{
				*cell = filler;
				if (--depth == 0 && filler == sandId)
				{
					step();
					depth = static_cast<int_t>((high & 0xFFFFu) >> 14); // nextInt(4)
					filler = sandstoneId;
				}
			}

			column[0] = bedrockId;
			if ((bits & 0xFu) >= 4u)
				column[1] = bedrockId;
			if ((bits & 0xF0u) >= 0x70u)
				column[2] = bedrockId;
			if ((bits & 0xF00u) >= 0xA00u)
				column[3] = bedrockId;
			if ((bits & 0xF000u) >= 0xD000u)
				column[4] = bedrockId;
		}
	}
	rand.restoreState(static_cast<long_t>(static_cast<std::uint64_t>(high & 0xFFFFu) << 32 | low));
}
#endif

void ChunkProviderGenerate::heightmapColumns(byte_t *abyte0, int_t l0, int_t l1)
{
#if PLATFORM_DSI && Q16_PERLIN_PARTS
	if (WorldGenProfile::breezeTerrain())
	{
		breezeColumns(abyte0, l0, l1);
		return;
	}
#endif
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
#if Q16_PERLIN_PARTS
	static_assert(latticeShift == 2, "columnShapeLatticeQ16() takes quarter fractions");
	bool latticeFits = true;
	for (int_t a = 0; a < 5; ++a)
		for (int_t b = 0; b < 5; ++b)
			latticeFits = latticeFits && DsiHeightmap::shapeFitsLattice(latticeQ16[a][b]);
#endif
	for (int_t l = l0; l < l1; l++)
	{
		const int_t latticeX = l >> latticeShift;
		const std::int32_t fractionXQ16 = (l & ((1 << latticeShift) - 1)) * 16384;
#if Q16_PERLIN_PARTS
		std::int32_t columnContinental[16], columnDetail[16];
		if (latticeFits)
			noise->surfaceNoiseColumnQ16(l, lightNoise, columnContinental, columnDetail);
#endif
		for (int_t k = 0; k < 16; k++)
		{
			const int_t latticeZ = k >> latticeShift;
			const std::int32_t fractionZQ16 = (k & ((1 << latticeShift) - 1)) * 16384;
			std::int32_t detailQ16 = 0;
			std::int32_t heightQ16;
#if Q16_PERLIN_PARTS
			if (latticeFits)
			{
				// The same height as below: the lattice part of the surface
				// formula in 32-bit products, the noise from gradient parts.
				const DsiHeightmap::ColumnShape shape = DsiHeightmap::columnShapeLatticeQ16(
					latticeQ16[latticeX][latticeZ], latticeQ16[latticeX + 1][latticeZ],
					latticeQ16[latticeX][latticeZ + 1], latticeQ16[latticeX + 1][latticeZ + 1],
					l & 3, k & 3, PLATFORM_HEIGHTMAP_BASE_HEIGHT, PLATFORM_HEIGHTMAP_AMPLITUDE);
				detailQ16 = columnDetail[k];
				heightQ16 = DsiHeightmap::surfaceFromShapeQ16(columnContinental[k], detailQ16, shape, PLATFORM_HEIGHTMAP_AMPLITUDE);
			}
			else
#endif
			heightQ16 = lightNoise
				? noise->surfaceYLightQ16(l, k,
					latticeQ16[latticeX][latticeZ], latticeQ16[latticeX + 1][latticeZ],
					latticeQ16[latticeX][latticeZ + 1], latticeQ16[latticeX + 1][latticeZ + 1],
					fractionXQ16, fractionZQ16, detailQ16)
				: noise->surfaceYQ16(l, k,
					latticeQ16[latticeX][latticeZ], latticeQ16[latticeX + 1][latticeZ],
					latticeQ16[latticeX][latticeZ + 1], latticeQ16[latticeX + 1][latticeZ + 1],
					fractionXQ16, fractionZQ16, detailQ16);
			int_t h = static_cast<int_t>(heightQ16 >> 16);
			if (h < 1)   h = 1;
			if (h > 120) h = 120;

			const int_t col = l * 16 + k;
			const int_t base = col * 128;
			liteColumnTop[col] = static_cast<byte_t>(h < seaLevel ? seaLevel - 1 : h);
			liteTerrainHeight[col] = static_cast<byte_t>(h);
			// stoneNoise (detailQ16 * kQ16ToStoneNoise) is only read where
			// replaceBlocksForBiomeHeightmap() falls back to the float depth;
			// it works it out from liteDetailQ16 there.
			liteDetailQ16[col] = detailQ16;

			const bool cold = liteColdColumn[col] != 0;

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


void ChunkProviderGenerate::replaceBlocksForBiomeHeightmap(byte_t *blocks, BiomeGenBase **biomes)
{
	constexpr int_t seaLevel = 63;
	const byte_t stoneId = static_cast<byte_t>(Block::stone->blockID);
	const byte_t bedrockId = static_cast<byte_t>(Block::bedrock->blockID);
	const byte_t iceId = static_cast<byte_t>(Block::ice->blockID);
	const byte_t waterId = static_cast<byte_t>(Block::waterStill->blockID);
	const byte_t sandId = static_cast<byte_t>(Block::sand->blockID);
	const byte_t sandstoneId = static_cast<byte_t>(Block::sandStone->blockID);

#if PLATFORM_DSI && Q16_PERLIN_PARTS
	if (WorldGenProfile::breezeTerrain())
	{
		breezeSurface(blocks, biomes);
		return;
	}
#endif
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
#if defined(DSI_PLATFORM)
			// stoneNoise is exactly 3d / 32768 (d: liteDetailQ16, 3d within 24
			// bits), so the float path's / 3 and + 3 are exact: b = (d + 98304)
			// / 32768. Only + depthRandom / 4 rounds, and it can only change the
			// truncated result when the sum lies within half an ulp below an
			// integer: there (a 2^-19 margin) the float expression decides.
			// Five soft-float operations a column otherwise.
			bool depthDone = false;
			if (std::is_same<terrain_noise_real_t, float>::value)
			{
				const std::int32_t d = liteDetailQ16[columnIndex];
				if (d > -98304 && d < 163840) // 0 < b < 8: an ulp of the sum is at most 2^-21
				{
					const std::uint32_t b = static_cast<std::uint32_t>(d + 98304);
					const std::uint32_t whole = b >> 15, frac15 = b & 32767u;
					const float r = static_cast<float>(depthRandom);
					std::uint32_t bits;
					std::memcpy(&bits, &r, sizeof(bits));
					std::uint64_t rQ32 = 0; // floor(r * 2^32), r in [0, 1)
					if ((bits & 0x7fffffffu) != 0u && (bits >> 31) == 0u)
					{
						const int shift = static_cast<int>(bits >> 23) - 127 + 32 - 23;
						const std::uint64_t m = (bits & 0x7fffffu) | 0x800000u;
						rQ32 = shift >= 0 ? (m << shift) : (shift > -40 ? (m >> -shift) : 0u);
					}
					const std::uint64_t fracQ32 = (static_cast<std::uint64_t>(frac15) << 17) + (rQ32 >> 2);
					const std::uint64_t one = 1ull << 32;
					if (fracQ32 < one - (1u << 13) || fracQ32 >= one)
					{
						depth = static_cast<int_t>(whole + (fracQ32 >= one ? 1u : 0u));
						depthDone = true;
					}
				}
			}
			if (!depthDone)
				stoneNoise[columnIndex] = static_cast<terrain_noise_real_t>(
					static_cast<float>(liteDetailQ16[columnIndex]) * (6.0f / 65536.0f));
			if (!depthDone)
#endif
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
}

#endif // PLATFORM_USE_HEIGHTMAP_TERRAIN
