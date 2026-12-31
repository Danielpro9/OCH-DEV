#include "java/Math.h"
#include "ChunkProviderHell.h"
#include "java/Arithmetic.h"
#include "platform/Log.h"
#include "platform/PlatformCompat.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include "World.h"
#include "WorldChunkManager.h"
#include "Chunk.h"
#include "Block.h"
#include "MapGenCavesHell.h"
#include "MapGenNetherBridge.h"
#include "WorldGenHellLava.h"
#include "WorldGenFire.h"
#include "WorldGenGlowStone1.h"
#include "WorldGenGlowStone2.h"
#include "WorldGenFlowers.h"
#include "BlockSand.h"
#include "BlockFlower.h"
#include "BiomeGenBase.h"
#include "EnumCreatureType.h"
#if defined(DSI_PLATFORM)
#include "dsi/world/DsiSurfaceColumn.h"
#include "dsi/world/DsiExactOps.h"
#endif

// The per-block loops in ARM on the DS too, where this file is Thumb (code
// size): its 48-bit Random steps are library calls there (no long multiply)
// and the loops spill out of eight registers. Not inlined: GCC inlines across
// instruction sets, in the caller's. The DSi builds the whole file in ARM.
#if defined(DSI_NTR_BUILD) && defined(__arm__)
#define DSI_HELL_ARM __attribute__((target("arm"), noinline))
#else
#define DSI_HELL_ARM
#endif

ChunkProviderHell::ChunkProviderHell(World *world, long_t l)
	: hellRNG(l)
	, field_4169_i(hellRNG, 16)
	, field_4168_j(hellRNG, 16)
	, field_4167_k(hellRNG, 8)
	, field_4166_l(hellRNG, 4)
	, field_4165_m(hellRNG, 4)
	, field_4177_a(hellRNG, 10)
	, field_4176_b(hellRNG, 16)
	, worldObj(world)
	, caveGenerator(nullptr)
	, netherBridgeGenerator(nullptr)
{
#if PLATFORM_DSI
	// Columns of another world's (another seed's) noise must not be reused.
	DsiDensityField::clearColumnCache();
#endif
	field_4162_p.resize(256);
	field_4161_q.resize(256);
	field_4160_r.resize(256);
	caveGenerator = new MapGenCavesHell();
	netherBridgeGenerator = new MapGenNetherBridge();
}

ChunkProviderHell::~ChunkProviderHell()
{
	delete caveGenerator;
	delete netherBridgeGenerator;
}

void ChunkProviderHell::generateHellTerrain(int_t i, int_t j, byte_t *abyte0)
{
	const int_t byte0 = 4;
	int_t k = byte0 + 1;
	const int_t byte2 = 17;
	int_t l = byte0 + 1;
	field_4163_o = generateNoiseField(field_4163_o, i * byte0, 0, j * byte0, k, byte2, l);
	interpolateHellTerrain(abyte0, 0, byte0);
}

// The interpolation half of generateHellTerrain(): expands the 5x17x5 noise
// grid in field_4163_o into blocks, one x slab (4 columns of blocks) at a
// time. slabBegin..slabEnd are slab indices, 0..4.
DSI_HELL_ARM
void ChunkProviderHell::interpolateHellTerrain(byte_t *abyte0, int_t slabBegin, int_t slabEnd, int_t layerBegin, int_t layerEnd)
{
#if PLATFORM_DSI
	// Integer form on the density lattice in 1/256 (dsiDensityQ, filled by
	// shapeNoiseField()). The trilinear steps divide by 8 (y), 4 (x) and 4
	// (z): with the corners scaled by 128 every step is an exact integer, so
	// a block is solid exactly where the interpolated density is above zero
	// -- the float loop below paid ~5 soft-float operations a block (58 ms of
	// a Nether chunk in log 086e9592). A cell whose eight corners share a
	// sign is filled outright.
	if (dsiDensityQ.size() == 5u * 17u * 5u)
	{
		const std::int32_t *q = dsiDensityQ.data();
		const byte_t rock = static_cast<byte_t>(Block::netherrack->blockID);
		const byte_t lava = static_cast<byte_t>(Block::lavaStill->blockID);
		for (int_t i1 = slabBegin; i1 < slabEnd; i1++)
		{
			for (int_t j1 = 0; j1 < 4; j1++)
			{
				const std::int32_t *c00 = q + ((i1 + 0) * 5 + (j1 + 0)) * 17;
				const std::int32_t *c01 = q + ((i1 + 0) * 5 + (j1 + 1)) * 17;
				const std::int32_t *c10 = q + ((i1 + 1) * 5 + (j1 + 0)) * 17;
				const std::int32_t *c11 = q + ((i1 + 1) * 5 + (j1 + 1)) * 17;
				for (int_t k1 = layerBegin; k1 < layerEnd; k1++)
				{
					// y = k1*8 .. k1*8+7 is wholly below or above the lava level (32).
					const byte_t open = k1 * 8 < 32 ? lava : static_cast<byte_t>(0);
					const std::int32_t lo = std::min(std::min(std::min(c00[k1], c01[k1]), std::min(c10[k1], c11[k1])),
						std::min(std::min(c00[k1 + 1], c01[k1 + 1]), std::min(c10[k1 + 1], c11[k1 + 1])));
					const std::int32_t hi = std::max(std::max(std::max(c00[k1], c01[k1]), std::max(c10[k1], c11[k1])),
						std::max(std::max(c00[k1 + 1], c01[k1 + 1]), std::max(c10[k1 + 1], c11[k1 + 1])));
					if (lo > 0 || hi <= 0)
					{
						const byte_t fill = lo > 0 ? rock : open;
						byte_t *const cell = abyte0 + ((i1 * 4) << 11 | (j1 * 4) << 7 | (k1 * 8));
						if ((reinterpret_cast<std::uintptr_t>(cell) & 3u) == 0u)
						{
							// Two words a column of the cell (its 8 blocks start
							// at a multiple of 8): a memset() of 8 bytes went
							// byte by byte, ~87K instructions a chunk.
							typedef std::uint32_t __attribute__((__may_alias__)) BlockWord;
							const std::uint32_t word = 0x01010101u * static_cast<std::uint8_t>(fill);
							for (int_t i2 = 0; i2 < 4; ++i2)
								for (int_t k2 = 0; k2 < 4; ++k2)
								{
									BlockWord *const at = reinterpret_cast<BlockWord *>(cell + (i2 << 11 | k2 << 7));
									at[0] = word;
									at[1] = word;
								}
						}
						else
						{
							for (int_t i2 = 0; i2 < 4; ++i2)
								for (int_t k2 = 0; k2 < 4; ++k2)
									std::memset(cell + (i2 << 11 | k2 << 7), fill, 8);
						}
						continue;
					}
					std::int32_t v1 = c00[k1] * 128, v2 = c01[k1] * 128, v3 = c10[k1] * 128, v4 = c11[k1] * 128;
					const std::int32_t s1 = (c00[k1 + 1] - c00[k1]) * 16, s2 = (c01[k1 + 1] - c01[k1]) * 16;
					const std::int32_t s3 = (c10[k1 + 1] - c10[k1]) * 16, s4 = (c11[k1 + 1] - c11[k1]) * 16;
					if ((reinterpret_cast<std::uintptr_t>(abyte0) & 3u) == 0u)
					{
						// Column by column: up a column the value is at + l1 * up,
						// at and up the same exact trilinear steps made on the
						// corners and on their per-layer slopes. Linear, so its
						// sign changes at most once: a column whose two ends agree
						// is one fill, else the change is found in three tests.
						// Two word stores a column for the eight byte stores (and
						// the eight steps) of the loop below, same blocks.
						typedef std::uint32_t __attribute__((__may_alias__)) BlockWord;
						static const std::uint32_t kLanes[16] = {
							0x00000000u, 0x000000ffu, 0x0000ff00u, 0x0000ffffu, 0x00ff0000u, 0x00ff00ffu, 0x00ffff00u, 0x00ffffffu,
							0xff000000u, 0xff0000ffu, 0xff00ff00u, 0xff00ffffu, 0xffff0000u, 0xffff00ffu, 0xffffff00u, 0xffffffffu};
						const std::uint32_t openWord = 0x01010101u * static_cast<std::uint8_t>(open);
						const std::uint32_t flipWord = (0x01010101u * static_cast<std::uint8_t>(rock)) ^ openWord;
						std::int32_t atLeft = v1, atRight = v2, upLeft = s1, upRight = s2;
						const std::int32_t atLeftStep = (v3 - v1) >> 2, atRightStep = (v4 - v2) >> 2;
						const std::int32_t upLeftStep = (s3 - s1) >> 2, upRightStep = (s4 - s2) >> 2;
						for (int_t i2 = 0; i2 < 4; i2++)
						{
							byte_t *dst = abyte0 + ((i2 + i1 * 4) << 11 | (j1 * 4) << 7 | (k1 * 8));
							std::int32_t at = atLeft, up = upLeft;
							const std::int32_t atStep = (atRight - atLeft) >> 2, upStep = (upRight - upLeft) >> 2;
							for (int_t k2 = 0; k2 < 4; k2++)
							{
								// Bit l1 of `solid`: block l1 of the column is rock.
								const bool bottom = at > 0;
								const std::int32_t up2 = up * 2, up4 = up * 4;
								const std::int32_t top = at + up4 + up2 + up;
								std::uint32_t solid;
								if (bottom == (top > 0))
									solid = bottom ? 0xffu : 0u;
								else
								{
									// The first layer whose side differs from the bottom's.
									int_t change;
									if (((at + up4) > 0) != bottom)
									{
										if (((at + up2) > 0) != bottom)
											change = ((at + up) > 0) != bottom ? 1 : 2;
										else
											change = ((at + up2 + up) > 0) != bottom ? 3 : 4;
									}
									else
										change = ((at + up4 + up2) > 0) != bottom ? (((at + up4 + up) > 0) != bottom ? 5 : 6) : 7;
									const std::uint32_t below = (1u << change) - 1u;
									solid = bottom ? below : 0xffu ^ below;
								}
								BlockWord *const words = reinterpret_cast<BlockWord *>(dst);
								words[0] = openWord ^ (kLanes[solid & 15u] & flipWord);
								words[1] = openWord ^ (kLanes[solid >> 4] & flipWord);
								dst += 128;
								at += atStep;
								up += upStep;
							}
							atLeft += atLeftStep;
							atRight += atRightStep;
							upLeft += upLeftStep;
							upRight += upRightStep;
						}
						continue;
					}
					for (int_t l1 = 0; l1 < 8; l1++)
					{
						std::int32_t a = v1, b = v2;
						const std::int32_t da = (v3 - v1) >> 2, db = (v4 - v2) >> 2;
						for (int_t i2 = 0; i2 < 4; i2++)
						{
							byte_t *dst = abyte0 + ((i2 + i1 * 4) << 11 | (j1 * 4) << 7 | (k1 * 8 + l1));
							std::int32_t value = a;
							const std::int32_t dz = (b - a) >> 2;
							for (int_t k2 = 0; k2 < 4; k2++)
							{
								*dst = value > 0 ? rock : open;
								dst += 128;
								value += dz;
							}
							a += da;
							b += db;
						}
						v1 += s1;
						v2 += s2;
						v3 += s3;
						v4 += s4;
					}
				}
			}
		}
		return;
	}
#endif
	const int_t byte0 = 4;
	const int_t byte1 = 32;
	int_t k = byte0 + 1;
	const int_t byte2 = 17;
	int_t l = byte0 + 1;
	(void)k;

	for (int_t i1 = slabBegin; i1 < slabEnd; i1++)
	{
		for (int_t j1 = 0; j1 < byte0; j1++)
		{
			for (int_t k1 = layerBegin; k1 < layerEnd; k1++)
			{
				const terrain_noise_real_t d = static_cast<terrain_noise_real_t>(0.125f);
				terrain_noise_real_t d1 = field_4163_o[((i1 + 0) * l + (j1 + 0)) * byte2 + (k1 + 0)];
				terrain_noise_real_t d2 = field_4163_o[((i1 + 0) * l + (j1 + 1)) * byte2 + (k1 + 0)];
				terrain_noise_real_t d3 = field_4163_o[((i1 + 1) * l + (j1 + 0)) * byte2 + (k1 + 0)];
				terrain_noise_real_t d4 = field_4163_o[((i1 + 1) * l + (j1 + 1)) * byte2 + (k1 + 0)];
				terrain_noise_real_t d5 = (field_4163_o[((i1 + 0) * l + (j1 + 0)) * byte2 + (k1 + 1)] - d1) * d;
				terrain_noise_real_t d6 = (field_4163_o[((i1 + 0) * l + (j1 + 1)) * byte2 + (k1 + 1)] - d2) * d;
				terrain_noise_real_t d7 = (field_4163_o[((i1 + 1) * l + (j1 + 0)) * byte2 + (k1 + 1)] - d3) * d;
				terrain_noise_real_t d8 = (field_4163_o[((i1 + 1) * l + (j1 + 1)) * byte2 + (k1 + 1)] - d4) * d;

				for (int_t l1 = 0; l1 < 8; l1++)
				{
					const terrain_noise_real_t d9 = static_cast<terrain_noise_real_t>(0.25f);
					terrain_noise_real_t d10 = d1;
					terrain_noise_real_t d11 = d2;
					const terrain_noise_real_t d12 = (d3 - d1) * d9;
					const terrain_noise_real_t d13 = (d4 - d2) * d9;

					for (int_t i2 = 0; i2 < 4; i2++)
					{
						int_t j2 = (i2 + i1 * 4) << 11 | (0 + j1 * 4) << 7 | (k1 * 8 + l1);
						const int_t stride = 128;
						const terrain_noise_real_t d14 = static_cast<terrain_noise_real_t>(0.25f);
						terrain_noise_real_t d15 = d10;
						const terrain_noise_real_t d16 = (d11 - d10) * d14;

						for (int_t k2 = 0; k2 < 4; k2++)
						{
							int_t l2 = 0;
							if (k1 * 8 + l1 < byte1)
								l2 = Block::lavaStill->blockID;
							if (d15 > static_cast<terrain_noise_real_t>(0.0f))
								l2 = Block::netherrack->blockID;
							abyte0[j2] = (byte_t)l2;
							j2 += stride;
							d15 += d16;
						}
						d10 += d12;
						d11 += d13;
					}
					d1 += d5;
					d2 += d6;
					d3 += d7;
					d4 += d8;
				}
			}
		}
	}
}

