#include "dsi/world/DsiRavines.h"

#include <cmath>
#include <cstring>

#include "java/Arithmetic.h"
#include "java/Random.h"
#include "net/minecraft/src/BiomeGenBase.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/BlockGrass.h"
#include "net/minecraft/src/World.h"
#include "net/minecraft/src/WorldChunkManager.h"
#include "platform/PlatformCompat.h"

namespace
{
// sin(index * 2pi / 65536) in Q16 from a quarter-wave table, interpolated
// every 64 indices (as the integer caves: MapGenCaves.cpp). Built once from
// the same double sine on every console: the same table, the same ravines.
std::int32_t g_ravineSine[258];
bool g_ravineSineReady = false;

void prepareRavineSine()
{
	for (int i = 0; i < 258; ++i)
		g_ravineSine[i] = static_cast<std::int32_t>(std::sin(i * (3.14159265358979323846 / 512.0)) * 65536.0 + 0.5);
	g_ravineSineReady = true;
}

inline std::int32_t sinQ16(int_t index)
{
	index &= 0xffff;
	const int_t quadrant = index >> 14;
	int_t j = index & 0x3fff;
	if (quadrant & 1)
		j = 0x4000 - j;
	const int_t i = j >> 6;
	const std::int32_t a = g_ravineSine[i];
	const std::int32_t v = a + (((g_ravineSine[i + 1] - a) * (j & 63)) >> 6);
	return quadrant >= 2 ? -v : v;
}

// The sine table index of an angle in Q16 radians (65536 / 2pi per radian).
inline int_t sineIndexOfQ16(std::int32_t angle)
{
	return static_cast<int_t>((static_cast<std::int64_t>(angle) * 683565253LL) >> 32);
}

// nextInt(3) == 0 and nextInt(50) == 0 without the division: the same draws
// (Java's rejection of the last partial range included), the same answers.
// u % 3 == 0 <=> u * inverse(3) <= (2^32 - 1) / 3 for any 32-bit u; u % 50 == 0
// <=> u even and (u / 2) % 25 == 0, the same test with inverse(25).
inline bool nextIntIsZero3(Random &random)
{
	for (;;)
	{
		const std::uint32_t u = static_cast<std::uint32_t>(random.nextInline(31));
		if (u < 2147483646u) // Java redraws the top 2 (u - u % 3 + 2 overflows)
			return u * 0xAAAAAAABu <= 0x55555555u;
	}
}

inline bool nextIntIsZero50(Random &random)
{
	for (;;)
	{
		const std::uint32_t u = static_cast<std::uint32_t>(random.nextInline(31));
		if (u < 2147483600u) // Java redraws the top 48 (u - u % 50 + 49 overflows)
			return (u & 1u) == 0u && (u >> 1) * 0xC28F5C29u <= 0x0A3D70A3u;
	}
}

inline std::int32_t mulQ16(std::int32_t a, std::int32_t b)
{
	return static_cast<std::int32_t>((static_cast<std::int64_t>(a) * b) >> 16);
}

// 2^32 / v for a Q16 radius v >= 1.0: the reciprocal in Q16 (radii are at
// least 1.5 * 0.75 blocks, so it stays below 2^16).
inline std::uint32_t reciprocalQ16(std::int32_t v)
{
	return 0xFFFFFFFFu / static_cast<std::uint32_t>(v);
}
} // namespace

void DsiRavines::prepareSeeds(World *world)
{
	const long_t seed = world->getRandomSeed();
	if (seedsValid && seed == worldSeed)
		return;
	// MapGenBase's per-column seeding (the caves use the same).
	Random random(seed);
	worldSeed = seed;
	xMultiplier = random.nextLong();
	zMultiplier = random.nextLong();
	seedsValid = true;
	for (Path &path : paths)
		path.valid = false;
	for (Bounds &b : bounds)
		b.valid = false;
}

long_t DsiRavines::sourceSeed(int_t sourceX, int_t sourceZ) const
{
	const long_t xSeed = JavaArithmetic::longMul(static_cast<long_t>(sourceX), xMultiplier);
	const long_t zSeed = JavaArithmetic::longMul(static_cast<long_t>(sourceZ), zMultiplier);
	return JavaArithmetic::longFromBits(static_cast<ulong_t>(xSeed) ^ static_cast<ulong_t>(zSeed) ^
		static_cast<ulong_t>(worldSeed));
}

