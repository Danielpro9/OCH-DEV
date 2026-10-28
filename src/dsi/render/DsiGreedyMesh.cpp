#include "dsi/render/DsiGreedyMesh.h"

#ifdef DSI_PLATFORM

#include <cstdint>

#include "platform/PlatformCompat.h"
#include "platform/PlatformTuning.h"

#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/BlockGrass.h"
#include "net/minecraft/src/BlockLeaves.h"
#include "net/minecraft/src/BlockMycelium.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/ChunkCache.h"
#include "net/minecraft/src/Config.h"
#include "net/minecraft/src/ConnectedTextures.h"
#include "net/minecraft/src/RenderBlocks.h"
#include "net/minecraft/src/Tessellator.h"
#include "dsi/render/DsiBlockRenderInfo.h"
#include "dsi/DsiEarlyInit.h"

namespace
{
// See DsiGreedyMesh.h's own comment on dsiGetTotalGreedyQuads()/
// dsiGetTotalGreedyFacesCovered() for why these exist and what they prove.
unsigned long g_dsiGreedyQuadCount = 0ul;
unsigned long g_dsiGreedyFacesCoveredCount = 0ul;
// Of g_dsiGreedyQuadCount, how many went out as tiled merges (own repeating
// tile texture, merge limit DSI_GREEDY_MAX_MERGE_TILED).
unsigned long g_dsiGreedyTiledQuadCount = 0ul;
// See dsi_set_greedy_max_merge_override()'s own comment (DsiGreedyMesh.h).
int g_dsiGreedyMaxMergeOverride = -1;

struct FaceKey
{
	int_t texture;
	int_t brightness;
	unsigned char red;
	unsigned char green;
	unsigned char blue;
	bool valid;
};

static DsiGreedyProfile g_dsiGreedyProfile;

static bool isOpaqueBlockId(int_t id)
{
	if (id <= 0 || id >= Block::BLOCK_REGISTRY_SIZE)
		return false;

	Block *block = Block::blocksList[id];
	if (block == nullptr)
		return false;
	if (Block::staticOpaqueCubeLookupSafe[id])
		return Block::opaqueCubeLookup[id];
	return block->isOpaqueCube();
}

// Matches Ps2GreedyMesh.cpp's SectionReader::isOpaque: a position outside a
// resident chunk column counts as opaque so a section at the edge of loaded
// terrain never merges a face into an unstreamed neighbour.
static bool isOpaque(ChunkCache &cc, int_t x, int_t y, int_t z)
{
	if (y >= 0 && y < Chunk::WORLD_HEIGHT && !cc.hasResidentChunkAtBlock(x, z))
		return true;

	return isOpaqueBlockId(cc.getBlockId(x, y, z));
}

static bool sameKey(const FaceKey &a, const FaceKey &b)
{
	return a.valid && b.valid && a.texture == b.texture &&
	       a.brightness == b.brightness &&
	       a.red == b.red && a.green == b.green && a.blue == b.blue;
}

// A section's block ids and the answers that depend only on them, read once per
// build instead of once per face direction per cell.
//
// A section build asks ChunkCache::getBlockId() for the cell itself and, for
// every non-air cell, for its neighbour: 6 face directions x 4096 cells, so
// ~25 000 cell reads plus ~one neighbour read per solid cell, ~50 000 virtual-
// free but bounds-checked, multi-indirection lookups per section -- an
// estimated 20ms+ of the ~30-40ms a section takes on this ARM9, which is also
// what a placed or broken block waits for before it shows (log 75d09a53: half
// a second to a second). The ids are read here into an 18x18x18 byte slab (the
// section plus a one-block border) and everything else reads the slab.
//
// Built when a section's build starts (face 0, first slice -- which is also
// where every restart begins, so an edit always refetches) and kept across the
// calls that finish that build. Several builds can be in flight at once, so
// there is a small pool keyed by the section's origin; a call that finds no
// slab for its section (evicted) refills one. The border cells outside any
// resident chunk are marked kNotResident, which counts as opaque exactly like
// isOpaque() above treats them. The per-id tables (greedy cube? opaque?) are
// computed with the slab so a Fancy/Better-Grass switch is seen by the next
// build, like the per-call checks they replace.
constexpr int kSlabSide = 18;
constexpr std::uint8_t kNotResident = 255;
struct SectionSlab
{
	bool valid = false;
	int_t ox = 0, oy = 0, oz = 0;
	unsigned int lastUse = 0;
	std::uint8_t ids[kSlabSide * kSlabSide * kSlabSide];
	bool greedy[256];
	bool opaque[256];
	// Which cells can produce a face, per direction, as bit rows: a greedy cube
	// whose neighbour on that side is not opaque -- exactly makeFaceKey()'s
	// two early outs, from the same tables, so a cell outside these bits is one
	// makeFaceKey() would have rejected. Faces 0-3: [face][y][z], bit x. Faces
	// 4-5 (the slice runs along x): [face][x][y], bit z. Local section coords.
	std::uint16_t exposed[6][16][16];

