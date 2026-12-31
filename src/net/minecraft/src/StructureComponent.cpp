#include "StructureComponent.h"

#include <algorithm>
#include <cmath>

#include "Block.h"
#include "ChunkPosition.h"
#include "Item.h"
#include "ItemDoor.h"
#include "ItemStack.h"
#include "Material.h"
#include "StructureBoundingBox.h"
#include "StructurePieceBlockSelector.h"
#include "StructurePieceTreasure.h"
#include "TileEntity.h"
#include "TileEntityChest.h"
#include "WeightedRandom.h"
#include "World.h"
#include <vector>
#include <cstdint>
#include <cstring>
#include "java/Random.h"
#include "java/Arithmetic.h"

// Live structure pieces and starts, for the memory diagnostics line
// (World::formatMemDiag()).
unsigned g_dsiLiveStructurePieces = 0;

StructureComponent::StructureComponent(int_t type)
	: coordBaseMode(-1), componentType(type)
{
	++g_dsiLiveStructurePieces;
}

StructureComponent::~StructureComponent()
{
	--g_dsiLiveStructurePieces;
}

void StructureComponent::buildComponent(StructureComponent *,
                                        std::vector<StructureComponent *> &,
                                        Random &)
{
}

StructureBoundingBox *StructureComponent::getBoundingBox() const
{
	return boundingBox.get();
}

int_t StructureComponent::getComponentType() const
{
	return componentType;
}

unsigned StructureComponent::layoutEpoch = 0;

#if PLATFORM_DSI
namespace
{
// The boxes of the pieces findIntersecting() is asked about, side by side in
// one array: a structure being laid out asks for every new piece against all
// the earlier ones (a mineshaft: hundreds), and each test chased a pointer
// into the heap -- 17% of an emulated chunk generation's cycles, most of them
// cache misses. A start lays its pieces out in its constructor, into its own
// vector, which only grows while it does, and the boxes do not move until the
// layout is done (markAvailableHeight() and the village pieces move them
// later). So the array belongs to the latest layout (layoutEpoch) and grows
// with the vector: a new layout starts it again; the vector's storage moving
// as it grows changes nothing. It was checked by the vector's address and its
// first and last pieces and boxes on every query, and built again from the
// first piece whenever the vector moved (most appends were those rebuilds).
struct PieceBoxCache
{
	unsigned epoch = ~0u;
	const StructureComponent *last = nullptr; // the last piece in the array
	std::size_t count = 0;                    // pieces in the array
	std::size_t capacity = 0;                 // pieces the buffers hold (a multiple of kGroup)
	std::size_t lastHit = 0;                  // the box anyIntersecting() found last
	// minX minY minZ maxX maxY maxZ (StructureBoundingBox's order), or an
	// empty box for no piece.
	std::int32_t *boxes = nullptr;
	// The X and Z extent of each run of kGroup consecutive boxes (same
	// layout), as minX minZ maxX maxZ: a query tests a run's extent first and
	// skips its boxes when it misses. A mineshaft's pieces lie next to their
	// neighbours in the list, so most runs are skipped whole; the array of
	// boxes (24 bytes a piece, hundreds of pieces, past the 4 KB data cache)
	// was read through on every query. Only X and Z: nearly every run that
	// overlaps a query there overlaps it in height too (95%), and the height
	// of the runs was kept up to date for nothing.
	std::int32_t *groups = nullptr;
	static constexpr std::size_t kGroup = 8;
};
PieceBoxCache g_pieceBoxes;

void growPieceBoxes(PieceBoxCache &c, std::size_t n)
{
	std::size_t capacity = c.capacity < 64 ? 64 : c.capacity * 2;
	while (capacity < n)
		capacity *= 2;
	std::int32_t *boxes = new std::int32_t[capacity * 6];
	std::int32_t *groups = new std::int32_t[capacity / PieceBoxCache::kGroup * 4];
	if (c.count > 0)
	{
		std::memcpy(boxes, c.boxes, c.count * 6 * sizeof(std::int32_t));
		std::memcpy(groups, c.groups,
			(c.count + PieceBoxCache::kGroup - 1) / PieceBoxCache::kGroup * 4 * sizeof(std::int32_t));
	}
	delete[] c.boxes;
	delete[] c.groups;
	c.boxes = boxes;
	c.groups = groups;
	c.capacity = capacity;
}

// The pieces added to the vector since the last query (nearly always one).
void appendPieceBoxes(PieceBoxCache &c, const std::vector<StructureComponent *> &components)
{
	const std::size_t n = components.size();
	if (n > c.capacity)
		growPieceBoxes(c, n);
	for (std::size_t i = c.count; i < n; ++i)
	{
		// Never intersects: min above max on every axis.
		std::int32_t minX = 0x7FFFFFFF, minY = 0x7FFFFFFF, minZ = 0x7FFFFFFF;
		std::int32_t maxX = -0x7FFFFFFF, maxY = -0x7FFFFFFF, maxZ = -0x7FFFFFFF;
		const StructureComponent *piece = components[i];
		if (piece != nullptr && piece->getBoundingBox() != nullptr)
		{
			const StructureBoundingBox &b = *piece->getBoundingBox();
			minX = b.minX; minY = b.minY; minZ = b.minZ;
			maxX = b.maxX; maxY = b.maxY; maxZ = b.maxZ;
		}
		std::int32_t *box = c.boxes + i * 6;
		box[0] = minX; box[1] = minY; box[2] = minZ;
		box[3] = maxX; box[4] = maxY; box[5] = maxZ;
		// The first box of a run starts its extent; the others widen it.
		std::int32_t *u = c.groups + i / PieceBoxCache::kGroup * 4;
		if (i % PieceBoxCache::kGroup == 0)
		{
			u[0] = minX; u[1] = minZ; u[2] = maxX; u[3] = maxZ;
		}
		else
		{
			if (minX < u[0]) u[0] = minX;
			if (minZ < u[1]) u[1] = minZ;
			if (maxX > u[2]) u[2] = maxX;
			if (maxZ > u[3]) u[3] = maxZ;
		}
	}
	c.count = n;
	c.last = components[n - 1];
}

// The cache brought up to the vector: another layout, or (never seen) a
// vector that lost pieces, starts it again.
inline PieceBoxCache &pieceBoxesFor(const std::vector<StructureComponent *> &components)
{
	PieceBoxCache &c = g_pieceBoxes;
	const std::size_t n = components.size();
	if (c.epoch != StructureComponent::layoutEpoch || c.count > n || (c.count > 0 && components[c.count - 1] != c.last))
	{
		c.epoch = StructureComponent::layoutEpoch;
		c.count = 0;
		c.lastHit = 0;
	}
	if (c.count < n)
		appendPieceBoxes(c, components);
	return c;
}

// StructureBoundingBox::intersectsWith(), on a cached box.
inline bool boxIntersects(const std::int32_t *b, const StructureBoundingBox &q)
{
	return b[3] >= q.minX && b[0] <= q.maxX && b[5] >= q.minZ && b[2] <= q.maxZ && b[4] >= q.minY && b[1] <= q.maxY;
}

// A box intersecting the query lies inside its run's extent, so the extent
// intersects it too: a run whose extent misses has no hit in it.
inline bool runMisses(const std::int32_t *g, const StructureBoundingBox &q)
{
	return g[2] < q.minX || g[0] > q.maxX || g[3] < q.minZ || g[1] > q.maxZ;
}
}
#endif