void ChunkProviderHell::replaceHellBlocks(int_t i, int_t j, byte_t *abyte0)
{
	for (int_t which = 0; which < 3; ++which)
		replaceHellNoise(i, j, which);
	replaceHellColumns(i, j, abyte0, 0, 16);
}

// The three surface noise fields (soul sand, gravel, depth), one per call.
// half 0/1 computes just the first/second 8 columns of x (sliced generation:
// the fields are laid out x-major, so each half is one contiguous run).
void ChunkProviderHell::replaceHellNoise(int_t i, int_t j, int_t which, int_t half)
{
	const int_t sizeX = half < 0 ? 16 : 8;
	const int_t xShift = half > 0 ? 8 : 0;
#if PLATFORM_FLOAT_TERRAIN_NOISE
	const terrain_coord_real_t d = static_cast<terrain_coord_real_t>(0.03125f);
	const terrain_coord_real_t blockX = static_cast<terrain_coord_real_t>(JavaArithmetic::intMul(i, 16) + xShift);
	const terrain_coord_real_t blockZ = static_cast<terrain_coord_real_t>(JavaArithmetic::intMul(j, 16));
	TerrainNoiseBuffer &whole = which == 0 ? field_4162_p : (which == 1 ? field_4161_q : field_4160_r);
	TerrainNoiseBuffer &out = half < 0 ? whole : noiseSlice;
	if (which == 0)
		out = field_4166_l.generateNoiseOctavesFloat(out, blockX, blockZ, 0.0f, sizeX, 16, 1, d, d, 1.0f);
	else if (which == 1)
		out = field_4166_l.generateNoiseOctavesFloat(out, blockX, 109.0f, blockZ, sizeX, 1, 16, d, 1.0f, d);
	else
		out = field_4165_m.generateNoiseOctavesFloat(out, blockX, blockZ, 0.0f, sizeX, 16, 1, d * 2.0f, d * 2.0f, d * 2.0f);
	if (half >= 0)
	{
		if (whole.size() != 256)
			whole.resize(256);
		for (std::size_t n = 0; n < 128; ++n)
			whole[static_cast<std::size_t>(half) * 128u + n] = noiseSlice[n];
	}
#else
	(void)xShift;
	double d = 0.03125;
	if (which == 0)
		field_4162_p = field_4166_l.generateNoiseOctaves(field_4162_p, (double)JavaArithmetic::intMul(i, 16), (double)JavaArithmetic::intMul(j, 16), 0.0, 16, 16, 1, d, d, 1.0);
	else if (which == 1)
		field_4161_q = field_4166_l.generateNoiseOctaves(field_4161_q, (double)JavaArithmetic::intMul(i, 16), 109.0, (double)JavaArithmetic::intMul(j, 16), 16, 1, 16, d, 1.0, d);
	else
		field_4160_r = field_4165_m.generateNoiseOctaves(field_4160_r, (double)JavaArithmetic::intMul(i, 16), (double)JavaArithmetic::intMul(j, 16), 0.0, 16, 16, 1, d * 2.0, d * 2.0, d * 2.0);
	(void)sizeX; (void)half;
#endif
}

#if PLATFORM_DSI && PLATFORM_FLOAT_TERRAIN_NOISE
namespace
{
// A column's edge bedrock, with its draws in the per-block loop's order: y =
// 127 down to 123, then 4 down to 0, each bedrock where y >= 127 - nextInt(5)
// or, that failing, y <= nextInt(5). Bit y (0..4) or y & 31 (123..127) set
// where it is. The draws go through a local copy of the generator, written
// back once: a member's seed was stored and reloaded around each of them.
__attribute__((always_inline)) inline std::uint32_t hellBedrockLayersInline(Random &random)
{
	Random r = random;
	std::uint32_t layers = 0;
	// A nextInt(5) rejects a draw u when u - u % 5 + 4 overflows, u >=
	// 2^31 - 3, and draws again.
	const auto accepted = [&r]() __attribute__((always_inline)) -> std::uint32_t {
		std::uint32_t u;
		while ((u = static_cast<std::uint32_t>(r.nextInline(31))) >= 0x7ffffffdu)
		{
		}
		return u;
	};
	// Its value, u % 5, as a multiply: 0xCCCCCCCD is 2^34 / 5 rounded up,
	// exact for any 32-bit u. The DS build (-Os) made the % a library
	// division, ~100 instructions a draw (2M of a 8-chunk row walk).
	const auto value = [](std::uint32_t u) __attribute__((always_inline)) -> std::uint32_t {
		return u - static_cast<std::uint32_t>((static_cast<std::uint64_t>(u) * 0xCCCCCCCDu) >> 34) * 5u;
	};
	// The second draw (y <= r) never holds for these.
	for (int_t y = 127; y >= 123; --y)
	{
		if (value(accepted()) >= static_cast<std::uint32_t>(127 - y))
			layers |= 1u << (y & 31);
		else
			accepted();
	}
	// The first test never holds here; the second draw decides.
	for (int_t y = 4; y >= 0; --y)
	{
		accepted();
		if (static_cast<std::uint32_t>(y) <= value(accepted()))
			layers |= 1u << y;
	}
	random = r;
	return layers;
}
}
#endif