	inline std::uint8_t at(int_t x, int_t y, int_t z) const
	{
		return ids[((x - ox + 1) * kSlabSide + (z - oz + 1)) * kSlabSide + (y - oy + 1)];
	}
};
SectionSlab g_slabs[4];
unsigned int g_slabClock = 0;

void fillSlab(SectionSlab &slab, ChunkCache &cc, int_t ox, int_t oy, int_t oz)
{
	slab.ox = ox;
	slab.oy = oy;
	slab.oz = oz;
	for (int_t lx = 0; lx < kSlabSide; ++lx)
	{
		for (int_t lz = 0; lz < kSlabSide; ++lz)
		{
			const int_t wx = ox - 1 + lx;
			const int_t wz = oz - 1 + lz;
			const bool resident = cc.hasResidentChunkAtBlock(wx, wz);
			std::uint8_t *column = slab.ids + (lx * kSlabSide + lz) * kSlabSide;
			for (int_t ly = 0; ly < kSlabSide; ++ly)
			{
				const int_t wy = oy - 1 + ly;
				if (wy < 0 || wy >= Chunk::WORLD_HEIGHT)
				{
					column[ly] = 0; // getBlockId() answers air there; isOpaque() skips residency
					continue;
				}
				if (!resident)
				{
					column[ly] = kNotResident;
					continue;
				}
				const int_t id = cc.getBlockId(wx, wy, wz);
				column[ly] = static_cast<std::uint8_t>(id < 0 ? 0 : (id > 254 ? 254 : id));
			}
		}
	}
	slab.greedy[0] = false;
	slab.opaque[0] = false;
	for (int_t id = 1; id < 256; ++id)
	{
		Block *block = id < Block::BLOCK_REGISTRY_SIZE ? Block::blocksList[id] : nullptr;
		slab.greedy[id] = id != kNotResident && block != nullptr && dsi_is_greedy_cube(block);
		slab.opaque[id] = id == kNotResident || isOpaqueBlockId(id);
	}

	// Exposed-face rows (see SectionSlab::exposed). The greedy pass used to ask
	// makeFaceKey() about every cell of every slice of every direction --
	// 6 x 4096 = 24 576 calls per section -- to find the few hundred faces that
	// are actually visible; underground and in the air nearly every one was an
	// early out. Here the same answer comes from 16-bit row operations over the
	// slab: one pass to build the rows, then each direction is an AND-NOT of a
	// row with its neighbour row, and the face pass skips empty slices and rows
	// outright and visits only the set bits.
	static std::uint32_t opaqueRow[kSlabSide][kSlabSide]; // [ly][lz], bit lx (0..17)
	static std::uint16_t greedyRow[16][16];               // [y][z],   bit x  (0..15)
	for (int_t ly = 0; ly < kSlabSide; ++ly)
		for (int_t lz = 0; lz < kSlabSide; ++lz)
			opaqueRow[ly][lz] = 0;
	for (int_t y = 0; y < 16; ++y)
		for (int_t z = 0; z < 16; ++z)
			greedyRow[y][z] = 0;
	for (int_t lx = 0; lx < kSlabSide; ++lx)
	{
		for (int_t lz = 0; lz < kSlabSide; ++lz)
		{
			const std::uint8_t *column = slab.ids + (lx * kSlabSide + lz) * kSlabSide;
			const bool insideXZ = lx >= 1 && lx <= 16 && lz >= 1 && lz <= 16;
			for (int_t ly = 0; ly < kSlabSide; ++ly)
			{
				const std::uint8_t id = column[ly];
				if (slab.opaque[id])
					opaqueRow[ly][lz] |= 1u << lx;
				if (insideXZ && ly >= 1 && ly <= 16 && slab.greedy[id])
					greedyRow[ly - 1][lz - 1] = static_cast<std::uint16_t>(greedyRow[ly - 1][lz - 1] | (1u << (lx - 1)));
			}
		}
	}
	for (int_t y = 0; y < 16; ++y)
	{
		for (int_t z = 0; z < 16; ++z)
		{
			const std::uint32_t cubes = greedyRow[y][z];
			// opaqueRow bit lx is cell x = lx - 1: >> 1 aligns the same x,
			// no shift reads x - 1, >> 2 reads x + 1.
			slab.exposed[0][y][z] = static_cast<std::uint16_t>(cubes & ~(opaqueRow[y][z + 1] >> 1));
			slab.exposed[1][y][z] = static_cast<std::uint16_t>(cubes & ~(opaqueRow[y + 2][z + 1] >> 1));
			slab.exposed[2][y][z] = static_cast<std::uint16_t>(cubes & ~(opaqueRow[y + 1][z] >> 1));
			slab.exposed[3][y][z] = static_cast<std::uint16_t>(cubes & ~(opaqueRow[y + 1][z + 2] >> 1));
		}
	}
	for (int_t x = 0; x < 16; ++x)
		for (int_t y = 0; y < 16; ++y)
			slab.exposed[4][x][y] = slab.exposed[5][x][y] = 0;
	for (int_t y = 0; y < 16; ++y)
	{
		for (int_t z = 0; z < 16; ++z)
		{
			const std::uint32_t cubes = greedyRow[y][z];
			const std::uint32_t towardMinusX = cubes & ~opaqueRow[y + 1][z + 1];
			const std::uint32_t towardPlusX = cubes & ~(opaqueRow[y + 1][z + 1] >> 2);
			for (int_t x = 0; x < 16; ++x)
			{
				if (towardMinusX & (1u << x))
					slab.exposed[4][x][y] = static_cast<std::uint16_t>(slab.exposed[4][x][y] | (1u << z));
				if (towardPlusX & (1u << x))
					slab.exposed[5][x][y] = static_cast<std::uint16_t>(slab.exposed[5][x][y] | (1u << z));
			}
		}
	}
	slab.valid = true;
}

// The slab for the section at (ox, oy, oz); refilled when this call starts a
// build (face 0, first slice) or no slab holds the section.
SectionSlab &acquireSlab(ChunkCache &cc, int_t ox, int_t oy, int_t oz, bool startsBuild)
{
	SectionSlab *victim = &g_slabs[0];
	for (SectionSlab &slab : g_slabs)
	{
		if (slab.valid && slab.ox == ox && slab.oy == oy && slab.oz == oz)
		{
			slab.lastUse = ++g_slabClock;
			if (startsBuild)
				fillSlab(slab, cc, ox, oy, oz);
			return slab;
		}
		if (!slab.valid || slab.lastUse < victim->lastUse)
			victim = &slab;
	}
	fillSlab(*victim, cc, ox, oy, oz);
	victim->lastUse = ++g_slabClock;
	return *victim;
}

// Called once per candidate cell scanned while merging a section's greedy
// mesh -- by far the hottest sub-function in this file (dsi_greedy_mesh_face()
// itself only runs ~6 times per section build, once per face direction; this
// runs once per block cell those 6 passes walk). ITCM_CODE (see
// PLATFORM_FAST_CODE's own comment, PlatformCompat.h) only speeds up this
// function's own instruction fetches -- the virtual getBlockTexture()/
// colorMultiplier() calls it makes still run out of main RAM like always --
// but that's still every branch, multiply and the early-outs above, which is
// most of this function's body for any face that doesn't reach them.
PLATFORM_FAST_CODE static FaceKey makeFaceKey(ChunkCache &cc, const SectionSlab &slab, int_t face, int_t x, int_t y, int_t z)
{
	FaceKey key = { 0, 0, 0, 0, 0, false };
	const unsigned long long keyStartUs = PlatformCompat::getMonotonicMicros();
	++g_dsiGreedyProfile.keyCalls;
	struct KeyScope
	{
		unsigned long long start;
		~KeyScope() { g_dsiGreedyProfile.keyUs += PlatformCompat::getMonotonicMicros() - start; }
	} keyScope{keyStartUs};
	const int_t id = slab.at(x, y, z);
	if (!slab.greedy[id])
		return key; // air, a non-cube, an unknown id: the same early outs as before

	Block *block = Block::blocksList[id];

	int_t nx = x;
	int_t ny = y;
	int_t nz = z;
	switch (face)
	{
		case 0: --ny; break;
		case 1: ++ny; break;
		case 2: --nz; break;
		case 3: ++nz; break;
		case 4: --nx; break;
		case 5: ++nx; break;
		default: return key;
	}

	if (slab.opaque[slab.at(nx, ny, nz)])
		return key;

	const DsiBlockRenderInfo &renderInfo = dsiGetBlockRenderInfo(id);
	int_t texture = -1;
	if (renderInfo.staticTextureBySide)
	{
		texture = renderInfo.textureBySide[static_cast<std::size_t>(face)];
	}
	else
	{
		texture = block->getBlockTexture(&cc, x, y, z, face);
	}
	if (texture < 0)
		return key;

	// Grass is tinted on its top face only: RenderBlocks'
	// renderStandardBlockWithColorMultiplier() leaves a grass block's sides and
	// bottom at the plain directional shade (its `block != Block::grass`
	// branch), and Fast graphics -- the only mode dsi_is_greedy_cube() lets
	// grass in -- draws no tinted side overlay on top of them.
	const bool tinted = !renderInfo.defaultWhiteColorMultiplier &&
		(face == 1 || block != static_cast<Block *>(Block::grass));
	int_t tint = 0xffffff;
	if (tinted)
	{
		const unsigned long long tintStartUs = PlatformCompat::getMonotonicMicros();
		tint = block->colorMultiplier(&cc, x, y, z);
		g_dsiGreedyProfile.tintUs += PlatformCompat::getMonotonicMicros() - tintStartUs;
		++g_dsiGreedyProfile.tintCalls;
	}
	// Directional shade 0.5/1.0/0.8/0.8/0.6/0.6 as exact integer ratios: the
	// float version converted each channel to float and back on every
	// scanned cell, soft-float on this FPU-less ARM9, and truncated to the
	// same values these produce (the shade floats sit at or a hair above the
	// exact ratio, so their truncated products match the floored ones here).
	static const unsigned char kShadeNum[6] = { 1, 1, 4, 4, 3, 3 };
	static const unsigned char kShadeDen[6] = { 2, 1, 5, 5, 5, 5 };
	const int_t num = kShadeNum[face];
	const int_t den = kShadeDen[face];

	key.texture = texture;
	const unsigned long long lightStartUs = PlatformCompat::getMonotonicMicros();
	key.brightness = block->getMixedBrightnessForBlock(&cc, nx, ny, nz);
	g_dsiGreedyProfile.lightUs += PlatformCompat::getMonotonicMicros() - lightStartUs;
	++g_dsiGreedyProfile.keyKept;
	key.red = static_cast<unsigned char>(((tint >> 16) & 0xff) * num / den);
	key.green = static_cast<unsigned char>(((tint >> 8) & 0xff) * num / den);
	key.blue = static_cast<unsigned char>((tint & 0xff) * num / den);
	key.valid = true;
	return key;
}

static void addVertex(Tessellator &t, tess_coord_t x, tess_coord_t y, tess_coord_t z,
	                  tess_coord_t u, tess_coord_t v)
{
	t.addVertexWithUV(x, y, z, u, v);
}

// Same atlas-tile math RenderBlocks.cpp uses for every non-merged block face
// (see e.g. its renderStandardBlockWithColorMultiplier neighbours): tile index
// -> (tileX, tileY) in 16px units, normalised against the atlas's logical
// 256x256 grid. Unlike Ps2GreedyMesh.cpp's emitQuad, u1/v1 do NOT scale with
// width/height -- see this file's header comment on why (no DS hardware
// region-repeat to tile a scaled UV span against).
static const tess_coord_t kDsiGreedyUvGuard = (tess_coord_t)0.01;

// How far a grass top face is pushed out over a neighbouring grass top, in
// blocks (never along its normal: the face stays in its plane). Real-hardware
// report: a hairline of background along the outline of merged grass areas.
// Greedy merging puts T-junctions everywhere -- the long edge of a 2- or
// 4-block quad meets the corners of the 1-block quads next to it mid-edge --
// and the DS rasterizer rounds the long edge and the short ones to different
// pixels, leaving uncovered ones between them. Overlapping the neighbour
// covers that rounding. On request it is limited to grass top faces and only
// to edges with another grass top beyond them (the caller decides, see
// dsi_greedy_mesh_face()): on a side face or at a terrain edge it showed as
// the face sticking out of its block. The overlap is coplanar, so the depth
// test keeps whichever quad was drawn first there and nothing z-fights; UVs
// are unchanged (the tile stretches by under 6.25% instead of sampling the
// next atlas tile). 1/16 is exact in the v16 vertex format. It was 5/128
// (3.9%) until real-hardware feedback on build 7fb4fc4: the hairlines were
// much rarer but still visible, most on distant ground.
static const tess_coord_t kDsiGreedySeamOverlap = (tess_coord_t)0.0625f;

// Atlas tiles whose top faces get the seam overlap: grass top (0), mycelium
// top (78) and end stone (175).
static bool isSeamOverlapTile(int_t tile)
{
	return tile == 0 || tile == 78 || tile == 175;
}

// edgeOverlap: how far to push each edge out (see kDsiGreedySeamOverlap) --
// [0] -X, [1] +X, [2] -Z, [3] +Z; only ever non-null for grass top faces.
static void emitQuad(int_t face, const FaceKey &key,
	                 int_t x, int_t y, int_t z,
	                 int_t width, int_t height, bool tiled,
	                 const tess_coord_t *edgeOverlap = nullptr)
{
	// See dsiGetStackLowWater()'s own comment (DsiEarlyInit.h).
	dsiNoteStackDepth();
	Tessellator &t = Tessellator::instance;
	t.setBrightness(key.brightness);
	t.setColorOpaque((int_t)key.red, (int_t)key.green, (int_t)key.blue);

	// Tiled merge: the run was allowed past DSI_GREEDY_MAX_MERGE because this
	// tile has its own repeating texture (dsiEnsureTerrainTile()). If writing
	// it that way fails after all (Tessellator state the fast path does not
	// take), never stretch the tile across the whole run: emit the run as
	// the single-block faces it covers instead -- correct, just unmerged.
	if (tiled && (width > 1 || height > 1))
	{
		// Top faces carry the seam overlap (kDsiGreedySeamOverlap) like the
		// atlas path below; the tile's UV span grows with the rectangle, so
		// it stretches by under 6.25% of a block per overlapped edge.
		tess_coord_t tx = (tess_coord_t)x, tz = (tess_coord_t)z;
		tess_coord_t tw = (tess_coord_t)width, th = (tess_coord_t)height;
		if (edgeOverlap != nullptr && face == 1)
		{
			tx -= edgeOverlap[0];
			tw += edgeOverlap[0] + edgeOverlap[1];
			tz -= edgeOverlap[2];
			th += edgeOverlap[2] + edgeOverlap[3];
		}
		if (t.addAxisAlignedFaceTiledDsi(face, tx, (tess_coord_t)y, tz, tw, th, key.texture))
		{
			++g_dsiGreedyQuadCount;
			++g_dsiGreedyTiledQuadCount;
			g_dsiGreedyFacesCoveredCount += (unsigned long)(width * height);
			return;
		}
		for (int_t dv = 0; dv < height; ++dv)
		{
			for (int_t du = 0; du < width; ++du)
			{
				int_t cx = x, cy = y, cz = z;
				if (face <= 1) { cx += du; cz += dv; }
				else if (face <= 3) { cx += du; cy += dv; }
				else { cz += du; cy += dv; }
				emitQuad(face, key, cx, cy, cz, 1, 1, false);
			}
		}
		return;
	}

	++g_dsiGreedyQuadCount;
	g_dsiGreedyFacesCoveredCount += (unsigned long)(width * height);

	const tess_coord_t atlasU = (tess_coord_t)((key.texture & 0xf) << 4);
	const tess_coord_t atlasV = (tess_coord_t)(key.texture & 0xf0);
	const tess_coord_t u0 = atlasU / 256.0f;
	const tess_coord_t v0 = atlasV / 256.0f;
	const tess_coord_t u1 = (atlasU + (tess_coord_t)16.0f - kDsiGreedyUvGuard) / 256.0f;
	const tess_coord_t v1 = (atlasV + (tess_coord_t)16.0f - kDsiGreedyUvGuard) / 256.0f;

	// See kDsiGreedySeamOverlap: grass top faces only, and only towards the
	// neighbouring grass tops (edgeOverlap, worked out by the caller), so
	// nothing sticks out at a terrain edge.
	tess_coord_t fx = (tess_coord_t)x;
	tess_coord_t fy = (tess_coord_t)y;
	tess_coord_t fz = (tess_coord_t)z;
	tess_coord_t fw = (tess_coord_t)width;
	tess_coord_t fh = (tess_coord_t)height;
	if (edgeOverlap != nullptr && face == 1)
	{
		fx -= edgeOverlap[0];
		fw += edgeOverlap[0] + edgeOverlap[1];
		fz -= edgeOverlap[2];
		fh += edgeOverlap[2] + edgeOverlap[3];
	}
	// Tessellator.h's addAxisAlignedFaceWithUVFast() guard now also admits
	// DSI_PLATFORM. Verified bit-for-bit against the manual per-vertex
	// switch this replaced (all 6 faces, including the U-mirroring on faces
	// 2/5): writeFastTerrainVertex() (Tessellator.cpp) writes the exact same
	// 8-word raw layout addVertex()/addVertexWithUV() do, just without the
	// per-vertex setTextureUV() call and float-state bookkeeping each of
	// those four addVertex() calls paid on this FPU-less ARM9. width/height
	// here are already each face's own X/Z, X/Y or Z/Y pair -- the same
	// parameters addAxisAlignedFaceWithUVFast() itself expects, no remapping
	// needed. Falls through to the manual path below only on a Tessellator
	// state this call doesn't support (never expected here: this file
	// always has texture/color/brightness set and no normals), so the
	// fallback costs nothing in the case that actually happens.
	if (!t.addAxisAlignedFaceWithUVFast(face, fx, fy, fz, fw, fh, u0, u1, v0, v1))
	{
		switch (face)
		{
			case 0: // Y-, width=X, height=Z
				addVertex(t, fx,      fy, fz + fh, u0, v1);
				addVertex(t, fx,      fy, fz,      u0, v0);
				addVertex(t, fx + fw, fy, fz,      u1, v0);
				addVertex(t, fx + fw, fy, fz + fh, u1, v1);
				break;
			case 1: // Y+, width=X, height=Z
				addVertex(t, fx + fw, fy + 1.0f, fz + fh, u1, v1);
				addVertex(t, fx + fw, fy + 1.0f, fz,      u1, v0);
				addVertex(t, fx,      fy + 1.0f, fz,      u0, v0);
				addVertex(t, fx,      fy + 1.0f, fz + fh, u0, v1);
				break;
			case 2: // Z-, width=X, height=Y; texture U is mirrored
				addVertex(t, fx,      fy + fh, fz, u1, v0);
				addVertex(t, fx + fw, fy + fh, fz, u0, v0);
				addVertex(t, fx + fw, fy,      fz, u0, v1);
				addVertex(t, fx,      fy,      fz, u1, v1);
				break;
			case 3: // Z+, width=X, height=Y
				addVertex(t, fx,      fy + fh, fz + 1.0f, u0, v0);
				addVertex(t, fx,      fy,      fz + 1.0f, u0, v1);
				addVertex(t, fx + fw, fy,      fz + 1.0f, u1, v1);
				addVertex(t, fx + fw, fy + fh, fz + 1.0f, u1, v0);
				break;
			case 4: // X-, width=Z, height=Y
				addVertex(t, fx, fy + fh, fz + fw, u1, v0);
				addVertex(t, fx, fy + fh, fz,      u0, v0);
				addVertex(t, fx, fy,      fz,      u0, v1);
				addVertex(t, fx, fy,      fz + fw, u1, v1);
				break;
			case 5: // X+, width=Z, height=Y; texture U is mirrored
				addVertex(t, fx + 1.0f, fy,      fz + fw, u0, v1);
				addVertex(t, fx + 1.0f, fy,      fz,      u1, v1);
				addVertex(t, fx + 1.0f, fy + fh, fz,      u1, v0);
				addVertex(t, fx + 1.0f, fy + fh, fz + fw, u0, v0);
				break;
		}
	}
}

static void faceCellCoordinates(int_t face, int_t slice, int_t u, int_t v,
	                            int_t x0, int_t y0, int_t z0,
	                            int_t &x, int_t &y, int_t &z)
{
	if (face <= 1)
	{
		x = x0 + u;
		y = y0 + slice;
		z = z0 + v;
	}
	else if (face <= 3)
	{
		x = x0 + u;
		y = y0 + v;
		z = z0 + slice;
	}
	else
	{
		x = x0 + slice;
		y = y0 + v;
		z = z0 + u;
	}
}
} // namespace

