#include "ComponentMineshaftEntrance.h"

#include "Block.h"
#include "StructureBoundingBox.h"
#include "StructureMineshaftStart.h"
#include "World.h"
#include "java/Random.h"

namespace
{
constexpr int_t kMaxSteps = 64; // the masks' bits

// The column of step i (i blocks out from the room `r`) in lane `lane` across
// the tunnel: 0..2 the tunnel, -1 and 3 its walls. dir as the mineshaft's
// pieces (0 +z, 1 -x, 2 -z, 3 +x); `edge` is lane 0's x (dir 0, 2) or z
// (dir 1, 3) along the room's wall. The same columns as getXWithOffset() and
// getZWithOffset() give the finished piece (coordBaseMode = dir).
inline void columnAt(const StructureBoundingBox &r, int_t dir, int_t edge, int_t lane, int_t i,
                     int_t &x, int_t &z)
{
	switch (dir)
	{
	case 0: x = edge + lane; z = r.maxZ + 1 + i; break;
	case 2: x = edge + lane; z = r.minZ - 1 - i; break;
	case 1: x = r.minX - 1 - i; z = edge + lane; break;
	default: x = r.maxX + 1 + i; z = edge + lane; break;
	}
}

// Steps a..b's box: lanes 0..2, from step a's stair to 3 above step b's.
StructureBoundingBox stretch(const StructureBoundingBox &r, int_t dir, int_t edge, int_t base, int_t a, int_t b)
{
	int_t x0, z0, x1, z1;
	columnAt(r, dir, edge, 0, a, x0, z0);
	columnAt(r, dir, edge, 2, b, x1, z1);
	return StructureBoundingBox(x0 < x1 ? x0 : x1, base + a, z0 < z1 ? z0 : z1,
		x0 < x1 ? x1 : x0, base + b + 3, z0 < z1 ? z1 : z0);
}
} // namespace

ComponentMineshaftEntrance::ComponentMineshaftEntrance(int_t direction, const StructureBoundingBox &bounds,
	int_t stepCount, std::uint64_t frameBits, std::uint64_t torchBits)
	: StructureComponent(1), frames(frameBits), torches(torchBits), steps(static_cast<std::uint8_t>(stepCount))
{
	coordBaseMode = direction;
	boundingBox = PieceBox(bounds);
}

bool ComponentMineshaftEntrance::add(const StructureComponent &room,
	std::vector<StructureComponent *> &components, Random &random, MineSurface &surface)
{
	const StructureBoundingBox *r = room.getBoundingBox();
	if (r == nullptr)
		return false;
	// markAvailableHeight() moved every piece after anyIntersecting() last
	// cached their boxes: a new epoch reads them again.
	++StructureComponent::layoutEpoch;
	const int_t base = r->minY + 1; // the first stair stands on the room's floor
	// Per step: the lowest of the tunnel's 3 tops; each wall's top.
	std::uint8_t lowest[kMaxSteps], wallTop[kMaxSteps][2];
	const int_t first = random.nextInt(4);
	for (int_t turn = 0; turn < 4; ++turn)
	{
		const int_t dir = (first + turn) & 3;
		const bool wallAlongX = dir == 0 || dir == 2;
		const int_t wallLength = wallAlongX ? r->getXSize() : r->getZSize(); // 8..13
		const int_t edge = (wallAlongX ? r->minX : r->minZ) + random.nextInt(wallLength - 2);

		// Out and up until the stair is level with the ground over all 3
		// lanes, clear of the mine's other pieces: each 4 steps' box is
		// tested before their columns are read (the plans further out cost
		// most), so a blocked side stops at the piece in its way.
		int_t steps = 0;
		bool open = true;
		const int_t across = wallAlongX ? 1 : 0; // lanes along +x (dir 0, 2) or +z
		for (int_t i = 0; i < kMaxSteps && steps == 0; ++i)
		{
			if ((i & 3) == 0 &&
			    StructureComponent::anyIntersecting(components, stretch(*r, dir, edge, base, i, i + 3)))
			{
				open = false;
				break;
			}
			const int_t stair = base + i;
			int_t top[5], x, z;
			columnAt(*r, dir, edge, -1, i, x, z);
			surface.tops(x, z, across, 1 - across, 5, top);
			int_t high = top[1], low = top[1];
			for (int_t lane = 0; lane < 5; ++lane)
			{
				// A sea column holds water from h + 1 to 62: none of it may
				// sit beside or over the cut (stair + 1 .. stair + 3).
				if (top[lane] < 62 && top[lane] <= stair + 3)
					open = false;
				if (lane >= 2 && lane <= 3)
				{
					high = top[lane] > high ? top[lane] : high;
					low = top[lane] < low ? top[lane] : low;
				}
			}
			if (!open)
				break;
			lowest[i] = static_cast<std::uint8_t>(low);
			wallTop[i][0] = static_cast<std::uint8_t>(top[0]);
			wallTop[i][1] = static_cast<std::uint8_t>(top[4]);
			if (stair >= high)
				steps = i + 1;
		}
		if (!open || steps == 0)
			continue;

		// A frame every 4 steps down from the top, where its beam (3 over
		// the stair) is under the ground; midway between two a torch, the
		// topmost always and then 1 in 3, on the left wall and the right by
		// turns, where that wall is under the ground.
		std::uint64_t frames = 0, torches = 0;
		for (int_t i = steps - 5; i >= 1; i -= 4)
			if (base + i + 3 < lowest[i])
				frames |= std::uint64_t{1} << i;
		for (int_t i = steps - 7, k = 0; i >= 1; i -= 4, ++k)
			if ((k == 0 || random.nextInt(3) == 0) && base + i + 2 < wallTop[i][k & 1])
				torches |= std::uint64_t{1} << i;
		components.push_back(new ComponentMineshaftEntrance(dir, stretch(*r, dir, edge, base, 0, steps - 1),
			steps, frames, torches));
		return true;
	}
	return false;
}

