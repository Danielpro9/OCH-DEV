#pragma once

#ifdef DSI_PLATFORM

#include "java/Type.h"

// Greedy mesher for the DSi terrain build path -- a port of the proven, already
// shipping PS2 implementation (src/ps2/render/Ps2GreedyMesh.h/.cpp), reachable
// on DSi through the very hooks src/platform/RenderTerrainAPI_DSI.cpp already
// declared but never called (renderTerrainIsGreedyCube/renderTerrainGreedyMeshFace).
//
// Merging adjacent, identically-shaded faces of full opaque cubes into one
// larger quad cuts the vertex count DSi's captured-mesh replay
// (RenderAPI_DSI.cpp's drawCapturedMeshFast/drawInterleavedMesh) has to push
// through immediate-mode GL calls every frame -- see WorldRendererDsi.cpp's own
// file banner on why that per-vertex replay cost is this platform's real
// bottleneck, same shape of problem PS2's greedy mesher was built to reduce.
//
// One deliberate deviation from PS2's version: PS2's emitQuad() scales a merged
// quad's UV span by its width/height and relies on the GS's hardware
// REGION_REPEAT wrap mode to tile the source 16x16 texture across the larger
// area. The DS 3D engine has no region-repeat equivalent (confirmed absent from
// libnds' texture-parameter API), so DsiGreedyMesh keeps every merged quad's UV
// span identical to a single unmerged tile's -- the source texture is stretched
// across the merged geometry instead of tiled. PS2_GREEDY_MAX_MERGE (and its
// DSi counterpart, DSI_GREEDY_MAX_MERGE) caps this at 2x2, so the visible cost
// is a mildly stretched texture on merged runs, never a wrong or bled-in tile.
//
// Also simplified versus PS2: no row-bitmask per-section cache
// (Ps2MeshSectionCache/ps2_prepare_greedy_section_cache) and no raw
// six-slot-layout emitter -- DSi's per-step slice budget (DSI_GREEDY_SLICES_PER_
// STEP) already bounds a single call's cost the same way PS2's own slicing
// does (see Ps2GreedyMesh.h's own comment on why slicing alone fixed PS2's
// original "whole section in one frame" spike), and DSi's build loop already
// captures through the standard Tessellator API (WorldRendererDsi.cpp's
// dsiBuildRendererStep(), not a raw slot writer), so only the Tessellator-based
// emit path is needed. Revisit the section cache if a real hardware profile
// shows the per-cell FaceKey probes themselves are the bottleneck, not just the
// vertex count they used to produce.

class Block;
class ChunkCache;

// True when this block is handled by the greedy pass and must therefore be
// skipped by the per-block RenderBlocks loop (opaque pass only).
bool dsi_is_greedy_cube(Block* block);

// User-requested LOD experiment: sections far enough to sit inside DSi's own
// fog-hidden band (WorldRendererDsi.cpp's DSI_DECORATIVE_CULL_DISTANCE_SQ --
// the same threshold the decorative-block cull already uses) can tolerate a
// coarser merge than DSI_GREEDY_MAX_MERGE allows everywhere else: fog already
// hides the extra texture stretch a wider merge run causes (DsiGreedyMesh.h's
// own banner above explains why a merged quad stretches instead of tiling),
// so trading a bit more visible stretch for fewer vertices/draw calls is a
// deliberately *free* trade here -- geometry only, no VRAM cost the way a
// second lower-quality texture would have (see this session's earlier,
// rejected texture-LOD research). Set once per dsiBuildRendererStep() call,
// consumed by every dsi_greedy_mesh_face() call that call makes; a value <= 0
// means "use DSI_GREEDY_MAX_MERGE as configured", the default.
void dsi_set_greedy_max_merge_override(int maxMergeOrNonPositiveForDefault);