void dsi_set_greedy_max_merge_override(int maxMergeOrNonPositiveForDefault)
{
	g_dsiGreedyMaxMergeOverride = maxMergeOrNonPositiveForDefault;
}

bool dsi_is_greedy_cube(Block *block)
{
	if (block == nullptr || block->blockID < 0 || block->blockID >= Block::BLOCK_REGISTRY_SIZE)
		return false;

	// Leaves (handled below): ported from upstream OptiCraft Heritage Edition's PS2 fix
	// (ps2_is_greedy_cube) -- in Fast graphics BlockLeaves::isOpaqueCube()
	// returns true (== !graphicsLevel) and already culls leaf-to-leaf faces
	// the same as any other opaque cube, so it is safe to let Fast leaves
	// through the same conservative greedy path as terrain: fewer quads and
	// faster rebuilds for dense canopies. DsiEarlyInit's GameDefaults.cpp
	// already defaults DSi to Fast graphics (fancyGraphics = false) for
	// exactly this culling behaviour, so this applies on every DSi world
	// unless the player explicitly switches to Fancy. Fancy leaves
	// (isOpaqueCube() false, translucent) still fall through to RenderBlocks
	// below, unmerged, same as before.
	if (Block::isBlockContainer[block->blockID])
		return false;

	// Grass: the most common exposed face in the game (every surface
	// column's top), and until now always left to RenderBlocks' per-block
	// float path. It only needs that path for the looks Fast graphics does
	// not draw: Fancy graphics (RenderBlocks::fancyGrass) adds a tinted side
	// overlay quad (atlas tile 38) and Better Grass swaps side textures per
	// neighbour, neither of which one FaceKey per merged run can represent.
	// In Fast graphics with Better Grass off -- this platform's defaults --
	// grass is a plain cube: an untinted side texture (3, or 68 under snow,
	// both resolved by getBlockTexture() in makeFaceKey()), a dirt bottom, and
	// a top tinted by its biome colour, which is constant across a biome with
	// Smooth Biomes off (also this platform's default) and so merges like any
	// other face. makeFaceKey() applies that tint to the top face only.
	if (block == static_cast<Block *>(Block::grass))
	{
		if (RenderBlocks::fancyGrass || Config::isBetterGrass())
			return false;
		return dsiGetBlockRenderInfo(block->blockID).simpleOpaqueCube;
	}

	if (block == static_cast<Block *>(Block::leaves))
		return block->isOpaqueCube();

	return dsiGetBlockRenderInfo(block->blockID).simpleOpaqueCube;
}