StructureComponent *StructureComponent::findIntersecting(
	const std::vector<StructureComponent *> &components,
	const StructureBoundingBox &bounds)
{
#if PLATFORM_DSI
	PieceBoxCache &c = pieceBoxesFor(components);
	const std::size_t n = c.count;
	// Runs are walked in order, so the first piece found is still the first
	// in the list.
	const std::int32_t *g = c.groups;
	for (std::size_t first = 0; first < n; first += PieceBoxCache::kGroup, g += 4)
	{
		if (runMisses(g, bounds))
			continue;
		const std::size_t end = first + PieceBoxCache::kGroup < n ? first + PieceBoxCache::kGroup : n;
		const std::int32_t *b = c.boxes + first * 6;
		for (std::size_t i = first; i < end; ++i, b += 6)
		{
			if (boxIntersects(b, bounds))
				return components[i];
		}
	}
	return nullptr;
#else
	for (StructureComponent *component : components)
	{
		if (component != nullptr && component->getBoundingBox() != nullptr &&
		    component->getBoundingBox()->intersectsWith(bounds))
			return component;
	}
	return nullptr;
#endif
}

bool StructureComponent::anyIntersecting(
	const std::vector<StructureComponent *> &components,
	const StructureBoundingBox &bounds)
{
#if PLATFORM_DSI
	PieceBoxCache &c = pieceBoxesFor(components);
	const std::size_t n = c.count;
	if (n == 0)
		return false;
	// Any hit will do, so the likely ones go first. The piece the last query
	// hit: a corridor that did not fit is tried again shorter, from the same
	// place, and a piece's next exits look next to the last one.
	if (c.lastHit < n && boxIntersects(c.boxes + c.lastHit * 6, bounds))
		return true;
	// Then the newest runs: a piece is placed next to its parent, which was
	// added a few pieces before, and the depth-first layout keeps a branch's
	// pieces together at the end of the list.
	std::size_t first = (n - 1) / PieceBoxCache::kGroup * PieceBoxCache::kGroup;
	const std::int32_t *g = c.groups + first / PieceBoxCache::kGroup * 4;
	for (;; first -= PieceBoxCache::kGroup, g -= 4)
	{
		if (!runMisses(g, bounds))
		{
			const std::size_t end = first + PieceBoxCache::kGroup < n ? first + PieceBoxCache::kGroup : n;
			const std::int32_t *b = c.boxes + end * 6;
			for (std::size_t i = end; i-- > first;)
			{
				b -= 6;
				if (boxIntersects(b, bounds))
				{
					c.lastHit = i;
					return true;
				}
			}
		}
		if (first == 0)
			return false;
	}
#else
	return findIntersecting(components, bounds) != nullptr;
#endif
}

ChunkPosition *StructureComponent::getCenter() const
{
	if (!boundingBox)
		return nullptr;
	return new ChunkPosition(boundingBox->getCenterX(), boundingBox->getCenterY(), boundingBox->getCenterZ());
}

