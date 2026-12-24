#include "ChunkProviderEnd.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "BiomeGenBase.h"
#include "Block.h"
#include "BlockSand.h"
#include "Chunk.h"
#include "MathHelper.h"
#include "World.h"
#include "WorldChunkManager.h"
#include "java/Arithmetic.h"
#include "java/Math.h"
#include "platform/PlatformCompat.h"
#include <cstdint>
#include <cstring>
#if PLATFORM_DSI
#include "dsi/world/DsiExactOps.h"
#endif

#if PLATFORM_DSI
namespace
{
// The first lattice layer whose density is below 0 whatever the noise. Each
// octave's value is within +-2 (two gradient components of at most 1 each,
// then convex fade weights), so a 16-octave field's sum is at most
// 2 * (2^16 - 1) / 512 < 256 density units, the island adds at most 80, and
// the top fade (1 - fade, -3000 * fade) takes the rest: layer 21 at most
// (256 - 8 + 80) * 57/64 - 328.125 = -36. A cell whose 8 corners are all at or
// below 0 is air (interpolateCell()), so the layers above that one shape
// nothing: their noise is not summed (endSkipLayers()), they are set to a
// value below 0 (dsiShapeLattice()). That layer itself is worked out as
// usual (the cell under it can be mixed).
int_t endFirstAirLayer()
{
	for (int_t y = 33 / 2 - 1; y < 33; ++y)
	{
		float fade = static_cast<float>(y - (33 / 2 - 2)) / 64.0f;
		if (fade < 0.0f) fade = 0.0f;
		if (fade > 1.0f) fade = 1.0f;
		const float worst = (256.0f + 1.0f - 8.0f + 80.0f) * (1.0f - fade) + -3000.0f * fade;
		if (worst < -1.0f)
			return y;
	}
	return 33;
}

// The layers whose noise is never read: 1 (its fade weighs the density 0)
// and those above endFirstAirLayer().
std::uint64_t endSkipLayers()
{
	static std::uint64_t skip = 0;
	if (skip == 0)
	{
		const int_t air = endFirstAirLayer();
		const std::uint64_t all = (static_cast<std::uint64_t>(1) << 33) - 1u;
		const std::uint64_t upToAir = air >= 33 ? all : (static_cast<std::uint64_t>(1) << (air + 1)) - 1u;
		skip = (static_cast<std::uint64_t>(1) << 1) | (all & ~upToAir);
	}
	return skip;
}
} // namespace
#endif

ChunkProviderEnd::ChunkProviderEnd(World *world, long_t seed) :
	endRNG(seed), noiseGen1(endRNG, 16), noiseGen2(endRNG, 16), noiseGen3(endRNG, 8),
	noiseGen4(endRNG, 10), noiseGen5(endRNG, 16), endWorld(world)
{
}

void ChunkProviderEnd::generateTerrain(int_t chunkX, int_t chunkZ, byte_t *blocks,
                                       const std::vector<BiomeGenBase *> &)
{
	const int_t horizontalCells = 2;
	const int_t horizontalPoints = horizontalCells + 1;
	const int_t verticalPoints = 33;
	densities = initializeNoiseField(densities, JavaArithmetic::intMul(chunkX, horizontalCells), 0,
	                                 JavaArithmetic::intMul(chunkZ, horizontalCells), horizontalPoints,
	                                 verticalPoints, horizontalPoints);
	for (int_t cellX = 0; cellX < horizontalCells; ++cellX)
		for (int_t cellZ = 0; cellZ < horizontalCells; ++cellZ)
			interpolateCell(blocks, cellX, cellZ, 0, 32);
}