// The block-replacement sweep over rows rowBegin..rowEnd-1 (of 16). Consumes
// hellRNG in the stock order, so the rows must be done in order.
DSI_HELL_ARM
void ChunkProviderHell::replaceHellColumns(int_t i, int_t j, byte_t *abyte0, int_t rowBegin, int_t rowEnd)
{
	(void)i; (void)j;
	const int_t byte0 = 64;
#if PLATFORM_DSI && PLATFORM_FLOAT_TERRAIN_NOISE
	// The loop below, a column at a time, with the 118 layers that cannot be
	// bedrock (the two draws are 0..4, so only y 123..127 and 0..4 can) walked
	// as runs: air, the surface block and the few under it, then plain rock
	// down to the next opening. The per-block form tested both bedrock bounds
	// and every state on each of the 32768 blocks (~25 instructions each, 0.8M
	// a chunk in the emulator) to change a few hundred of them. Same blocks,
	// except that the two bedrock draws are only made where one can pass: 236
	// draws a column only moved the sequence along, so the ragged bedrock and
	// the soul sand / gravel edges come from other numbers than before.
	const byte_t rock = static_cast<byte_t>(Block::netherrack->blockID);
	const byte_t bedrock = static_cast<byte_t>(Block::bedrock->blockID);
	const byte_t gravel = static_cast<byte_t>(Block::gravel->blockID);
	const byte_t soulSand = static_cast<byte_t>(Block::slowSand->blockID);
	const byte_t lava = static_cast<byte_t>(Block::lavaStill->blockID);
	for (int_t k = rowBegin; k < rowEnd; k++)
	{
		for (int_t l = 0; l < 16; l++)
		{
			const std::size_t surfaceIndex = static_cast<std::size_t>(k + l * 16);
			const bool flag = DsiSurface::noiseAbove(hellRNG, static_cast<float>(field_4162_p[surfaceIndex]), 0);
			const bool flag1 = DsiSurface::noiseAbove(hellRNG, static_cast<float>(field_4161_q[surfaceIndex]), 0);
			const int_t i1 = DsiSurface::surfaceDepth(hellRNG, static_cast<float>(field_4160_r[surfaceIndex]));
			byte_t *const column = abyte0 + (l * 16 + k) * 128;
			// The layers a bedrock draw can reach, the column's ~17 draws all
			// made here, in their order (nothing else draws from hellRNG until
			// the next column).
			const std::uint32_t bedrockLayers = hellBedrockLayersInline(hellRNG);
			// Bedrock first: the walk below reads no edge layer that is
			// bedrock, and those layers never touch its state (j1).
			for (std::uint32_t bits = bedrockLayers; bits != 0u; bits &= bits - 1u)
			{
				const int_t b = __builtin_ctz(bits);
				column[b < 5 ? b : b + 96] = bedrock;
			}

			// With a depth (i1 > 0) the surface blocks byte1 and byte2 are rock
			// -- every write a no-op -- until the first surface between 60 and
			// 65 (a rock block under an opening: from 32 up there is only air
			// and rock, so one with air right above it). Without soul sand
			// (flag) byte2 stays rock for good: only such a surface at 63..65
			// changes, to gravel (flag1). With soul sand the walk starts at the
			// first such surface; without one nothing changes.
			int_t walkFrom = 122;
			if (i1 > 0)
			{
				if (!flag)
				{
					if (flag1)
						for (int_t y = 65; y >= 63; --y)
							if (column[y] == rock && column[y + 1] == 0)
								column[y] = gravel;
					continue;
				}
				walkFrom = 65;
				while (walkFrom >= 60 && (column[walkFrom] != rock || column[walkFrom + 1] != 0))
					--walkFrom;
				if (walkFrom < 60)
					continue;
			}

			int_t j1 = -1;
			byte_t byte1 = rock;
			byte_t byte2 = rock;
			// A rock block that is the first under an opening (j1 == -1) or
			// one of the j1 under it.
			const auto surface = [&](int_t k1) __attribute__((always_inline)) {
				if (j1 == -1)
				{
					if (i1 <= 0)
					{
						byte1 = 0;
						byte2 = rock;
					}
					else if (k1 >= byte0 - 4 && k1 <= byte0 + 1)
					{
						byte1 = rock;
						byte2 = rock;
						if (flag1) byte1 = gravel;
						if (flag) { byte1 = soulSand; byte2 = soulSand; }
					}
					if (k1 < byte0 && byte1 == 0)
						byte1 = lava;
					j1 = i1;
					column[k1] = k1 >= byte0 - 1 ? byte1 : byte2;
				}
				else if (j1 > 0)
				{
					j1--;
					column[k1] = byte2;
				}
			};
			// An edge layer that is not bedrock, as the per-block loop.
			const auto edge = [&](int_t k1) __attribute__((always_inline)) {
				if (((bedrockLayers >> (k1 & 31)) & 1u) != 0u)
					return;
				const byte_t id = column[k1];
				if (id == 0)
					j1 = -1;
				else if (id == rock)
					surface(k1);
			};

			// The top layers matter only without a depth (their first rock
			// turns to air); with one, the walk starts at its surface.
			if (i1 <= 0)
				for (int_t k1 = 127; k1 >= 123; k1--)
					edge(k1);
			int_t k1 = walkFrom;
			while (k1 >= 5)
			{
				const byte_t id = column[k1];
				if (id == 0)
				{
					j1 = -1;
					k1 = DsiSurface::skipDown(column, k1 - 1, false);
				}
				else if (id != rock)
					--k1;
				else if (j1 == -1 || (j1 > 0 && byte2 != rock))
					surface(k1--);
				else
				{
					// Nothing under the surface layers changes before the next
					// opening. So it is with layers still to count (j1 > 0) that
					// turn rock into rock: only an opening ends them, as it ends
					// j1 == 0 (byte2 only changes at the first block under one).
					j1 = 0;
					k1 = DsiSurface::skipDown(column, k1 - 1, true);
				}
			}
			for (k1 = 4; k1 >= 0; k1--)
				edge(k1);
		}
	}
#else
	for (int_t k = rowBegin; k < rowEnd; k++)
	{
		for (int_t l = 0; l < 16; l++)
		{
#if PLATFORM_FLOAT_TERRAIN_NOISE
			const std::size_t surfaceIndex = static_cast<std::size_t>(k + l * 16);
			const terrain_noise_real_t soulSandRandom = static_cast<terrain_noise_real_t>(hellRNG.nextDoubleFloat());
			const terrain_noise_real_t gravelRandom = static_cast<terrain_noise_real_t>(hellRNG.nextDoubleFloat());
			const terrain_noise_real_t depthRandom = static_cast<terrain_noise_real_t>(hellRNG.nextDoubleFloat());
			bool flag = field_4162_p[surfaceIndex]
				+ soulSandRandom * static_cast<terrain_noise_real_t>(0.2f) > static_cast<terrain_noise_real_t>(0.0f);
			bool flag1 = field_4161_q[surfaceIndex]
				+ gravelRandom * static_cast<terrain_noise_real_t>(0.2f) > static_cast<terrain_noise_real_t>(0.0f);
			int_t i1 = JavaArithmetic::floatToInt(
				field_4160_r[surfaceIndex] / static_cast<terrain_noise_real_t>(3.0f)
				+ static_cast<terrain_noise_real_t>(3.0f)
				+ depthRandom * static_cast<terrain_noise_real_t>(0.25f));
#else
			bool flag  = field_4162_p[k + l * 16] + hellRNG.nextDouble() * 0.2 > 0.0;
			bool flag1 = field_4161_q[k + l * 16] + hellRNG.nextDouble() * 0.2 > 0.0;
			int_t i1 = JavaArithmetic::doubleToInt(
				field_4160_r[k + l * 16] / 3.0 + 3.0 + hellRNG.nextDouble() * 0.25);
#endif
			int_t j1 = -1;
			byte_t byte1 = (byte_t)Block::netherrack->blockID;
			byte_t byte2 = (byte_t)Block::netherrack->blockID;

			for (int_t k1 = 127; k1 >= 0; k1--)
			{
				int_t l1 = (l * 16 + k) * 128 + k1;
#if PLATFORM_FLOAT_TERRAIN_NOISE
				if (k1 >= 127 - hellRNG.nextInt5())
#else
				if (k1 >= 127 - hellRNG.nextInt(5))
#endif
				{
					abyte0[l1] = (byte_t)Block::bedrock->blockID;
					continue;
				}
#if PLATFORM_FLOAT_TERRAIN_NOISE
				if (k1 <= hellRNG.nextInt5())
#else
				if (k1 <= 0 + hellRNG.nextInt(5))
#endif
				{
					abyte0[l1] = (byte_t)Block::bedrock->blockID;
					continue;
				}
				byte_t byte3 = abyte0[l1];
				if (byte3 == 0) { j1 = -1; continue; }
				if (byte3 != (byte_t)Block::netherrack->blockID) continue;

				if (j1 == -1)
				{
					if (i1 <= 0)
					{
						byte1 = 0;
						byte2 = (byte_t)Block::netherrack->blockID;
					}
					else if (k1 >= byte0 - 4 && k1 <= byte0 + 1)
					{
						byte1 = (byte_t)Block::netherrack->blockID;
						byte2 = (byte_t)Block::netherrack->blockID;
						if (flag1) { byte1 = (byte_t)Block::gravel->blockID; }
						if (flag1) { byte2 = (byte_t)Block::netherrack->blockID; }
						if (flag)  { byte1 = (byte_t)Block::slowSand->blockID; }
						if (flag)  { byte2 = (byte_t)Block::slowSand->blockID; }
					}
					if (k1 < byte0 && byte1 == 0)
						byte1 = (byte_t)Block::lavaStill->blockID;
					j1 = i1;
					if (k1 >= byte0 - 1)
						abyte0[l1] = byte1;
					else
						abyte0[l1] = byte2;
					continue;
				}
				if (j1 > 0)
				{
					j1--;
					abyte0[l1] = byte2;
				}
			}
		}
	}
#endif
}

Chunk *ChunkProviderHell::prepareChunk(int_t i, int_t j)
{
	return provideChunk(i, j);
}

ulong_t ChunkProviderHell::chunkSeedBits(int_t i, int_t j) const
{
	return static_cast<ulong_t>(static_cast<long_t>(i)) * 0x4f9939f508ULL
	     + static_cast<ulong_t>(static_cast<long_t>(j)) * 0x1ef1565bd5ULL;
}