bool StructureComponent::isLiquidInStructureBoundingBox(
	World *world, const StructureBoundingBox &chunkBounds) const
{
	if (world == nullptr || !boundingBox)
		return false;

	const int_t minX = std::max(JavaArithmetic::intSub(boundingBox->minX, 1), chunkBounds.minX);
	const int_t minY = std::max(JavaArithmetic::intSub(boundingBox->minY, 1), chunkBounds.minY);
	const int_t minZ = std::max(JavaArithmetic::intSub(boundingBox->minZ, 1), chunkBounds.minZ);
	const int_t maxX = std::min(JavaArithmetic::intAdd(boundingBox->maxX, 1), chunkBounds.maxX);
	const int_t maxY = std::min(JavaArithmetic::intAdd(boundingBox->maxY, 1), chunkBounds.maxY);
	const int_t maxZ = std::min(JavaArithmetic::intAdd(boundingBox->maxZ, 1), chunkBounds.maxZ);

	// One bit an id instead of blocksList + the virtual Material::getIsLiquid()
	// per read: ~5300 reads for a 59-corridor mineshaft (lab_mineTest). The
	// registry is fixed once the blocks exist, so the table is built once.
	static std::uint8_t s_liquidBits[(Block::BLOCK_REGISTRY_SIZE + 7) / 8];
	static bool s_liquidBitsReady = false;
	if (!s_liquidBitsReady)
	{
		for (int_t id = 1; id < Block::BLOCK_REGISTRY_SIZE; ++id)
		{
			const Block *block = Block::blocksList[id];
			if (block != nullptr && block->blockMaterial->getIsLiquid())
				s_liquidBits[id >> 3] |= static_cast<std::uint8_t>(1u << (id & 7));
		}
		s_liquidBitsReady = true;
	}
	auto isLiquid = [world](int_t x, int_t y, int_t z)
	{
		const std::uint32_t blockId = static_cast<std::uint32_t>(world->getBlockId(x, y, z));
		return blockId < static_cast<std::uint32_t>(Block::BLOCK_REGISTRY_SIZE) &&
		       (s_liquidBits[blockId >> 3] >> (blockId & 7) & 1u) != 0;
	};

	// The six faces read a section at a time (World::populationBoxHasIdIn()):
	// a packed section whose palette holds no liquid is passed whole, the
	// others read straight from their cells -- the per-cell getBlockId() calls
	// below were ~80 instructions each, 14% of placing a mineshaft (lab). The
	// answer is the same, whatever order the cells are read in; outside a
	// population pass, or for an empty range, the cell by cell loops.
	if (minX <= maxX && minY <= maxY && minZ <= maxZ)
	{
		static bool s_noLiquid[256];
		static bool s_noLiquidReady = false;
		if (!s_noLiquidReady)
		{
			for (int_t id = 0; id < 256; ++id)
				s_noLiquid[id] = !(id < Block::BLOCK_REGISTRY_SIZE && (s_liquidBits[id >> 3] >> (id & 7) & 1u) != 0);
			s_noLiquidReady = true;
		}
		const int_t faces[6][6] = {
			{minX, minY, minZ, maxX, minY, maxZ}, {minX, maxY, minZ, maxX, maxY, maxZ},
			{minX, minY, minZ, maxX, maxY, minZ}, {minX, minY, maxZ, maxX, maxY, maxZ},
			{minX, minY, minZ, minX, maxY, maxZ}, {maxX, minY, minZ, maxX, maxY, maxZ}};
		bool answered = true;
		for (const auto &f : faces)
		{
			const int found = world->populationBoxHasIdIn(f[0], f[1], f[2], f[3], f[4], f[5],
				s_liquidBits, Block::BLOCK_REGISTRY_SIZE, s_noLiquid);
			if (found > 0)
				return true;
			if (found < 0)
			{
				answered = false;
				break;
			}
		}
		if (answered)
			return false;
	}

	for (int_t x = minX; x <= maxX; ++x)
	{
		for (int_t z = minZ; z <= maxZ; ++z)
		{
			if (isLiquid(x, minY, z) || isLiquid(x, maxY, z))
				return true;
		}
	}

	for (int_t x = minX; x <= maxX; ++x)
	{
		for (int_t y = minY; y <= maxY; ++y)
		{
			if (isLiquid(x, y, minZ) || isLiquid(x, y, maxZ))
				return true;
		}
	}

	for (int_t z = minZ; z <= maxZ; ++z)
	{
		for (int_t y = minY; y <= maxY; ++y)
		{
			if (isLiquid(minX, y, z) || isLiquid(maxX, y, z))
				return true;
		}
	}

	return false;
}

int_t StructureComponent::getXWithOffset(int_t x, int_t z) const
{
	if (!boundingBox)
		return x;
	switch (coordBaseMode)
	{
	case 0:
	case 2:
		return JavaArithmetic::intAdd(boundingBox->minX, x);
	case 1:
		return JavaArithmetic::intSub(boundingBox->maxX, z);
	case 3:
		return JavaArithmetic::intAdd(boundingBox->minX, z);
	default:
		return x;
	}
}

