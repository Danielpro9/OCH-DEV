#include "WorldGenMinable.h"
#include "WorldGenProfile.h"

#include <cstddef>
#include <cstdint>

#include "Block.h"
#include "Chunk.h"
#include "ExtendedBlockStorage.h"
#include "MathHelper.h"
#include "World.h"
#include "java/Arithmetic.h"
#include "java/Random.h"
#include "dsi/world/DsiOreVein.h"
#include "platform/PlatformTuning.h"

namespace
{
// The vein tables (DsiOreVein::tablesFor()) are cached per sine type: one
// type for the chunk-local carve and one for the carve into the world (the
// Java table is active only there), instead of one 2.8 KB cache per call
// site -- four on every build, the plain DS's included.
struct LocalVeinSine
{
	float operator()(float v) const { return MathHelper::sin(v); }
};
struct WorldVeinSine
{
	float operator()(float v) const { return MathHelper::sin(v); }
};
}

WorldGenMinable::WorldGenMinable(int_t i, int_t j)
{
	minableBlockId = i;
	numberOfBlocks = j;
}

// Vein placement is the dominant cost of chunk decoration on console, and it is
// dominated in turn by the arithmetic type rather than by the block writes: the
// EE has no hardware double FPU, so every `double` below is software-emulated.
// One populate() runs ~92 veins (10 clay + 20 dirt + 10 gravel + 20 coal +
// 20 iron + 2 gold + 8 redstone + 1 diamond + 1 lapis), each sweeping a ~5^3
// box for 33 steps with several doubles per cell — a few million emulated ops,
// which is the 400-500 ms "chunkUnload" (= drainPendingPopulate -> populate)
// spike in the [PS2][FRAME] log.
//
// Every one of those values feeds either a comparison against 1.0 (the ellipsoid
// test) or a floor(), so float carries ample precision. This is the same trade
// PS2_FLOAT_BIOME_NOISE already makes for the biome field. The RNG call sequence
// is preserved exactly — same calls, same order, same consumed state — so vein
// *placement* still follows the seed; only the vein's rounded shape can differ
// by a block against the double path. Set PLATFORM_FLOAT_ORE_VEINS to 0 to fall
// back to the exact double arithmetic.
#if PLATFORM_FLOAT_ORE_VEINS
typedef float  gen_real_t;
#define GEN_FLOOR(v) MathHelper::floor_float(v)
#else
typedef double gen_real_t;
#define GEN_FLOOR(v) MathHelper::floor_double(v)
#endif

// Literals must carry the working type. Writing a bare `1.0` next to a float
// promotes the whole comparison back to double, which is exactly the emulated
// arithmetic this is trying to avoid.
#define GEN_R(lit) ((gen_real_t)(lit))

