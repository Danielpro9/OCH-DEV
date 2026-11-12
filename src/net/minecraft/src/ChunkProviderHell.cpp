#include "java/Math.h"
#include "ChunkProviderHell.h"
#include "java/Arithmetic.h"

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

#if PLATFORM_DSI
// Shared by the Hell and End interpolations: true (and the cell written) when
// the eight corner densities all lie on one side of zero with a margin of
// 1/4096 of the largest one.
static int dsiCornerSign(const terrain_noise_real_t *c)
{
	terrain_noise_real_t lo = c[0], hi = c[0], big = c[0] < 0 ? -c[0] : c[0];
	for (int n = 1; n < 8; ++n)
	{
		if (c[n] < lo) lo = c[n];
		if (c[n] > hi) hi = c[n];
		const terrain_noise_real_t a = c[n] < 0 ? -c[n] : c[n];
		if (a > big) big = a;
	}
	const terrain_noise_real_t margin = big * static_cast<terrain_noise_real_t>(1.0f / 4096.0f);
	if (lo > margin)
		return 1;
	if (hi < -margin)
		return -1;
	return 0;
}

// Hell cell: 4 x by 4 z by 8 y blocks starting at (i1*4, k1*8, j1*4).
static bool dsiHellCellUniform(const terrain_noise_real_t *c, byte_t *blocks, int_t i1, int_t j1, int_t k1, int_t lavaTop)
{
	const int sign = dsiCornerSign(c);
	if (sign == 0)
		return false;
	// y = k1*8 .. k1*8+7 lies wholly below or above lavaTop (32, a multiple of 8).
	const byte_t fill = sign > 0 ? (byte_t)Block::netherrack->blockID
	                             : (k1 * 8 < lavaTop ? (byte_t)Block::lavaStill->blockID : (byte_t)0);
	for (int_t i2 = 0; i2 < 4; ++i2)
		for (int_t k2 = 0; k2 < 4; ++k2)
			std::memset(blocks + ((i2 + i1 * 4) << 11 | (k2 + j1 * 4) << 7 | (k1 * 8)), fill, 8);
	return true;
}
#endif