bool ComponentMineshaftEntrance::addComponentParts(World *world, Random &,
	const StructureBoundingBox &chunkBounds)
{
	const StructureBoundingBox &b = *boundingBox;
	// The steps over the chunk: the tunnel runs along one axis.
	int_t from, to;
	switch (coordBaseMode)
	{
	case 0: from = chunkBounds.minZ - b.minZ; to = chunkBounds.maxZ - b.minZ; break;
	case 2: from = b.maxZ - chunkBounds.maxZ; to = b.maxZ - chunkBounds.minZ; break;
	case 1: from = b.maxX - chunkBounds.maxX; to = b.maxX - chunkBounds.minX; break;
	default: from = chunkBounds.minX - b.minX; to = chunkBounds.maxX - b.minX; break;
	}
	if (from < 0)
		from = 0;
	if (to > steps - 1)
		to = steps - 1;

	const int_t stairs = Block::stairCompactPlanks->blockID;
	const int_t stairMeta = getMetadataWithOffset(stairs, 3); // up towards the surface
	const int_t fence = Block::fence->blockID, planks = Block::planks->blockID;
	for (int_t i = from; i <= to; ++i)
	{
		// Local y: step i's stair is at i (the box starts at the first stair).
		const bool frame = (frames >> i & 1) != 0;
		for (int_t x = 0; x <= 2; ++x)
		{
			const int_t post = frame && x != 1 ? fence : 0;
			placeBlockAtCurrentPosition(world, stairs, stairMeta, x, i, i, chunkBounds);
			placeBlockAtCurrentPosition(world, post, 0, x, i + 1, i, chunkBounds);
			placeBlockAtCurrentPosition(world, post, 0, x, i + 2, i, chunkBounds);
			placeBlockAtCurrentPosition(world, frame ? planks : 0, 0, x, i + 3, i, chunkBounds);
		}
		if ((torches >> i & 1) != 0)
		{
			// add()'s turns: the topmost torch on the left wall (lane -1).
			const bool right = ((steps - 7 - i) >> 2 & 1) != 0;
			const int_t lane = right ? 2 : 0, wall = right ? 3 : -1;
			const int_t tx = getXWithOffset(lane, i), ty = getYWithOffset(i + 2), tz = getZWithOffset(lane, i);
			// Only on a wall that is there (a cave may have taken it).
			if (chunkBounds.isVecInside(tx, ty, tz) &&
			    world->isBlockNormalCubeDefault(getXWithOffset(wall, i), ty, getZWithOffset(wall, i), false))
			{
				// On the wall at local x -1 or 3: world -x / +x (coordBaseMode
				// 0, 2) or -z / +z (1, 3).
				const int_t torch = Block::torchWood->blockID;
				const int_t meta = (coordBaseMode & 1) != 0 ? (right ? 4 : 3) : (right ? 2 : 1);
				world->setBlockAndMetadata(tx, ty, tz, torch, meta);
				// onBlockAdded() turns a torch to its first solid side in the
				// order -x, +x, -z, +z: along x that is the next step up or
				// down, still stone here or in the next chunk, dug later.
				if (world->getBlockId(tx, ty, tz) == torch)
					world->setBlockMetadata(tx, ty, tz, meta);
			}
		}
	}
	return true;
}