Chunk *ChunkProviderHell::provideChunk(int_t i, int_t j)
{
#if PLATFORM_DSI && PLATFORM_INCREMENTAL_CHUNK_GENERATION
	// A whole chunk asked for while a stepped one is part-way (a block read
	// into a chunk not generated yet): this call fills the same noise and
	// density buffers the stepped chunk's remaining steps read. They are put
	// back afterwards -- the stepped chunk used to finish on this chunk's
	// densities (a slab of another chunk's terrain inside it).
	const bool dsiTaskMidWay = task.active && task.stage != StageDone;
	TerrainNoiseBuffer savedNoise[9];
	std::vector<std::int32_t> savedDensityQ;
	TerrainNoiseBuffer *const sharedNoise[9] = {&field_4163_o, &field_4175_c, &field_4174_d, &field_4173_e,
		&field_4172_f, &field_4171_g, &field_4162_p, &field_4161_q, &field_4160_r};
	if (dsiTaskMidWay)
	{
		for (int n = 0; n < 9; ++n)
			savedNoise[n] = *sharedNoise[n];
		savedDensityQ = dsiDensityQ;
	}
	// So is the generator's random sequence: the stepped chunk's remaining
	// surface rows went on from this chunk's seed.
	const Random savedRandom = hellRNG;
#endif
	hellRNG.setSeed(JavaArithmetic::longFromBits(chunkSeedBits(i, j)));
	std::vector<byte_t> abyte0(32768, 0);
	generateHellTerrain(i, j, abyte0.data());
	replaceHellBlocks(i, j, abyte0.data());
	caveGenerator->generate(this, worldObj, i, j, abyte0.data());
	netherBridgeGenerator->generate(this, worldObj, i, j, abyte0.data());
#if PLATFORM_DSI && PLATFORM_INCREMENTAL_CHUNK_GENERATION
	if (dsiTaskMidWay)
	{
		for (int n = 0; n < 9; ++n)
			sharedNoise[n]->swap(savedNoise[n]);
		dsiDensityQ.swap(savedDensityQ);
		hellRNG = savedRandom;
	}
#endif
#if PLATFORM_DSI
	{
		// Its own flood: a stepped chunk may be part-way through dsiBlockLight.
		DsiChunkBlockLight stepped;
		std::swap(stepped, dsiBlockLight);
		dsiBlockLight.begin();
		while (!dsiBlockLight.step(abyte0.data(), 1 << 20))
		{
		}
		Chunk *whole = buildChunkFromBlocks(i, j, abyte0);
		std::swap(stepped, dsiBlockLight);
		return whole;
	}
#endif
	return buildChunkFromBlocks(i, j, abyte0);
}

// Wraps the finished block column in a Chunk: biomes and relight bookkeeping.
Chunk *ChunkProviderHell::buildChunkFromBlocks(int_t i, int_t j, std::vector<byte_t> &abyte0)
{
	Chunk *chunk = new Chunk(worldObj, abyte0, i, j);
	worldObj->getWorldChunkManager()->loadBlockGeneratorData(
		biomesForGeneration, JavaArithmetic::intMul(i, 16), JavaArithmetic::intMul(j, 16), 16, 16);
	std::vector<byte_t> &biomeArray = chunk->getBiomeArray();
	for (std::size_t index = 0; index < biomeArray.size() && index < biomesForGeneration.size(); ++index)
	{
		if (biomesForGeneration[index] != nullptr)
			biomeArray[index] = static_cast<byte_t>(biomesForGeneration[index]->biomeID);
	}
#if PLATFORM_DSI
	// The light was flooded from the block array (StageLight, or right here
	// for a chunk generated in one call); no relight crawl is armed.
	dsiBlockLight.apply(chunk);
#else
	chunk->resetRelightChecks();
#endif
	return chunk;
}

#if PLATFORM_DSI
// The lattice layers no block depends on, whose noise is not summed: the top
// one (y = 16), which shapeNoiseField() fades to -10 with a weight of
// exactly 1, and the bottom one (y = 0). Its density is the read field / 512
// (within +-160) plus 638, the floor's offset, above 478 whatever the noise;
// layer 1's is above 109. The cell between them, the only one that reads
// layer 0, is solid netherrack either way: interpolateHellTerrain() fills it
// outright (eight corners above zero). Left unsummed, layer 0 still shapes to
// 638. A sixteenth of the samples, the same blocks.
constexpr std::uint64_t kHellUnreadLayers = (static_cast<std::uint64_t>(1) << 16) | 1u;
#endif

TerrainNoiseBuffer &ChunkProviderHell::generateNoiseField(TerrainNoiseBuffer &ad,
	int_t i, int_t j, int_t k, int_t l, int_t i1, int_t j1)
{
	if (ad.empty())
	{
		const std::size_t noiseCount = checkedNoiseVolumeSize(l, i1, j1);
		if (noiseCount == 0)
			throw std::length_error("Invalid Nether noise field size");
		ad.resize(noiseCount);
	}

#if PLATFORM_FLOAT_TERRAIN_NOISE
	const terrain_coord_real_t d = static_cast<terrain_coord_real_t>(684.412f);
	const terrain_coord_real_t d1 = static_cast<terrain_coord_real_t>(2053.236f);
	const terrain_coord_real_t noiseX = static_cast<terrain_coord_real_t>(i);
	const terrain_coord_real_t noiseY = static_cast<terrain_coord_real_t>(j);
	const terrain_coord_real_t noiseZ = static_cast<terrain_coord_real_t>(k);
#if PLATFORM_DSI
	// field_4172_f and field_4171_g (10 and 16 octaves over the 5x5 columns)
	// only feed shapeNoiseField()'s d3 and d5, which shape nothing in the
	// Nether: not generated (see shapeNoiseField()).
#else
	field_4172_f = field_4177_a.generateNoiseOctavesFloat(field_4172_f, noiseX, noiseY, noiseZ, l, 1, j1, 1.0f, 0.0f, 1.0f);
	field_4171_g = field_4176_b.generateNoiseOctavesFloat(field_4171_g, noiseX, noiseY, noiseZ, l, 1, j1, 100.0f, 0.0f, 100.0f);
#endif
#if PLATFORM_DSI
	if (l == 5 && i1 == 17 && j1 == 5 && j == 0)
	{
		// Same integer fields as the stepped generation, so a chunk comes out
		// the same whichever way it is generated. Its own accumulator: a
		// stepped chunk may be part-way through dsiDensity.
		DsiDensityField whole;
		whole.begin(5, 17, 5, kHellUnreadLayers);
		whole.useColumnCache(&field_4167_k, i, k);
		int_t densityCursor = 0;
		while (!dsiDensityStep(whole, i, k, densityCursor))
		{
		}
		// Shaped straight from the sums: the float fields and `ad` are not
		// filled (interpolateHellTerrain() reads dsiDensityQ).
		whole.finishCache();
		dsiShapeLattice(whole);
		return ad;
	}
	else
#endif
	{
	field_4175_c = field_4167_k.generateNoiseOctavesFloat(field_4175_c, noiseX, noiseY, noiseZ, l, i1, j1, d / 80.0f, d1 / 60.0f, d / 80.0f);
	field_4174_d = field_4169_i.generateNoiseOctavesFloat(field_4174_d, noiseX, noiseY, noiseZ, l, i1, j1, d, d1, d);
	field_4173_e = field_4168_j.generateNoiseOctavesFloat(field_4173_e, noiseX, noiseY, noiseZ, l, i1, j1, d, d1, d);
	}
#else
	const double d  = 684.412;
	const double d1 = 2053.236;
	field_4172_f = field_4177_a.generateNoiseOctaves(field_4172_f, (double)i, (double)j, (double)k, l, 1, j1, 1.0, 0.0, 1.0);
	field_4171_g = field_4176_b.generateNoiseOctaves(field_4171_g, (double)i, (double)j, (double)k, l, 1, j1, 100.0, 0.0, 100.0);
	field_4175_c = field_4167_k.generateNoiseOctaves(field_4175_c, (double)i, (double)j, (double)k, l, i1, j1, d / 80.0, d1 / 60.0, d / 80.0);
	field_4174_d = field_4169_i.generateNoiseOctaves(field_4174_d, (double)i, (double)j, (double)k, l, i1, j1, d, d1, d);
	field_4173_e = field_4168_j.generateNoiseOctaves(field_4173_e, (double)i, (double)j, (double)k, l, i1, j1, d, d1, d);
#endif

	shapeNoiseField(ad, i1, l, j1);
	return ad;
}

#if PLATFORM_DSI
// One step of the integer density noise at lattice origin (noiseX, noiseZ) =
// (chunkX * 4, chunkZ * 4). Scales: 684.412 (x/z) and 2053.236 (y) for the two
// fields, /80 and /60 of those for the selector, times 65536. The top and
// bottom lattice layers are not sampled (kHellUnreadLayers).
bool ChunkProviderHell::dsiDensityStep(DsiDensityField &field, int_t noiseX, int_t noiseZ, int_t &cursor)
{
	static const DsiDensityScales kScales = {
		static_cast<std::uint32_t>(684.412 / 80.0 * 65536.0 + 0.5),
		static_cast<std::uint32_t>(2053.236 / 60.0 * 65536.0 + 0.5),
		static_cast<std::uint32_t>(684.412 * 65536.0 + 0.5),
		static_cast<std::uint32_t>(2053.236 * 65536.0 + 0.5)};
	return field.step(field_4167_k, field_4169_i, field_4168_j, noiseX, noiseZ, kScales, cursor);
}
#endif

#if PLATFORM_DSI
// shapeNoiseField()'s per-layer term (ad1): it only depends on the layer count.
static void hellLayerTerms(terrain_noise_real_t *ad1, int_t i1)
{
	for (int_t i2 = 0; i2 < i1; i2++)
	{
#if PLATFORM_FLOAT_TERRAIN_NOISE
		ad1[i2] = std::cos((static_cast<float>(i2) * 3.1415927f * 6.0f) / static_cast<float>(i1)) * 2.0f;
		terrain_noise_real_t d2 = static_cast<float>(i2);
#else
		ad1[i2] = JavaMath::cos(((double)i2 * 3.1415926535897931 * 6.0) / (double)i1) * 2.0;
		terrain_noise_real_t d2 = static_cast<double>(i2);
#endif
		if (i2 > i1 / 2) d2 = static_cast<terrain_noise_real_t>(i1 - 1 - i2);
		if (d2 < static_cast<terrain_noise_real_t>(4.0))
		{
			d2 = static_cast<terrain_noise_real_t>(4.0) - d2;
			ad1[i2] -= d2 * d2 * d2 * static_cast<terrain_noise_real_t>(10.0);
		}
	}
}