// Greedy-mesh ONE face direction (0..5, matching RenderBlocks: 0=Y- 1=Y+ 2=Z-
// 3=Z+ 4=X- 5=X+) of the opaque full cubes inside [x0,x1) x [y0,y1) x [z0,z1)
// into Tessellator::instance (the caller must have started a quad batch).
// Coordinates are world block coordinates; vertices are emitted in world space
// (the section translation is applied by the caller, exactly like the per-block
// loop it replaces). Returns true if anything was emitted.
bool dsi_greedy_mesh_face(ChunkCache& cc, int face,
                          int x0, int y0, int z0,
                          int x1, int y1, int z1);

// Read-only view of the block ids the greedy pass read for a section (see
// SectionSlab, DsiGreedyMesh.cpp), for the per-block loop that follows it in
// the same build: one byte per cell instead of a ChunkCache lookup. nullptr
// when no slab holds that section (never built by the greedy pass, or evicted
// by other builds): the caller falls back to ChunkCache. Only valid for the
// build whose greedy pass just ran -- the slab is refilled when the next
// build starts.
struct DsiGreedySectionView
{
	// 18x18x18, index ((lx + 1) * 18 + (lz + 1)) * 18 + (ly + 1) for local
	// cell (lx, ly, lz); 255 = outside any resident chunk.
	const unsigned char* ids;
	// Per block id: does the greedy pass handle it (dsi_is_greedy_cube)?
	const bool* greedy;
};
bool dsi_greedy_section_view(int sectionX, int sectionY, int sectionZ, DsiGreedySectionView& out);

// Number of face directions dsi_greedy_mesh_face accepts.
enum { DSI_GREEDY_FACE_COUNT = 6 };

// Cumulative, process-lifetime counters for verifying on real hardware that
// this file is actually merging faces, not just running as an expensive
// no-op pass that happens to emit one quad per block every time (which would
// look identical to "working" from FPS alone -- the whole point of these is
// to not have to infer correctness from frame rate). dsiGetTotalGreedyQuads()
// is how many quads dsi_greedy_mesh_face() has emitted in total;
// dsiGetTotalGreedyFacesCovered() is how many individual block faces those
// quads cover (sum of each quad's width*height). Surfaced on Minecraft.cpp's
// memtrend line as greedyQuads=/greedyFaces=: if greedyFaces stays equal to
// greedyQuads as both climb, every merge came out 1x1 -- the pass is running
// but never actually merging anything, which DSI_GREEDY_MESH_RUNTIME_ENABLED
// being 1 and dsiAllowGreedyMesh being true do not by themselves rule out
// (a FaceKey mismatch on every single adjacent cell would produce exactly
// that). greedyFaces noticeably larger than greedyQuads is the actual proof
// merging is happening, not just that the code path was reached.
unsigned long dsiGetTotalGreedyQuads();

// Where the greedy pass's time goes (log c3da8e7c: 84 ms per section build for
// ~137 quads, ~600 us a quad, with the exposed-face rows already skipping the
// empty cells). Accumulated since the last call, which also clears it:
// acquireSlab/fillSlab, makeFaceKey() split into the tint (colorMultiplier) and
// light (getMixedBrightnessForBlock) calls and the rest, the merge + emit loop,
// and how many cells makeFaceKey() was asked about / how many faces it kept.
struct DsiGreedyProfile
{
	unsigned long long slabUs = 0;
	unsigned long long keyUs = 0;    // all of makeFaceKey(), tint and light included
	unsigned long long tintUs = 0;
	unsigned long long lightUs = 0;
	unsigned long long emitUs = 0;   // merge search + emitQuad()
	unsigned long keyCalls = 0;
	unsigned long keyKept = 0;
	unsigned long tintCalls = 0;
	unsigned long slices = 0;
	unsigned long slicesSkipped = 0;
};
void dsiTakeGreedyProfile(DsiGreedyProfile &out);
unsigned long dsiGetTotalGreedyFacesCovered();
// Of dsiGetTotalGreedyQuads(), how many were tiled merges (own repeating tile
// texture, see DSI_GREEDY_TILED_TEXTURES): 0 while the faces/quads ratio
// still rises means every tile fell back to the 2x2 path (texture VRAM full).
unsigned long dsiGetTotalGreedyTiledQuads();

#endif // DSI_PLATFORM