// ARM on the DS too, where this file is Thumb (code size): the column loop
// holds more values than Thumb's eight registers. Not inlined: GCC inlines
// across instruction sets, in the caller's.
#if defined(DSI_NTR_BUILD) && defined(__arm__)
__attribute__((target("arm"), noinline))
#endif
void ChunkProviderEnd::interpolateCell(byte_t *blocks, int_t cellX, int_t cellZ, int_t cellYBegin, int_t cellYEnd)
{
#if PLATFORM_DSI
	// Integer form on the density lattice in 1/256 (dsiDensityQ, filled by
	// shapeDensities()). The steps divide by 4 (y), 8 (x) and 8 (z): with the
	// corners scaled by 256 every step is an exact integer. A cell whose eight
	// corners share a sign -- nearly all of the End -- is filled outright.
	if (dsiDensityQ.size() == 3u * 33u * 3u)
	{
		const std::int32_t *q = dsiDensityQ.data();
		const byte_t stone = static_cast<byte_t>(Block::whiteStone->blockID);
		const std::int32_t *c00 = q + ((cellX + 0) * 3 + cellZ + 0) * 33;
		const std::int32_t *c01 = q + ((cellX + 0) * 3 + cellZ + 1) * 33;
		const std::int32_t *c10 = q + ((cellX + 1) * 3 + cellZ + 0) * 33;
		const std::int32_t *c11 = q + ((cellX + 1) * 3 + cellZ + 1) * 33;
		for (int_t cellY = cellYBegin; cellY < cellYEnd; ++cellY)
		{
			const std::int32_t lo = std::min(std::min(std::min(c00[cellY], c01[cellY]), std::min(c10[cellY], c11[cellY])),
				std::min(std::min(c00[cellY + 1], c01[cellY + 1]), std::min(c10[cellY + 1], c11[cellY + 1])));
			const std::int32_t hi = std::max(std::max(std::max(c00[cellY], c01[cellY]), std::max(c10[cellY], c11[cellY])),
				std::max(std::max(c00[cellY + 1], c01[cellY + 1]), std::max(c10[cellY + 1], c11[cellY + 1])));
			if (lo > 0 || hi <= 0)
			{
				const byte_t fill = lo > 0 ? stone : static_cast<byte_t>(0);
				byte_t *const cell = blocks + ((cellX * 8) << 11 | (cellZ * 8) << 7 | cellY * 4);
				if ((reinterpret_cast<std::uintptr_t>(cell) & 3u) == 0u)
				{
					// A word a column of the cell (its 4 blocks start at a
					// multiple of 4): a memset() of 4 bytes went byte by
					// byte, ~160K instructions an End chunk.
					typedef std::uint32_t __attribute__((__may_alias__)) BlockWord;
					const std::uint32_t word = 0x01010101u * static_cast<std::uint8_t>(fill);
					for (int_t subX = 0; subX < 8; ++subX)
						for (int_t subZ = 0; subZ < 8; ++subZ)
							*reinterpret_cast<BlockWord *>(cell + (subX << 11 | subZ << 7)) = word;
				}
				else
				{
					for (int_t subX = 0; subX < 8; ++subX)
						for (int_t subZ = 0; subZ < 8; ++subZ)
							std::memset(cell + (subX << 11 | subZ << 7), fill, 4);
				}
				continue;
			}
			std::int32_t v00 = c00[cellY] * 256, v01 = c01[cellY] * 256, v10 = c10[cellY] * 256, v11 = c11[cellY] * 256;
			const std::int32_t s00 = (c00[cellY + 1] - c00[cellY]) * 64, s01 = (c01[cellY + 1] - c01[cellY]) * 64;
			const std::int32_t s10 = (c10[cellY + 1] - c10[cellY]) * 64, s11 = (c11[cellY + 1] - c11[cellY]) * 64;
			if ((reinterpret_cast<std::uintptr_t>(blocks) & 3u) == 0u)
			{
				// Column by column: up a column the value is at + subY * up, at
				// and up the same exact trilinear steps made on the corners and
				// on their per-layer slopes. Linear, so its sign changes at most
				// once: a column whose two ends agree is one fill, else the
				// change is found in two tests. A word store a column for the
				// four byte stores (and the four steps) of the loop below, same
				// blocks.
				typedef std::uint32_t __attribute__((__may_alias__)) BlockWord;
				static const std::uint32_t kLanes[16] = {
					0x00000000u, 0x000000ffu, 0x0000ff00u, 0x0000ffffu, 0x00ff0000u, 0x00ff00ffu, 0x00ffff00u, 0x00ffffffu,
					0xff000000u, 0xff0000ffu, 0xff00ff00u, 0xff00ffffu, 0xffff0000u, 0xffff00ffu, 0xffffff00u, 0xffffffffu};
				const std::uint32_t stoneWord = 0x01010101u * static_cast<std::uint8_t>(stone);
				std::int32_t atLeft = v00, atRight = v01, upLeft = s00, upRight = s01;
				const std::int32_t atLeftStep = (v10 - v00) >> 3, atRightStep = (v11 - v01) >> 3;
				const std::int32_t upLeftStep = (s10 - s00) >> 3, upRightStep = (s11 - s01) >> 3;
				for (int_t subX = 0; subX < 8; ++subX)
				{
					byte_t *dst = blocks + ((subX + cellX * 8) << 11 | (cellZ * 8) << 7 | (cellY * 4));
					std::int32_t at = atLeft, up = upLeft;
					const std::int32_t atStep = (atRight - atLeft) >> 3, upStep = (upRight - upLeft) >> 3;
					for (int_t subZ = 0; subZ < 8; ++subZ)
					{
						// Bit subY of `solid`: block subY of the column is stone.
						const bool bottom = at > 0;
						const std::int32_t up2 = up * 2;
						std::uint32_t solid;
						if (bottom == ((at + up2 + up) > 0))
							solid = bottom ? 15u : 0u;
						else
						{
							// The first layer whose side differs from the bottom's.
							const int_t change = ((at + up2) > 0) != bottom ? (((at + up) > 0) != bottom ? 1 : 2) : 3;
							const std::uint32_t below = (1u << change) - 1u;
							solid = bottom ? below : 15u ^ below;
						}
						*reinterpret_cast<BlockWord *>(dst) = kLanes[solid] & stoneWord;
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
			for (int_t subY = 0; subY < 4; ++subY)
			{
				std::int32_t a = v00, b = v01;
				const std::int32_t da = (v10 - v00) >> 3, db = (v11 - v01) >> 3;
				for (int_t subX = 0; subX < 8; ++subX)
				{
					byte_t *dst = blocks + ((subX + cellX * 8) << 11 | (cellZ * 8) << 7 | (cellY * 4 + subY));
					std::int32_t value = a;
					const std::int32_t dz = (b - a) >> 3;
					for (int_t subZ = 0; subZ < 8; ++subZ)
					{
						*dst = value > 0 ? stone : static_cast<byte_t>(0);
						dst += 128;
						value += dz;
					}
					a += da;
					b += db;
				}
				v00 += s00;
				v01 += s01;
				v10 += s10;
				v11 += s11;
			}
		}
		return;
	}
#endif
	const int_t horizontalPoints = 3;
	const int_t verticalPoints = 33;
	for (int_t cellY = cellYBegin; cellY < cellYEnd; ++cellY)
	{
		const terrain_noise_real_t yStep = static_cast<terrain_noise_real_t>(0.25);
		terrain_noise_real_t d00 = densities[((cellX + 0) * horizontalPoints + cellZ + 0) * verticalPoints + cellY];
		terrain_noise_real_t d01 = densities[((cellX + 0) * horizontalPoints + cellZ + 1) * verticalPoints + cellY];
		terrain_noise_real_t d10 = densities[((cellX + 1) * horizontalPoints + cellZ + 0) * verticalPoints + cellY];
		terrain_noise_real_t d11 = densities[((cellX + 1) * horizontalPoints + cellZ + 1) * verticalPoints + cellY];
		const terrain_noise_real_t dy00 = (densities[((cellX + 0) * horizontalPoints + cellZ + 0) * verticalPoints + cellY + 1] - d00) * yStep;
		const terrain_noise_real_t dy01 = (densities[((cellX + 0) * horizontalPoints + cellZ + 1) * verticalPoints + cellY + 1] - d01) * yStep;
		const terrain_noise_real_t dy10 = (densities[((cellX + 1) * horizontalPoints + cellZ + 0) * verticalPoints + cellY + 1] - d10) * yStep;
		const terrain_noise_real_t dy11 = (densities[((cellX + 1) * horizontalPoints + cellZ + 1) * verticalPoints + cellY + 1] - d11) * yStep;

		for (int_t subY = 0; subY < 4; ++subY)
		{
			const terrain_noise_real_t xStep = static_cast<terrain_noise_real_t>(0.125);
			terrain_noise_real_t x0 = d00;
			terrain_noise_real_t x1 = d01;
			const terrain_noise_real_t dx0 = (d10 - d00) * xStep;
			const terrain_noise_real_t dx1 = (d11 - d01) * xStep;

			for (int_t subX = 0; subX < 8; ++subX)
			{
				int_t index = (subX + cellX * 8) << 11 | (cellZ * 8) << 7 | cellY * 4 + subY;
				const int_t zStride = 128;
				const terrain_noise_real_t zStep = static_cast<terrain_noise_real_t>(0.125);
				terrain_noise_real_t density = x0;
				const terrain_noise_real_t dz = (x1 - x0) * zStep;

				for (int_t subZ = 0; subZ < 8; ++subZ)
				{
					blocks[index] = density > static_cast<terrain_noise_real_t>(0.0) ? (byte_t)Block::whiteStone->blockID : 0;
					index += zStride;
					density += dz;
				}
				x0 += dx0;
				x1 += dx1;
			}

			d00 += dy00;
			d01 += dy01;
			d10 += dy10;
			d11 += dy11;
		}
	}
}

void ChunkProviderEnd::replaceBlocksForBiome(int_t, int_t, byte_t *blocks,
                                             const std::vector<BiomeGenBase *> &)
{
	// The End terrain holds only end stone and air (interpolateCell), never
	// the plain stone this pass rewrites: a full 32K-block scan (~5 ms on
	// hardware) that changed nothing.
	return;
	for (int_t x = 0; x < 16; ++x)
	{
		for (int_t z = 0; z < 16; ++z)
		{
			const int_t depth = 1;
			int_t remaining = -1;
			byte_t top = (byte_t)Block::whiteStone->blockID;
			byte_t filler = (byte_t)Block::whiteStone->blockID;
			for (int_t y = 127; y >= 0; --y)
			{
				const int_t index = (z * 16 + x) * 128 + y;
				const int_t id = blocks[index] & 255;
				if (id == 0)
				{
					remaining = -1;
				}
				else if (id == Block::stone->blockID)
				{
					if (remaining == -1)
					{
						if (depth <= 0)
						{
							top = 0;
							filler = (byte_t)Block::whiteStone->blockID;
						}
						remaining = depth;
						blocks[index] = top;
					}
					else if (remaining > 0)
					{
						--remaining;
						blocks[index] = filler;
					}
				}
			}
		}
	}
}

Chunk *ChunkProviderEnd::prepareChunk(int_t x, int_t z)
{
	return provideChunk(x, z);
}

Chunk *ChunkProviderEnd::loadChunk(int_t x, int_t z)
{
	return provideChunk(x, z);
}

Chunk *ChunkProviderEnd::provideChunk(int_t x, int_t z)
{
	const long_t seedX = JavaArithmetic::longMul((long_t)x, 341873128712LL);
	const long_t seedZ = JavaArithmetic::longMul((long_t)z, 132897987541LL);
	endRNG.setSeed(JavaArithmetic::longAdd(seedX, seedZ));

#if PLATFORM_DSI && PLATFORM_INCREMENTAL_CHUNK_GENERATION
	// As ChunkProviderHell::provideChunk(): a stepped chunk part-way keeps its
	// own noise, density and biome buffers across this whole-chunk call.
	const bool dsiTaskMidWay = task.active && task.stage != StageDone;
	TerrainNoiseBuffer savedNoise[6];
	std::vector<std::int32_t> savedDensityQ;
	std::vector<BiomeGenBase *> savedBiomes;
	TerrainNoiseBuffer *const sharedNoise[6] = {&densities, &noiseData1, &noiseData2, &noiseData3, &noiseData4, &noiseData5};
	if (dsiTaskMidWay)
	{
		for (int n = 0; n < 6; ++n)
			savedNoise[n] = *sharedNoise[n];
		savedDensityQ = dsiDensityQ;
		savedBiomes = biomesForGeneration;
	}
#endif
	std::vector<byte_t> blocks(32768, 0);
	endWorld->getWorldChunkManager()->loadBlockGeneratorData(
		biomesForGeneration, JavaArithmetic::intMul(x, 16), JavaArithmetic::intMul(z, 16), 16, 16);
	generateTerrain(x, z, blocks.data(), biomesForGeneration);
	replaceBlocksForBiome(x, z, blocks.data(), biomesForGeneration);

	Chunk *whole = buildChunk(x, z, blocks);
#if PLATFORM_DSI && PLATFORM_INCREMENTAL_CHUNK_GENERATION
	if (dsiTaskMidWay)
	{
		for (int n = 0; n < 6; ++n)
			sharedNoise[n]->swap(savedNoise[n]);
		dsiDensityQ.swap(savedDensityQ);
		biomesForGeneration.swap(savedBiomes);
	}
#endif
	return whole;
}

Chunk *ChunkProviderEnd::buildChunk(int_t x, int_t z, std::vector<byte_t> &blocks)
{
	Chunk *chunk = new Chunk(endWorld, blocks, x, z);
	std::vector<byte_t> &biomeArray = chunk->getBiomeArray();
	for (std::size_t i = 0; i < biomeArray.size() && i < biomesForGeneration.size(); ++i)
		biomeArray[i] = biomesForGeneration[i] == nullptr ? 0 : (byte_t)biomesForGeneration[i]->biomeID;
	chunk->generateSkylightMap();
	return chunk;
}

TerrainNoiseBuffer &ChunkProviderEnd::initializeNoiseField(TerrainNoiseBuffer &values,
	int_t x, int_t y, int_t z, int_t sizeX, int_t sizeY, int_t sizeZ)
{
	const std::size_t requiredSize = checkedNoiseVolumeSize(sizeX, sizeY, sizeZ);
	if (values.size() != requiredSize)
		values.assign(requiredSize, 0.0);
	else
		std::fill(values.begin(), values.end(), 0.0);

#if PLATFORM_FLOAT_TERRAIN_NOISE
	terrain_noise_real_t scaleXZ = static_cast<terrain_noise_real_t>(684.412f);
	const terrain_noise_real_t scaleY = static_cast<terrain_noise_real_t>(684.412f);
#if PLATFORM_DSI
	// noiseData4 and noiseData5 (10 and 16 octaves over the columns) shape
	// nothing (see shapeDensities()): not generated.
#else
	noiseData4 = noiseGen4.getBiomeGenForCoordsFloat(noiseData4, x, z, sizeX, sizeZ, 1.121f, 1.121f, 0.5f);
	noiseData5 = noiseGen5.getBiomeGenForCoordsFloat(noiseData5, x, z, sizeX, sizeZ, 200.0f, 200.0f, 0.5f);
#endif
	scaleXZ *= static_cast<terrain_noise_real_t>(2.0f);
	const terrain_coord_real_t noiseX = static_cast<terrain_coord_real_t>(x);
	const terrain_coord_real_t noiseY = static_cast<terrain_coord_real_t>(y);
	const terrain_coord_real_t noiseZ = static_cast<terrain_coord_real_t>(z);
#if PLATFORM_DSI
	if (sizeX == 3 && sizeY == 33 && sizeZ == 3 && y == 0)
	{
		// The integer fields of the stepped generation (same chunk either
		// way), in an accumulator of their own.
		DsiDensityField whole;
		whole.begin(3, 33, 3, endSkipLayers());
		int_t densityCursor = 0;
		while (!dsiDensityStep(whole, x, z, densityCursor))
		{
		}
		// Shaped from the integer sums (dsiShapeLattice()): noiseData1-3
		// and the float lattice are not needed (interpolateCell() reads
		// dsiDensityQ).
		whole.finishCache();
		dsiShapeLattice(whole, x, z);
		(void)noiseX; (void)noiseY; (void)noiseZ;
		return values;
	}
	else
#endif
	{
	noiseData1 = noiseGen3.generateNoiseOctavesFloat(noiseData1, noiseX, noiseY, noiseZ, sizeX, sizeY, sizeZ,
	                                                 scaleXZ / 80.0f, scaleY / 160.0f, scaleXZ / 80.0f);
	noiseData2 = noiseGen1.generateNoiseOctavesFloat(noiseData2, noiseX, noiseY, noiseZ, sizeX, sizeY, sizeZ,
	                                                 scaleXZ, scaleY, scaleXZ);
	noiseData3 = noiseGen2.generateNoiseOctavesFloat(noiseData3, noiseX, noiseY, noiseZ, sizeX, sizeY, sizeZ,
	                                                 scaleXZ, scaleY, scaleXZ);
	}
#else
	terrain_noise_real_t scaleXZ = static_cast<terrain_noise_real_t>(684.412);
	const terrain_noise_real_t scaleY = static_cast<terrain_noise_real_t>(684.412);
	noiseData4 = noiseGen4.getBiomeGenForCoords(noiseData4, x, z, sizeX, sizeZ, 1.121, 1.121, 0.5);
	noiseData5 = noiseGen5.getBiomeGenForCoords(noiseData5, x, z, sizeX, sizeZ, 200.0, 200.0, 0.5);
	scaleXZ *= static_cast<terrain_noise_real_t>(2.0);
	noiseData1 = noiseGen3.generateNoiseOctaves(noiseData1, x, y, z, sizeX, sizeY, sizeZ,
	                                            scaleXZ / static_cast<terrain_noise_real_t>(80.0), scaleY / static_cast<terrain_noise_real_t>(160.0), scaleXZ / static_cast<terrain_noise_real_t>(80.0));
	noiseData2 = noiseGen1.generateNoiseOctaves(noiseData2, x, y, z, sizeX, sizeY, sizeZ,
	                                            scaleXZ, scaleY, scaleXZ);
	noiseData3 = noiseGen2.generateNoiseOctaves(noiseData3, x, y, z, sizeX, sizeY, sizeZ,
	                                            scaleXZ, scaleY, scaleXZ);
#endif

	shapeDensities(values, x, z, sizeX, sizeY, sizeZ);
	return values;
}

#if PLATFORM_DSI
// One step of the integer density noise at lattice origin (noiseX, noiseZ) =
// (chunkX * 2, chunkZ * 2). Scales: 1368.824 (x/z) and 684.412 (y) for the two
// fields, /80 and /160 of those for the selector, times 65536. Lattice layer 1
// is not sampled: shapeDensities() fades it to -30 with a weight of exactly 1.
bool ChunkProviderEnd::dsiDensityStep(DsiDensityField &field, int_t noiseX, int_t noiseZ, int_t &cursor)
{
	static const DsiDensityScales kScales = {
		static_cast<std::uint32_t>(1368.824 / 80.0 * 65536.0 + 0.5),
		static_cast<std::uint32_t>(684.412 / 160.0 * 65536.0 + 0.5),
		static_cast<std::uint32_t>(1368.824 * 65536.0 + 0.5),
		static_cast<std::uint32_t>(684.412 * 65536.0 + 0.5)};
	return field.step(noiseGen3, noiseGen1, noiseGen2, noiseX, noiseZ, kScales, cursor);
}
#endif

#if PLATFORM_DSI
namespace
{
using DsiExactOps::Value;

// One lattice point the float way: DsiDensityField::finish(), then
// shapeDensities() and its conversion to 1/256, operation for operation.
std::int32_t endShapeFloat(std::int32_t selSum, std::int32_t lowSum, std::int32_t highSum, float islandHeight, int_t y)
{
	const float c = static_cast<float>(selSum) * (1.0f / 256.0f);
	const float l = static_cast<float>(lowSum) * (1.0f / 256.0f);
	const float h = static_cast<float>(highSum) * (1.0f / 256.0f);
	const float low = l / 512.0f;
	const float high = h / 512.0f;
	const float blend = (c / 10.0f + 1.0f) / 2.0f;
	float density;
	if (blend < 0.0f)
		density = low;
	else if (blend > 1.0f)
		density = high;
	else
		density = low + (high - low) * blend;
	density -= 8.0f;
	density += islandHeight;
	if (y > 33 / 2 - 2)
	{
		float fade = static_cast<float>(y - (33 / 2 - 2)) / 64.0f;
		if (fade < 0.0f) fade = 0.0f;
		if (fade > 1.0f) fade = 1.0f;
		density = density * (1.0f - fade) + -3000.0f * fade;
	}
	if (y < 8)
	{
		const float fade = static_cast<float>(8 - y) / 7.0f;
		density = density * (1.0f - fade) + -30.0f * fade;
	}
	float v = density * 256.0f;
	if (v > 8000000.0f) v = 8000000.0f;
	if (v < -8000000.0f) v = -8000000.0f;
	return static_cast<std::int32_t>(v);
}

// The same point in exact integers (dsi/world/DsiExactOps.h): every float
// operation above worked out exactly and rounded as single precision rounds
// it; false where a value leaves the checked ranges (the float path then).
// A field's sum is read only where the float result depends on it (the
// field the selector does not read may be incomplete). 82M host cases
// against IEEE single, no difference.
__attribute__((always_inline, flatten)) inline bool endShapeExact(std::int32_t s, std::int32_t lowSum, std::int32_t highSum,
	const Value &island, bool faded, const Value &keep, const Value &fadeAdd, std::int32_t &q)
{
	Value d;
	if (s < -2688)
		d = DsiExactOps::round24(Value{lowSum, -17}); // blend < 0 (below -0.025)
	else if (s > 2688)
		d = DsiExactOps::round24(Value{highSum, -17}); // blend > 1 (above 1.025)
	else
	{
		Value blend;
		if (!DsiExactOps::add(DsiExactOps::tenthOfQ8(s), Value{1, 0}, blend))
			return false;
		blend.e -= 1;
		const Value low = DsiExactOps::round24(Value{lowSum, -17});
		if (blend.m < 0)
			d = low;
		else
		{
			const Value high = DsiExactOps::round24(Value{highSum, -17});
			if (DsiExactOps::aboveOne(blend))
				d = high;
			else
			{
				Value diff;
				if (!DsiExactOps::sub(high, low, diff) || !DsiExactOps::add(low, DsiExactOps::mul(diff, blend), d))
					return false;
			}
		}
	}
	if (!DsiExactOps::sub(d, Value{8, 0}, d) || !DsiExactOps::add(d, island, d))
		return false;
	if (faded && !DsiExactOps::add(DsiExactOps::mul(d, keep), fadeAdd, d))
		return false;
	return DsiExactOps::times256(d, q);
}
} // namespace

// The lattice's ~20 soft-float operations a point (~800 instructions) were a
// quarter of an End chunk's generation. In integers now, in ARM state on both
// builds (64-bit work is a helper call per operation in Thumb), the same
// values:
// - Fast path (most points: the selector past its blend zone, |field sum|
//   under 2^24): the exact real value R = (L * 2^-17 - 8 + island) * keep
//   + add in 64-bit fixed point (2^-24). The float pipeline rounds each step
//   to 24 bits, |error| <= 2^-24 * (|R1| + 2|R2| + |R3|) (R1 = L * 2^-17 - 8
//   < 136, R2 = R1 + island < 236, R3 = R in magnitude); where 256 * R is
//   more than twice that (plus the fixed point's own 2 units) from every
//   integer, trunc(256 * float result) = trunc(256 * R). Host-tested over
//   47M cases aimed at the integers: no difference (none with the bound
//   itself as margin either; a quarter of it does give differences).
// - Otherwise each float operation exactly (endShapeExact()), and past its
//   ranges the float path itself.
// - The layers above endFirstAirLayer(): below 0 whatever the noise, which
//   is not summed there.
PLATFORM_DSI_ARM_CODE void ChunkProviderEnd::dsiShapeLattice(const DsiDensityField &field, int_t x, int_t z)
{
	if (!dsiLayersReady)
	{
		dsiFirstAir = endFirstAirLayer();
		for (int_t y = 0; y < 33; ++y)
		{
			DsiEndLayer &layer = dsiLayers[y];
			float keep = 1.0f, add = 0.0f;
			layer.faded = y > 33 / 2 - 2 || y < 8;
			if (y > 33 / 2 - 2)
			{
				float fade = static_cast<float>(y - (33 / 2 - 2)) / 64.0f;
				if (fade < 0.0f) fade = 0.0f;
				if (fade > 1.0f) fade = 1.0f;
				keep = 1.0f - fade;
				add = -3000.0f * fade;
			}
			else if (y < 8)
			{
				const float fade = static_cast<float>(8 - y) / 7.0f;
				keep = 1.0f - fade;
				add = -30.0f * fade;
			}
			layer.keep = keep;
			layer.add = add;
			Value keepX, addX;
			dsiExactOk = dsiExactOk && DsiExactOps::fromFloat(keep, keepX) && DsiExactOps::fromFloat(add, addX);
			// The fixed-point forms, where exact (a zero factor: any exponent).
			layer.fastOk = dsiExactOk && (keepX.m == 0 || (keepX.e + 26 >= 0 && keepX.e + 26 <= 3)) &&
				(addX.m == 0 || (addX.e + 24 >= 0 && addX.e + 24 <= 24));
			layer.keepQ26 = 0;
			layer.addQ24 = 0;
			if (layer.fastOk)
			{
				if (keepX.m != 0)
					layer.keepQ26 = static_cast<std::int32_t>(keepX.m * (static_cast<std::int64_t>(1) << (keepX.e + 26)));
				if (addX.m != 0)
					layer.addQ24 = addX.m * (static_cast<std::int64_t>(1) << (addX.e + 24));
			}
			// The bound above in 2^-24 of a density, doubled, plus slack:
			// the result's 2^-16 are those same units (256 * 2^-24).
			const std::int32_t r3 = layer.faded
				? static_cast<std::int32_t>(236.0f * (keep < 0.0f ? -keep : keep) + (add < 0.0f ? -add : add)) + 1
				: 236;
			const std::int32_t bound = layer.faded ? 136 + 2 * 236 + r3 : 136 + 236;
			layer.margin = 2 * bound + 16;
		}
		// Layer 1 fades with a weight of exactly 1 (7.0f / 7.0f): -30 whatever
		// the (finite) density -- and the field does not sample it.
		dsiLayerOneQ = endShapeFloat(0, 0, 0, 0.0f, 1);
		dsiLayersReady = true;
	}
	const bool exactOk = dsiExactOk;
	const int_t firstAir = dsiFirstAir;
	const std::int32_t layerOneQ = dsiLayerOneQ;
	const int_t points = field.pointCount();
	const std::int32_t *const sel = field.rawSums();
	const std::int32_t *const low = sel + points;
	const std::int32_t *const high = low + points;
	dsiDensityQ.resize(3u * 33u * 3u);
	std::int32_t *const out = dsiDensityQ.data();
	for (int_t localX = 0; localX < 3; ++localX)
	{
		for (int_t localZ = 0; localZ < 3; ++localZ)
		{
			const float worldX = static_cast<float>(JavaArithmetic::intAdd(localX, x));
			const float worldZ = static_cast<float>(JavaArithmetic::intAdd(localZ, z));
			float islandHeight = 100.0f - MathHelper::sqrt_float(worldX * worldX + worldZ * worldZ) * 8.0f;
			if (islandHeight > 80.0f)
				islandHeight = 80.0f;
			if (islandHeight < -100.0f)
				islandHeight = -100.0f;
			Value island;
			const bool islandOk = exactOk && DsiExactOps::fromFloat(islandHeight, island);
			// island - 8 in 2^-24 (|island| <= 100: an integer there unless
			// under 1/2, then floored, within the slack).
			std::int64_t islandMinus8Q24 = -(static_cast<std::int64_t>(8) << 24);
			if (islandOk && island.m != 0)
				islandMinus8Q24 += island.e + 24 >= 0 ? island.m * (static_cast<std::int64_t>(1) << (island.e + 24))
					: island.e + 24 > -40 ? island.m >> -(island.e + 24) : (island.m < 0 ? -1 : 0);
			const int_t base = (localX * 3 + localZ) * 33;
			for (int_t y = 0; y < 33; ++y)
			{
				const int_t n = base + y;
				if (y == 1)
				{
					out[n] = layerOneQ;
					continue;
				}
				if (y > firstAir)
				{
					out[n] = -256; // below 0 whatever the noise (not summed)
					continue;
				}
				const std::int32_t s = sel[n];
				const DsiEndLayer &layer = dsiLayers[y];
				if (islandOk && layer.fastOk && static_cast<std::uint32_t>(s + 2688) > 5376u)
				{
					const std::int32_t sum = s < 0 ? low[n] : high[n];
					if (static_cast<std::uint32_t>(sum + 0xFFFFFF) < 0x1FFFFFFu) // |sum| < 2^24
					{
						std::int64_t v = (static_cast<std::int64_t>(sum) << 7) + islandMinus8Q24;
						if (layer.faded)
							v = ((v * layer.keepQ26) >> 26) + layer.addQ24;
						const std::uint64_t mag = static_cast<std::uint64_t>(v < 0 ? -v : v);
						const std::uint32_t frac = static_cast<std::uint32_t>(mag) & 0xFFFFu;
						if (frac > static_cast<std::uint32_t>(layer.margin) && frac < 0x10000u - static_cast<std::uint32_t>(layer.margin))
						{
							const std::int32_t whole = static_cast<std::int32_t>(mag >> 16);
							out[n] = v < 0 ? -whole : whole;
							continue;
						}
					}
				}
				if (islandOk)
				{
					Value keep, add;
					DsiExactOps::fromFloat(layer.keep, keep);
					DsiExactOps::fromFloat(layer.add, add);
					if (endShapeExact(s, low[n], high[n], island, layer.faded, keep, add, out[n]))
						continue;
				}
				out[n] = endShapeFloat(s, low[n], high[n], islandHeight, y);
			}
		}
	}
}
#endif

void ChunkProviderEnd::shapeDensities(TerrainNoiseBuffer &values, int_t x, int_t z, int_t sizeX, int_t sizeY, int_t sizeZ)
{
	int_t noiseIndex = 0;
#if !PLATFORM_DSI
	int_t columnIndex = 0;
#endif
	for (int_t localX = 0; localX < sizeX; ++localX)
	{
		for (int_t localZ = 0; localZ < sizeZ; ++localZ)
		{
#if PLATFORM_DSI
			// The stock code also works out var16 and var18 here from
			// noiseData4 and noiseData5, but var18 ends up 0 and var16 only
			// feeds verticalDistance, which shapes nothing: left out, and the
			// two fields are not generated.
			const float worldX = static_cast<float>(JavaArithmetic::intAdd(localX, x));
			const float worldZ = static_cast<float>(JavaArithmetic::intAdd(localZ, z));
			float islandHeight = 100.0f - MathHelper::sqrt_float(worldX * worldX + worldZ * worldZ) * 8.0f;
			if (islandHeight > 80.0f)
				islandHeight = 80.0f;
			if (islandHeight < -100.0f)
				islandHeight = -100.0f;
#else
			terrain_noise_real_t var16 = (noiseData4[columnIndex] + static_cast<terrain_noise_real_t>(256.0)) / static_cast<terrain_noise_real_t>(512.0);
			if (var16 > static_cast<terrain_noise_real_t>(1.0))
				var16 = static_cast<terrain_noise_real_t>(1.0);
			terrain_noise_real_t var18 = noiseData5[columnIndex] / static_cast<terrain_noise_real_t>(8000.0);
			if (var18 < static_cast<terrain_noise_real_t>(0.0))
				var18 = -var18 * static_cast<terrain_noise_real_t>(0.3);
			var18 = var18 * static_cast<terrain_noise_real_t>(3.0) - static_cast<terrain_noise_real_t>(2.0);

			const float worldX = static_cast<float>(JavaArithmetic::intAdd(localX, x));
			const float worldZ = static_cast<float>(JavaArithmetic::intAdd(localZ, z));
			float islandHeight = 100.0f - MathHelper::sqrt_float(worldX * worldX + worldZ * worldZ) * 8.0f;
			if (islandHeight > 80.0f)
				islandHeight = 80.0f;
			if (islandHeight < -100.0f)
				islandHeight = -100.0f;

			if (var18 > static_cast<terrain_noise_real_t>(1.0))
				var18 = static_cast<terrain_noise_real_t>(1.0);
			var18 /= static_cast<terrain_noise_real_t>(8.0);
			var18 = static_cast<terrain_noise_real_t>(0.0);
			if (var16 < static_cast<terrain_noise_real_t>(0.0))
				var16 = static_cast<terrain_noise_real_t>(0.0);
			var16 += static_cast<terrain_noise_real_t>(0.5);
			var18 = var18 * static_cast<terrain_noise_real_t>(sizeY) / static_cast<terrain_noise_real_t>(16.0);
			++columnIndex;
			const terrain_noise_real_t centerY = static_cast<terrain_noise_real_t>(sizeY) / static_cast<terrain_noise_real_t>(2.0);
#endif

			for (int_t localY = 0; localY < sizeY; ++localY)
			{
				terrain_noise_real_t density;
#if !PLATFORM_DSI
				const terrain_noise_real_t verticalDistance = std::abs((static_cast<terrain_noise_real_t>(localY) - centerY) * static_cast<terrain_noise_real_t>(8.0) / var16);
#endif
				const terrain_noise_real_t low = noiseData2[noiseIndex] / static_cast<terrain_noise_real_t>(512.0);
				const terrain_noise_real_t high = noiseData3[noiseIndex] / static_cast<terrain_noise_real_t>(512.0);
				const terrain_noise_real_t blend = (noiseData1[noiseIndex] / static_cast<terrain_noise_real_t>(10.0) + static_cast<terrain_noise_real_t>(1.0)) / static_cast<terrain_noise_real_t>(2.0);
				if (blend < static_cast<terrain_noise_real_t>(0.0))
					density = low;
				else if (blend > static_cast<terrain_noise_real_t>(1.0))
					density = high;
				else
					density = low + (high - low) * blend;
				density -= static_cast<terrain_noise_real_t>(8.0);
				density += islandHeight;

				const int_t topFade = 2;
				if (localY > sizeY / 2 - topFade)
				{
					terrain_noise_real_t fade = static_cast<terrain_noise_real_t>(static_cast<float>(localY - (sizeY / 2 - topFade)) / 64.0f);
					if (fade < static_cast<terrain_noise_real_t>(0.0)) fade = static_cast<terrain_noise_real_t>(0.0);
					if (fade > static_cast<terrain_noise_real_t>(1.0)) fade = static_cast<terrain_noise_real_t>(1.0);
					density = density * (static_cast<terrain_noise_real_t>(1.0) - fade) + static_cast<terrain_noise_real_t>(-3000.0) * fade;
				}

				if (localY < 8)
				{
					const terrain_noise_real_t fade = static_cast<terrain_noise_real_t>(static_cast<float>(8 - localY) / 7.0f);
					density = density * (static_cast<terrain_noise_real_t>(1.0) - fade) + static_cast<terrain_noise_real_t>(-30.0) * fade;
				}

#if !PLATFORM_DSI
				(void)verticalDistance;
#endif
				values[noiseIndex++] = density;
			}
		}
	}
#if PLATFORM_DSI
	// The lattice in 1/256 for interpolateCell()'s integer loop.
	if (sizeX == 3 && sizeY == 33 && sizeZ == 3)
	{
		dsiDensityQ.resize(3u * 33u * 3u);
		for (std::size_t n = 0; n < dsiDensityQ.size(); ++n)
		{
			float v = static_cast<float>(values[n]) * 256.0f;
			if (v > 8000000.0f) v = 8000000.0f;
			if (v < -8000000.0f) v = -8000000.0f;
			dsiDensityQ[n] = static_cast<std::int32_t>(v);
		}
	}
	else
		dsiDensityQ.clear();
#endif
}

bool ChunkProviderEnd::chunkExists(int_t, int_t)
{
	return true;
}

void ChunkProviderEnd::populate(IChunkProvider *, int_t x, int_t z)
{
	BlockSand::fallInstantly = true;
	const int_t blockX = JavaArithmetic::intMul(x, 16);
	const int_t blockZ = JavaArithmetic::intMul(z, 16);
	BiomeGenBase *biome = endWorld->getBiomeGenForCoords(JavaArithmetic::intAdd(blockX, 16), JavaArithmetic::intAdd(blockZ, 16));
	if (biome != nullptr)
		biome->decorate(endWorld, endWorld->rand, blockX, blockZ);
	BlockSand::fallInstantly = false;
}

bool ChunkProviderEnd::saveChunks(bool, IProgressUpdate *) { return true; }
bool ChunkProviderEnd::unload100OldestChunks() { return false; }
bool ChunkProviderEnd::canSave() { return true; }
jstring ChunkProviderEnd::makeString() { return "RandomLevelSource"; }

std::vector<SpawnListEntry> *ChunkProviderEnd::getPossibleCreatures(const EnumCreatureType &type, int_t x, int_t, int_t z)
{
	BiomeGenBase *biome = endWorld->getBiomeGenForCoords(x, z);
	return biome == nullptr ? nullptr : biome->getSpawnableList(type);
}

ChunkPosition *ChunkProviderEnd::findClosestStructure(World *, const jstring &, int_t, int_t, int_t)
{
	return nullptr;
}

#if PLATFORM_INCREMENTAL_CHUNK_GENERATION
bool ChunkProviderEnd::beginGenerationTask(int_t chunkX, int_t chunkZ)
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

const char *ChunkProviderEnd::generationTaskStageName() const
{
	switch (task.stage)
	{
	case StageSeed: return "EndSeed";
	case StageNoise2D: return "EndNoise2D";
	case StageNoise3D: return "EndNoise3D";
	case StageShape: return "EndShape";
	case StageInterp: return "EndInterp";
	case StageReplace: return "EndReplace";
	case StageFinish: return "EndFinish";
	default: return "EndDone";
	}
}

bool ChunkProviderEnd::advanceGenerationTask()
{
	if (!task.active || task.stage == StageDone)
		return false;
	const int_t cx = task.x, cz = task.z;
	const int_t nx0 = JavaArithmetic::intMul(cx, 2), nz0 = JavaArithmetic::intMul(cz, 2);
	switch (task.stage)
	{
	case StageSeed:
	{
		const long_t seedX = JavaArithmetic::longMul((long_t)cx, 341873128712LL);
		const long_t seedZ = JavaArithmetic::longMul((long_t)cz, 132897987541LL);
		endRNG.setSeed(JavaArithmetic::longAdd(seedX, seedZ));
		endWorld->getWorldChunkManager()->loadBlockGeneratorData(
			biomesForGeneration, JavaArithmetic::intMul(cx, 16), JavaArithmetic::intMul(cz, 16), 16, 16);
		task.stage = StageNoise2D;
		break;
	}
	case StageNoise2D:
#if PLATFORM_DSI
		// noiseData4 and noiseData5: not generated (see shapeDensities()).
#elif PLATFORM_FLOAT_TERRAIN_NOISE
		noiseData4 = noiseGen4.getBiomeGenForCoordsFloat(noiseData4, nx0, nz0, 3, 3, 1.121f, 1.121f, 0.5f);
		noiseData5 = noiseGen5.getBiomeGenForCoordsFloat(noiseData5, nx0, nz0, 3, 3, 200.0f, 200.0f, 0.5f);
#else
		noiseData4 = noiseGen4.getBiomeGenForCoords(noiseData4, nx0, nz0, 3, 3, 1.121, 1.121, 0.5);
		noiseData5 = noiseGen5.getBiomeGenForCoords(noiseData5, nx0, nz0, 3, 3, 200.0, 200.0, 0.5);
#endif
#if !PLATFORM_DSI
		for (TerrainNoiseBuffer *buffer : {&noiseData1, &noiseData2, &noiseData3})
			if (buffer->size() != 3u * 33u * 3u)
				buffer->assign(3u * 33u * 3u, 0);
#endif
		task.stage = StageNoise3D;
		task.cursor = 0;
		break;
	case StageNoise3D:
	{
#if PLATFORM_DSI
		// The selector, then the two fields where it reads them, two octaves
		// over the whole 3x33x3 lattice a step (dsi/world/DsiDensityField.h).
		if (task.cursor == 0)
			dsiDensity.begin(3, 33, 3, endSkipLayers());
		if (dsiDensityStep(dsiDensity, nx0, nz0, task.cursor))
		{
			dsiDensity.finishCache(); // shaped from its sums (StageShape)
			task.stage = StageShape;
		}
		break;
#else
		// 9 (x,z) columns x 3 generators, each 1x33x1 of the 3x33x3 grid
		// (layout (x*3 + z)*33 + y, as the one-shot field writes it).
		const int_t cell = task.cursor / 3;
		const int_t which = task.cursor % 3;
		const int_t ix = cell / 3, iz = cell % 3;
		TerrainNoiseBuffer &dst = which == 0 ? noiseData1 : (which == 1 ? noiseData2 : noiseData3);
#if PLATFORM_FLOAT_TERRAIN_NOISE
		const float scaleXZ = 684.412f * 2.0f;
		const float scaleY = 684.412f;
		const terrain_coord_real_t nx = static_cast<terrain_coord_real_t>(nx0 + ix);
		const terrain_coord_real_t nz = static_cast<terrain_coord_real_t>(nz0 + iz);
		if (which == 0)
			noiseSlice = noiseGen3.generateNoiseOctavesFloat(noiseSlice, nx, 0.0f, nz, 1, 33, 1, scaleXZ / 80.0f, scaleY / 160.0f, scaleXZ / 80.0f);
		else if (which == 1)
			noiseSlice = noiseGen1.generateNoiseOctavesFloat(noiseSlice, nx, 0.0f, nz, 1, 33, 1, scaleXZ, scaleY, scaleXZ);
		else
			noiseSlice = noiseGen2.generateNoiseOctavesFloat(noiseSlice, nx, 0.0f, nz, 1, 33, 1, scaleXZ, scaleY, scaleXZ);
#else
		const double scaleXZ = 684.412 * 2.0;
		const double scaleY = 684.412;
		if (which == 0)
			noiseSlice = noiseGen3.generateNoiseOctaves(noiseSlice, nx0 + ix, 0, nz0 + iz, 1, 33, 1, scaleXZ / 80.0, scaleY / 160.0, scaleXZ / 80.0);
		else if (which == 1)
			noiseSlice = noiseGen1.generateNoiseOctaves(noiseSlice, nx0 + ix, 0, nz0 + iz, 1, 33, 1, scaleXZ, scaleY, scaleXZ);
		else
			noiseSlice = noiseGen2.generateNoiseOctaves(noiseSlice, nx0 + ix, 0, nz0 + iz, 1, 33, 1, scaleXZ, scaleY, scaleXZ);
#endif
		const std::size_t base = static_cast<std::size_t>(ix * 3 + iz) * 33u;
		for (std::size_t y = 0; y < 33; ++y)
			dst[base + y] = noiseSlice[y];
		if (++task.cursor >= 9 * 3)
			task.stage = StageShape;
		break;
#endif
	}
	case StageShape:
	{
#if PLATFORM_DSI
		dsiShapeLattice(dsiDensity, nx0, nz0);
#else
		const std::size_t required = checkedNoiseVolumeSize(3, 33, 3);
		if (densities.size() != required)
			densities.assign(required, 0);
		shapeDensities(densities, nx0, nz0, 3, 33, 3);
#endif
		task.stage = StageInterp;
		task.cursor = 0;
		break;
	}
	case StageInterp:
		// 4 cells x 4 slices of 8 layers: ~2.7 ms a step (a whole cell
		// column was 10.8 ms, too long for the slack scheduler to start).
		interpolateCell(task.blocks.data(), (task.cursor >> 2) / 2, (task.cursor >> 2) % 2,
		                (task.cursor & 3) * 8, (task.cursor & 3) * 8 + 8);
		if (++task.cursor >= 16)
			task.stage = StageReplace;
		break;
	case StageReplace:
		replaceBlocksForBiome(cx, cz, task.blocks.data(), biomesForGeneration);
		task.stage = StageFinish;
		break;
	case StageFinish:
		task.chunk = buildChunk(cx, cz, task.blocks);
		task.stage = StageDone;
		break;
	default:
		return false;
	}
	return true;
}

void ChunkProviderEnd::cancelGenerationTask()
{
	delete task.chunk;
	task.chunk = nullptr;
	task.active = false;
	task.stage = StageSeed;
	task.cursor = 0;
}

Chunk *ChunkProviderEnd::takeGeneratedChunk()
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
