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
#include <cstring>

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

#if PLATFORM_DSI
// 1 / -1 when the eight corner densities all lie above / below zero by more
// than 1/4096 of the largest one (far beyond the float steps' rounding), else 0.
static int dsiEndCornerSign(const terrain_noise_real_t *c)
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
#endif

void ChunkProviderEnd::interpolateCell(byte_t *blocks, int_t cellX, int_t cellZ, int_t cellYBegin, int_t cellYEnd)
{
	const int_t horizontalPoints = 3;
	const int_t verticalPoints = 33;
	for (int_t cellY = cellYBegin; cellY < cellYEnd; ++cellY)
	{
		const terrain_noise_real_t yStep = static_cast<terrain_noise_real_t>(0.25);
		terrain_noise_real_t d00 = densities[((cellX + 0) * horizontalPoints + cellZ + 0) * verticalPoints + cellY];
		terrain_noise_real_t d01 = densities[((cellX + 0) * horizontalPoints + cellZ + 1) * verticalPoints + cellY];
		terrain_noise_real_t d10 = densities[((cellX + 1) * horizontalPoints + cellZ + 0) * verticalPoints + cellY];
		terrain_noise_real_t d11 = densities[((cellX + 1) * horizontalPoints + cellZ + 1) * verticalPoints + cellY];
#if PLATFORM_DSI
		// Same blocks without the per-block soft-float when all eight corners
		// are clearly on one side of zero (most of the End is void): see
		// dsiCornerSign() -- trilinear values stay within the corners' range.
		{
			const terrain_noise_real_t c[8] = {d00, d01, d10, d11,
				densities[((cellX + 0) * horizontalPoints + cellZ + 0) * verticalPoints + cellY + 1],
				densities[((cellX + 0) * horizontalPoints + cellZ + 1) * verticalPoints + cellY + 1],
				densities[((cellX + 1) * horizontalPoints + cellZ + 0) * verticalPoints + cellY + 1],
				densities[((cellX + 1) * horizontalPoints + cellZ + 1) * verticalPoints + cellY + 1]};
			const int sign = dsiEndCornerSign(c);
			if (sign != 0)
			{
				const byte_t fill = sign > 0 ? (byte_t)Block::whiteStone->blockID : (byte_t)0;
				for (int_t subX = 0; subX < 8; ++subX)
					for (int_t subZ = 0; subZ < 8; ++subZ)
						std::memset(blocks + ((subX + cellX * 8) << 11 | (subZ + cellZ * 8) << 7 | cellY * 4), fill, 4);
				continue;
			}
		}
#endif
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

	std::vector<byte_t> blocks(32768, 0);
	endWorld->getWorldChunkManager()->loadBlockGeneratorData(
		biomesForGeneration, JavaArithmetic::intMul(x, 16), JavaArithmetic::intMul(z, 16), 16, 16);
	generateTerrain(x, z, blocks.data(), biomesForGeneration);
	replaceBlocksForBiome(x, z, blocks.data(), biomesForGeneration);

	return buildChunk(x, z, blocks);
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
	noiseData4 = noiseGen4.getBiomeGenForCoordsFloat(noiseData4, x, z, sizeX, sizeZ, 1.121f, 1.121f, 0.5f);
	noiseData5 = noiseGen5.getBiomeGenForCoordsFloat(noiseData5, x, z, sizeX, sizeZ, 200.0f, 200.0f, 0.5f);
	scaleXZ *= static_cast<terrain_noise_real_t>(2.0f);
	const terrain_coord_real_t noiseX = static_cast<terrain_coord_real_t>(x);
	const terrain_coord_real_t noiseY = static_cast<terrain_coord_real_t>(y);
	const terrain_coord_real_t noiseZ = static_cast<terrain_coord_real_t>(z);
	noiseData1 = noiseGen3.generateNoiseOctavesFloat(noiseData1, noiseX, noiseY, noiseZ, sizeX, sizeY, sizeZ,
	                                                 scaleXZ / 80.0f, scaleY / 160.0f, scaleXZ / 80.0f);
	noiseData2 = noiseGen1.generateNoiseOctavesFloat(noiseData2, noiseX, noiseY, noiseZ, sizeX, sizeY, sizeZ,
	                                                 scaleXZ, scaleY, scaleXZ);
	noiseData3 = noiseGen2.generateNoiseOctavesFloat(noiseData3, noiseX, noiseY, noiseZ, sizeX, sizeY, sizeZ,
	                                                 scaleXZ, scaleY, scaleXZ);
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

void ChunkProviderEnd::shapeDensities(TerrainNoiseBuffer &values, int_t x, int_t z, int_t sizeX, int_t sizeY, int_t sizeZ)
{
	int_t noiseIndex = 0;
	int_t columnIndex = 0;
	for (int_t localX = 0; localX < sizeX; ++localX)
	{
		for (int_t localZ = 0; localZ < sizeZ; ++localZ)
		{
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

			for (int_t localY = 0; localY < sizeY; ++localY)
			{
				terrain_noise_real_t density;
				const terrain_noise_real_t verticalDistance = std::abs((static_cast<terrain_noise_real_t>(localY) - centerY) * static_cast<terrain_noise_real_t>(8.0) / var16);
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

				(void)verticalDistance;
				values[noiseIndex++] = density;
			}
		}
	}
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
#if PLATFORM_FLOAT_TERRAIN_NOISE
		noiseData4 = noiseGen4.getBiomeGenForCoordsFloat(noiseData4, nx0, nz0, 3, 3, 1.121f, 1.121f, 0.5f);
		noiseData5 = noiseGen5.getBiomeGenForCoordsFloat(noiseData5, nx0, nz0, 3, 3, 200.0f, 200.0f, 0.5f);
#else
		noiseData4 = noiseGen4.getBiomeGenForCoords(noiseData4, nx0, nz0, 3, 3, 1.121, 1.121, 0.5);
		noiseData5 = noiseGen5.getBiomeGenForCoords(noiseData5, nx0, nz0, 3, 3, 200.0, 200.0, 0.5);
#endif
		for (TerrainNoiseBuffer *buffer : {&noiseData1, &noiseData2, &noiseData3})
			if (buffer->size() != 3u * 33u * 3u)
				buffer->assign(3u * 33u * 3u, 0);
		task.stage = StageNoise3D;
		task.cursor = 0;
		break;
	case StageNoise3D:
	{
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
	}
	case StageShape:
	{
		const std::size_t required = checkedNoiseVolumeSize(3, 33, 3);
		if (densities.size() != required)
			densities.assign(required, 0);
		shapeDensities(densities, nx0, nz0, 3, 33, 3);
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