// The source column's draws, then the walk (Java's generateChunk() and
// generateRavine() with every target-dependent part left out). False: the
// column starts no ravine.
bool DsiRavines::walk(int_t sourceX, int_t sourceZ, Path &path)
{
	if (!g_ravineSineReady)
		prepareRavineSine();
	Random source(sourceSeed(sourceX, sourceZ));
	if (!nextIntIsZero50(source))
		return false;
	const int_t startX = source.nextInt(16);
	const int_t startY = source.nextInt(source.nextInt(40) + 8) + 20;
	const int_t startZ = source.nextInt(16);
	// yaw = nextFloat() * 2pi, pitch = (nextFloat() - 0.5) * 2 / 8,
	// width = (nextFloat() * 2 + nextFloat()) * 2 -- in Q16.
	std::int32_t yaw = static_cast<std::int32_t>((static_cast<std::int64_t>(source.nextInline(24)) * 411775) >> 24);
	std::int32_t pitch = (source.nextInline(24) - (1 << 23)) >> 10;
	const std::int32_t first = source.nextInline(24), second = source.nextInline(24);
	const std::int32_t widthQ16 = (2 * first + second) >> 7;
	Random walker(source.nextLong());

	path.sourceX = sourceX;
	path.sourceZ = sourceZ;
	path.maxReachQ16 = widthQ16 + (18 << 16);
	const int_t maxSteps = kSourceRadius * 16 - 16;
	const int_t endStep = maxSteps - walker.nextInt(maxSteps / 4);

	// The wall profile: (1 + a * b)^2 per height, a new draw one height in 3.
	std::uint32_t shape = 65536;
	for (int_t k = 0; k < 128; ++k)
	{
		if (k == 0 || nextIntIsZero3(walker))
		{
			const std::uint64_t a = static_cast<std::uint32_t>(walker.nextInline(24));
			const std::uint64_t b = static_cast<std::uint32_t>(walker.nextInline(24));
			const std::uint32_t f = 65536u + static_cast<std::uint32_t>((a * b) >> 32);
			shape = static_cast<std::uint32_t>((static_cast<std::uint64_t>(f) * f) >> 16);
		}
		path.shapeQ16[k] = shape;
	}

	path.steps.clear();
	path.steps.reserve(static_cast<std::size_t>(endStep));
	std::int32_t x = startX << 16, y = startY << 16, z = startZ << 16;
	std::int32_t yawVelocity = 0, pitchVelocity = 0;
	const int_t originX = sourceX * 16, originZ = sourceZ * 16;
	bool any = false;
	// step * 32768 / endStep (pi is index 32768), stepped without a division:
	// the quotient and remainder of 32768 / endStep added each step.
	const int_t arcStep = 32768 / endStep, arcRemainder = 32768 % endStep;
	int_t arc = 0, arcCarry = 0;
	for (int_t step = 0; step < endStep; ++step)
	{
		// 1.5 + sin(step * pi / endStep) * width.
		std::int32_t hr = 98304 + mulQ16(sinQ16(arc), widthQ16);
		arc += arcStep;
		arcCarry += arcRemainder;
		if (arcCarry >= endStep)
		{
			arcCarry -= endStep;
			++arc;
		}
		std::int32_t vr = hr * 3;
		hr = mulQ16(hr, 49152 + (walker.nextInline(24) >> 10));
		vr = mulQ16(vr, 49152 + (walker.nextInline(24) >> 10));

		const int_t pitchIndex = sineIndexOfQ16(pitch);
		const int_t yawIndex = sineIndexOfQ16(yaw);
		const std::int32_t cosPitch = sinQ16(pitchIndex + 16384);
		x += mulQ16(sinQ16(yawIndex + 16384), cosPitch);
		y += sinQ16(pitchIndex);
		z += mulQ16(sinQ16(yawIndex), cosPitch);

		pitch = mulQ16(pitch, 45875) + mulQ16(pitchVelocity, 3277); // * 0.7, + v * 0.05
		yaw += mulQ16(yawVelocity, 3277);
		pitchVelocity = mulQ16(pitchVelocity, 52429);                // * 0.8
		yawVelocity = mulQ16(yawVelocity, 32768);                    // * 0.5
		{
			const std::int32_t a = walker.nextInline(24), b = walker.nextInline(24);
			const std::int64_t c = walker.nextInline(24);
			pitchVelocity += static_cast<std::int32_t>((static_cast<std::int64_t>(a - b) * c) >> 31);
		}
		{
			const std::int32_t a = walker.nextInline(24), b = walker.nextInline(24);
			const std::int64_t c = walker.nextInline(24);
			yawVelocity += static_cast<std::int32_t>((static_cast<std::int64_t>(a - b) * c) >> 30);
		}
		// nextInt(4) == 0: next(31) >> 29.
		if ((walker.nextInline(31) >> 29) == 0)
			continue;

		path.steps.push_back(Step{x, y, z, hr, vr, static_cast<std::int16_t>(endStep - step)});
		const int_t lowX = originX + ((x - hr) >> 16) - 1, highX = originX + ((x + hr) >> 16) + 1;
		const int_t lowZ = originZ + ((z - hr) >> 16) - 1, highZ = originZ + ((z + hr) >> 16) + 1;
		if (!any || lowX < path.minX) path.minX = lowX;
		if (!any || highX > path.maxX) path.maxX = highX;
		if (!any || lowZ < path.minZ) path.minZ = lowZ;
		if (!any || highZ > path.maxZ) path.maxZ = highZ;
		any = true;
	}
	if (!any)
	{
		path.minX = path.minZ = 0;
		path.maxX = path.maxZ = -1;
	}
	return true;
}