int_t StructureComponent::getYWithOffset(int_t y) const
{
	return coordBaseMode == -1 || !boundingBox ? y : JavaArithmetic::intAdd(y, boundingBox->minY);
}

int_t StructureComponent::getZWithOffset(int_t x, int_t z) const
{
	if (!boundingBox)
		return z;
	switch (coordBaseMode)
	{
	case 0:
		return JavaArithmetic::intAdd(boundingBox->minZ, z);
	case 1:
	case 3:
		return JavaArithmetic::intAdd(boundingBox->minZ, x);
	case 2:
		return JavaArithmetic::intSub(boundingBox->maxZ, z);
	default:
		return z;
	}
}

int_t StructureComponent::getMetadataWithOffset(int_t blockId, int_t metadata) const
{
	if (Block::rail != nullptr && blockId == Block::rail->blockID)
	{
		if (coordBaseMode == 1 || coordBaseMode == 3)
			return metadata == 1 ? 0 : 1;
	}
	else if ((Block::doorWood != nullptr && blockId == Block::doorWood->blockID) ||
	         (Block::doorSteel != nullptr && blockId == Block::doorSteel->blockID))
	{
		if (coordBaseMode == 0)
		{
			if (metadata == 0) return 2;
			if (metadata == 2) return 0;
		}
		else if (coordBaseMode == 1)
		{
			return (metadata + 1) & 3;
		}
		else if (coordBaseMode == 3)
		{
			return (metadata + 3) & 3;
		}
	}
	else
	{
		const bool isStairs =
			(Block::stairCompactCobblestone != nullptr && blockId == Block::stairCompactCobblestone->blockID) ||
			(Block::stairCompactPlanks != nullptr && blockId == Block::stairCompactPlanks->blockID) ||
			blockId == 109 || blockId == 114;
		if (isStairs)
		{
			if (coordBaseMode == 0)
			{
				if (metadata == 2) return 3;
				if (metadata == 3) return 2;
			}
			else if (coordBaseMode == 1)
			{
				if (metadata == 0) return 2;
				if (metadata == 1) return 3;
				if (metadata == 2) return 0;
				if (metadata == 3) return 1;
			}
			else if (coordBaseMode == 3)
			{
				if (metadata == 0) return 2;
				if (metadata == 1) return 3;
				if (metadata == 2) return 1;
				if (metadata == 3) return 0;
			}
		}
		else if (Block::ladder != nullptr && blockId == Block::ladder->blockID)
		{
			if (coordBaseMode == 0)
			{
				if (metadata == 2) return 3;
				if (metadata == 3) return 2;
			}
			else if (coordBaseMode == 1)
			{
				if (metadata == 2) return 4;
				if (metadata == 3) return 5;
				if (metadata == 4) return 2;
				if (metadata == 5) return 3;
			}
			else if (coordBaseMode == 3)
			{
				if (metadata == 2) return 5;
				if (metadata == 3) return 4;
				if (metadata == 4) return 2;
				if (metadata == 5) return 3;
			}
		}
		else if (Block::button != nullptr && blockId == Block::button->blockID)
		{
			if (coordBaseMode == 0)
			{
				if (metadata == 3) return 4;
				if (metadata == 4) return 3;
			}
			else if (coordBaseMode == 1)
			{
				if (metadata == 3) return 1;
				if (metadata == 4) return 2;
				if (metadata == 2) return 3;
				if (metadata == 1) return 4;
			}
			else if (coordBaseMode == 3)
			{
				if (metadata == 3) return 2;
				if (metadata == 4) return 1;
				if (metadata == 2) return 3;
				if (metadata == 1) return 4;
			}
		}
	}

	return metadata;
}

namespace
{
// getXWithOffset(), getYWithOffset() and getZWithOffset() of one piece, its
// box and mode read once for a whole fill instead of in every call.
struct PieceFrame
{
	bool box = false;
	int_t mode = -1;
	int_t minX = 0, maxX = 0, minY = 0, minZ = 0, maxZ = 0;

	PieceFrame(const PieceBox &b, int_t coordBaseMode)
	{
		if (b)
		{
			box = true;
			mode = coordBaseMode;
			minX = b->minX;
			maxX = b->maxX;
			minY = b->minY;
			minZ = b->minZ;
			maxZ = b->maxZ;
		}
	}
	int_t worldX(int_t x, int_t z) const
	{
		if (!box)
			return x;
		switch (mode)
		{
		case 0:
		case 2:
			return JavaArithmetic::intAdd(minX, x);
		case 1:
			return JavaArithmetic::intSub(maxX, z);
		case 3:
			return JavaArithmetic::intAdd(minX, z);
		default:
			return x;
		}
	}
	int_t worldY(int_t y) const
	{
		return mode == -1 || !box ? y : JavaArithmetic::intAdd(y, minY);
	}
	int_t worldZ(int_t x, int_t z) const
	{
		if (!box)
			return z;
		switch (mode)
		{
		case 0:
			return JavaArithmetic::intAdd(minZ, z);
		case 1:
		case 3:
			return JavaArithmetic::intAdd(minZ, x);
		case 2:
			return JavaArithmetic::intSub(maxZ, z);
		default:
			return z;
		}
	}
};

inline bool insideXZ(const StructureBoundingBox &b, int_t x, int_t z)
{
	return x >= b.minX && x <= b.maxX && z >= b.minZ && z <= b.maxZ;
}
inline bool insideY(const StructureBoundingBox &b, int_t y)
{
	return y >= b.minY && y <= b.maxY;
}

// Where a fill's cells are, without PieceFrame's per-cell mode switch: a
// cell's world column is (rowX(x) + stepXz * z, rowZ(x) + stepZz * z), the
// steps 0, 1 or -1, in the same wrapping arithmetic as the frame's adds. The
// piece's x runs forward along one world axis (base bx) and its z along the
// other (base bz, backward in modes 1 and 2), so the cells inside chunkBounds
// are the rectangle [xa, xb] x [za, zb] of the piece's own coordinates. That
// holds when the ten values involved are within 2^29 of zero (no add can
// wrap); otherwise check is set, the ranges are the fill's own and every
// cell is tested as before. Either way the cells come in the same order.
#if defined(DSI_NTR_BUILD)
#define PIECE_CLIP_SMALL // the DS build is -Os already
#else
#define PIECE_CLIP_SMALL __attribute__((optimize("Os")))
#endif
struct PieceClip
{
	bool check;
	int_t xa, xb, za, zb;
	std::uint32_t baseX, baseZ;
	int_t stepXx, stepXz, stepZx, stepZz;