#if PLATFORM_DSI && PLATFORM_FLOAT_ORE_VEINS
namespace
{
// A vein into the generator's own chunk buffer (index = x << 11 | z << 7 | y),
// metadata cleared. The origin (originX, originZ) is the buffer's cell the
// Q16 ends are relative to.
bool carveIntoBuffer(const ChunkLocalDecorationTarget::RawWindow &window, Random &random, int n, int stoneId, int ore,
	int originX, int originZ, std::int32_t x0, std::int32_t x1, std::int32_t z0, std::int32_t z1, int d4, int d5,
	int topY, int stride)
{
	std::uint8_t *const blocks = reinterpret_cast<std::uint8_t *>(window.blocks);
	std::uint8_t *const metadata = reinterpret_cast<std::uint8_t *>(window.metadata);
	const DsiOreVein::Clip clip{-originX, 15 - originX, 0, topY < 127 ? topY : 127, -originZ, 15 - originZ};
	std::uint64_t state = static_cast<std::uint64_t>(random.currentState());
	const bool carved = DsiOreVein::carveVein(state, n, x0, x1, z0, z1, d4, d5, LocalVeinSine{}, clip, stride,
		[=](int x, int y, int z, std::uint32_t cells)
		{
			// Added, not ORed: a run may start in a clipped cell at z = -1.
			std::size_t at = static_cast<std::size_t>(((x + originX) << 11) + (z + originZ) * 128 + y);
			for (; cells != 0u; cells >>= 1, at += 128)
				if ((cells & 1u) != 0u && blocks[at] == stoneId)
				{
					blocks[at] = static_cast<std::uint8_t>(ore);
					metadata[at] = 0;
				}
		});
	random.restoreState(static_cast<long_t>(state));
	return carved;
}
// No clip but the world's height.
constexpr DsiOreVein::Clip kWorldClip{-DsiOreVein::kWin, DsiOreVein::kWin, 0, 127, -DsiOreVein::kWin, DsiOreVein::kWin};

#if DSI_BREEZE_CLASSIC
// Breeze worlds' vein, all integer: the angle a 15-bit draw on the integer
// sine, the end points straight in Q16, both end heights from one draw, and
// every stride-th sphere (DsiOreVein::veinStride()). About a third of a
// classic vein's cost was its soft-float set-up (sin, cos, products and
// conversions). The same on both consoles. False only for sizes the fixed-
// point carve does not take (none of the game's veins). Only the classic
// form of Breeze comes here: the current one places its ores itself
// (ChunkProviderGenerateBreeze3.cpp), and this code and its 700 bytes of
// tables stayed in the DS's resident RAM for nothing.
bool breezeVein(World *world, Random &random, int_t i, int_t j, int_t k, int n, int ore, int stoneId)
{
	const DsiOreVein::SizeTables *tables = DsiOreVein::tablesFor(n, LocalVeinSine{});
	if (tables == nullptr || ore <= 0 || ore >= 256 || ore == stoneId)
		return false;
	const int stride = DsiOreVein::veinStride(n);
	const std::uint32_t angle = static_cast<std::uint32_t>(random.nextInline(15)); // [0, pi)
	const std::int32_t spreadX = static_cast<std::int32_t>((static_cast<std::int64_t>(DsiOreVein::veinSinQ16(angle)) * n) >> 3);
	const std::int32_t spreadZ = static_cast<std::int32_t>((static_cast<std::int64_t>(DsiOreVein::veinSinQ16(angle + 16384u)) * n) >> 3);
	const std::uint32_t heights = static_cast<std::uint32_t>(random.nextInline(30));
	const int d4 = j + static_cast<int>(((heights & 0x7fffu) * 3u) >> 15) - 2;
	const int d5 = j + static_cast<int>((((heights >> 15) & 0x7fffu) * 3u) >> 15) - 2;
	auto skip = [&random, n, stride]()
	{
		// Two draws a carved sphere; per vein size, built once.
		static ulong_t s_mul[DsiOreVein::kMaxBlocks + 1], s_add[DsiOreVein::kMaxBlocks + 1];
		static bool s_ready[DsiOreVein::kMaxBlocks + 1];
		if (!s_ready[n])
		{
			Random::lcgJump(static_cast<unsigned>(2 * DsiOreVein::veinSteps(n, stride)), s_mul[n], s_add[n]);
			s_ready[n] = true;
		}
		random.advance(s_mul[n], s_add[n]);
	};
	const int lowY = (d4 < d5 ? d4 : d5) - 3; // a sphere's radius stays under 3
	if (const ChunkLocalDecorationTarget *target = world->chunkLocalDecorationTarget())
	{
		ChunkLocalDecorationTarget::RawWindow window;
		if (target->rawWindow(window))
		{
			if (lowY > target->highestNonAirY())
			{
				skip();
				return true;
			}
			const int spanX = (spreadX < 0 ? -spreadX : spreadX) >> 16, spanZ = (spreadZ < 0 ? -spreadZ : spreadZ) >> 16;
			const int boxMinX = i + 8 - spanX - 4, boxMaxX = i + 8 + spanX + 3;
			const int boxMinZ = k + 8 - spanZ - 4, boxMaxZ = k + 8 + spanZ + 3;
			const int boxMaxY = (d4 < d5 ? d5 : d4) + 3;
			if (!target->reservationMayIntersect(boxMinX, lowY, boxMinZ, boxMaxX, boxMaxY, boxMaxZ))
				return carveIntoBuffer(window, random, n, stoneId, ore, i + 8 - window.baseX, k + 8 - window.baseZ,
					spreadX, -spreadX, spreadZ, -spreadZ, d4, d5, target->highestNonAirY(), stride);
		}
	}
	// Into the world, a cell at a time (near a reserved structure).
	if (lowY > world->populationFootprintTopY())
	{
		skip();
		return true;
	}
	const int_t baseX = i + 8, baseZ = k + 8;
	std::uint64_t state = static_cast<std::uint64_t>(random.currentState());
	const bool carved = DsiOreVein::carveVein(state, n, spreadX, -spreadX, spreadZ, -spreadZ, d4, d5, WorldVeinSine{},
		kWorldClip, stride,
		[world, baseX, baseZ, stoneId, ore](int x, int y, int z, std::uint32_t cells)
		{
			for (; cells != 0u; ++z, cells >>= 1)
				if ((cells & 1u) != 0u)
					world->replaceBlockForPopulation(baseX + x, y, baseZ + z, stoneId, ore);
		});
	random.restoreState(static_cast<long_t>(state));
	return carved;
}
#endif
} // namespace
#endif