// Most source columns start no ravine: answered by their first draw alone,
// every time (a seed and one nextInt). The ones that do are kept with the
// box their walk can touch -- only those, so the few that exist are not
// pushed out by the many that do not (the walk is the expensive part).
const DsiRavines::Bounds *DsiRavines::boundsFor(int_t sourceX, int_t sourceZ)
{
	const std::uint32_t h = (static_cast<std::uint32_t>(sourceX) * 73856093u) ^
		(static_cast<std::uint32_t>(sourceZ) * 19349663u);
	Bounds &b = bounds[(h ^ (h >> 11)) & static_cast<std::uint32_t>(kBounds - 1)];
	if (b.valid && b.sourceX == sourceX && b.sourceZ == sourceZ)
		return &b;
	Random source(sourceSeed(sourceX, sourceZ));
	if (!nextIntIsZero50(source))
		return nullptr;
	const Path *path = pathFor(sourceX, sourceZ);
	if (path == nullptr)
		return nullptr;
	b.valid = true;
	b.sourceX = sourceX;
	b.sourceZ = sourceZ;
	b.minX = path->minX;
	b.maxX = path->maxX;
	b.minZ = path->minZ;
	b.maxZ = path->maxZ;
	return &b;
}

const DsiRavines::Path *DsiRavines::pathFor(int_t sourceX, int_t sourceZ)
{
	Path *slot = nullptr;
	for (Path &path : paths)
	{
		if (path.valid && path.sourceX == sourceX && path.sourceZ == sourceZ)
		{
			path.lastUse = ++clock;
			return &path;
		}
		if (slot == nullptr || !path.valid || (slot->valid && path.lastUse < slot->lastUse))
			slot = &path;
	}
	slot->valid = false;
	if (!walk(sourceX, sourceZ, *slot))
		return nullptr;
	slot->valid = true;
	slot->lastUse = ++clock;
	return slot;
}