	std::uint32_t rowX(int_t x) const { return baseX + static_cast<std::uint32_t>(stepXx) * static_cast<std::uint32_t>(x); }
	std::uint32_t rowZ(int_t x) const { return baseZ + static_cast<std::uint32_t>(stepZx) * static_cast<std::uint32_t>(x); }

	// Out of line, once for the three fills, and without a branch per mode
	// (code the DS keeps in RAM); for size on the DSi too, as a fill calls it
	// once.
	__attribute__((noinline)) PIECE_CLIP_SMALL PieceClip(const PieceFrame &f, const StructureBoundingBox &cb, int_t minX, int_t maxX,
		int_t minZ, int_t maxZ)
		: xa(minX), xb(maxX), za(minZ), zb(maxZ)
	{
		// Mode 0: X = minX + x, Z = minZ + z. 1: X = maxX - z, Z = minZ + x.
		// 2: X = minX + x, Z = maxZ - z. 3: X = minX + z, Z = minZ + x.
		// Anything else: X = x, Z = z. Per mode, a nibble picks bx and bz
		// from the frame's values below; bits pick swap (x runs along world
		// Z) and back (z runs backward).
		const int_t mode = f.box ? f.mode : -1;
		const unsigned m = static_cast<unsigned>(mode) <= 3u ? static_cast<unsigned>(mode) : 4u;
		const int_t v[6] = {f.minX, f.maxX, f.minZ, f.maxZ, 0, 0};
		const int_t bx = v[(0x42020u >> (m * 4)) & 15u];
		const int_t bz = v[(0x40312u >> (m * 4)) & 15u];
		const bool swap = ((0x0Au >> m) & 1u) != 0;
		const bool back = ((0x06u >> m) & 1u) != 0;
		const int_t sz = back ? -1 : 1;
		baseX = static_cast<std::uint32_t>(swap ? bz : bx);
		baseZ = static_cast<std::uint32_t>(swap ? bx : bz);
		stepXx = swap ? 0 : 1;
		stepXz = swap ? sz : 0;
		stepZx = swap ? 1 : 0;
		stepZz = swap ? 0 : sz;
		const unsigned k = 1u << 29;
		check = (((unsigned)bx + k) | ((unsigned)bz + k) | ((unsigned)cb.minX + k) | ((unsigned)cb.maxX + k) |
			((unsigned)cb.minZ + k) | ((unsigned)cb.maxZ + k) | ((unsigned)minX + k) | ((unsigned)maxX + k) |
			((unsigned)minZ + k) | ((unsigned)maxZ + k)) >= 2u * k;
		if (check)
			return;
		const int_t loA = swap ? cb.minZ : cb.minX, hiA = swap ? cb.maxZ : cb.maxX; // x's world axis
		const int_t loB = swap ? cb.minX : cb.minZ, hiB = swap ? cb.maxX : cb.maxZ; // z's world axis
		xa = std::max(xa, loA - bx);
		xb = std::min(xb, hiA - bx);
		za = std::max(za, back ? bz - hiB : loB - bz);
		zb = std::min(zb, back ? bz - loB : hiB - bz);
	}
};

// roll > chance for the roll nextFloat() would return, from the next(24)
// it is made of: that float is n * 2^-24 exactly and chance * 2^24 is exact
// too (a power-of-two scale), so for the integer n the test is
// n > floor(chance * 2^24), one integer compare a cell instead of an
// int-to-float conversion and a soft-float compare.
inline int_t rollSkipThreshold(float chance)
{
	const float scaled = chance * 16777216.0f;
	if (!(scaled < 16777216.0f))
		return 16777216; // never above (NaN included: no roll is above it)
	if (scaled < 0.0f)
		return -1; // always above
	return static_cast<int_t>(scaled);
}
}