// The 17-layer lattice's terms, worked out once (17 float cos() a chunk).
static const terrain_noise_real_t *hellLatticeLayerTerms()
{
	static terrain_noise_real_t terms[17];
	static bool ready = false;
	if (!ready)
	{
		hellLayerTerms(terms, 17);
		ready = true;
	}
	return terms;
}
#endif

#if PLATFORM_DSI
namespace
{
// One point of the lattice in 1/256 from its three sums (1/256), the way
// finish() then shapeNoiseField() work it out in float: the same operations
// in the same order. d7 is the layer's term, l2 the layer.
std::int32_t hellShapeFloat(std::int32_t selSum, std::int32_t lowSum, std::int32_t highSum, float d7, int_t l2)
{
	const float c10 = static_cast<float>(selSum) * (1.0f / 256.0f);
	const float d8 = static_cast<float>(lowSum) * (1.0f / 256.0f) / 512.0f;
	const float d9 = static_cast<float>(highSum) * (1.0f / 256.0f) / 512.0f;
	float d6;
	if (c10 < -10.5f)      d6 = d8;
	else if (c10 > 10.5f)  d6 = d9;
	else
	{
		const float d10 = (c10 / 10.0f + 1.0f) / 2.0f;
		if (d10 < 0.0f)       d6 = d8;
		else if (d10 > 1.0f)  d6 = d9;
		else                  d6 = d8 + (d9 - d8) * d10;
	}
	d6 -= d7;
	if (l2 > 17 - 4)
	{
		const float d11 = static_cast<float>(l2 - (17 - 4)) / 3.0f;
		d6 = d6 * (1.0f - d11) + -10.0f * d11;
	}
	float v = d6 * 256.0f;
	if (v > 8000000.0f) v = 8000000.0f;
	if (v < -8000000.0f) v = -8000000.0f;
	return static_cast<std::int32_t>(v);
}

// The same for a point whose selector reads one field outright, on a layer
// without the top fade: d6 = field / 512 - d7, then trunc(d6 * 256). The
// field's float is sum / 2^17 exactly (a sum under 2^24 converts exactly;
// the scalings are powers of two), d7 is a whole number of 2^-26 (term26),
// so the difference is exact in 2^-26 as an int64; it is rounded to the 24
// bits of a float as the subtraction rounds it (to nearest, ties to even).
// False (no answer) for a sum the float conversion would round.
inline bool hellShapeExact(std::int32_t sum, std::int64_t term26, std::int32_t &q)
{
	if (sum >= (1 << 24) || sum <= -(1 << 24))
		return false;
	const std::int64_t x = static_cast<std::int64_t>(sum) * 512 - term26;
	std::uint64_t m = static_cast<std::uint64_t>(x < 0 ? -x : x);
	if (m >> 40)
		return false;
	const std::uint32_t mHigh = static_cast<std::uint32_t>(m >> 32);
	const int_t lead = mHigh != 0u ? 63 - __builtin_clz(mHigh)
		: (m != 0u ? 31 - __builtin_clz(static_cast<std::uint32_t>(m)) : 0);
	if (lead > 23)
	{
		const int_t r = lead - 23;
		const std::uint64_t half = static_cast<std::uint64_t>(1) << (r - 1);
		const std::uint64_t rest = m & ((half << 1) - 1u);
		m >>= r;
		if (rest > half || (rest == half && (m & 1u) != 0u))
			++m;
		m <<= r;
	}
	// * 256, then toward zero: 2^-26 * 2^8 = 2^-18. Far inside the +-8e6 clamp.
	const std::int32_t magnitude = static_cast<std::int32_t>(m >> 18);
	q = x < 0 ? -magnitude : magnitude;
	return true;
}

#if !defined(DSI_NTR_BUILD)
// The rest of the points (the selector's blend zone, the faded top layers)
// in the same exact way, operation by operation: each float addition,
// subtraction, product and the selector's division by 10 worked out exactly
// in integers, then rounded to 24 bits as the float operation rounds
// (2^-k steps and int64 room checked; out of range, the float path). 59M
// host cases against IEEE single, no difference. DSi only: on the plain DS
// (Thumb-1, a helper call for each 64-bit shift) it was slower than the float
// path, and in ARM 3.3 KB more resident code for ~1% of a Nether chunk.
// The operations: dsi/world/DsiExactOps.h.
using DsiExactOps::Value;

inline bool hellShapeGeneric(std::int32_t s, std::int32_t lowSum, std::int32_t highSum,
	const Value &term, bool fade, const Value &fadeKeep, const Value &fadeAdd,
	std::int32_t &q)
{
	if (lowSum >= (1 << 24) || lowSum <= -(1 << 24) || highSum >= (1 << 24) || highSum <= -(1 << 24))
		return false;
	const Value d8 = {lowSum, -17};
	const Value d9 = {highSum, -17};
	Value d6;
	if (s < -2688)
		d6 = d8;
	else if (s > 2688)
		d6 = d9;
	else
	{
		Value d10;
		const Value one = {1, 0};
		if (!DsiExactOps::add(DsiExactOps::tenthOfQ8(s), one, d10))
			return false;
		d10.e -= 1;
		// d10 against 0 and 1, exactly.
		if (d10.m < 0)
			d6 = d8;
		else if (DsiExactOps::aboveOne(d10))
			d6 = d9;
		else
		{
			Value diff, part;
			if (!DsiExactOps::sub(d9, d8, diff))
				return false;
			part = DsiExactOps::mul(diff, d10);
			if (!DsiExactOps::add(d8, part, d6))
				return false;
		}
	}
	if (!DsiExactOps::sub(d6, term, d6))
		return false;
	if (fade)
	{
		Value kept = DsiExactOps::mul(d6, fadeKeep);
		if (!DsiExactOps::add(kept, fadeAdd, d6))
			return false;
	}
	return DsiExactOps::times256(d6, q);
}
#endif
}

// finish() turned the three sums into floats and shapeNoiseField() shaped
// them, ~5 soft-float operations a point and three conversions (~600
// instructions). A point whose selector is beyond +-10.5 (sum beyond 2688)
// reads one field outright; below the faded top layers it is worked out in
// integers (hellShapeExact()), the rest the float way (hellShapeFloat()).
// Same lattice.
DSI_HELL_ARM
void ChunkProviderHell::dsiShapeLattice(const DsiDensityField &field)
{
	const terrain_noise_real_t *const terms = hellLatticeLayerTerms();
	// Each layer's term in 2^-26 (all are whole numbers of 2^-26: the
	// smallest in magnitude, 2 cos(7 * 6 pi / 17), is above 0.18).
	static std::int64_t term26[17];
	static bool termExact[17];
	static bool termsReady = false;
	if (!termsReady)
	{
		for (int_t y = 0; y < 17; ++y)
		{
			const float t = static_cast<float>(terms[y]);
			std::uint32_t bits;
			std::memcpy(&bits, &t, sizeof bits);
			const int_t exponent = static_cast<int_t>((bits >> 23) & 0xffu);
			const std::uint32_t mantissa = (bits & 0x7fffffu) | (exponent != 0 ? 0x800000u : 0u);
			const int_t shift = exponent - 124; // value = mantissa * 2^(exponent - 150)
			std::int64_t fixed = 0;
			bool exact = true;
			if (mantissa == 0u)
				fixed = 0;
			else if (exponent == 0 || exponent == 255 || shift > 20)
				exact = false;
			else if (shift >= 0)
				fixed = static_cast<std::int64_t>(mantissa) << shift;
			else if (shift > -24 && (mantissa & ((1u << -shift) - 1u)) == 0u)
				fixed = static_cast<std::int64_t>(mantissa >> -shift);
			else
				exact = false;
			term26[y] = (bits >> 31) != 0u ? -fixed : fixed;
			termExact[y] = exact;
		}
		termsReady = true;
	}
	// The top layer's fade has a weight of exactly 1 (3.0f / 3.0f): d6 * 0
	// + -10 * 1 is -10 whatever the (finite) d6, so one value.
	static const std::int32_t topQ = hellShapeFloat(0, 0, 0, static_cast<float>(terms[16]), 16);
#if !defined(DSI_NTR_BUILD)
	// The terms and the two faded layers' factors (shapeNoiseField()'s
	// 1 - d11 and -10 * d11) as exact values.
	static Value termX[17], keepX[17], addX[17];
	static bool termXOk[17];
	static bool exactReady = false;
	if (!exactReady)
	{
		for (int_t y = 0; y < 17; ++y)
		{
			termXOk[y] = DsiExactOps::fromFloat(static_cast<float>(terms[y]), termX[y]);
			keepX[y] = addX[y] = Value{0, 0};
			if (y > 17 - 4)
			{
				const float d11 = static_cast<float>(y - (17 - 4)) / 3.0f;
				termXOk[y] = termXOk[y] && DsiExactOps::fromFloat(1.0f - d11, keepX[y]) && DsiExactOps::fromFloat(-10.0f * d11, addX[y]);
			}
		}
		exactReady = true;
	}
#endif
	const int_t points = field.pointCount();
	const std::int32_t *const sel = field.rawSums();
	const std::int32_t *const low = sel + points;
	const std::int32_t *const high = sel + points * 2;
	dsiDensityQ.resize(5u * 17u * 5u);
	std::int32_t *const out = dsiDensityQ.data();
	for (int_t n = 0, c = 0; c < 25; ++c)
	{
		for (int_t y = 0; y < 17; ++y, ++n)
		{
			// The field read outright: the selector's side, or either when
			// both are the same (d8 + (d9 - d8) * d10 is then d8: the unread
			// bottom layer, all three sums 0).
			const std::int32_t s = sel[n];
			if (y <= 17 - 4 && termExact[y] && (s < -2688 || s > 2688 || low[n] == high[n])
				&& hellShapeExact(s < 0 ? low[n] : high[n], term26[y], out[n]))
				continue;
			if (y == 16)
			{
				out[n] = topQ;
				continue;
			}
#if !defined(DSI_NTR_BUILD)
			if (termXOk[y] && hellShapeGeneric(s, low[n], high[n], termX[y], y > 17 - 4, keepX[y], addX[y], out[n]))
				continue;
#endif
			out[n] = hellShapeFloat(s, low[n], high[n], static_cast<float>(terms[y]), y);
		}
	}
}
#endif