// generateRavine()'s carve for one chunk, over the stored steps: the stop and
// reach tests against the chunk's centre, the water scan of the box, then the
// cells whose (dx^2 + dz^2) * shape + dy^2 / 6 is below 1 (all in Q16).
int_t DsiRavines::carve(const Path &path, WorldChunkManager *biomes, int_t chunkX, int_t chunkZ, byte_t *blocks,
                        int_t firstStep, unsigned long long deadlineUs) const
{
	const byte_t stoneId = static_cast<byte_t>(Block::stone->blockID);
	const byte_t dirtId = static_cast<byte_t>(Block::dirt->blockID);
	const byte_t grassId = static_cast<byte_t>(Block::grass->blockID);
	const byte_t lavaId = static_cast<byte_t>(Block::lavaMoving->blockID);
	const byte_t waterMovingId = static_cast<byte_t>(Block::waterMoving->blockID);
	const byte_t waterStillId = static_cast<byte_t>(Block::waterStill->blockID);
	// The chunk relative to the source column's origin.
	const int_t relX = chunkX * 16 - path.sourceX * 16;
	const int_t relZ = chunkZ * 16 - path.sourceZ * 16;
	const std::int64_t centreX = static_cast<std::int64_t>(relX + 8) << 16;
	const std::int64_t centreZ = static_cast<std::int64_t>(relZ + 8) << 16;
	const std::int64_t maxReachSq = static_cast<std::int64_t>(path.maxReachQ16) * path.maxReachQ16;

	const int_t stepCount = static_cast<int_t>(path.steps.size());
	for (int_t stepIndex = firstStep; stepIndex < stepCount; ++stepIndex)
	{
		// Resumable between two steps: a ravine across the chunk is tens of
		// thousands of cells (20-32 ms in one go on the plain DS, log 5e55bda2).
		if (deadlineUs != 0 && stepIndex > firstStep && PlatformCompat::getMonotonicMicros() >= deadlineUs)
			return stepIndex;
		const Step &s = path.steps[static_cast<std::size_t>(stepIndex)];
		const std::int64_t dx = s.x - centreX;
		const std::int64_t dz = s.z - centreZ;
		const std::int64_t remaining = static_cast<std::int64_t>(s.remaining) << 16;
		if (dx * dx + dz * dz - remaining * remaining > maxReachSq)
			return -1; // out of reach for good: Java ends the walk here
		const std::int64_t reach = (16LL << 16) + 2LL * s.hr;
		if (dx < -reach || dz < -reach || dx > reach || dz > reach)
			continue;

		int_t minX = ((s.x - s.hr) >> 16) - relX - 1, maxX = ((s.x + s.hr) >> 16) - relX + 1;
		int_t minY = ((s.y - s.vr) >> 16) - 1, maxY = ((s.y + s.vr) >> 16) + 1;
		int_t minZ = ((s.z - s.hr) >> 16) - relZ - 1, maxZ = ((s.z + s.hr) >> 16) - relZ + 1;
		if (minX < 0) minX = 0;
		if (maxX > 16) maxX = 16;
		if (minY < 1) minY = 1;
		if (maxY > 120) maxY = 120;
		if (minZ < 0) minZ = 0;
		if (maxZ > 16) maxZ = 16;
		if (minX >= maxX || minZ >= maxZ || minY >= maxY)
			continue;

		// Water in the box (its sides in full, top and bottom inside): the
		// step is left out.
		bool hitWater = false;
		for (int_t lx = minX; !hitWater && lx < maxX; ++lx)
		{
			for (int_t lz = minZ; !hitWater && lz < maxZ; ++lz)
			{
				const byte_t *column = blocks + (lx * 16 + lz) * 128;
				const bool side = lx == minX || lx == maxX - 1 || lz == minZ || lz == maxZ - 1;
				for (int_t ly = maxY + 1; ly >= minY - 1; --ly)
				{
					if (ly >= 0 && ly < 128 && (column[ly] == waterMovingId || column[ly] == waterStillId))
					{
						hitWater = true;
						break;
					}
					if (!side && ly != minY - 1)
						ly = minY;
				}
			}
		}
		if (hitWater)
			continue;

		const std::uint32_t inverseHr = reciprocalQ16(s.hr);
		const std::uint32_t inverseVr = reciprocalQ16(s.vr);
		// dz^2 per column and dy^2 / 6 per height, normalised, in Q16.
		std::int32_t zTerm[16];
		for (int_t lz = minZ; lz < maxZ; ++lz)
		{
			const std::int32_t nz = static_cast<std::int32_t>(
				(static_cast<std::int64_t>(((lz + relZ) << 16) + 32768 - s.z) * inverseHr) >> 16);
			zTerm[lz] = static_cast<std::int32_t>((static_cast<std::int64_t>(nz) * nz) >> 16);
		}
		// Static: the ARM9 stack is the small DTCM (carve() is never re-entered).
		static std::int32_t limit[128];
		for (int_t ly = minY; ly < maxY; ++ly)
		{
			const std::int32_t ny = static_cast<std::int32_t>(
				(static_cast<std::int64_t>((ly << 16) + 32768 - s.y) * inverseVr) >> 16);
			const std::int64_t square = (static_cast<std::int64_t>(ny) * ny) >> 16;
			const std::int32_t yTerm = static_cast<std::int32_t>((square * 10923) >> 16); // / 6
			// The cell test (h * shape >> 16) + yTerm < 1 as h <= limit: with
			// T = 1 - yTerm (Q16), h * shape < T << 16 <=> h < ceil((T << 16) / shape).
			// The same cells, one compare each instead of a multiply.
			const std::int64_t t = 65536 - static_cast<std::int64_t>(yTerm);
			if (t <= 0)
				limit[ly] = -1;
			else
			{
				const std::uint64_t shape = path.shapeQ16[ly];
				limit[ly] = static_cast<std::int32_t>(((static_cast<std::uint64_t>(t) << 16) + shape - 1) / shape) - 1;
			}
		}
		for (int_t lx = minX; lx < maxX; ++lx)
		{
			const std::int32_t nx = static_cast<std::int32_t>(
				(static_cast<std::int64_t>(((lx + relX) << 16) + 32768 - s.x) * inverseHr) >> 16);
			const std::int32_t xTerm = static_cast<std::int32_t>((static_cast<std::int64_t>(nx) * nx) >> 16);
			if (xTerm >= 65536)
				continue;
			for (int_t lz = minZ; lz < maxZ; ++lz)
			{
				const std::int32_t horizontal = xTerm + zTerm[lz];
				if (horizontal >= 65536)
					continue;
				// One block above the height tested, as Java's ravine (and caves).
				int_t index = (lx * 16 + lz) * 128 + maxY;
				bool removedGrass = false;
				for (int_t ly = maxY - 1; ly >= minY; --ly, --index)
				{
					if (horizontal > limit[ly])
						continue;
					const byte_t block = blocks[index];
					if (block == grassId)
						removedGrass = true;
					if (block != stoneId && block != dirtId && block != grassId)
						continue;
					if (ly < 10)
					{
						blocks[index] = lavaId;
						continue;
					}
					blocks[index] = 0;
					if (removedGrass && blocks[index - 1] == dirtId)
					{
						BiomeGenBase *biome = biomes != nullptr
							? biomes->getBiomeGenAt(chunkX * 16 + lx, chunkZ * 16 + lz) : nullptr;
						blocks[index - 1] = biome != nullptr ? biome->topBlock : grassId;
					}
				}
			}
		}
	}
	return -1;
}