void StructureComponent::placeBlockAtCurrentPosition(
	World *world, int_t blockId, int_t metadata,
	int_t x, int_t y, int_t z, const StructureBoundingBox &chunkBounds) const
{
	const int_t worldX = getXWithOffset(x, z);
	const int_t worldY = getYWithOffset(y);
	const int_t worldZ = getZWithOffset(x, z);
	if (chunkBounds.isVecInside(worldX, worldY, worldZ))
		world->setBlockAndMetadata(worldX, worldY, worldZ, blockId, metadata);
}

int_t StructureComponent::getBlockIdAtCurrentPosition(
	World *world, int_t x, int_t y, int_t z,
	const StructureBoundingBox &chunkBounds) const
{
	const int_t worldX = getXWithOffset(x, z);
	const int_t worldY = getYWithOffset(y);
	const int_t worldZ = getZWithOffset(x, z);
	return chunkBounds.isVecInside(worldX, worldY, worldZ)
		? world->getBlockId(worldX, worldY, worldZ)
		: 0;
}

void StructureComponent::fillWithBlocks(
	World *world, const StructureBoundingBox &chunkBounds,
	int_t minX, int_t minY, int_t minZ,
	int_t maxX, int_t maxY, int_t maxZ,
	int_t boundaryBlockId, int_t insideBlockId, int_t replace) const
{
	// A cell outside chunkBounds reads as air and is not written: only the
	// cells inside do anything, in the same order. PieceClip gives them
	// without the frame's transform and the bounds test of every cell of the
	// fill: those were ~45% of a mineshaft corridor's fills and ~60
	// instructions a cell outside (lab).
	const PieceFrame frame(boundingBox, coordBaseMode);
	const PieceClip clip(frame, chunkBounds, minX, maxX, minZ, maxZ);
	for (int_t y = minY; y <= maxY; ++y)
	{
		const int_t worldY = frame.worldY(y);
		if (!insideY(chunkBounds, worldY))
			continue;
		const bool layerBoundary = y == minY || y == maxY;
		for (int_t x = clip.xa; x <= clip.xb; ++x)
		{
			const bool rowBoundary = layerBoundary || x == minX || x == maxX;
			std::uint32_t wx = clip.rowX(x) + static_cast<std::uint32_t>(clip.stepXz) * static_cast<std::uint32_t>(clip.za);
			std::uint32_t wz = clip.rowZ(x) + static_cast<std::uint32_t>(clip.stepZz) * static_cast<std::uint32_t>(clip.za);
			for (int_t z = clip.za; z <= clip.zb; ++z, wx += clip.stepXz, wz += clip.stepZz)
			{
				const int_t worldX = static_cast<int_t>(wx), worldZ = static_cast<int_t>(wz);
				if (clip.check && !insideXZ(chunkBounds, worldX, worldZ))
					continue;
				if (replace != kFillAll && (world->getBlockId(worldX, worldY, worldZ) == 0) == (replace == kFillNonAir))
					continue;
				const bool boundary = rowBoundary || z == minZ || z == maxZ;
				world->setBlockAndMetadata(worldX, worldY, worldZ, boundary ? boundaryBlockId : insideBlockId, 0);
			}
		}
	}
}

void StructureComponent::fillWithRandomizedBlocks(
	World *world, const StructureBoundingBox &chunkBounds,
	int_t minX, int_t minY, int_t minZ,
	int_t maxX, int_t maxY, int_t maxZ,
	bool onlyReplaceNonAir, Random &random,
	StructurePieceBlockSelector &selector) const
{
	// The selector draws its randoms for every cell it is asked about: a cell
	// outside chunkBounds still asks it unless onlyReplaceNonAir (where such
	// a cell reads as air and is passed), and is then not written, as before.
	const PieceFrame frame(boundingBox, coordBaseMode);
	for (int_t y = minY; y <= maxY; ++y)
	{
		const int_t worldY = frame.worldY(y);
		const bool layerInside = insideY(chunkBounds, worldY);
		if (onlyReplaceNonAir && !layerInside)
			continue;
		for (int_t x = minX; x <= maxX; ++x)
		{
			for (int_t z = minZ; z <= maxZ; ++z)
			{
				const int_t worldX = frame.worldX(x, z);
				const int_t worldZ = frame.worldZ(x, z);
				const bool inside = layerInside && insideXZ(chunkBounds, worldX, worldZ);
				if (onlyReplaceNonAir && (!inside || world->getBlockId(worldX, worldY, worldZ) == 0))
					continue;
				const bool boundary = y == minY || y == maxY || x == minX || x == maxX || z == minZ || z == maxZ;
				selector.selectBlocks(random, x, y, z, boundary);
				if (inside)
					world->setBlockAndMetadata(worldX, worldY, worldZ, selector.getSelectedBlockId(),
						selector.getSelectedBlockMetaData());
			}
		}
	}
}