// The second half of generateNoiseField(): turns the five raw noise octave
// fields into the shaped 5x17x5 density grid in `ad`.
void ChunkProviderHell::shapeNoiseField(TerrainNoiseBuffer &ad, int_t i1, int_t l, int_t j1)
{
	int_t k1 = 0;
#if !PLATFORM_DSI
	int_t l1 = 0;
#endif

#if PLATFORM_DSI
	std::vector<terrain_noise_real_t> ad1Other;
	const terrain_noise_real_t *ad1 = hellLatticeLayerTerms();
	if (i1 != 17)
	{
		ad1Other.resize(static_cast<std::size_t>(i1));
		hellLayerTerms(ad1Other.data(), i1);
		ad1 = ad1Other.data();
	}
#else
	std::vector<terrain_noise_real_t> ad1(i1);
	for (int_t i2 = 0; i2 < i1; i2++)
	{
#if PLATFORM_FLOAT_TERRAIN_NOISE
		ad1[i2] = std::cos((static_cast<float>(i2) * 3.1415927f * 6.0f) / static_cast<float>(i1)) * 2.0f;
		terrain_noise_real_t d2 = static_cast<float>(i2);
#else
		ad1[i2] = JavaMath::cos(((double)i2 * 3.1415926535897931 * 6.0) / (double)i1) * 2.0;
		terrain_noise_real_t d2 = static_cast<double>(i2);
#endif
		if (i2 > i1 / 2) d2 = static_cast<terrain_noise_real_t>(i1 - 1 - i2);
		if (d2 < static_cast<terrain_noise_real_t>(4.0))
		{
			d2 = static_cast<terrain_noise_real_t>(4.0) - d2;
			ad1[i2] -= d2 * d2 * d2 * static_cast<terrain_noise_real_t>(10.0);
		}
	}
#endif

	for (int_t j2 = 0; j2 < l; j2++)
	{
		for (int_t k2 = 0; k2 < j1; k2++)
		{
#if PLATFORM_DSI
			// The stock code works out d3 and d5 here from the two 2D fields,
			// but they shape nothing, and d4 is 0, so no layer gets the fade
			// it sets: all left out, and the two fields are not generated.
#else
			terrain_noise_real_t d3 = (field_4172_f[l1] + static_cast<terrain_noise_real_t>(256.0)) / static_cast<terrain_noise_real_t>(512.0);
			if (d3 > static_cast<terrain_noise_real_t>(1.0)) d3 = static_cast<terrain_noise_real_t>(1.0);
			terrain_noise_real_t d4 = static_cast<terrain_noise_real_t>(0.0);
			terrain_noise_real_t d5 = field_4171_g[l1] / static_cast<terrain_noise_real_t>(8000.0);
			if (d5 < static_cast<terrain_noise_real_t>(0.0)) d5 = -d5;
			d5 = d5 * static_cast<terrain_noise_real_t>(3.0) - static_cast<terrain_noise_real_t>(3.0);
			if (d5 < static_cast<terrain_noise_real_t>(0.0))
			{
				d5 /= static_cast<terrain_noise_real_t>(2.0);
				if (d5 < static_cast<terrain_noise_real_t>(-1.0)) d5 = static_cast<terrain_noise_real_t>(-1.0);
				d5 /= static_cast<terrain_noise_real_t>(1.4);
				d5 /= static_cast<terrain_noise_real_t>(2.0);
				d3 = static_cast<terrain_noise_real_t>(0.0);
			}
			else
			{
				if (d5 > static_cast<terrain_noise_real_t>(1.0)) d5 = static_cast<terrain_noise_real_t>(1.0);
				d5 /= static_cast<terrain_noise_real_t>(6.0);
			}
			d3 += static_cast<terrain_noise_real_t>(0.5);
			d5 = (d5 * static_cast<terrain_noise_real_t>(i1)) / static_cast<terrain_noise_real_t>(16.0);
			l1++;
#endif

			for (int_t l2 = 0; l2 < i1; l2++)
			{
				terrain_noise_real_t d6 = static_cast<terrain_noise_real_t>(0.0);
				terrain_noise_real_t d7 = ad1[l2];
				terrain_noise_real_t d8 = field_4174_d[k1] / static_cast<terrain_noise_real_t>(512.0);
				terrain_noise_real_t d9 = field_4173_e[k1] / static_cast<terrain_noise_real_t>(512.0);
#if PLATFORM_DSI && PLATFORM_FLOAT_TERRAIN_NOISE
				// The selector's (c / 10 + 1) / 2 only matters between 0 and 1:
				// past +-10.5 (c / 10 rounds beyond +-1.05) its side is known
				// without the division (~100 instructions of soft float each,
				// 425 a chunk). Inside, the same expression as below.
				const terrain_noise_real_t c10 = field_4175_c[k1];
				if (c10 < static_cast<terrain_noise_real_t>(-10.5f))      d6 = d8;
				else if (c10 > static_cast<terrain_noise_real_t>(10.5f))  d6 = d9;
				else
				{
					const terrain_noise_real_t d10 = (c10 / static_cast<terrain_noise_real_t>(10.0) + static_cast<terrain_noise_real_t>(1.0)) / static_cast<terrain_noise_real_t>(2.0);
					if (d10 < static_cast<terrain_noise_real_t>(0.0))       d6 = d8;
					else if (d10 > static_cast<terrain_noise_real_t>(1.0))  d6 = d9;
					else                  d6 = d8 + (d9 - d8) * d10;
				}
#else
				terrain_noise_real_t d10 = (field_4175_c[k1] / static_cast<terrain_noise_real_t>(10.0) + static_cast<terrain_noise_real_t>(1.0)) / static_cast<terrain_noise_real_t>(2.0);
				if (d10 < static_cast<terrain_noise_real_t>(0.0))       d6 = d8;
				else if (d10 > static_cast<terrain_noise_real_t>(1.0))  d6 = d9;
				else                  d6 = d8 + (d9 - d8) * d10;
#endif
				d6 -= d7;
				if (l2 > i1 - 4)
				{
					terrain_noise_real_t d11 = (float)(l2 - (i1 - 4)) / 3.0f;
					d6 = d6 * (static_cast<terrain_noise_real_t>(1.0) - d11) + static_cast<terrain_noise_real_t>(-10.0) * d11;
				}
#if !PLATFORM_DSI
				if (static_cast<terrain_noise_real_t>(l2) < d4)
				{
					terrain_noise_real_t d12 = (d4 - static_cast<terrain_noise_real_t>(l2)) / static_cast<terrain_noise_real_t>(4.0);
					if (d12 < static_cast<terrain_noise_real_t>(0.0)) d12 = static_cast<terrain_noise_real_t>(0.0);
					if (d12 > static_cast<terrain_noise_real_t>(1.0)) d12 = static_cast<terrain_noise_real_t>(1.0);
					d6 = d6 * (static_cast<terrain_noise_real_t>(1.0) - d12) + static_cast<terrain_noise_real_t>(-10.0) * d12;
				}
#endif
				ad[k1] = static_cast<terrain_noise_real_t>(d6);
				k1++;
			}
		}
	}
#if PLATFORM_DSI
	// The lattice in 1/256 for interpolateHellTerrain()'s integer loop.
	if (i1 == 17 && l == 5 && j1 == 5)
	{
		dsiDensityQ.resize(5u * 17u * 5u);
		for (std::size_t n = 0; n < dsiDensityQ.size(); ++n)
		{
			float v = static_cast<float>(ad[n]) * 256.0f;
			if (v > 8000000.0f) v = 8000000.0f;
			if (v < -8000000.0f) v = -8000000.0f;
			dsiDensityQ[n] = static_cast<std::int32_t>(v);
		}
	}
	else
		dsiDensityQ.clear();
#endif
}


bool ChunkProviderHell::chunkExists(int_t i, int_t j)
{
	return true;
}

void ChunkProviderHell::populate(IChunkProvider *ichunkprovider, int_t i, int_t j)
{
	BlockSand::fallInstantly = true;
	int_t k = JavaArithmetic::intMul(i, 16);
	int_t l = JavaArithmetic::intMul(j, 16);
	netherBridgeGenerator->generateStructuresInChunk(worldObj, hellRNG, i, j);

	for (int_t i1 = 0; i1 < 8; i1++)
	{
		int_t k1 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
		int_t i3 = hellRNG.nextInt(120) + 4;
		int_t k4 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
		WorldGenHellLava(Block::lavaMoving->blockID).generate(worldObj, hellRNG, k1, i3, k4);
	}

	int_t j1 = hellRNG.nextInt(hellRNG.nextInt(10) + 1) + 1;
	for (int_t l1 = 0; l1 < j1; l1++)
	{
		int_t j3 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
		int_t l4 = hellRNG.nextInt(120) + 4;
		int_t i6 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
		WorldGenFire().generate(worldObj, hellRNG, j3, l4, i6);
	}

	j1 = hellRNG.nextInt(hellRNG.nextInt(10) + 1);
	for (int_t i2 = 0; i2 < j1; i2++)
	{
		int_t k3 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
		int_t i5 = hellRNG.nextInt(120) + 4;
		int_t j6 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
		WorldGenGlowStone1().generate(worldObj, hellRNG, k3, i5, j6);
	}

	for (int_t j2 = 0; j2 < 10; j2++)
	{
		int_t l3 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
		int_t j5 = hellRNG.nextInt(128);
		int_t k6 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
		WorldGenGlowStone2().generate(worldObj, hellRNG, l3, j5, k6);
	}

	if (hellRNG.nextInt(1) == 0)
	{
		int_t k2 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
		int_t i4 = hellRNG.nextInt(128);
		int_t k5 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
		WorldGenFlowers(Block::mushroomBrown->blockID).generate(worldObj, hellRNG, k2, i4, k5);
	}
	if (hellRNG.nextInt(1) == 0)
	{
		int_t l2 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
		int_t j4 = hellRNG.nextInt(128);
		int_t l5 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
		WorldGenFlowers(Block::mushroomRed->blockID).generate(worldObj, hellRNG, l2, j4, l5);
	}
#if PLATFORM_DSI
	// As populateStep()'s last two stages.
	worldObj->dsiStitchBlockLight(worldObj->getChunkIfExists(i, j), worldObj->getChunkIfExists(i + 1, j));
	worldObj->dsiStitchBlockLight(worldObj->getChunkIfExists(i, j), worldObj->getChunkIfExists(i, j + 1));
#endif

	BlockSand::fallInstantly = false;
}