bool dsi_greedy_section_view(int sectionX, int sectionY, int sectionZ, DsiGreedySectionView &out)
{
	for (const SectionSlab &slab : g_slabs)
	{
		if (slab.valid && slab.ox == sectionX && slab.oy == sectionY && slab.oz == sectionZ)
		{
			out.ids = slab.ids;
			out.greedy = slab.greedy;
			return true;
		}
	}
	return false;
}

bool dsi_greedy_mesh_face(ChunkCache &cc, int face,
	                      int x0, int y0, int z0,
	                      int x1, int y1, int z1)
{
	if (face < 0 || face >= DSI_GREEDY_FACE_COUNT)
		return false;

	const int_t sliceCount = face <= 1 ? y1 - y0 : (face <= 3 ? z1 - z0 : x1 - x0);
	const int_t uCount = face <= 3 ? x1 - x0 : z1 - z0;
	const int_t vCount = face <= 1 ? z1 - z0 : y1 - y0;
	if (sliceCount <= 0 || sliceCount > 16 || uCount <= 0 || uCount > 16 ||
	    vCount <= 0 || vCount > 16)
		return false;

	// static, not locals: ~3.3 KB that sat on the ARM9's 16 KB DTCM stack on
	// top of the caller's ChunkCache (~4.4 KB), on the deepest call chain in
	// the game -- see ConnectedTextures::peekTerrainTextureId() for what
	// overflowing that stack corrupted. Safe because this is never re-entered:
	// it only runs from WorldRendererDsi's build step on the main thread, and
	// nothing it calls builds a mesh. Both arrays are fully reset per slice
	// below, so no state carries over between calls.
	static FaceKey mask[16 * 16];
	static bool used[16 * 16];
	bool emittedAny = false;

	// The section's origin (sections are 16-aligned) and whether this call is
	// the first of a build: face 0, first slice of its axis.
	const int_t sectionX = (x0 >> 4) << 4;
	const int_t sectionY = (y0 >> 4) << 4;
	const int_t sectionZ = (z0 >> 4) << 4;
	const bool startsBuild = face == 0 && y0 == sectionY;
	const unsigned long long slabStartUs = PlatformCompat::getMonotonicMicros();
	const SectionSlab &slab = acquireSlab(cc, sectionX, sectionY, sectionZ, startsBuild);
	g_dsiGreedyProfile.slabUs += PlatformCompat::getMonotonicMicros() - slabStartUs;
	const int_t configuredMerge = g_dsiGreedyMaxMergeOverride > 0 ? g_dsiGreedyMaxMergeOverride : DSI_GREEDY_MAX_MERGE;
	const int_t maxMerge = configuredMerge < 1 ? 1 :
	                       (configuredMerge > 16 ? 16 : configuredMerge);
	// A tile with its own repeating texture can merge much further: the
	// texture repeats per block instead of stretching, so the only limit left
	// is the section face itself (see DSI_GREEDY_TILED_TEXTURES).
	const int_t tiledMerge = DSI_GREEDY_MAX_MERGE_TILED < 1 ? 1 :
	                         (DSI_GREEDY_MAX_MERGE_TILED > 16 ? 16 : DSI_GREEDY_MAX_MERGE_TILED);
	const int atlasTextureId = DSI_GREEDY_TILED_TEXTURES ? ConnectedTextures::peekTerrainTextureId() : 0;

	// Local (section-relative) origin of this call's u/v/slice ranges, to read
	// the slab's exposed-face rows.
	const int_t sliceBase = face <= 1 ? y0 - sectionY : (face <= 3 ? z0 - sectionZ : x0 - sectionX);
	const int_t uBase = face <= 3 ? x0 - sectionX : z0 - sectionZ;
	const int_t vBase = face <= 1 ? z0 - sectionZ : y0 - sectionY;
	const std::uint32_t uWindow = (uCount >= 16 ? 0xFFFFu : ((1u << uCount) - 1u)) << uBase;

	for (int_t slice = 0; slice < sliceCount; ++slice)
	{
		const int_t localSlice = sliceBase + slice;
		std::uint16_t rows[16];
		std::uint32_t anyRow = 0;
		for (int_t v = 0; v < vCount; ++v)
		{
			const int_t localV = vBase + v;
			std::uint32_t bits;
			if (face <= 1)
				bits = slab.exposed[face][localSlice][localV];
			else if (face <= 3)
				bits = slab.exposed[face][localV][localSlice];
			else
				bits = slab.exposed[face][localSlice][localV];
			bits &= uWindow;
			rows[v] = static_cast<std::uint16_t>(bits >> uBase);
			anyRow |= bits;
		}
		++g_dsiGreedyProfile.slices;
		if (anyRow == 0)
		{
			++g_dsiGreedyProfile.slicesSkipped;
			continue; // nothing in this slice can make a face
		}

		for (int_t index = 0; index < 16 * 16; ++index)
		{
			mask[index].valid = false;
			used[index] = false;
		}

		for (int_t v = 0; v < vCount; ++v)
		{
			std::uint32_t bits = rows[v];
			while (bits != 0)
			{
				const int_t u = __builtin_ctz(bits);
				bits &= bits - 1u;
				int_t x, y, z;
				faceCellCoordinates(face, slice, u, v, x0, y0, z0, x, y, z);
				mask[v * 16 + u] = makeFaceKey(cc, slab, face, x, y, z);
			}
		}

		const unsigned long long emitStartUs = PlatformCompat::getMonotonicMicros();
		for (int_t v = 0; v < vCount; ++v)
		{
			for (int_t u = 0; u < uCount; ++u)
			{
				const int_t first = v * 16 + u;
				if (used[first] || !mask[first].valid)
					continue;

				const bool tiled = atlasTextureId > 0 && tiledMerge > maxMerge &&
					dsiEnsureTerrainTile(atlasTextureId, (int)mask[first].texture);
				const int_t runMerge = tiled ? tiledMerge : maxMerge;

				int_t width = 1;
				while (width < runMerge && u + width < uCount)
				{
					const int_t candidate = v * 16 + u + width;
					if (used[candidate] || !sameKey(mask[first], mask[candidate]))
						break;
					++width;
				}

				int_t height = 1;
				while (height < runMerge && v + height < vCount)
				{
					bool rowMatches = true;
					for (int_t du = 0; du < width; ++du)
					{
						const int_t candidate = (v + height) * 16 + u + du;
						if (used[candidate] || !sameKey(mask[first], mask[candidate]))
						{
							rowMatches = false;
							break;
						}
					}
					if (!rowMatches)
						break;
					++height;
				}

				for (int_t dv = 0; dv < height; ++dv)
					for (int_t du = 0; du < width; ++du)
						used[(v + dv) * 16 + u + du] = true;

				int_t x, y, z;
				faceCellCoordinates(face, slice, u, v, x0, y0, z0, x, y, z);
				// Seam overlap, on request: grass top faces only (atlas tile 0),
				// pushed out only on an edge where the next cell over is also
				// a visible grass top -- inside this slice's mask, or read
				// from the chunk cache across the section border.
				tess_coord_t edgeOverlap[4] = {0.0f, 0.0f, 0.0f, 0.0f};
				// Only the top faces of grass, mycelium and end stone take the
				// overlap, towards a visible top face of one of those beside
				// them (hardware report: on leaves and the like it is seen as
				// the face sticking out, and their seams are not noticeable).
				// Merged runs of any of them -- tiled or not -- have the T-
				// junctions the overlap hides.
				const bool grassTop = face == 1 && isSeamOverlapTile(mask[first].texture);
				if (grassTop)
				{
					auto grassTopAt = [&](int_t uu, int_t vv) -> bool
					{
						if (uu >= 0 && uu < uCount && vv >= 0 && vv < vCount)
						{
							const FaceKey &k = mask[vv * 16 + uu];
							return k.valid && isSeamOverlapTile(k.texture);
						}
						int_t nx, ny, nz;
						faceCellCoordinates(face, slice, uu, vv, x0, y0, z0, nx, ny, nz);
						if (!cc.hasResidentChunkAtBlock(nx, nz))
							return false;
						const int_t id = cc.getBlockId(nx, ny, nz);
						return (id == Block::grass->blockID || id == Block::mycelium->blockID ||
							id == Block::whiteStone->blockID) && !isOpaque(cc, nx, ny + 1, nz);
					};
					for (int_t dv = 0; dv < height && edgeOverlap[0] == 0.0f; ++dv)
						if (grassTopAt(u - 1, v + dv)) edgeOverlap[0] = kDsiGreedySeamOverlap;
					for (int_t dv = 0; dv < height && edgeOverlap[1] == 0.0f; ++dv)
						if (grassTopAt(u + width, v + dv)) edgeOverlap[1] = kDsiGreedySeamOverlap;
					for (int_t du = 0; du < width && edgeOverlap[2] == 0.0f; ++du)
						if (grassTopAt(u + du, v - 1)) edgeOverlap[2] = kDsiGreedySeamOverlap;
					for (int_t du = 0; du < width && edgeOverlap[3] == 0.0f; ++du)
						if (grassTopAt(u + du, v + height)) edgeOverlap[3] = kDsiGreedySeamOverlap;
				}
				emitQuad(face, mask[first], x, y, z, width, height, tiled, grassTop ? edgeOverlap : nullptr);
				emittedAny = true;
			}
		}
		g_dsiGreedyProfile.emitUs += PlatformCompat::getMonotonicMicros() - emitStartUs;
	}

	return emittedAny;
}

// See DsiGreedyMesh.h. Defined out here: the profile it reads lives in this
// file's anonymous namespace, so a definition next to it would have internal
// linkage (the link error of the first build of this profile).
void dsiTakeGreedyProfile(DsiGreedyProfile &out)
{
	out = g_dsiGreedyProfile;
	g_dsiGreedyProfile = DsiGreedyProfile{};
}

unsigned long dsiGetTotalGreedyQuads()
{
	return g_dsiGreedyQuadCount;
}

unsigned long dsiGetTotalGreedyFacesCovered()
{
	return g_dsiGreedyFacesCoveredCount;
}

unsigned long dsiGetTotalGreedyTiledQuads()
{
	return g_dsiGreedyTiledQuadCount;
}

#endif // DSI_PLATFORM