void StructureComponent::randomlyFillWithBlocks(
	World *world, const StructureBoundingBox &chunkBounds,
	Random &random, float chance,
	int_t minX, int_t minY, int_t minZ,
	int_t maxX, int_t maxY, int_t maxZ,
	int_t boundaryBlockId, int_t insideBlockId, bool onlyReplaceNonAir) const
{
	// Every cell still draws its float (the sequence stays the same); a cell
	// outside chunkBounds then does nothing, as before. The draw is next(24),
	// the float's own integer, compared with rollSkipThreshold(), and the
	// cells outside are known from the clip without their transform: the
	// int-to-float conversion, the soft-float compare and the frame's mode
	// switch were most of the ~90 instructions a cell (lab).
	const PieceFrame frame(boundingBox, coordBaseMode);
	const PieceClip clip(frame, chunkBounds, minX, maxX, minZ, maxZ);
	const int_t skipAbove = rollSkipThreshold(chance);
	for (int_t y = minY; y <= maxY; ++y)
	{
		const int_t worldY = frame.worldY(y);
		const bool layerInside = insideY(chunkBounds, worldY);
		const bool layerBoundary = y == minY || y == maxY;
		for (int_t x = minX; x <= maxX; ++x)
		{
			const bool rowInside = layerInside && x >= clip.xa && x <= clip.xb;
			const bool rowBoundary = layerBoundary || x == minX || x == maxX;
			const std::uint32_t rowX = clip.rowX(x), rowZ = clip.rowZ(x);
			for (int_t z = minZ; z <= maxZ; ++z)
			{
				const int_t roll = random.next(24);
				if (!rowInside || z < clip.za || z > clip.zb || roll > skipAbove)
					continue;
				const int_t worldX = static_cast<int_t>(rowX + static_cast<std::uint32_t>(clip.stepXz) * static_cast<std::uint32_t>(z));
				const int_t worldZ = static_cast<int_t>(rowZ + static_cast<std::uint32_t>(clip.stepZz) * static_cast<std::uint32_t>(z));
				if (clip.check && !insideXZ(chunkBounds, worldX, worldZ))
					continue;
				if (onlyReplaceNonAir && world->getBlockId(worldX, worldY, worldZ) == 0)
					continue;
				const bool boundary = rowBoundary || z == minZ || z == maxZ;
				world->setBlockAndMetadata(worldX, worldY, worldZ, boundary ? boundaryBlockId : insideBlockId, 0);
			}
		}
	}
}

void StructureComponent::randomlyPlaceBlock(
	World *world, const StructureBoundingBox &chunkBounds,
	Random &random, float chance,
	int_t x, int_t y, int_t z, int_t blockId, int_t metadata) const
{
	if (random.nextFloat() < chance)
		placeBlockAtCurrentPosition(world, blockId, metadata, x, y, z, chunkBounds);
}

void StructureComponent::randomlyRareFillWithBlocks(
	World *world, const StructureBoundingBox &chunkBounds,
	int_t minX, int_t minY, int_t minZ,
	int_t maxX, int_t maxY, int_t maxZ,
	int_t blockId, bool onlyReplaceNonAir) const
{
	const float sizeX = static_cast<float>(maxX - minX + 1);
	const float sizeY = static_cast<float>(maxY - minY + 1);
	const float sizeZ = static_cast<float>(maxZ - minZ + 1);
	const float centerX = static_cast<float>(minX) + sizeX / 2.0f;
	const float centerZ = static_cast<float>(minZ) + sizeZ / 2.0f;

	// The same float operations on the same values, each done once: z's
	// square for each z, x's for each (y, x), then (x^2 + y^2) + z^2 against
	// 1.05 per cell -- before, two divisions and three products a cell, for
	// every cell of the room's box, inside chunkBounds or not (a mineshaft
	// room's dome was ~180000 instructions of software float, lab). A cell
	// outside chunkBounds reads as air and is not written: skipped first.
	constexpr int_t kMaxSpan = 64;
	const int_t spanZ = maxZ - minZ + 1;
	if (spanZ > 0 && spanZ <= kMaxSpan)
	{
		float squareZ[kMaxSpan];
		for (int_t z = minZ; z <= maxZ; ++z)
		{
			const float normalizedZ = (static_cast<float>(z) - centerZ) / (sizeZ * 0.5f);
			squareZ[z - minZ] = normalizedZ * normalizedZ;
		}
		const PieceFrame frame(boundingBox, coordBaseMode);
		for (int_t y = minY; y <= maxY; ++y)
		{
			const int_t worldY = frame.worldY(y);
			if (!insideY(chunkBounds, worldY))
				continue;
			const float normalizedY = static_cast<float>(y - minY) / sizeY;
			const float squareY = normalizedY * normalizedY;
			for (int_t x = minX; x <= maxX; ++x)
			{
				bool haveSquareXY = false;
				float squareXY = 0.0f;
				for (int_t z = minZ; z <= maxZ; ++z)
				{
					const int_t worldX = frame.worldX(x, z);
					const int_t worldZ = frame.worldZ(x, z);
					if (!insideXZ(chunkBounds, worldX, worldZ))
						continue;
					if (onlyReplaceNonAir && world->getBlockId(worldX, worldY, worldZ) == 0)
						continue;
					if (!haveSquareXY)
					{
						const float normalizedX = (static_cast<float>(x) - centerX) / (sizeX * 0.5f);
						squareXY = normalizedX * normalizedX + squareY;
						haveSquareXY = true;
					}
					if (squareXY + squareZ[z - minZ] <= 1.05f)
						world->setBlockAndMetadata(worldX, worldY, worldZ, blockId, 0);
				}
			}
		}
		return;
	}

	for (int_t y = minY; y <= maxY; ++y)
	{
		const float normalizedY = static_cast<float>(y - minY) / sizeY;
		for (int_t x = minX; x <= maxX; ++x)
		{
			const float normalizedX = (static_cast<float>(x) - centerX) / (sizeX * 0.5f);
			for (int_t z = minZ; z <= maxZ; ++z)
			{
				const float normalizedZ = (static_cast<float>(z) - centerZ) / (sizeZ * 0.5f);
				if (onlyReplaceNonAir && getBlockIdAtCurrentPosition(world, x, y, z, chunkBounds) == 0)
					continue;
				const float distance = normalizedX * normalizedX + normalizedY * normalizedY + normalizedZ * normalizedZ;
				if (distance <= 1.05f)
					placeBlockAtCurrentPosition(world, blockId, 0, x, y, z, chunkBounds);
			}
		}
	}
}

