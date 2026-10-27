#include "dsi/render/DsiGreedyMesh.h"

#ifdef DSI_PLATFORM

#include "platform/PlatformCompat.h"
#include "platform/PlatformTuning.h"

#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/BlockGrass.h"
#include "net/minecraft/src/BlockLeaves.h"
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

// Called once per candidate cell scanned while merging a section's greedy
// mesh -- by far the hottest sub-function in this file (dsi_greedy_mesh_face()
// itself only runs ~6 times per section build, once per face direction; this
// runs once per block cell those 6 passes walk). ITCM_CODE (see
// PLATFORM_FAST_CODE's own comment, PlatformCompat.h) only speeds up this
// function's own instruction fetches -- the virtual getBlockTexture()/
// colorMultiplier() calls it makes still run out of main RAM like always --
// but that's still every branch, multiply and the early-outs above, which is
// most of this function's body for any face that doesn't reach them.
PLATFORM_FAST_CODE static FaceKey makeFaceKey(ChunkCache &cc, int_t face, int_t x, int_t y, int_t z)
{
	FaceKey key = { 0, 0, 0, 0, 0, false };
	const int_t id = cc.getBlockId(x, y, z);
	if (id <= 0 || id >= Block::BLOCK_REGISTRY_SIZE)
		return key;

	Block *block = Block::blocksList[id];
	if (!dsi_is_greedy_cube(block))
		return key;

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

	if (isOpaque(cc, nx, ny, nz))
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
	const int_t tint = tinted ? block->colorMultiplier(&cc, x, y, z) : 0xffffff;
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
	key.brightness = block->getMixedBrightnessForBlock(&cc, nx, ny, nz);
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
// are unchanged (the tile stretches by under 4% instead of sampling the next
// atlas tile). 5/128 is exact in the v16 vertex format.
static const tess_coord_t kDsiGreedySeamOverlap = (tess_coord_t)0.0390625f;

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
		if (t.addAxisAlignedFaceTiledDsi(face, (tess_coord_t)x, (tess_coord_t)y, (tess_coord_t)z,
				(tess_coord_t)width, (tess_coord_t)height, key.texture))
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
	const int_t configuredMerge = g_dsiGreedyMaxMergeOverride > 0 ? g_dsiGreedyMaxMergeOverride : DSI_GREEDY_MAX_MERGE;
	const int_t maxMerge = configuredMerge < 1 ? 1 :
	                       (configuredMerge > 16 ? 16 : configuredMerge);
	// A tile with its own repeating texture can merge much further: the
	// texture repeats per block instead of stretching, so the only limit left
	// is the section face itself (see DSI_GREEDY_TILED_TEXTURES).
	const int_t tiledMerge = DSI_GREEDY_MAX_MERGE_TILED < 1 ? 1 :
	                         (DSI_GREEDY_MAX_MERGE_TILED > 16 ? 16 : DSI_GREEDY_MAX_MERGE_TILED);
	const int atlasTextureId = DSI_GREEDY_TILED_TEXTURES ? ConnectedTextures::peekTerrainTextureId() : 0;

	for (int_t slice = 0; slice < sliceCount; ++slice)
	{
		for (int_t index = 0; index < 16 * 16; ++index)
		{
			mask[index].valid = false;
			used[index] = false;
		}

		for (int_t v = 0; v < vCount; ++v)
		{
			for (int_t u = 0; u < uCount; ++u)
			{
				int_t x, y, z;
				faceCellCoordinates(face, slice, u, v, x0, y0, z0, x, y, z);
				mask[v * 16 + u] = makeFaceKey(cc, face, x, y, z);
			}
		}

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
				const bool grassTop = face == 1 && !tiled && mask[first].texture == 0;
				if (grassTop)
				{
					auto grassTopAt = [&](int_t uu, int_t vv) -> bool
					{
						if (uu >= 0 && uu < uCount && vv >= 0 && vv < vCount)
						{
							const FaceKey &k = mask[vv * 16 + uu];
							return k.valid && k.texture == 0;
						}
						int_t nx, ny, nz;
						faceCellCoordinates(face, slice, uu, vv, x0, y0, z0, nx, ny, nz);
						if (!cc.hasResidentChunkAtBlock(nx, nz))
							return false;
						return cc.getBlockId(nx, ny, nz) == Block::grass->blockID && !isOpaque(cc, nx, ny + 1, nz);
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
	}

	return emittedAny;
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