#if PLATFORM_DSI
bool ChunkProviderHell::populateStep(IChunkProvider *ichunkprovider, int_t i, int_t j)
{
	// A task per chunk part-way. A chunk asked for while another is part-way
	// (that one set aside outside the window, or this one wanted now) is
	// stepped too, on the RNG state its whole populate() would have had then;
	// with a single task it was decorated whole in one call, its lava flowing
	// with no deadline (up to 988 ms in a Nether flight), and so was every
	// chunk after it while the part-way one stayed away.
	HellPopulateTask *task = nullptr, *idle = nullptr, *gone = nullptr;
	for (HellPopulateTask &t : popTasks)
	{
		if (t.active && t.x == i && t.z == j)
		{
			task = &t;
			break;
		}
		if (!t.active)
		{
			if (idle == nullptr)
				idle = &t;
		}
		else if (gone == nullptr && worldObj->getChunkIfExists(t.x, t.z) == nullptr)
			gone = &t;
	}
	if (task == nullptr)
	{
		// A task whose chunk has unloaded is let go when one is needed: were
		// that chunk loaded again, it would be decorated from the start.
		task = idle != nullptr ? idle : gone;
		if (task == nullptr)
		{
			// Every task is held by a loaded chunk part-way: this one whole.
			const std::uint64_t dsiWholeStartUs = PlatformCompat::getMonotonicMicros();
			populate(ichunkprovider, i, j);
			// Logged as the stage lines below are: this one is not sliced.
			const std::uint64_t dsiWholeUs = PlatformCompat::getMonotonicMicros() - dsiWholeStartUs;
			if (dsiWholeUs >= 8000u)
				MC_LOG_INFO("dsi", "hell populate whole at %d,%d (%d tasks part-way) took %lluus\n", (int)i, (int)j,
					kPopTasks, (unsigned long long)dsiWholeUs);
			return true;
		}
		task->active = true;
		task->x = i;
		task->z = j;
		task->stage = 0;
		task->index = 0;
		task->count = 0;
		task->rng = hellRNG;
	}
	HellPopulateTask &popTask = *task;
	// Same calls in the same order as populate(), on the RNG state it would
	// have had: generation steps in between overwrite hellRNG.
	hellRNG = popTask.rng;
	BlockSand::fallInstantly = true;
	const int dsiRanStage = popTask.stage;
	const std::uint64_t dsiStepStartUs = PlatformCompat::getMonotonicMicros();
	const int_t k = JavaArithmetic::intMul(i, 16);
	const int_t l = JavaArithmetic::intMul(j, 16);
	bool done = false;
	switch (popTask.stage)
	{
	case 0:
	{
		// A fortress piece a step (the whole chunk's pieces were one step of
		// up to 99 ms, log 13b19d9b).
		bool generated = false;
		if (netherBridgeGenerator->dsiPlaceStructuresStep(worldObj, hellRNG, i, j, generated))
			popTask.stage = 1;
		break;
	}
	case 1:
	{
		// The eight lava springs one a step. A spring that opens flows out
		// through immediate block updates; those run until kSpringStepUs has
		// gone by and the rest goes on in the following steps, before the
		// next spring -- one spring's whole flow was a single 70-196 ms step
		// (log 2985a28e), the Nether's hitches while walking.
		constexpr std::uint64_t kSpringStepUs = 6000;
		if (worldObj->dsiHasPendingImmediateUpdates())
		{
			worldObj->dsiDrainImmediateUpdates(dsiStepStartUs + kSpringStepUs);
			break;
		}
		if (popTask.index < 8)
		{
			int_t k1 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
			int_t i3 = hellRNG.nextInt(120) + 4;
			int_t k4 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
			worldObj->dsiImmediateDeadlineUs = dsiStepStartUs + kSpringStepUs;
			WorldGenHellLava(Block::lavaMoving->blockID).generate(worldObj, hellRNG, k1, i3, k4);
			worldObj->dsiImmediateDeadlineUs = 0;
			++popTask.index;
			break;
		}
		const int_t fires = hellRNG.nextInt(hellRNG.nextInt(10) + 1) + 1;
		for (int_t l1 = 0; l1 < fires; l1++)
		{
			int_t j3 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
			int_t l4 = hellRNG.nextInt(120) + 4;
			int_t i6 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
			WorldGenFire().generate(worldObj, hellRNG, j3, l4, i6);
		}
		popTask.count = hellRNG.nextInt(hellRNG.nextInt(10) + 1);
		popTask.index = 0;
		popTask.stage = popTask.count > 0 ? 2 : 3;
		break;
	}
	case 2:
	{
		int_t k3 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
		int_t i5 = hellRNG.nextInt(120) + 4;
		int_t j6 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
		WorldGenGlowStone1().generate(worldObj, hellRNG, k3, i5, j6);
		if (++popTask.index >= popTask.count)
		{
			popTask.stage = 3;
			popTask.index = 0;
		}
		break;
	}
	case 3:
	{
		int_t l3 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
		int_t j5 = hellRNG.nextInt(128);
		int_t k6 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
		WorldGenGlowStone2().generate(worldObj, hellRNG, l3, j5, k6);
		if (++popTask.index >= 10)
			popTask.stage = 4;
		break;
	}
	case 4:
		if (hellRNG.nextInt(1) == 0)
		{
			int_t k2 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
			int_t i4 = hellRNG.nextInt(128);
			int_t k5 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
			WorldGenFlowers(Block::mushroomBrown->blockID).generate(worldObj, hellRNG, k2, i4, k5);
		}
		if (hellRNG.nextInt(1) == 0)
		{
			int_t l2 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
			int_t j4 = hellRNG.nextInt(128);
			int_t l5 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
			WorldGenFlowers(Block::mushroomRed->blockID).generate(worldObj, hellRNG, l2, j4, l5);
		}
		popTask.stage = 5;
		break;
	case 5:
		// Block light across this chunk's east and south borders: each chunk
		// was flooded on its own (DsiChunkBlockLight). A chunk is populated
		// once, with these two neighbours present, so every border is settled
		// exactly once.
		worldObj->dsiStitchBlockLight(worldObj->getChunkIfExists(i, j), worldObj->getChunkIfExists(i + 1, j));
		popTask.stage = 6;
		break;
	default:
		worldObj->dsiStitchBlockLight(worldObj->getChunkIfExists(i, j), worldObj->getChunkIfExists(i, j + 1));
		done = true;
		break;
	}
	BlockSand::fallInstantly = false;
	popTask.rng = hellRNG;
	if (done)
		popTask.active = false;
	{
		// Which stage is behind a long "populate drain" line (as the
		// overworld's "populate stage" lines): 0 fortress piece, 1 lava spring
		// or fire, 2-3 glowstone, 4 mushrooms, 5-6 light across the borders.
		const std::uint64_t dsiStepUs = PlatformCompat::getMonotonicMicros() - dsiStepStartUs;
		if (dsiStepUs >= 8000u)
			MC_LOG_INFO("dsi", "hell populate stage %d at %d,%d took %lluus\n", dsiRanStage, (int)i, (int)j,
				(unsigned long long)dsiStepUs);
	}
	return done;
}
#endif

std::vector<SpawnListEntry> *ChunkProviderHell::getPossibleCreatures(const EnumCreatureType &type, int_t x, int_t y, int_t z)
{
	if (type.getCreatureTag() == EnumCreatureTypeTag::monster_tag && netherBridgeGenerator != nullptr &&
		netherBridgeGenerator->isInsideStructure(x, y, z))
		return netherBridgeGenerator->getSpawnList();

	BiomeGenBase *biome = worldObj->getBiomeGenForCoords(x, z);
	return biome == nullptr ? nullptr : biome->getSpawnableList(type);
}

ChunkPosition *ChunkProviderHell::findClosestStructure(World *, const jstring &, int_t, int_t, int_t)
{
	return nullptr;
}

bool ChunkProviderHell::saveChunks(bool flag, IProgressUpdate *iprogressupdate)
{
	return true;
}

bool ChunkProviderHell::unload100OldestChunks()
{
	return false;
}

bool ChunkProviderHell::canSave()
{
	return true;
}

jstring ChunkProviderHell::makeString()
{
	return "HellRandomLevelSource";
}


#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
bool ChunkProviderHell::beginGenerationTask(int_t chunkX, int_t chunkZ)
{
	if (task.active)
		return false;
	delete task.chunk;
	task.chunk = nullptr;
	task.blocks.assign(32768, 0);
	task.x = chunkX;
	task.z = chunkZ;
	task.stage = StageSeed;
	task.cursor = 0;
	task.active = true;
	return true;
}

const char *ChunkProviderHell::generationTaskStageName() const
{
	switch (task.stage)
	{
	case StageSeed: return "HellSeed";
	case StageNoise2D: return "HellNoise2D";
	case StageNoise3D: return "HellNoise3D";
	case StageShape: return "HellShape";
	case StageInterp: return "HellInterp";
	case StageReplaceNoise: return "HellReplaceNoise";
	case StageReplaceColumns: return "HellReplaceRows";
	case StageCaves: return "HellCaves";
	case StageBridge: return "HellBridge";
	case StageLight: return "HellLight";
	case StageFinish: return "HellFinish";
	default: return "HellDone";
	}
}