void StructureComponent::clearCurrentPositionBlocksUpwards(
	World *world, int_t x, int_t y, int_t z,
	const StructureBoundingBox &chunkBounds) const
{
	const int_t worldX = getXWithOffset(x, z);
	int_t worldY = getYWithOffset(y);
	const int_t worldZ = getZWithOffset(x, z);
	if (!chunkBounds.isVecInside(worldX, worldY, worldZ))
		return;

	while (!world->isAirBlock(worldX, worldY, worldZ) && worldY < 255)
	{
		world->setBlockAndMetadata(worldX, worldY, worldZ, 0, 0);
		++worldY;
	}
}

void StructureComponent::fillCurrentPositionBlocksDownwards(
	World *world, int_t blockId, int_t metadata,
	int_t x, int_t y, int_t z, const StructureBoundingBox &chunkBounds) const
{
	const int_t worldX = getXWithOffset(x, z);
	int_t worldY = getYWithOffset(y);
	const int_t worldZ = getZWithOffset(x, z);
	if (!chunkBounds.isVecInside(worldX, worldY, worldZ))
		return;

	while ((world->isAirBlock(worldX, worldY, worldZ) ||
	        world->getBlockMaterial(worldX, worldY, worldZ)->getIsLiquid()) && worldY > 1)
	{
		world->setBlockAndMetadata(worldX, worldY, worldZ, blockId, metadata);
		--worldY;
	}
}

void StructureComponent::createTreasureChestAtCurrentPosition(
	World *world, const StructureBoundingBox &chunkBounds, Random &random,
	int_t x, int_t y, int_t z,
	const std::vector<StructurePieceTreasure> &loot, int_t rolls) const
{
	const int_t worldX = getXWithOffset(x, z);
	const int_t worldY = getYWithOffset(y);
	const int_t worldZ = getZWithOffset(x, z);
	if (!chunkBounds.isVecInside(worldX, worldY, worldZ) ||
	    world->getBlockId(worldX, worldY, worldZ) == Block::chest->blockID)
		return;

	world->setBlockWithNotify(worldX, worldY, worldZ, Block::chest->blockID);
	TileEntityChest *chest = dynamic_cast<TileEntityChest *>(world->getBlockTileEntity(worldX, worldY, worldZ));
	if (chest != nullptr)
		fillTreasureChestWithLoot(random, loot, chest, rolls);
}

void StructureComponent::fillTreasureChestWithLoot(
	Random &random, const std::vector<StructurePieceTreasure> &loot,
	TileEntityChest *chest, int_t rolls)
{
	std::vector<WeightedRandomChoice *> choices;
	choices.reserve(loot.size());
	for (const StructurePieceTreasure &entry : loot)
		choices.push_back(const_cast<StructurePieceTreasure *>(&entry));

	for (int_t roll = 0; roll < rolls; ++roll)
	{
		auto *entry = dynamic_cast<StructurePieceTreasure *>(WeightedRandom::getRandomItem(random, choices));
		if (entry == nullptr)
			continue;
		const int_t count = entry->minItemStack + random.nextInt(entry->maxItemStack - entry->minItemStack + 1);
		if (entry->itemID >= 0 && entry->itemID < Item::ITEM_LIST_SIZE && Item::itemsList[entry->itemID] != nullptr &&
		    Item::itemsList[entry->itemID]->getItemStackLimit() >= count)
		{
			chest->setInventorySlotContents(random.nextInt(chest->getSizeInventory()),
			                                new ItemStack(entry->itemID, count, entry->itemMetadata));
		}
		else
		{
			for (int_t item = 0; item < count; ++item)
			{
				chest->setInventorySlotContents(random.nextInt(chest->getSizeInventory()),
				                                new ItemStack(entry->itemID, 1, entry->itemMetadata));
			}
		}
	}
}

void StructureComponent::placeDoorAtCurrentPosition(
	World *world, const StructureBoundingBox &chunkBounds, Random &,
	int_t x, int_t y, int_t z, int_t direction) const
{
	const int_t worldX = getXWithOffset(x, z);
	const int_t worldY = getYWithOffset(y);
	const int_t worldZ = getZWithOffset(x, z);
	if (chunkBounds.isVecInside(worldX, worldY, worldZ))
		ItemDoor::placeDoorBlock(world, worldX, worldY, worldZ, direction, Block::doorWood);
}