bool DsiRavines::generateStep(World *world, WorldChunkManager *biomes, int_t chunkX, int_t chunkZ, byte_t *blocks,
                              int_t &cursor, long long budgetUs)
{
	if (world == nullptr || blocks == nullptr)
		return true;
	prepareSeeds(world);
	const int_t axis = kSourceRadius * 2 + 1;
	const int_t columns = axis * axis;
	if (cursor < 0)
		cursor = 0;
	// cursor: the source column (low 12 bits) and, while a ravine is being
	// carved across several calls, the next step of its walk + 1 (above).
	const unsigned long long startUs = PlatformCompat::getMonotonicMicros();
	const unsigned long long deadlineUs = budgetUs > 0 ? startUs + static_cast<unsigned long long>(budgetUs) : 0;
	const int_t chunkMinX = chunkX * 16, chunkMaxX = chunkMinX + 15;
	const int_t chunkMinZ = chunkZ * 16, chunkMaxZ = chunkMinZ + 15;
	while ((cursor & 0xfff) < columns)
	{
		const int_t column = cursor & 0xfff;
		const int_t resumeStep = cursor >> 12; // 0: the column is not started
		const int_t sourceX = chunkX - kSourceRadius + column / axis;
		const int_t sourceZ = chunkZ - kSourceRadius + column % axis;
		const Bounds *b = boundsFor(sourceX, sourceZ);
		if (b != nullptr && b->minX <= b->maxX && b->maxX >= chunkMinX && b->minX <= chunkMaxX &&
			b->maxZ >= chunkMinZ && b->minZ <= chunkMaxZ)
		{
			if (const Path *path = pathFor(sourceX, sourceZ))
			{
				const int_t next = carve(*path, biomes, chunkX, chunkZ, blocks,
					resumeStep > 0 ? resumeStep - 1 : 0, deadlineUs);
				if (next >= 0)
				{
					cursor = column | ((next + 1) << 12);
					return false;
				}
			}
		}
		cursor = column + 1;
		// The clock every 8 columns: one column with no ravine is ~100 instructions.
		if (deadlineUs != 0 && (cursor & 7) == 0 && PlatformCompat::getMonotonicMicros() >= deadlineUs)
			break;
	}
	return (cursor & 0xfff) >= columns;
}