bool ChunkProviderHell::advanceGenerationTask()
{
	if (!task.active || task.stage == StageDone)
		return false;

	const int_t cx = task.x, cz = task.z;
	switch (task.stage)
	{
	case StageSeed:
		hellRNG.setSeed(JavaArithmetic::longFromBits(chunkSeedBits(cx, cz)));
		task.stage = StageNoise2D;
		break;

	case StageNoise2D:
	{
		// The two small 2D fields (5x1x5): cheap, one step.
#if PLATFORM_DSI
		// Not generated: nothing reads them (see shapeNoiseField()).
#elif PLATFORM_FLOAT_TERRAIN_NOISE
		const terrain_coord_real_t nx = static_cast<terrain_coord_real_t>(cx * 4);
		const terrain_coord_real_t nz = static_cast<terrain_coord_real_t>(cz * 4);
		field_4172_f = field_4177_a.generateNoiseOctavesFloat(field_4172_f, nx, 0.0f, nz, 5, 1, 5, 1.0f, 0.0f, 1.0f);
		field_4171_g = field_4176_b.generateNoiseOctavesFloat(field_4171_g, nx, 0.0f, nz, 5, 1, 5, 100.0f, 0.0f, 100.0f);
#else
		field_4172_f = field_4177_a.generateNoiseOctaves(field_4172_f, (double)(cx * 4), 0.0, (double)(cz * 4), 5, 1, 5, 1.0, 0.0, 1.0);
		field_4171_g = field_4176_b.generateNoiseOctaves(field_4171_g, (double)(cx * 4), 0.0, (double)(cz * 4), 5, 1, 5, 100.0, 0.0, 100.0);
#endif
		if (field_4163_o.empty())
			field_4163_o.resize(checkedNoiseVolumeSize(5, 17, 5));
		task.stage = StageNoise3D;
		task.cursor = 0;
		break;
	}

	case StageNoise3D:
	{
#if PLATFORM_DSI
		// The selector, then the two fields where it reads them, two octaves
		// over the whole 5x17x5 lattice a step (dsi/world/DsiDensityField.h).
		if (task.cursor == 0)
		{
			dsiDensity.begin(5, 17, 5, kHellUnreadLayers);
			dsiDensity.useColumnCache(&field_4167_k, cx * 4, cz * 4);
		}
		if (dsiDensityStep(dsiDensity, cx * 4, cz * 4, task.cursor))
		{
			// The sums stay in dsiDensity for StageShape (dsiShapeLattice()).
			dsiDensity.finishCache();
			task.stage = StageShape;
		}
		break;
#else
		// 25 (x,z) cells x 3 generators, each a 1x17x1 column of the 5x17x5 grid
		// (array layout (x*5 + z)*17 + y, as generateNoiseField() writes it).
		const int_t cell = task.cursor / 3;
		const int_t which = task.cursor % 3;
		const int_t ix = cell / 5, iz = cell % 5;
		TerrainNoiseBuffer &dst = which == 0 ? field_4175_c : (which == 1 ? field_4174_d : field_4173_e);
		if (dst.size() != 5 * 17 * 5)
			dst.resize(5 * 17 * 5);
#if PLATFORM_FLOAT_TERRAIN_NOISE
		const terrain_coord_real_t d = static_cast<terrain_coord_real_t>(684.412f);
		const terrain_coord_real_t d1 = static_cast<terrain_coord_real_t>(2053.236f);
		const terrain_coord_real_t nx = static_cast<terrain_coord_real_t>(cx * 4 + ix);
		const terrain_coord_real_t nz = static_cast<terrain_coord_real_t>(cz * 4 + iz);
		if (which == 0)
			noiseSlice = field_4167_k.generateNoiseOctavesFloat(noiseSlice, nx, 0.0f, nz, 1, 17, 1, d / 80.0f, d1 / 60.0f, d / 80.0f);
		else if (which == 1)
			noiseSlice = field_4169_i.generateNoiseOctavesFloat(noiseSlice, nx, 0.0f, nz, 1, 17, 1, d, d1, d);
		else
			noiseSlice = field_4168_j.generateNoiseOctavesFloat(noiseSlice, nx, 0.0f, nz, 1, 17, 1, d, d1, d);
#else
		const double d = 684.412, d1 = 2053.236;
		const double nx = (double)(cx * 4 + ix), nz = (double)(cz * 4 + iz);
		if (which == 0)
			noiseSlice = field_4167_k.generateNoiseOctaves(noiseSlice, nx, 0.0, nz, 1, 17, 1, d / 80.0, d1 / 60.0, d / 80.0);
		else if (which == 1)
			noiseSlice = field_4169_i.generateNoiseOctaves(noiseSlice, nx, 0.0, nz, 1, 17, 1, d, d1, d);
		else
			noiseSlice = field_4168_j.generateNoiseOctaves(noiseSlice, nx, 0.0, nz, 1, 17, 1, d, d1, d);
#endif
		const std::size_t base = static_cast<std::size_t>(ix * 5 + iz) * 17u;
		for (std::size_t y = 0; y < 17; ++y)
			dst[base + y] = noiseSlice[y];
		if (++task.cursor >= 25 * 3)
			task.stage = StageShape;
		break;
#endif
	}

	case StageShape:
#if PLATFORM_DSI
		dsiShapeLattice(dsiDensity);
#else
		shapeNoiseField(field_4163_o, 17, 5, 5);
#endif
		task.stage = StageInterp;
		task.cursor = 0;
		break;

	case StageInterp:
		// 4 x slabs, each in four quarters of 4 layers (~3.7 ms a step on
		// hardware; halves were 7.3 ms, too long for the slack scheduler).
		interpolateHellTerrain(task.blocks.data(), task.cursor / 4, task.cursor / 4 + 1,
			(task.cursor % 4) * 4, (task.cursor % 4) * 4 + 4);
		if (++task.cursor >= 16)
		{
			task.stage = StageReplaceNoise;
			task.cursor = 0;
		}
		break;

	case StageReplaceNoise:
		// 3 fields x 2 halves of the 16 columns.
		replaceHellNoise(cx, cz, task.cursor / 2, task.cursor % 2);
		if (++task.cursor >= 6)
		{
			// The stock flow seeds hellRNG once per chunk and the surface sweep
			// is the only thing that draws from it: start the sweep from that
			// seed and carry the state between its steps (a one-shot
			// provideChunk() on another chunk may reseed hellRNG in between).
			hellRNG.setSeed(JavaArithmetic::longFromBits(chunkSeedBits(cx, cz)));
			task.rng = hellRNG;
			task.stage = StageReplaceColumns;
			task.cursor = 0;
		}
		break;

	case StageReplaceColumns:
		hellRNG = task.rng;
		// One row of 16 columns a step (~2.5 ms; four rows were 9.8 ms).
		replaceHellColumns(cx, cz, task.blocks.data(), task.cursor, task.cursor + 1);
		task.rng = hellRNG;
		if (++task.cursor >= 16)
		{
			task.stage = StageCaves;
			task.cursor = 0;
		}
		break;

	case StageCaves:
		// The source sweep one column a step, same blocks as the whole
		// generate(). A column's caves are recorded once and replayed for
		// each chunk they reach (MapGenCavesHell.h); walked again for every
		// target, a column with a cave system was a 25-58 ms step (log
		// 086e9592).
		if (caveGenerator->generateRange(worldObj, cx, cz, task.blocks.data(), task.cursor, 1))
		{
			task.stage = StageBridge;
			task.cursor = 0;
		}
		break;

	case StageBridge:
		// 289 source columns of ~20 us (fortress starts only): 32 a step.
		if (netherBridgeGenerator->generateRange(worldObj, cx, cz, task.blocks.data(), task.cursor, 32))
		{
#if PLATFORM_DSI
			task.stage = StageLight;
			dsiBlockLight.begin();
#else
			task.stage = StageFinish;
#endif
			task.cursor = 0;
		}
		break;

#if PLATFORM_DSI
	case StageLight:
		// 256 flood cells a step (~180 instructions each).
		if (dsiBlockLight.step(task.blocks.data(), 256))
		{
			task.stage = StageFinish;
			task.cursor = 0;
		}
		break;
#endif

	case StageFinish:
#if PLATFORM_DSI
	{
		// buildChunkFromBlocks() in pieces, as the overworld's BuildChunk
		// stage: the chunk and its biomes, two sections of blocks a step, then
		// the light. Whole it was one 8-9 ms step (log 13b19d9b:
		// HellFinish=56772us/7), more than a frame at 60 FPS has left.
		if (task.cursor == 0)
		{
			delete task.chunk;
			task.chunk = new Chunk(worldObj, cx, cz);
			worldObj->getWorldChunkManager()->loadBlockGeneratorData(
				biomesForGeneration, JavaArithmetic::intMul(cx, 16), JavaArithmetic::intMul(cz, 16), 16, 16);
			std::vector<byte_t> &biomeArray = task.chunk->getBiomeArray();
			for (std::size_t index = 0; index < biomeArray.size() && index < biomesForGeneration.size(); ++index)
			{
				if (biomesForGeneration[index] != nullptr)
					biomeArray[index] = static_cast<byte_t>(biomesForGeneration[index]->biomeID);
			}
			task.cursor = 1;
			break;
		}
		const int_t first = (task.cursor - 1) * 2;
		if (first < Chunk::SECTION_COUNT)
		{
			const int_t end = first + 2 < Chunk::SECTION_COUNT ? first + 2 : Chunk::SECTION_COUNT;
			task.chunk->importGeneratedSections(task.blocks.data(), task.blocks.size(), nullptr,
				first, end, end >= Chunk::SECTION_COUNT);
			++task.cursor;
			break;
		}
		dsiBlockLight.apply(task.chunk);
		task.cursor = 0;
		task.stage = StageDone;
		break;
	}
#else
		task.chunk = buildChunkFromBlocks(cx, cz, task.blocks);
		task.stage = StageDone;
		break;
#endif

	default:
		return false;
	}
	return true;
}

void ChunkProviderHell::cancelGenerationTask()
{
	delete task.chunk;
	task.chunk = nullptr;
	task.active = false;
	task.stage = StageSeed;
	task.cursor = 0;
}

Chunk *ChunkProviderHell::takeGeneratedChunk()
{
	if (!task.active || task.stage != StageDone)
		return nullptr;
	Chunk *chunk = task.chunk;
	task.chunk = nullptr;
	task.active = false;
	task.stage = StageSeed;
	task.cursor = 0;
	return chunk;
}
#endif