// The interpolation half of generateHellTerrain(): expands the 5x17x5 noise
// grid in field_4163_o into blocks, one x slab (4 columns of blocks) at a
// time. slabBegin..slabEnd are slab indices, 0..4.
void ChunkProviderHell::interpolateHellTerrain(byte_t *abyte0, int_t slabBegin, int_t slabEnd, int_t layerBegin, int_t layerEnd)
{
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
#if PLATFORM_DSI
				// A cell whose eight corners are all clearly above zero is solid
				// netherrack throughout, all clearly below zero is lava/air by
				// height: trilinear values never leave [min, max] of the corners,
				// and the float steps below stray from the exact value by far less
				// than the 1/4096 of the largest corner kept as margin. Same
				// blocks, ~70% of the cells, none of the per-block soft-float.
				{
					const terrain_noise_real_t c[8] = {
						d1, d2, d3, d4,
						field_4163_o[((i1 + 0) * l + (j1 + 0)) * byte2 + (k1 + 1)],
						field_4163_o[((i1 + 0) * l + (j1 + 1)) * byte2 + (k1 + 1)],
						field_4163_o[((i1 + 1) * l + (j1 + 0)) * byte2 + (k1 + 1)],
						field_4163_o[((i1 + 1) * l + (j1 + 1)) * byte2 + (k1 + 1)]};
					if (dsiHellCellUniform(c, abyte0, i1, j1, k1, byte1))
						continue;
				}
#endif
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

// The block-replacement sweep over rows rowBegin..rowEnd-1 (of 16). Consumes
// hellRNG in the stock order, so the rows must be done in order.
void ChunkProviderHell::replaceHellColumns(int_t i, int_t j, byte_t *abyte0, int_t rowBegin, int_t rowEnd)
{
	(void)i; (void)j;
	const int_t byte0 = 64;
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
#if PLATFORM_DSI && PLATFORM_FLOAT_TERRAIN_NOISE
				// Between y 5 and 122 neither bedrock test can pass (the draws
				// are 0..4): advance the RNG the same way, skip the value.
				if (k1 >= 5 && k1 <= 122)
				{
					hellRNG.skipInt5();
					hellRNG.skipInt5();
				}
				else
				{
#endif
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
#if PLATFORM_DSI && PLATFORM_FLOAT_TERRAIN_NOISE
				}
#endif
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
	hellRNG.setSeed(JavaArithmetic::longFromBits(chunkSeedBits(i, j)));
	std::vector<byte_t> abyte0(32768, 0);
	generateHellTerrain(i, j, abyte0.data());
	replaceHellBlocks(i, j, abyte0.data());
	caveGenerator->generate(this, worldObj, i, j, abyte0.data());
	netherBridgeGenerator->generate(this, worldObj, i, j, abyte0.data());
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
	chunk->resetRelightChecks();
	return chunk;
}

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
	field_4172_f = field_4177_a.generateNoiseOctavesFloat(field_4172_f, noiseX, noiseY, noiseZ, l, 1, j1, 1.0f, 0.0f, 1.0f);
	field_4171_g = field_4176_b.generateNoiseOctavesFloat(field_4171_g, noiseX, noiseY, noiseZ, l, 1, j1, 100.0f, 0.0f, 100.0f);
	field_4175_c = field_4167_k.generateNoiseOctavesFloat(field_4175_c, noiseX, noiseY, noiseZ, l, i1, j1, d / 80.0f, d1 / 60.0f, d / 80.0f);
	field_4174_d = field_4169_i.generateNoiseOctavesFloat(field_4174_d, noiseX, noiseY, noiseZ, l, i1, j1, d, d1, d);
	field_4173_e = field_4168_j.generateNoiseOctavesFloat(field_4173_e, noiseX, noiseY, noiseZ, l, i1, j1, d, d1, d);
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

// The second half of generateNoiseField(): turns the five raw noise octave
// fields into the shaped 5x17x5 density grid in `ad`.
void ChunkProviderHell::shapeNoiseField(TerrainNoiseBuffer &ad, int_t i1, int_t l, int_t j1)
{
	int_t k1 = 0;
	int_t l1 = 0;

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

	for (int_t j2 = 0; j2 < l; j2++)
	{
		for (int_t k2 = 0; k2 < j1; k2++)
		{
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

			for (int_t l2 = 0; l2 < i1; l2++)
			{
				terrain_noise_real_t d6 = static_cast<terrain_noise_real_t>(0.0);
				terrain_noise_real_t d7 = ad1[l2];
				terrain_noise_real_t d8 = field_4174_d[k1] / static_cast<terrain_noise_real_t>(512.0);
				terrain_noise_real_t d9 = field_4173_e[k1] / static_cast<terrain_noise_real_t>(512.0);
				terrain_noise_real_t d10 = (field_4175_c[k1] / static_cast<terrain_noise_real_t>(10.0) + static_cast<terrain_noise_real_t>(1.0)) / static_cast<terrain_noise_real_t>(2.0);
				if (d10 < static_cast<terrain_noise_real_t>(0.0))       d6 = d8;
				else if (d10 > static_cast<terrain_noise_real_t>(1.0))  d6 = d9;
				else                  d6 = d8 + (d9 - d8) * d10;
				d6 -= d7;
				if (l2 > i1 - 4)
				{
					terrain_noise_real_t d11 = (float)(l2 - (i1 - 4)) / 3.0f;
					d6 = d6 * (static_cast<terrain_noise_real_t>(1.0) - d11) + static_cast<terrain_noise_real_t>(-10.0) * d11;
				}
				if (static_cast<terrain_noise_real_t>(l2) < d4)
				{
					terrain_noise_real_t d12 = (d4 - static_cast<terrain_noise_real_t>(l2)) / static_cast<terrain_noise_real_t>(4.0);
					if (d12 < static_cast<terrain_noise_real_t>(0.0)) d12 = static_cast<terrain_noise_real_t>(0.0);
					if (d12 > static_cast<terrain_noise_real_t>(1.0)) d12 = static_cast<terrain_noise_real_t>(1.0);
					d6 = d6 * (static_cast<terrain_noise_real_t>(1.0) - d12) + static_cast<terrain_noise_real_t>(-10.0) * d12;
				}
				ad[k1] = static_cast<terrain_noise_real_t>(d6);
				k1++;
			}
		}
	}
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

	BlockSand::fallInstantly = false;
}

#if PLATFORM_DSI
bool ChunkProviderHell::populateStep(IChunkProvider *ichunkprovider, int_t i, int_t j)
{
	// Another chunk asked for while one is part-way: do it whole, keep ours.
	if (popTask.active && (popTask.x != i || popTask.z != j))
	{
		populate(ichunkprovider, i, j);
		return true;
	}
	if (!popTask.active)
	{
		popTask.active = true;
		popTask.x = i;
		popTask.z = j;
		popTask.stage = 0;
		popTask.index = 0;
		popTask.count = 0;
		popTask.rng = hellRNG;
	}
	// Same calls in the same order as populate(), on the RNG state it would
	// have had: generation steps in between overwrite hellRNG.
	hellRNG = popTask.rng;
	BlockSand::fallInstantly = true;
	const int_t k = JavaArithmetic::intMul(i, 16);
	const int_t l = JavaArithmetic::intMul(j, 16);
	bool done = false;
	switch (popTask.stage)
	{
	case 0:
		netherBridgeGenerator->generateStructuresInChunk(worldObj, hellRNG, i, j);
		popTask.stage = 1;
		break;
	case 1:
	{
		for (int_t i1 = 0; i1 < 8; i1++)
		{
			int_t k1 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(k, hellRNG.nextInt(16)), 8);
			int_t i3 = hellRNG.nextInt(120) + 4;
			int_t k4 = JavaArithmetic::intAdd(JavaArithmetic::intAdd(l, hellRNG.nextInt(16)), 8);
			WorldGenHellLava(Block::lavaMoving->blockID).generate(worldObj, hellRNG, k1, i3, k4);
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
	default:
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
		done = true;
		break;
	}
	BlockSand::fallInstantly = false;
	popTask.rng = hellRNG;
	if (done)
		popTask.active = false;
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
#if PLATFORM_FLOAT_TERRAIN_NOISE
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
	}

	case StageShape:
		shapeNoiseField(field_4163_o, 17, 5, 5);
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
		// generate(): a column with a cave system was 25-58 ms (log 086e9592),
		// most hold none.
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
			task.stage = StageFinish;
			task.cursor = 0;
		}
		break;

	case StageFinish:
		task.chunk = buildChunkFromBlocks(cx, cz, task.blocks);
		task.stage = StageDone;
		break;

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