bool WorldGenMinable::generate(World *world, Random &random, int_t i, int_t j, int_t k)
{
#if PLATFORM_DSI && PLATFORM_FLOAT_ORE_VEINS && DSI_BREEZE_CLASSIC
	if (WorldGenProfile::breezeTerrain() && breezeVein(world, random, i, j, k, numberOfBlocks, minableBlockId,
			Block::stone->blockID))
		return true;
#endif
	float f = random.nextFloat() * 3.1415927f;
	// The vein's half extent along x and z: the one expression the end points
	// below all repeated (three sines, three cosines and six products before),
	// evaluated once -- the same float values.
	const float spreadX = (MathHelper::sin(f) * (float)numberOfBlocks) / 8.0f;
	const float spreadZ = (MathHelper::cos(f) * (float)numberOfBlocks) / 8.0f;
	const int_t d4Int = JavaArithmetic::intSub(JavaArithmetic::intAdd(j, random.nextInt(3)), 2);
	const int_t d5Int = JavaArithmetic::intSub(JavaArithmetic::intAdd(j, random.nextInt(3)), 2);
	gen_real_t d4 = d4Int;
	gen_real_t d5 = d5Int;
	// Block::stone is a fixed pointer; the original re-read blockID through it on
	// every voxel test.
	const int_t stoneId = Block::stone->blockID;
#if PLATFORM_DSI && PLATFORM_FLOAT_ORE_VEINS
#if DSI_BREEZE_CLASSIC
	// Breeze worlds: every stride-th sphere (DsiOreVein::veinStride()), the
	// same on both consoles; the skips below jump over that many draws.
	const int stride = WorldGenProfile::breezeTerrain() ? DsiOreVein::veinStride(numberOfBlocks) : 1;
#else
	constexpr int stride = 1; // (Breeze worlds do not come here)
#endif
	auto skipVein = [&random, stride, this](const DsiOreVein::SizeTables *tables)
	{
		if (stride == 1)
		{
			random.advance(tables->jumpMul, tables->jumpAdd);
			return;
		}
#if DSI_BREEZE_CLASSIC
		// Two draws a carved sphere; per vein size, built once.
		static ulong_t s_mul[DsiOreVein::kMaxBlocks + 1], s_add[DsiOreVein::kMaxBlocks + 1];
		static bool s_ready[DsiOreVein::kMaxBlocks + 1];
		const int n = numberOfBlocks;
		if (!s_ready[n])
		{
			Random::lcgJump(static_cast<unsigned>(2 * DsiOreVein::veinSteps(n, stride)), s_mul[n], s_add[n]);
			s_ready[n] = true;
		}
		random.advance(s_mul[n], s_add[n]);
#endif
	};
	// DSi, decorating into the generator's own buffer (always, in game): the
	// whole vein in 16.16 fixed point straight into that buffer -- see
	// dsi/world/DsiOreVein.h for the why and the host check against the float
	// loop below (193 of 5.4M ore blocks differ, all on a vein's rounded edge).
	// Same random draws in the same order. A vein near a reserved structure
	// takes the generic per-block path.
	if (const ChunkLocalDecorationTarget *target = world->chunkLocalDecorationTarget())
	{
		ChunkLocalDecorationTarget::RawWindow window;
		if (target->rawWindow(window) && minableBlockId > 0 && minableBlockId < 256 && minableBlockId != stoneId &&
			numberOfBlocks > 0 && numberOfBlocks <= DsiOreVein::kMaxBlocks)
		{
			const int_t relI = JavaArithmetic::intSub(JavaArithmetic::intAdd(i, 8), window.baseX);
			const int_t relK = JavaArithmetic::intSub(JavaArithmetic::intAdd(k, 8), window.baseZ);
			const float x0 = (float)relI + spreadX, x1 = (float)relI - spreadX;
			const float z0 = (float)relK + spreadZ, z1 = (float)relK - spreadZ;
			// Bounding box of the whole vein (radius never exceeds 3 blocks) in
			// world coordinates, for the structure reservation test.
			const int_t boxMinX = GEN_FLOOR(x0 < x1 ? x0 : x1) - 3 + window.baseX;
			const int_t boxMaxX = GEN_FLOOR(x0 < x1 ? x1 : x0) + 3 + window.baseX;
			const int_t boxMinZ = GEN_FLOOR(z0 < z1 ? z0 : z1) - 3 + window.baseZ;
			const int_t boxMaxZ = GEN_FLOOR(z0 < z1 ? z1 : z0) + 3 + window.baseZ;
			const int_t boxMinY = (d4Int < d5Int ? d4Int : d5Int) - 3;
			const int_t boxMaxY = (d4Int < d5Int ? d5Int : d4Int) + 3;
			// A vein lying wholly above the highest block of the chunk (about a
			// third of the dirt, gravel and coal veins: y is uniform over 0..127
			// and the surface sits near 64-80) replaces nothing -- the radius
			// never exceeds 3, so no step reaches below boxMinY. Its 2 draws a
			// step are skipped with one LCG jump instead of 33 carve steps:
			// same random state afterwards, same blocks.
			if (boxMinY > target->highestNonAirY())
			{
				if (const DsiOreVein::SizeTables *tables = DsiOreVein::tablesFor(numberOfBlocks,
						LocalVeinSine{}))
				{
					skipVein(tables);
					return true;
				}
			}
			if (!target->reservationMayIntersect(boxMinX, boxMinY, boxMinZ, boxMaxX, boxMaxY, boxMaxZ))
			{
				// Q16 of the ends as the buffer's own coordinates round them.
				if (carveIntoBuffer(window, random, numberOfBlocks, stoneId, minableBlockId, relI, relK,
						DsiOreVein::toQ16(x0) - relI * 65536, DsiOreVein::toQ16(x1) - relI * 65536,
						DsiOreVein::toQ16(z0) - relK * 65536, DsiOreVein::toQ16(z1) - relK * 65536,
						d4Int, d5Int, target->highestNonAirY(), stride))
					return true;
			}
		}
	}
	// Java worlds decorate into the world at populate (veins cross chunk
	// edges): the same fixed-point vein, cells handed to the world one by one.
	// Dirt and gravel veins were ~50 ms a chunk each on soft-float (log
	// d3e25856, "decor: Dirt=1627698/356 Gravel=1464278/172" over 32 chunks).
	if (minableBlockId > 0 && numberOfBlocks > 0 && numberOfBlocks <= DsiOreVein::kMaxBlocks)
	{
		const int_t baseX = JavaArithmetic::intAdd(i, 8);
		const int_t baseZ = JavaArithmetic::intAdd(k, 8);
		// A vein wholly above every block of the footprint (dirt, gravel and
		// coal veins take y anywhere in 0..127, the surface is near 64-80)
		// replaces nothing -- a sphere's radius never exceeds 3 -- so its
		// draws are skipped with one LCG jump: same random state, same blocks.
		if ((d4Int < d5Int ? d4Int : d5Int) - 3 > world->populationFootprintTopY())
		{
			if (const DsiOreVein::SizeTables *tables = DsiOreVein::tablesFor(numberOfBlocks,
					WorldVeinSine{}))
			{
				skipVein(tables);
				return true;
			}
		}
		const int_t ore = minableBlockId;
		auto each = [world, stoneId, ore, baseX, baseZ](int x, int y, int z, std::uint32_t cells) __attribute__((noinline))
		{
			for (; cells != 0u; ++z, cells >>= 1)
				if ((cells & 1u) != 0u)
					world->replaceBlockForPopulation(baseX + x, y, baseZ + z, stoneId, ore);
		};
#if defined(DSI_NTR_BUILD)
		// Only near a reserved structure (the rest goes into the generator's
		// buffer above): a cell at a time.
		auto &cells = each;
#else
		// The direct-write test is the same for every cell of the vein: taken
		// once here instead of per cell (the per-cell call was a fifth of
		// populating a Java chunk, ARM-emulated profile).
		bool falling = false;
		const bool direct = world->populationDirectReplace(stoneId, ore, falling) && stoneId == 1;
		// The sections of the footprint the vein can reach, looked up once: at
		// most 2 * (32 / 8 + 4) + 1 blocks along x and z and 9 along y, so two
		// chunks each way and two sections (more, and cells go one by one).
		// Only stone changes; for any other cell nothing at all is done.
		struct VeinCells : DsiOreVein::RunSink
		{
			DsiOreVein::Store store;
			Chunk *chunks[8];
			ExtendedBlockStorage *storages[8];
			decltype(each) &one;
			World *world;
			Block *oreBlock; // of a falling block, else null
			int_t baseX, baseZ, cornerX, cornerY, cornerZ;
			bool direct;

			explicit VeinCells(decltype(each) &one) : one(one) {}
			void open(int_t fromY, int_t toY, int_t reachX, int_t reachZ, int_t stoneId, int_t ore)
			{
				cornerX = (baseX - reachX) & ~15;
				cornerY = fromY & ~15;
				cornerZ = (baseZ - reachZ) & ~15;
				if (!direct)
					return;
				const bool second[3] = {baseX + reachX > cornerX + 15, baseZ + reachZ > cornerZ + 15, toY > cornerY + 15};
				store.ore = static_cast<std::uint32_t>(ore);
				store.tell = oreBlock != nullptr;
				store.zBias = baseZ - DsiOreVein::kWin - cornerZ;
				const bool plainIds = ExtendedBlockStorage::sameTickClass(stoneId, ore);
				for (int_t n = 0; n < 8; ++n)
				{
					const int_t sectionY = (cornerY >> 4) + (n >> 2);
					if (((n & 1) != 0 && !second[0]) || ((n & 2) != 0 && !second[1]) || ((n & 4) != 0 && !second[2]))
					{
						// Out of the vein's reach.
						store.sections[n] = {nullptr, 0u, 0u, 0u};
						continue;
					}
					chunks[n] = world->populationFastChunkAt(cornerX + (n & 1) * 16, cornerZ + ((n >> 1) & 1) * 16);
					storages[n] = chunks[n] != nullptr && static_cast<unsigned>(sectionY) < 8u
						? chunks[n]->getBlockStorageArray()[sectionY] : nullptr;
					ubyte_t *ids = plainIds && storages[n] != nullptr ? storages[n]->plainIdsWithoutMetadata() : nullptr;
					if (storages[n] == nullptr && chunks[n] != nullptr)
						ids = DsiOreVein::noSection();
					store.sections[n] = {ids, 0u, 0u, 0u};
				}
			}
			void takeRuns(const std::uint32_t *list, std::uint32_t firstRow, int yBase)
			{
				if (!direct)
				{
					for (; *list != 0u; ++list)
					{
						const DsiOreVein::Run run(*list, firstRow, yBase);
						one(run.x, run.y, run.z, run.cells);
					}
					return;
				}
				store.next = list;
				store.firstRow = firstRow - (static_cast<std::uint32_t>(baseX - DsiOreVein::kWin - cornerX) << 6);
				store.yBias = yBase - cornerY;
				while (const int why = DsiOreVein::dsiVeinStore(&store))
				{
					if (why == 1)
					{
						const DsiOreVein::Run run(store.next[-1], firstRow, yBase);
						one(run.x, run.y, run.z, run.cells);
						continue;
					}
					const int_t x = cornerX + store.told[0], y = cornerY + store.told[1];
					int_t z = cornerZ + store.told[2];
					for (std::uint32_t changed = store.toldCells; changed != 0u; ++z, changed >>= 1)
						if ((changed & 1u) != 0u)
							oreBlock->onBlockAdded(world, x, y, z);
				}
			}
			// What replaceBlockIDForPopulation() notes for every changed cell.
			void close()
			{
				if (!direct)
					return;
				for (int_t n = 0; n < 8; ++n)
				{
					const DsiOreVein::Store::Section &s = store.sections[n];
					if (s.changedX == 0u)
						continue;
					storages[n]->dsiNoteWrite(0, 0, 0);
					// The bits count from the first section's corner.
					chunks[n]->noteReplacedCells((cornerY >> 4) + (n >> 2), s.changedX >> ((n & 1) * 16) & 0xffffu,
						s.changedY >> ((n >> 2) * 16) & 0xffffu, s.changedZ >> (((n >> 1) & 1) * 16) & 0xffffu);
				}
			}
		};
		VeinCells cells(each);
		cells.world = world;
		cells.oreBlock = falling ? Block::blocksList[ore] : nullptr;
		cells.baseX = baseX;
		cells.baseZ = baseZ;
		cells.direct = direct;
		// A sphere's radius stays under 3.
		const std::int32_t endX = DsiOreVein::toQ16(spreadX), endZ = DsiOreVein::toQ16(spreadZ);
		cells.open((d4Int < d5Int ? d4Int : d5Int) - 3, (d4Int < d5Int ? d5Int : d4Int) + 3,
			((endX < 0 ? -endX : endX) >> 16) + 4, ((endZ < 0 ? -endZ : endZ) >> 16) + 4, stoneId, ore);
#endif
		std::uint64_t state = static_cast<std::uint64_t>(random.currentState());
		const bool carved = DsiOreVein::carveVein(state, numberOfBlocks, DsiOreVein::toQ16(spreadX),
			DsiOreVein::toQ16(-spreadX), DsiOreVein::toQ16(spreadZ), DsiOreVein::toQ16(-spreadZ), d4Int, d5Int,
			WorldVeinSine{}, kWorldClip, stride,
			cells);
#if !defined(DSI_NTR_BUILD)
		cells.close();
#endif
		random.restoreState(static_cast<long_t>(state));
		if (carved)
			return true;
	}
#endif
	// The generic loop's end points (only it reads them).
	gen_real_t d = (float)JavaArithmetic::intAdd(i, 8) + spreadX;
	gen_real_t d1 = (float)JavaArithmetic::intAdd(i, 8) - spreadX;
	gen_real_t d2 = (float)JavaArithmetic::intAdd(k, 8) + spreadZ;
	gen_real_t d3 = (float)JavaArithmetic::intAdd(k, 8) - spreadZ;
#if PLATFORM_FLOAT_ORE_VEINS
	const gen_real_t inverseBlockCount = GEN_R(1.0) / static_cast<gen_real_t>(numberOfBlocks);
#endif
	for (int_t l = 0; l <= numberOfBlocks; l++)
	{
#if PLATFORM_FLOAT_ORE_VEINS
		const gen_real_t blockFraction = static_cast<gen_real_t>(l) * inverseBlockCount;
		gen_real_t d6 = d + (d1 - d) * blockFraction;
		gen_real_t d7 = d4 + (d5 - d4) * blockFraction;
		gen_real_t d8 = d2 + (d3 - d2) * blockFraction;
#else
		gen_real_t d6 = d + ((d1 - d) * (gen_real_t)l) / (gen_real_t)numberOfBlocks;
		gen_real_t d7 = d4 + ((d5 - d4) * (gen_real_t)l) / (gen_real_t)numberOfBlocks;
		gen_real_t d8 = d2 + ((d3 - d2) * (gen_real_t)l) / (gen_real_t)numberOfBlocks;
#endif
#if PLATFORM_FLOAT_ORE_VEINS
		const gen_real_t d9 = (static_cast<gen_real_t>(random.nextDoubleFloat()) *
			static_cast<gen_real_t>(numberOfBlocks)) / GEN_R(16.0);
#else
		const gen_real_t d9 = (static_cast<gen_real_t>(random.nextDouble()) *
			static_cast<gen_real_t>(numberOfBlocks)) / GEN_R(16.0);
#endif
		// d10 and d11 were two spellings of one expression, so they were always
		// equal; evaluating it once drops a sin() and a multiply per step.
		gen_real_t d10 = (gen_real_t)(MathHelper::sin(((float)l * 3.1415927f) / (float)numberOfBlocks) + 1.0f) * d9 + GEN_R(1.0);
		gen_real_t d11 = d10;
		// The half-extents are loop-invariant across the three nested voxel
		// loops, which recomputed `d10 / 2.0` for every single cell. Hoisting is
		// bit-identical (same expression, same operands), it just stops the
		// divide from running ~4000 times per vein instead of once per step.
		const gen_real_t r10 = d10 / GEN_R(2.0);
		const gen_real_t r11 = d11 / GEN_R(2.0);
#if PLATFORM_FLOAT_ORE_VEINS
		const gen_real_t inverseR10 = GEN_R(1.0) / r10;
		const gen_real_t inverseR11 = GEN_R(1.0) / r11;
#endif
		int_t i1 = GEN_FLOOR(d6 - r10);
		int_t j1 = GEN_FLOOR(d7 - r11);
		int_t k1 = GEN_FLOOR(d8 - r10);
		int_t l1 = GEN_FLOOR(d6 + r10);
		int_t i2 = GEN_FLOOR(d7 + r11);
		int_t j2 = GEN_FLOOR(d8 + r10);
		for (int_t k2 = i1; k2 <= l1; k2++)
		{
#if PLATFORM_FLOAT_ORE_VEINS
			gen_real_t d12 = (((gen_real_t)k2 + GEN_R(0.5)) - d6) * inverseR10;
#else
			gen_real_t d12 = (((gen_real_t)k2 + GEN_R(0.5)) - d6) / r10;
#endif
			// The original recomputed d12*d12 up to three times per voxel and
			// d13*d13 twice; the partial sums are the same value each time.
			gen_real_t sx = d12 * d12;
			if (sx >= GEN_R(1.0))
				continue;
			for (int_t l2 = j1; l2 <= i2; l2++)
			{
#if PLATFORM_FLOAT_ORE_VEINS
				gen_real_t d13 = (((gen_real_t)l2 + GEN_R(0.5)) - d7) * inverseR11;
#else
				gen_real_t d13 = (((gen_real_t)l2 + GEN_R(0.5)) - d7) / r11;
#endif
				gen_real_t sxy = sx + d13 * d13;
				if (sxy >= GEN_R(1.0))
					continue;
				for (int_t i3 = k1; i3 <= j2; i3++)
				{
#if PLATFORM_FLOAT_ORE_VEINS
					gen_real_t d14 = (((gen_real_t)i3 + GEN_R(0.5)) - d8) * inverseR10;
#else
					gen_real_t d14 = (((gen_real_t)i3 + GEN_R(0.5)) - d8) / r10;
#endif
					if (sxy + d14 * d14 < GEN_R(1.0))
						world->replaceBlockForPopulation(k2, l2, i3,
						                                 stoneId, minableBlockId);
				}
			}
		}
	}
	return true;
}
