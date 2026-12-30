#include "dsi/DsiEmuScope.h"
// WorldRenderer::updateRenderer() for DSi.
//
// The shared implementation in net/minecraft/src/WorldRenderer.cpp excludes
// DSI_PLATFORM (see its own #if guard) because it records a chunk's mesh into
// an OpenGL display list (renderBeginDisplayList/renderEndDisplayList), and
// the DS 3D engine has no such concept -- RenderAPI_DSI.cpp does not, and
// cannot, implement those two calls. src/wii/minecraft/WorldRendererWii.cpp
// and src/ps2/minecraft/WorldRendererPs2.cpp are excluded from that same
// function for an analogous reason (native GX display lists / VU0 packed
// meshes), and each provides its own updateRenderer() instead. This file is
// DSi's counterpart.
//
// Chosen mesh path: platform/RenderStaticMesh.cpp's generic captured-mesh
// mechanism (RenderStaticMesh + renderStaticMeshCompile/Draw), the same one
// RenderGlobal.cpp already uses for the sky/star meshes (skyMesh, skyMesh2,
// starMesh) and GuiIngame.cpp uses for the hotbar/crosshair/status HUD
// caches. It captures a Tessellator batch into a plain RenderCapturedMesh
// (position/texcoord/color/brightness interleaved, exactly like Wii's
// non-native fallback and PS2's own captured path) and replays it with
// immediate-mode calls every frame -- see RenderAPI_DSI.cpp's
// renderCaptureInterleaved()/renderDrawCaptured(). PLATFORM_PERSISTENT_RENDER_
// MESH is PLATFORM_WII only (PlatformConfig.h), so on DSi renderStaticMeshCompile/
// Draw always take that captured-replay branch, never a native persistent
// handle -- there is no "DSi native terrain pipeline" to bypass here at all.
//
// Incremental build, not single-shot: DsiWorldTuning.h / PlatformGameTuning.h
// fold DSi into PS2's per-frame chunk-build budget (PLATFORM_CHUNK_BUILD_
// BLOCKS_PER_STEP, PLATFORM_CHUNK_BUILD_BUDGET_MS, PLATFORM_COALESCE_MESH_
// REBUILDS, PLATFORM_MESH_BUDGET's scheduler in RenderGlobal::updateRenderers)
// rather than the desktop/PC_LEGACY single-call one. "Incremental" here means
// only "resumed across several updateRenderer() calls on the single main
// thread", the same cooperative-resumption meaning WII_PLATFORM's build state
// machine gives it below -- DSi genuinely has no working std::thread (see
// src/dsi/compat's shims), and nothing in this build is a background job.
// This file's structure mirrors src/wii/minecraft/WorldRendererWii.cpp
// closely for that reason (the simpler of the two incremental builders).
//
// PS2's greedy face merging IS reproduced here (dsiBuildRendererStep()'s
// PLATFORM_ENABLE_GREEDY_MESH-guarded block, forwarding through
// platform/RenderTerrainAPI.h to src/dsi/render/DsiGreedyMesh.cpp -- a port of
// src/ps2/render/Ps2GreedyMesh.cpp with one deliberate deviation, covered in
// that file's own header comment: DSi's version does not scale a merged
// quad's UV span by width/height, because the DS 3D engine has no hardware
// region-repeat wrap to tile a scaled span against the way the PS2 GS does.
// PS2's VU0 face-sorted publish is still not reproduced -- that is a
// GS/VU-specific optimisation with no DS 3D engine equivalent.
//
// Deliberately NOT reproduced from PS2/Wii (documented simplifications, not
// oversights):
//   * Wii's WiiBlockRenderInfo / renderSimpleOpaqueCubeWii fast opaque-cube
//     path, and PS2's matching PLATFORM_FAST_SIMPLE_CUBE_RENDER branch: both
//     replace renderBlockByRenderType() with a direct per-face emitter driven
//     by an exposed-face mask, which only pays off with a per-face-direction
//     replay to hand that mask's output to at draw time (PLATFORM_NATIVE_
//     TERRAIN_PIPELINE, Wii-only / PS2's VU1 path). This file's generic
//     RenderStaticMesh path has no such replay, so porting the fast emitter
//     here would only reorder which code builds the same quads, not skip any
//     work. PLATFORM_MESH_FACE_SORT is the same story: reordering a finished
//     mesh's vertices has nothing to exploit without a face-sorted replay
//     either, so it stays unused here too. A real profile once this runs on
//     hardware is what should decide whether either is worth porting on top
//     of greedy meshing.
//   * PLATFORM_SKIP_ENCLOSED_OPAQUE_CUBES, unlike the two above, does not
//     need a native replay -- it is a plain "don't call
//     renderBlockByRenderType() at all" pre-check, so dsiBuildRendererStep()
//     below DOES use it (dsiFullyEnclosedOpaqueCube()), independent of
//     whether the greedy pass is active: the greedy pass already skips its
//     own eligible blocks' buried interiors via its own per-face neighbour
//     check, but grass (excluded from greedy for its tint path) and every
//     simpleOpaqueCube block whenever Config::isConnectedTextures()/
//     isNaturalTextures() force dsiAllowGreedyMesh off still went through the
//     full per-block render path with no fast reject at all before this.
//   * Wii's alpha-test-aware early-depth batching in RenderList (submitting
//     opaque-and-not-alpha-tested sections before the rest so GX can reject
//     fragments before texturing). src/dsi/minecraft/RenderList.cpp submits
//     everything in one pass; it is a fill-rate optimisation, not a
//     correctness requirement, and the DS 3D engine's fixed-function
//     rasteriser/alpha-test path was not the part this port has verified yet.
//   * PS2's shared terrain-staging pool (RenderTerrainStaging.h/
//     Ps2MeshStagingPool). renderTerrainStagingHasFreeSlot() and friends
//     already default to "no pool, always free" outside PLATFORM_PS2 (see
//     RenderTerrainStaging.cpp), which is exactly Wii's behaviour too: each
//     renderer owns its own staging buffers directly, as this file does.
#ifdef DSI_PLATFORM

#include "net/minecraft/src/WorldRenderer.h"
#include "java/Arithmetic.h"

#include "platform/RenderAPI.h"
#include "platform/PlatformTuning.h"
#include "platform/PlatformCompat.h"
#include "platform/Log.h"
#include "net/minecraft/src/World.h"
#include <cstdio>
#include <cstring>
#include "net/minecraft/src/ConnectedTextures.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/Material.h"
#include "net/minecraft/src/RenderBlocks.h"
#include "net/minecraft/src/Tessellator.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/ChunkCache.h"
#include "net/minecraft/src/ClippingHelperImpl.h"
#include "net/minecraft/src/MathHelper.h"
#include "net/minecraft/src/ExtendedBlockStorage.h"
#include "net/minecraft/src/TileEntity.h"
#include "net/minecraft/src/TileEntityRenderer.h"
#include "net/minecraft/src/Config.h"
#include "net/minecraft/src/RenderEngine.h"
#include "net/minecraft/src/EntityLiving.h"
#include "net/minecraft/src/GameSettings.h"
#include "net/minecraft/src/WorldProvider.h"
#include "client/Minecraft.h"
#include "platform/RenderTerrainAPI.h"
#include "dsi/minecraft/DsiCapturedMeshRepack.h"
#include "dsi/render/DsiBlockRenderInfo.h"
#include "dsi/render/DsiWaterMerge.h"
#include "dsi/render/DsiGreedyMesh.h"
#include "dsi/render/DsiSectionVisibility.h"
#include "dsi/render/DsiDepthOcclusion.h"
#include <cstdlib>
#include "dsi/DsiEarlyInit.h"

#include <algorithm>
#include <new>
#include <cstdint>
#include <utility>
#include "dsi/minecraft/WorldRendererDsiScratch.h"

extern bool g_dsiCropLod;     // RenderBlocks.cpp
bool dsiHeapProbe(std::size_t bytes); // RenderAPI_DSI.cpp
unsigned g_dsiMeshOomDrops = 0;
extern unsigned g_dsiCaptureOomFails; // RenderAPI_DSI.cpp: renderCaptureInterleaved() found no block
unsigned g_dsiFluidOnlyBuilds = 0; // translucent-only rebuilds (dsiBuildFluidOnly)
unsigned g_dsiBuildsSkipped = 0;   // rebuilds skipped: nothing they read had changed
#if defined(DSI_EMU_TEST)
// Emulator test builds: set (by the flight script) to build the rebuilds the
// digest would skip and check that each makes the mesh it replaces.
extern "C" volatile int g_emuVerifySkips;
__attribute__((used)) volatile int g_emuVerifySkips = 0;
// The 27 sections' values at the start of the build in flight (whose renderer
// is g_dsiEmuSlotOwner): checking the digest (g_emuVerifySkips) only.
std::uint32_t g_dsiEmuSlotBuildIds[27];
std::uint32_t g_dsiEmuSlotBuildKey[27];
const WorldRenderer *g_dsiEmuSlotOwner = nullptr;
unsigned g_dsiEmuVerifySame = 0, g_dsiEmuVerifyDiffer = 0, g_dsiEmuVerifyUnknown = 0;
// The last digest's parts: 0 the section's place and settings and which
// chunks are around, 1 its own ids (uid, block serial), 2 those of the 26
// around, 3/4 its own sky/block light, 5/6 the light read around it.
std::uint32_t g_dsiEmuDigestParts[7] = {};
#endif
unsigned g_dsiOpacityKept = 0;     // builds that kept their visibility graph and occluders
extern bool g_dsiCropLodUsed;
extern bool g_dsiCropSeen;    // RenderBlocks.cpp: a section build met a crop

namespace
{
	// How many source ChunkCache columns (of the up to 3x3 a section's 1-block
	// margin can touch) this renderer will request per incremental step.
	// PLATFORM_WII_RENDERER_DEPENDENCY_REQUESTS_PER_STEP is Wii's own tuned
	// value (3); no PLATFORM_-generic equivalent exists (PS2's builder does not
	// have this section at all -- see src/ps2/minecraft/WorldRendererPs2.cpp),
	// so this follows PC_LEGACY_RENDERER_DEPENDENCY_REQUESTS_PER_STEP's lead
	// (pc/tuning/PcLegacyTuning.h) and picks the most conservative value, 1:
	// DSi's per-frame budget is the tightest of any platform this engine
	// targets, and a missing chunk here does not block drawing (the section
	// simply stays on its previous mesh and retries next step).
	constexpr int_t kDsiRendererDependencyRequestsPerStep = 1;

#if PLATFORM_SKIP_ENCLOSED_OPAQUE_CUBES
	// Mirrors WorldRendererPs2.cpp's ps2OpaqueNeighbour/ps2ExposedCubeFaceMask
	// (and DsiGreedyMesh.cpp's own identical isOpaque/isOpaqueBlockId pair) --
	// kept as its own local copy rather than a shared helper, matching how PS2
	// already keeps its version file-local. A position outside a resident
	// chunk column counts as opaque, same reasoning as both of those: a
	// section at the edge of loaded terrain must never treat an unstreamed
	// neighbour as "exposed" and draw a face into it.
	static bool dsiOpaqueNeighbour(ChunkCache &cache, int_t x, int_t y, int_t z)
	{
		if (y >= 0 && y < Chunk::WORLD_HEIGHT && !cache.hasResidentChunkAtBlock(x, z))
			return true;

		const int_t id = cache.getBlockId(x, y, z);
		if (id <= 0 || id >= Block::BLOCK_REGISTRY_SIZE)
			return false;

		Block *block = Block::blocksList[id];
		if (block == nullptr)
			return false;
		if (Block::staticOpaqueCubeLookupSafe[id])
			return Block::opaqueCubeLookup[id];
		return block->isOpaqueCube();
	}

	// True only if all six neighbours are opaque, i.e. this cube can never
	// contribute a visible face -- renderBlockByRenderType() would tessellate
	// all six sides just to have RenderBlocks' own per-face visibility check
	// discard every one of them. Checked only for simpleOpaqueCube blocks
	// (plain full cubes with default face culling): the same shape of block
	// DsiGreedyMesh.cpp's greedy pass already eligibility-gates on, so this
	// reuses that same safe, narrow precondition rather than a new one.
	static bool dsiFullyEnclosedOpaqueCube(ChunkCache &cache, int_t x, int_t y, int_t z)
	{
		return dsiOpaqueNeighbour(cache, x, y - 1, z) && dsiOpaqueNeighbour(cache, x, y + 1, z) &&
			dsiOpaqueNeighbour(cache, x, y, z - 1) && dsiOpaqueNeighbour(cache, x, y, z + 1) &&
			dsiOpaqueNeighbour(cache, x - 1, y, z) && dsiOpaqueNeighbour(cache, x + 1, y, z);
	}
#endif

	// See dsiGetTotalRendererRebuilds()'s own comment (DsiEarlyInit.h).
	unsigned int g_dsiTotalRendererRebuilds = 0u;
	// See dsiGetTotalBuildRestarts()'s own comment (DsiEarlyInit.h).
	unsigned int g_dsiTotalBuildRestarts = 0u;
	// See dsiGetStackLowWater()'s own comment (DsiEarlyInit.h).
	unsigned long g_dsiStackLowWater = 0ul;
	const char *g_dsiStackLowSite = nullptr;

	// After a publish the staging slot holds the previous live mesh's buffers
	// (raw + compiled list): handed back here rather than kept until the next
	// build, which for every section doubled terrain mesh RAM in steady
	// state. renderStaticMeshDestroy() frees the storage.
	void dsiReleaseStaticMesh(RenderStaticMesh &mesh)
	{
		renderStaticMeshDestroy(mesh);
	}

	// A published, compiled terrain mesh never reads raw again: every replay
	// is compiledCommands (POLY_ALPHA precomputed in compiledAlpha31), and
	// raw -- 32 bytes/vertex, more than twice the compact compiled records --
	// would sit unused until the next rebuild. A mesh that did NOT compile
	// keeps it: the per-vertex fallback replays raw, and
	// dsiRetryStuckLiveMesh() repacks from it.
	void dsiReleaseCompiledRaw(RenderStaticMesh &mesh)
	{
		RenderCapturedMesh &captured = mesh.captured;
		if (!captured.compiledCommands.empty() && !captured.raw.empty())
			std::vector<std::int32_t>().swap(captured.raw);
	}

#if DSI_TERRAIN_FACE_CULL
	// See dsiSetTerrainViewerPosition()'s own comment (DsiEarlyInit.h).
	bool g_dsiTerrainViewerValid = false;
	double g_dsiTerrainViewerX = 0.0, g_dsiTerrainViewerY = 0.0, g_dsiTerrainViewerZ = 0.0;

	// This frame's view-frustum planes for the per-cluster test, captured
	// once per opaque pass by dsiSetTerrainViewerPosition() from the same
	// ClippingHelper the section-level test already uses on this platform,
	// in 16.16 fixed point: plane i keeps world-relative-to-eye points with
	// a*x + b*y + c*z + d >= 0 (normalised, so the value is in blocks).
	// g_dsiFrustumD already folds in the eye, so a section only adds its own
	// origin -- integer-only per section, no soft-float.
	bool g_dsiTerrainFrustumValid = false;
	std::int64_t g_dsiFrustumA[6], g_dsiFrustumB[6], g_dsiFrustumC[6], g_dsiFrustumD[6];
	// g_dsiFrustumD is relative to this whole-block base (the eye, floored),
	// not to world 0: a 16.16 coefficient times a far world coordinate lost
	// up to coord/65536 blocks; times a base-relative one it stays ~1/200.
	int_t g_dsiFrustumBaseX = 0, g_dsiFrustumBaseY = 0, g_dsiFrustumBaseZ = 0;
	// Per frame, so the per-section draw setup is integer only (it was three
	// soft-float double subtractions and multiplies per section, plus a
	// double distance): the eye as base + (whole + fraction) sixteenths --
	// whole = floor((eye - base) * 16), hasFrac whether anything is left --
	// which reproduces dsiEyeToSectionV16()'s truncation exactly; the eye in
	// 1/256 blocks from the base for the near-ring test; and the per-frame
	// plane coefficients of the cluster test.
	std::int32_t g_dsiEyeWhole16[3] = {0, 0, 0};
	bool g_dsiEyeHasFrac[3] = {false, false, false};
	std::int32_t g_dsiEyeQ8[3] = {0, 0, 0};
	// The per-frame fields of the section cull (face-cull margin, frustum
	// flag and margin, the planes' coefficients in v16 units) are written
	// straight into the armed slot (dsiSectionCullSlot()) here; per section
	// drawCapturedTerrain() only adds the eye and the six plane offsets.

	// World eye coordinate -> section-local v16 units (16 per block, the
	// space the section's positions are compiled into), truncated toward zero
	// as (int)((eye - origin) * 16.0) did, from the per-frame decomposition:
	// (base - origin) * 16 + whole is floor(v); truncation adds 1 back when v
	// is negative and not whole. Integers only (checked equal to the double
	// form on 3M random eyes and origins).
	inline std::int32_t dsiEyeToSectionV16Fast(int axis, int_t base, int_t sectionOrigin)
	{
		const std::int32_t k = (base - sectionOrigin) * 16 + g_dsiEyeWhole16[axis];
		return k < 0 && g_dsiEyeHasFrac[axis] ? k + 1 : k;
	}
	// Whole-block section boxes against those planes, at a 1/16 block slack
	// on top of the box margin so rounding can only ever accept more.
	constexpr std::int64_t kDsiSectionFrustumSlack = 65536 / 16;

	// dsiSection16InFrustum(): per plane, all of the section test that does
	// not depend on where the section is -- the plane's offset, the slack and
	// the box's extent on the side the plane's normal picks -- for a 16-block
	// section at the renderer margin, in 32 bits; valid only when all of it
	// fits (see that function).
	constexpr int kDsiRendererBoxMargin = static_cast<int>(PLATFORM_RENDERER_AABB_MARGIN + 0.999f);
	// One plane's four words together, so the test loads each plane with one
	// LDM instead of four arrays' pointers (which spilled to the stack).
	struct DsiSection16Plane
	{
		std::int32_t a, b, c, e;
	};
	DsiSection16Plane g_dsiSection16[6];
	bool g_dsiSection16Valid = false;

	// The per-section cluster planes of drawCapturedTerrain(), in 32 bits:
	// a, b, c as above and the eye-relative offset d. Valid only while every
	// |a|, |b|, |c| < 66560 (unit planes are under 66224) and every
	// |d| < 2^29: for a section within 4095 blocks of the base on each axis,
	// d + a*dx + b*dy + c*dz then stays under 1.36e9 < 2^31 -- the same
	// integer the 64-bit sum gives.
	DsiSection16Plane g_dsiPlane32[6];
	bool g_dsiPlane32Valid = false;

#endif
}

bool dsiGetTerrainViewerPosition(double &x, double &y, double &z)
{
#if DSI_TERRAIN_FACE_CULL
	x = g_dsiTerrainViewerX;
	y = g_dsiTerrainViewerY;
	z = g_dsiTerrainViewerZ;
	return g_dsiTerrainViewerValid;
#else
	(void)x; (void)y; (void)z;
	return false;
#endif
}

void dsiSetTerrainViewerPosition(double x, double y, double z)
{
#if DSI_TERRAIN_FACE_CULL
	// Third person (F5, either side) moves the real camera up to 4 blocks
	// away from this position inside orientCamera()'s modelview; see
	// DSI_FACE_CULL_EYE_MARGIN_THIRD_PERSON. Re-read every pass so toggling
	// the view takes effect the very next frame.
	Minecraft *mc = Minecraft::getMinecraft();
	const bool firstPerson = mc != nullptr && mc->gameSettings != nullptr && mc->gameSettings->thirdPersonView == 0;
	const ClippingHelper *clip = ClippingHelperImpl::current();

	// Everything below is a function of the eye, the six planes, the view
	// mode and constants alone, and this runs three times a frame (the
	// frustum pass, then each terrain pass) with the same three: ~100
	// soft-float double operations each time on the FPU-less ARM9. Same
	// input bits as the last call leave every output as that call set it.
	// The planes are keyed by ClippingHelperImpl's serial (moved whenever
	// init() works them out again): comparing the 24 floats themselves read
	// six rows of frustum[16][16], 64 bytes apart -- six cache line fills,
	// under the terrain DMA's bus traffic, on every call.
	if (clip != nullptr)
	{
		static bool s_memoValid = false;
		static std::uint32_t s_memo[8];
		std::uint32_t key[8];
		std::memcpy(key + 0, &x, sizeof(double));
		std::memcpy(key + 2, &y, sizeof(double));
		std::memcpy(key + 4, &z, sizeof(double));
		key[6] = ClippingHelperImpl::planeSerial();
		key[7] = firstPerson ? 1u : 0u;
		std::uint32_t diff = s_memoValid ? 0u : 1u;
		for (int i = 0; i < 8; ++i)
			diff |= key[i] ^ s_memo[i];
		if (diff == 0u)
			return;
		std::memcpy(s_memo, key, sizeof(key));
		s_memoValid = true;
	}

	g_dsiTerrainViewerX = x;
	g_dsiTerrainViewerY = y;
	g_dsiTerrainViewerZ = z;
	g_dsiTerrainViewerValid = true;
	DsiSectionCull& slot = dsiSectionCullSlot();
	const float marginBlocks = firstPerson ? DSI_FACE_CULL_EYE_MARGIN_FIRST_PERSON : DSI_FACE_CULL_EYE_MARGIN_THIRD_PERSON;
	slot.faceCull = true;
	slot.eyeMargin = static_cast<std::int32_t>(marginBlocks * 16.0f);
	slot.faceThr[6] = INT32_MAX;
	slot.faceThr[7] = INT32_MAX;

	// Planes relative to this same interpolated position (EntityRenderer's
	// Frustrum::setPosition(renderPos...) subtracts exactly it), already
	// including any third-person offset baked into the modelview they were
	// built from -- so unlike the face cull, no camera margin is needed here.
	// A plane that is not unit length means getInstance() has not run yet
	// (all zero) or produced garbage: skip the frustum test, never guess.
	g_dsiTerrainFrustumValid = DSI_CLUSTER_FRUSTUM_CULL != 0;
	const int_t baseX = MathHelper::floor_double(x);
	const int_t baseY = MathHelper::floor_double(y);
	const int_t baseZ = MathHelper::floor_double(z);
	g_dsiFrustumBaseX = baseX;
	g_dsiFrustumBaseY = baseY;
	g_dsiFrustumBaseZ = baseZ;
	{
		const double rel[3] = {x - static_cast<double>(baseX), y - static_cast<double>(baseY), z - static_cast<double>(baseZ)};
		for (int a = 0; a < 3; ++a)
		{
			const double sixteenths = rel[a] * 16.0; // [0, 16)
			const std::int32_t whole = static_cast<std::int32_t>(sixteenths);
			g_dsiEyeWhole16[a] = whole;
			g_dsiEyeHasFrac[a] = static_cast<double>(whole) != sixteenths;
			g_dsiEyeQ8[a] = static_cast<std::int32_t>(rel[a] * 256.0);
		}
	}
	slot.frustumMargin = static_cast<std::int32_t>(DSI_CLUSTER_FRUSTUM_MARGIN_BLOCKS * 65536.0f);
	// Per plane, the length test and the three coefficients come from the
	// floats themselves: the double form was ~30 soft-float operations a
	// plane, ~180 a call, run once a frame whenever the camera moves or turns
	// (~150 us a frame, emulator U21e). Exact: a float times 65536 is exact in
	// float as in double, so its truncation is the same integer; the float
	// length is within 2e-7 of the double one, so outside a 0.001 band around
	// the two limits it gives the same answer, and inside the band (no real
	// plane is there) the double test decides. Only the offset, which sums
	// products with the eye's fraction, stays in double, as before.
	const double relX = static_cast<double>(baseX) - x;
	const double relY = static_cast<double>(baseY) - y;
	const double relZ = static_cast<double>(baseZ) - z;
	for (int i = 0; i < 6 && g_dsiTerrainFrustumValid; ++i)
	{
		const float fa = clip->frustum[i][0], fb = clip->frustum[i][1], fc = clip->frustum[i][2];
		const float lengthSqF = fa * fa + fb * fb + fc * fc;
		bool unitLength = lengthSqF > 0.981f && lengthSqF < 1.019f;
		if (!unitLength && lengthSqF > 0.979f && lengthSqF < 1.021f)
		{
			const double a = fa, b = fb, c = fc;
			const double lengthSq = a * a + b * b + c * c;
			unitLength = lengthSq > 0.98 && lengthSq < 1.02;
		}
		if (!unitLength)
		{
			g_dsiTerrainFrustumValid = false;
			break;
		}
		const std::int32_t coefA = static_cast<std::int32_t>(fa * 65536.0f);
		const std::int32_t coefB = static_cast<std::int32_t>(fb * 65536.0f);
		const std::int32_t coefC = static_cast<std::int32_t>(fc * 65536.0f);
		g_dsiFrustumA[i] = coefA;
		g_dsiFrustumB[i] = coefB;
		g_dsiFrustumC[i] = coefC;
		const double a = fa, b = fb, c = fc, d = clip->frustum[i][3];
		g_dsiFrustumD[i] = static_cast<std::int64_t>((d + a * relX + b * relY + c * relZ) * 65536.0);
		slot.planeA[i] = coefA / 16;
		slot.planeB[i] = coefB / 16;
		slot.planeC[i] = coefC / 16;
		// The section box's corners (see DsiSectionCull): each coefficient
		// times the box's end its sign picks, as the cluster test picks it.
		const std::int32_t pa = slot.planeA[i], pb = slot.planeB[i], pc = slot.planeC[i];
		constexpr std::int32_t lo = DsiDrawTable::kBoxLo, hi = DsiDrawTable::kBoxHi;
		slot.sectionHi[i] = pa * (pa > 0 ? hi : lo) + pb * (pb > 0 ? hi : lo) + pc * (pc > 0 ? hi : lo);
		slot.sectionLo[i] = pa * (pa > 0 ? lo : hi) + pb * (pb > 0 ? lo : hi) + pc * (pc > 0 ? lo : hi);
	}
	slot.frustum = g_dsiTerrainFrustumValid;
	g_dsiSection16Valid = g_dsiTerrainFrustumValid;
	for (int i = 0; i < 6 && g_dsiSection16Valid; ++i)
	{
		// The same coefficients dsiSectionBoxInFrustum() takes (unit planes:
		// each under 1.01 * 65536 < 2^17 in size).
		const std::int64_t a = static_cast<std::int32_t>(g_dsiFrustumA[i]);
		const std::int64_t b = static_cast<std::int32_t>(g_dsiFrustumB[i]);
		const std::int64_t c = static_cast<std::int32_t>(g_dsiFrustumC[i]);
		constexpr std::int64_t lo = -kDsiRendererBoxMargin, hi = 16 + kDsiRendererBoxMargin;
		const std::int64_t e = g_dsiFrustumD[i] + kDsiSectionFrustumSlack + a * (a > 0 ? hi : lo) +
			b * (b > 0 ? hi : lo) + c * (c > 0 ? hi : lo);
		const std::int64_t limit = std::int64_t(1) << 17;
		g_dsiSection16Valid = a > -limit && a < limit && b > -limit && b < limit && c > -limit && c < limit &&
			e > -(std::int64_t(1) << 28) && e < (std::int64_t(1) << 28);
		g_dsiSection16[i] = DsiSection16Plane{static_cast<std::int32_t>(a), static_cast<std::int32_t>(b),
			static_cast<std::int32_t>(c), static_cast<std::int32_t>(e)};
	}
	g_dsiPlane32Valid = g_dsiTerrainFrustumValid;
	for (int i = 0; i < 6 && g_dsiPlane32Valid; ++i)
	{
		const std::int64_t d = g_dsiFrustumD[i];
		const std::int64_t a = g_dsiFrustumA[i], b = g_dsiFrustumB[i], c = g_dsiFrustumC[i];
		constexpr std::int64_t kCoefLimit = 66560;
		g_dsiPlane32Valid = d > -(std::int64_t(1) << 29) && d < (std::int64_t(1) << 29) &&
			a > -kCoefLimit && a < kCoefLimit && b > -kCoefLimit && b < kCoefLimit && c > -kCoefLimit && c < kCoefLimit;
		g_dsiPlane32[i] = DsiSection16Plane{static_cast<std::int32_t>(g_dsiFrustumA[i]),
			static_cast<std::int32_t>(g_dsiFrustumB[i]), static_cast<std::int32_t>(g_dsiFrustumC[i]),
			static_cast<std::int32_t>(d)};
	}
#else
	(void)x;
	(void)y;
	(void)z;
#endif
}

// Section-box frustum test on the fixed-point planes: per plane one
// "positive vertex" (the corner that maximises a*x+b*y+c*z), three 32x32->64
// multiplies, no soft-float. Same answer as ClippingHelper::isBoxInFrustum()
// up to the slack, which only widens it. -1 = planes not captured (caller
// falls back to the float test).
int dsiSectionBoxInFrustum(int minX, int minY, int minZ, int maxX, int maxY, int maxZ)
{
#if DSI_TERRAIN_FACE_CULL
	if (!g_dsiTerrainFrustumValid)
		return -1;
	minX -= g_dsiFrustumBaseX; maxX -= g_dsiFrustumBaseX;
	minY -= g_dsiFrustumBaseY; maxY -= g_dsiFrustumBaseY;
	minZ -= g_dsiFrustumBaseZ; maxZ -= g_dsiFrustumBaseZ;
	for (int i = 0; i < 6; ++i)
	{
		const std::int32_t a = static_cast<std::int32_t>(g_dsiFrustumA[i]);
		const std::int32_t b = static_cast<std::int32_t>(g_dsiFrustumB[i]);
		const std::int32_t c = static_cast<std::int32_t>(g_dsiFrustumC[i]);
		const std::int64_t v = static_cast<std::int64_t>(a) * (a > 0 ? maxX : minX) +
			static_cast<std::int64_t>(b) * (b > 0 ? maxY : minY) +
			static_cast<std::int64_t>(c) * (c > 0 ? maxZ : minZ) + g_dsiFrustumD[i] + kDsiSectionFrustumSlack;
		if (v <= 0)
			return 0;
	}
	return 1;
#else
	(void)minX; (void)minY; (void)minZ; (void)maxX; (void)maxY; (void)maxZ;
	return -1;
#endif
}

// dsiSectionBoxInFrustum() for a 16-block section at margin `margin` (every
// renderer of the grid, from WorldRenderer::updateInFrustrum()), from its
// corner: the same plane values, as 32-bit integers. Per plane the box's
// positive vertex is a*(a > 0 ? x + 16 + m : x - m) + ... = a*x + b*y + c*z
// plus a part that is the same for every such section, worked out with the
// planes (g_dsiSection16[].e). The int64 form's products of a 32-bit
// coefficient and a spilled 32-bit coordinate, and their 64-bit sums, were
// ~200 instructions a section, 2% of a play frame (emulator, U21e). Exact:
// with coefficients under 2^17, coordinates within 2048 blocks of the eye and
// the fixed part under 2^28, no sum here reaches 2^30, so each value is the
// int64 one; anything else is passed to the int64 form. A function of its
// own, in ARM: inlined into EntityRenderer::renderWorld() its loop kept the
// three coordinates and the plane pointers on the stack, ~17 instructions a
// plane (emulator, U22e); here a plane is an LDM, three multiply-adds and a
// compare.
PLATFORM_DSI_ARM_CODE int dsiSection16InFrustum(int posX, int posY, int posZ, int margin)
{
#if DSI_TERRAIN_FACE_CULL
	const std::int32_t rx = posX - g_dsiFrustumBaseX;
	const std::int32_t ry = posY - g_dsiFrustumBaseY;
	const std::int32_t rz = posZ - g_dsiFrustumBaseZ;
	if (!g_dsiSection16Valid || margin != kDsiRendererBoxMargin ||
		static_cast<std::uint32_t>(rx + 2048) >= 4096u || static_cast<std::uint32_t>(ry + 2048) >= 4096u ||
		static_cast<std::uint32_t>(rz + 2048) >= 4096u)
		return dsiSectionBoxInFrustum(posX - margin, posY - margin, posZ - margin,
			posX + 16 + margin, posY + 16 + margin, posZ + 16 + margin);
	int r = 1;
	for (const DsiSection16Plane &p : g_dsiSection16)
	{
		if (p.a * rx + p.b * ry + p.c * rz + p.e <= 0)
		{
			r = 0;
			break;
		}
	}
#if defined(DSI_EMU_TEST)
	static unsigned s_checks = 0;
	if ((++s_checks & 15u) == 0u)
	{
		const int slow = dsiSectionBoxInFrustum(posX - margin, posY - margin, posZ - margin,
			posX + 16 + margin, posY + 16 + margin, posZ + 16 + margin);
		if (slow != r)
			MC_LOG_ERROR("dsi", "section16 frustum mismatch at %d,%d,%d: %d vs %d\n", posX, posY, posZ, r, slow);
	}
#endif
	return r;
#else
	return dsiSectionBoxInFrustum(posX - margin, posY - margin, posZ - margin,
		posX + 16 + margin, posY + 16 + margin, posZ + 16 + margin);
#endif
}

unsigned int dsiGetTotalRendererRebuilds()
{
	return g_dsiTotalRendererRebuilds;
}

bool g_dsiDirtyFromWorldTick = false;

unsigned int dsiGetTotalBuildRestarts()
{
	return g_dsiTotalBuildRestarts;
}

void dsiRecordBuildRestart()
{
	++g_dsiTotalBuildRestarts;
}

// noinline so the probe is a real frame below its caller's, not folded into
// it: the address of a local here is then at or below the caller's own SP.
__attribute__((noinline)) void dsiNoteStackDepth(const char *site)
{
	volatile unsigned char probe = 0;
	const unsigned long sp = static_cast<unsigned long>(reinterpret_cast<std::uintptr_t>(&probe));
	if (g_dsiStackLowWater == 0ul || sp < g_dsiStackLowWater)
	{
		g_dsiStackLowWater = sp;
		g_dsiStackLowSite = site;
	}
}

const char *dsiGetStackLowSite()
{
	return g_dsiStackLowSite != nullptr ? g_dsiStackLowSite : "greedy";
}

unsigned long dsiGetStackLowWater()
{
	return g_dsiStackLowWater;
}

// Section build profile: where a section's build time goes, one line per 32
// published sections -- the greedy face passes, the per-block loop (plants,
// water, non-cube blocks), and the rest of the steps (capture, compile, the
// v16/t16 repack, publish). Log e05ef249 puts the build phase at ~3.2 ms a
// frame for ~1236 sections over the session, tens of ms per section, with no
// breakdown to optimise against.
// The part of a build step that last started, for the scheduler's "mesh call
// ran past its deadline" line (DsiVBlankSlack.cpp).
const char *g_dsiMeshStepPhase = "idle";

namespace
{
struct DsiMeshBuildProfile
{
	std::uint64_t greedyUs = 0;
	std::uint64_t blocksUs = 0;
	std::uint64_t totalUs = 0;
	std::uint64_t repackUs = 0;   // dsiRepackCapturedMeshStep(): v16/t16 + GX command compile
	std::uint64_t publishUs = 0;  // tile-entity lists, mesh swap/release, visibility, bookkeeping
	std::uint64_t captureUs = 0;  // Tessellator captures + staging compile after each pass
	std::uint64_t setupUs = 0;    // step entry: source-chunk checks, fog/LOD setup (part of "other")
	std::uint64_t prepUs = 0;     // per pass iteration: chunk cache, RenderBlocks, tessellator start (part of "other")
	// Inside "blocks": time and count per render type of the blocks the
	// per-block pass tessellates (0 cube, 1 crossed plant, 2 torch, 4 fluid,
	// 6 crops, everything else in slot 7).
	std::uint64_t typeUs[8] = {};
	std::uint32_t typeCount[8] = {};
	// Time per block id in the per-block pass (us), for the top-five line:
	// which blocks make a section's "blocks" share (Java worlds: ~25 ms a
	// section against ~3 in simplified ones, log e966b480).
	std::uint32_t steps = 0;
	std::uint32_t published = 0;
	std::uint32_t greedyFacesBefore = 0;
	// Of the published builds: sections that already showed a mesh (a
	// rebuild), and of those the ones a player edit asked for.
	std::uint32_t rebuilt = 0;
	std::uint32_t urgent = 0;
	// Of the rebuilds, those of a mesh that had geometry (not an empty
	// section built before its chunk existed), and the step time of all
	// rebuilds.
	std::uint32_t rebuiltDrawn = 0;
	std::uint64_t rebuildUs = 0;
	// Per World::DsiMark* bit: rebuilds of a mesh with geometry it caused.
	std::uint32_t reasonCount[6] = {};
#if defined(DSI_EMU_TEST)
	// Emulator test builds: of those rebuilds, the ones that made the very
	// mesh they replaced (same GX words), per cause, and the ones that could
	// not be compared (the shown mesh recoloured by daylight or a held light).
	std::uint32_t sameCount = 0, sameReason[6] = {}, uncompared = 0;
	// Of the rebuilds that made the same mesh, why the digest did not skip
	// them: per bit of WorldRenderer::dsiEmuCheck.
	std::uint32_t sameWhy[11] = {};
#endif
};
DsiMeshBuildProfile g_dsiMeshBuildProfile;

// Adds the scope's elapsed time to `accumulator` on every exit path (the build
// step has several early returns).
struct DsiProfileScope
{
	std::uint64_t &accumulator;
	std::uint64_t start;
	explicit DsiProfileScope(std::uint64_t &acc, const char *phase = nullptr)
		: accumulator(acc), start(PlatformCompat::getMonotonicMicros())
	{
		if (phase != nullptr)
			g_dsiMeshStepPhase = phase;
	}
	~DsiProfileScope() { accumulator += PlatformCompat::getMonotonicMicros() - start; }
};
}

// Running totals of the build step's parts, for whoever times a call from the
// outside (the slack scheduler names the part a late call spent its time in).
void dsiMeshProfileUnits(std::uint32_t out[DSI_MESH_PROFILE_UNITS])
{
	const DsiMeshBuildProfile &profile = g_dsiMeshBuildProfile;
	out[0] = static_cast<std::uint32_t>(profile.setupUs);
	out[1] = static_cast<std::uint32_t>(profile.prepUs);
	out[2] = static_cast<std::uint32_t>(profile.greedyUs);
	out[3] = static_cast<std::uint32_t>(profile.blocksUs);
	out[4] = static_cast<std::uint32_t>(profile.captureUs);
	out[5] = static_cast<std::uint32_t>(profile.repackUs);
	out[6] = static_cast<std::uint32_t>(profile.publishUs);
}

#if defined(DSI_EMU_TEST)
// Set by the publish step: 1 the new mesh is word for word the one it
// replaces, 2 they could not be compared, 0 otherwise.
static int g_dsiEmuSameMesh = 0;
#endif

void WorldRenderer::updateRenderer()
{
	if (!needsUpdate)
		return;
#if defined(DSI_EMU_TEST)
	g_dsiEmuSameMesh = 0;
#endif

	const std::uint64_t startUs = PlatformCompat::getMonotonicMicros();
	const bool hadMesh = isInitialized;
	const bool hadGeometry = hadMesh &&
		(dsiLiveMesh[0].captured.vertexCount + dsiLiveMesh[1].captured.vertexCount +
		 dsiLiveMeshFast[0].captured.vertexCount + dsiLiveMeshFast[1].captured.vertexCount) > 0;
	const bool wasUrgent = urgentRebuild;
	const unsigned skippedBefore = g_dsiBuildsSkipped;
	const bool published = dsiBuildRendererStep(PLATFORM_CHUNK_BUILD_BLOCKS_PER_STEP);
	// A rebuild skipped because nothing it reads changed (counted on its own
	// in the mesh line): not a build here.
	if (g_dsiBuildsSkipped != skippedBefore)
		return;
	DsiMeshBuildProfile &profile = g_dsiMeshBuildProfile;
	const std::uint64_t stepUs = PlatformCompat::getMonotonicMicros() - startUs;
	profile.totalUs += stepUs;
	++profile.steps;
	if (hadMesh)
		profile.rebuildUs += stepUs;
	if (published && hadMesh)
	{
		++profile.rebuilt;
		if (hadGeometry)
		{
			++profile.rebuiltDrawn;
			for (int bit = 0; bit < 6; ++bit)
				if ((dsiBuildReasons >> bit) & 1u)
					++profile.reasonCount[bit];
#if defined(DSI_EMU_TEST)
			if (g_dsiEmuSameMesh == 1)
			{
				++profile.sameCount;
				for (int bit = 0; bit < 6; ++bit)
					if ((dsiBuildReasons >> bit) & 1u)
						++profile.sameReason[bit];
				for (int bit = 0; bit < 11; ++bit)
					if ((dsiEmuCheck >> bit) & 1u)
						++profile.sameWhy[bit];
			}
			else if (g_dsiEmuSameMesh == 2)
				++profile.uncompared;
#endif
		}
		if (wasUrgent)
			++profile.urgent;
	}
	if (published)
		dsiBuildReasons = 0;
	if (published && ++profile.published >= 128)
	{
		const std::uint64_t otherUs = profile.totalUs > profile.greedyUs + profile.blocksUs
			? profile.totalUs - profile.greedyUs - profile.blocksUs : 0;
		MC_LOG_INFO("dsi.perf", "section builds (128): %lluus per section -- greedy=%llu blocks=%llu repack=%llu publish=%llu capture=%llu other=%llu (setup=%llu prep=%llu) us, %u steps\n",
			(unsigned long long)(profile.totalUs / 128u), (unsigned long long)(profile.greedyUs / 128u),
			(unsigned long long)(profile.blocksUs / 128u), (unsigned long long)(profile.repackUs / 128u),
			(unsigned long long)(profile.publishUs / 128u), (unsigned long long)(profile.captureUs / 128u),
			(unsigned long long)(otherUs > profile.repackUs + profile.publishUs + profile.captureUs
				? (otherUs - profile.repackUs - profile.publishUs - profile.captureUs) / 128u : 0u),
			(unsigned long long)(profile.setupUs / 128u),
			(unsigned long long)(profile.prepUs / 128u),
			(unsigned)profile.steps);
		MC_LOG_INFO("dsi.perf", "section builds (128): %u rebuilds (%u of a mesh with geometry, %u player edits) took %llu%% of the time, smooth=%d\n",
			(unsigned)profile.rebuilt, (unsigned)profile.rebuiltDrawn, (unsigned)profile.urgent,
			(unsigned long long)(profile.totalUs > 0 ? profile.rebuildUs * 100u / profile.totalUs : 0u),
			(int)Minecraft::isAmbientOcclusionEnabled());
		{
			// The five block ids most often behind world-tick marks since the last line.
			extern std::uint16_t g_dsiTickMarkIds[256];
			char top[96];
			int len = 0;
			for (int pick = 0; pick < 5; ++pick)
			{
				int best = -1;
				for (int id = 0; id < 256; ++id)
					if (g_dsiTickMarkIds[id] != 0 && (best < 0 || g_dsiTickMarkIds[id] > g_dsiTickMarkIds[best]))
						best = id;
				if (best < 0)
					break;
				len += std::snprintf(top + len, sizeof(top) - (std::size_t)len, " %d:%u", best, (unsigned)g_dsiTickMarkIds[best]);
				g_dsiTickMarkIds[best] = 0;
			}
			top[len] = '\0';
			for (int id = 0; id < 256; ++id)
				g_dsiTickMarkIds[id] = 0;
#if defined(DSI_EMU_TEST)
			MC_LOG_INFO("dsi.perf", "tick marks by block id:%s\n", top);
#else
			MC_LOG_DEBUG("dsi.perf", "tick marks by block id:%s\n", top);
#endif
		}
		MC_LOG_INFO("dsi.perf", "section rebuild causes (128): light=%u edit=%u populate=%u publish=%u tick=%u fluid=%u (translucent-only builds so far: %u)\n",
			(unsigned)profile.reasonCount[0], (unsigned)profile.reasonCount[1], (unsigned)profile.reasonCount[2],
			(unsigned)profile.reasonCount[3], (unsigned)profile.reasonCount[4], (unsigned)profile.reasonCount[5],
			g_dsiFluidOnlyBuilds);
#if defined(DSI_EMU_TEST)
		MC_LOG_INFO("dsi.perf", "section rebuilds (128) that made the mesh they replaced: %u (light=%u tick=%u fluid=%u), not compared %u; skips so far %u, checked %u same %u other %u daylight moved\n",
			(unsigned)profile.sameCount, (unsigned)profile.sameReason[0], (unsigned)profile.sameReason[4],
			(unsigned)profile.sameReason[5], (unsigned)profile.uncompared, g_dsiBuildsSkipped,
			g_dsiEmuVerifySame, g_dsiEmuVerifyDiffer, g_dsiEmuVerifyUnknown);
		MC_LOG_INFO("dsi.perf", "same-mesh rebuilds not skipped (128): digest unset: written during build=%u forgotten=%u; eye decisions: mixed in the build=%u changed since=%u; changed: place/chunks=%u own ids=%u ids around=%u own sky=%u own block=%u sky around=%u block around=%u\n",
			(unsigned)profile.sameWhy[0], (unsigned)profile.sameWhy[2], (unsigned)profile.sameWhy[1],
			(unsigned)profile.sameWhy[3], (unsigned)profile.sameWhy[4], (unsigned)profile.sameWhy[5],
			(unsigned)profile.sameWhy[6], (unsigned)profile.sameWhy[7], (unsigned)profile.sameWhy[8],
			(unsigned)profile.sameWhy[9], (unsigned)profile.sameWhy[10]);
#endif
		profile = DsiMeshBuildProfile{};
	}
}

namespace
{
std::uint32_t g_dsiBuildSerialCounter = 0;

// ChunkCaches shared by the build steps. Each step used to construct its own
// (the nine chunk lookups and the section-base table, ~4k instructions) and a
// section takes dozens of steps. A cache aliases only storage the chunks own,
// so it stays valid while the same build runs against the same chunk
// topology: anything that loads or unloads a chunk changes the provider's
// topology version, and a restarted build gets a new serial.
//
// A pool, not one slot: the scheduler steps several sections a frame in
// rotation, and with one shared slot each of them evicted the others' cache --
// log 76b9c023: 4.3 ms of every section ("prep", 160 us a step) went to
// rebuilding it. One slot per section in flight, least recently used replaced.
#if defined(DSI_NTR_BUILD)
// The plain DS builds one section at a time (DSI_MAX_CONCURRENT_BUILDS 1) plus
// an edit's urgent one: two slots, 5 KB of static RAM back.
constexpr int kDsiChunkCacheSlots = 2;
#else
constexpr int kDsiChunkCacheSlots = 4;
#endif
struct DsiChunkCacheSlot
{
	alignas(ChunkCache) unsigned char storage[sizeof(ChunkCache)];
	bool live = false;
	std::uint32_t serial = 0;
	std::uint32_t topology = 0;
	std::uint32_t lastUse = 0;
	World *world = nullptr;
	int_t x0 = 0, y0 = 0, z0 = 0;
};
DsiChunkCacheSlot g_dsiChunkCacheSlots[kDsiChunkCacheSlots];
std::uint32_t g_dsiChunkCacheClock = 0;

ChunkCache &dsiAcquireChunkCache(World *world, std::uint32_t serial, int_t x0, int_t y0, int_t z0,
	int_t x1, int_t y1, int_t z1)
{
	const std::uint32_t topology = world->getChunkTopologyVersion();
	DsiChunkCacheSlot *victim = &g_dsiChunkCacheSlots[0];
	for (DsiChunkCacheSlot &slot : g_dsiChunkCacheSlots)
	{
		if (slot.live && topology != 0 && slot.serial == serial && slot.topology == topology && slot.world == world &&
			slot.x0 == x0 && slot.y0 == y0 && slot.z0 == z0)
		{
			slot.lastUse = ++g_dsiChunkCacheClock;
			return *reinterpret_cast<ChunkCache *>(slot.storage);
		}
		// Empty slots first, then the one not used for longest.
		if (!slot.live || (victim->live && slot.lastUse < victim->lastUse))
			victim = &slot;
	}
	DsiChunkCacheSlot &slot = *victim;
	if (slot.live)
		reinterpret_cast<ChunkCache *>(slot.storage)->~ChunkCache();
	slot.live = false;
	ChunkCache *cache = new (slot.storage) ChunkCache(world, x0 - 1, y0 - 1, z0 - 1, x1 + 1, y1 + 1, z1 + 1);
	slot.live = true;
	slot.serial = serial;
	slot.topology = topology;
	slot.world = world;
	slot.x0 = x0;
	slot.y0 = y0;
	slot.z0 = z0;
	slot.lastUse = ++g_dsiChunkCacheClock;
	return *cache;
}
}

void WorldRenderer::dsiResetBuildState()
{
	dsiBuildSerial = ++g_dsiBuildSerialCounter;
	dsiBuildActive = false;
	dsiBuildSourceAvailability = 0u;
	dsiBuildSourceAvailabilityValid = false;
	dsiSetupTopology = 0;
	dsiWaitTopology = 0;
	dsiBuildPass = 0;
	dsiBuildCursor = 0;
	dsiDeferredCells.clear();
	dsiDeferredPos = 0;
	dsiDeferredSorted = false;
	dsiBuildWaterLayer = 0;
	dsiBuildGreedyFace = 0;
	dsiBuildGreedySlice = 0;
	dsiBuildSlabStarted = false;
	dsiBuildSlabReady = false;
	dsiBuildFluidOnly = false;
	dsiBuildHasPass1 = false;
	dsiBuildHasIce = false;
	dsiBuildHasSnow = false;
	dsiBuildChunkLit = false;
	dsiBuildDirtyDuringBuild = false;
	dsiStepDidWork = false;
	dsiBuildTileEntityRenderers.clear();
	dsiBuildOpaqueCount = 0;
	// The build-only block (buffers, staging meshes, opacity map) goes back
	// whole; the next build that touches any of it gets a fresh, empty one.
	dsiReleaseScratch();
	for (int_t p = 0; p < 2; ++p)
	{
		dsiBuildVertexCount[p] = 0;
		dsiBuildVertexCountFast[p] = 0;
		dsiBuildHasTexture[p] = false;
		dsiBuildHasColor[p] = false;
		dsiBuildHasBrightness[p] = false;
		dsiBuildNeedsAlphaTest[p] = false;
		dsiBuildDrew[p] = false;
		dsiRepackStage[p] = 0;
		dsiRepackCursor[p] = 0;
		dsiRepackRetryCount[p] = 0;
		dsiRepackStageFast[p] = 0;
		dsiRepackCursorFast[p] = 0;
		dsiRepackRetryCountFast[p] = 0;
	}
}

namespace
{
// What the viewer's eye decides in a section build (dsiEyeDecisions()): the
// section's nearest point is beyond DSI_DECORATIVE_CULL_DISTANCE_SQ (wider
// greedy merges), or beyond DSI_CROP_LOD_DISTANCE_SQ (crops as two planes),
// or there is no eye (the Nether, no viewer) and neither applies. A build's
// key adds whether it met a crop (then the crop form mattered) and whether
// the decisions changed between its steps (nothing can be skipped against
// it); 0xFF before its first step.
constexpr std::uint8_t kDsiEyeFarMerge = 0x01;
constexpr std::uint8_t kDsiEyeFarCrops = 0x02;
constexpr std::uint8_t kDsiEyeNone = 0x04;
constexpr std::uint8_t kDsiEyeDecided = kDsiEyeFarMerge | kDsiEyeFarCrops | kDsiEyeNone;
constexpr std::uint8_t kDsiEyeCropsSeen = 0x20;
constexpr std::uint8_t kDsiEyeMixed = 0x40;
constexpr std::uint8_t kDsiEyeUnset = 0xFF;

// The viewer's eye as section builds read it (the render view entity's
// position, as floats); false in the Nether or with no viewer.
bool dsiBuildEye(float &ex, float &ey, float &ez)
{
	Minecraft *mc = Minecraft::getMinecraft();
	if (mc == nullptr || mc->renderViewEntity == nullptr || mc->theWorld == nullptr ||
		mc->theWorld->worldProvider == nullptr || mc->theWorld->worldProvider->isNether)
		return false;
	EntityLiving *e = mc->renderViewEntity;
	ex = static_cast<float>(e->posX);
	ey = static_cast<float>(e->posY + e->getEyeHeight());
	ez = static_cast<float>(e->posZ);
	return true;
}

// The eye's decisions for the section [x0,x1] x [y0,y1] x [z0,z1], measured
// from its nearest point: all that a build takes from where the viewer is
// (the per-block decoration cull is off, DSI_DECORATION_DISTANCE_CULL).
std::uint8_t dsiEyeDecisions(bool haveEye, float ex, float ey, float ez, int_t x0, int_t y0, int_t z0, int_t x1,
	int_t y1, int_t z1)
{
	if (!haveEye)
		return kDsiEyeNone;
	const float nx = std::max(static_cast<float>(x0), std::min(ex, static_cast<float>(x1)));
	const float ny = std::max(static_cast<float>(y0), std::min(ey, static_cast<float>(y1)));
	const float nz = std::max(static_cast<float>(z0), std::min(ez, static_cast<float>(z1)));
	const float dx = ex - nx, dy = ey - ny, dz = ez - nz;
	const float nearSq = dx * dx + dy * dy + dz * dz;
	std::uint8_t key = 0;
	if (nearSq > DSI_DECORATIVE_CULL_DISTANCE_SQ)
		key |= kDsiEyeFarMerge;
	if (nearSq > DSI_CROP_LOD_DISTANCE_SQ)
		key |= kDsiEyeFarCrops;
#if DSI_DECORATION_DISTANCE_CULL
	// The per-block cull decides alike for every cell only well inside or
	// well beyond its distance.
	const float fx = std::max(ex - static_cast<float>(x0), static_cast<float>(x1) - ex);
	const float fy = std::max(ey - static_cast<float>(y0), static_cast<float>(y1) - ey);
	const float fz = std::max(ez - static_cast<float>(z0), static_cast<float>(z1) - ez);
	if (!(fx * fx + fy * fy + fz * fz + 1.0f < DSI_DECORATIVE_CULL_DISTANCE_SQ) &&
		!(nearSq > DSI_DECORATIVE_CULL_DISTANCE_SQ + 1.0f))
		key |= kDsiEyeMixed;
#endif
	return key;
}

// A rebuild deciding `now` decides as the build behind `published` did: the
// same merges, and the same crop form if that build met crops.
inline bool dsiEyeSameDecisions(std::uint8_t published, std::uint8_t now)
{
	if (((published | now) & kDsiEyeMixed) != 0)
		return false;
	const std::uint8_t care = static_cast<std::uint8_t>(
		kDsiEyeFarMerge | kDsiEyeNone | ((published & kDsiEyeCropsSeen) != 0 ? kDsiEyeFarCrops : 0));
	return ((published ^ now) & care) == 0;
}
}

// A build being abandoned/restarted only ever has a half-finished staging
// mesh, never a published live one -- dsiLiveMesh is untouched here.
void WorldRenderer::dsiReleaseScratch()
{
	if (!dsiScratchPtr)
		return;
	for (int_t p = 0; p < 2; ++p)
	{
		dsiReleaseStaticMesh(dsiScratchPtr->stagingMesh[p]);
		dsiReleaseStaticMesh(dsiScratchPtr->stagingMeshFast[p]);
	}
	dsiScratchPtr.reset();
}

void WorldRenderer::dsiBeginBuildState()
{
	const bool publishedCropLod = dsiCropLod;
	dsiResetBuildState();
	dsiCropLod = false;
	dsiBuildActive = true;
	// This build reads every change marked so far; marks from here on belong
	// to the next rebuild (markDirtyFromLighting()).
	dsiFirstSoftMarkUs = 0;
	dsiLastSoftMarkUs = 0;
	dsiBuildReasons |= dsiDirtyReasons;
	dsiDirtyReasons = 0;
	if (dsiDigestPrecomputed)
		dsiDigestPrecomputed = false; // the skip check just worked it out
	else if (DSI_SKIP_UNCHANGED_REBUILDS)
	{
		dsiComputeInputDigest(dsiBuildInputDigest, dsiBuildWriteSum);
#if defined(DSI_EMU_TEST)
		// A build started over (a chunk around came or went) or begun without
		// the check: what the check predicted was for other inputs.
		dsiEmuPredictedSame = false;
#endif
	}
#if defined(DSI_EMU_TEST)
	std::memcpy(dsiEmuBuildParts, g_dsiEmuDigestParts, sizeof dsiEmuBuildParts);
	if (g_emuVerifySkips != 0)
	{
		dsiEmuFullDigest(dsiEmuBuildFull);
		dsiEmuSlots(g_dsiEmuSlotBuildIds, g_dsiEmuSlotBuildKey);
		g_dsiEmuSlotOwner = this;
	}
#endif
	dsiBuildEyeKey = kDsiEyeUnset;
	dsiBuildCullSubmerged = g_dsiViewCullsSubmerged;
	// Water moved and nothing else: only the translucent pass can differ
	// (World::dsiMarkFluidOnly). Needs a published opaque pass to keep, and
	// one that left no face out under the water: the water that hid it may
	// be what moved.
	dsiBuildFluidOnly = DSI_FLUID_ONLY_REBUILD && isInitialized && dsiBuildReasons == World::DsiMarkFluid &&
		!dsiSubmergedCulled;
	if (dsiBuildFluidOnly)
		dsiCropLod = publishedCropLod; // the kept opaque pass's crops
}

bool WorldRenderer::isTerrainBuildInProgress() const
{
	return dsiBuildActive;
}

bool WorldRenderer::lastTerrainBuildStepDidWork() const
{
	return dsiStepDidWork;
}

bool WorldRenderer::dsiBuildRendererStep(int_t blockBudget)
{
	dsiDynCompileSection(true, (int)posX, (int)posY, (int)posZ);
	struct DynSectionEnd { ~DynSectionEnd() { dsiDynCompileSection(false, 0, 0, 0); } } dsiDynSectionEnd;
	const uint64_t dsiStepEntryUs = PlatformCompat::getMonotonicMicros();
	g_dsiMeshStepPhase = "setup";
	dsiStepDidWork = false;
	if (worldObj == nullptr)
	{
		dsiResetBuildState();
		needsUpdate = false;
		return true;
	}

	const int_t x0 = posX;
	const int_t y0 = posY;
	const int_t z0 = posZ;
	const int_t x1 = posX + sizeWidth;
	const int_t y1 = posY + sizeHeight;
	const int_t z1 = posZ + sizeDepth;

	// Do not bake temporary air into a partial mesh. Snapshot every source
	// column ChunkCache can sample so a streamed neighbour appearing or
	// disappearing between two bounded steps restarts only this staging mesh
	// instead of mixing two source states -- see the identical comment on
	// WII_PLATFORM's wiiBuildRendererStep() this mirrors.
	unsigned int sourceAvailability = 0u;
	// Log 9d5c5402: ~70 us of every build step (2.5 ms of a ~42 ms section,
	// ~36 steps each) went to this preamble before any block was meshed.
	// Its nine chunk lookups can only change answer when a chunk is loaded or
	// unloaded, which bumps the topology version: same version as the last
	// step that ran the check, same availability.
	const std::uint32_t dsiTopology = worldObj->getChunkTopologyVersion();
	if (dsiTopology != 0u && dsiTopology == dsiWaitTopology)
		return false;
	if (dsiBuildActive && dsiBuildSourceAvailabilityValid && dsiTopology != 0u && dsiTopology == dsiSetupTopology)
	{
		sourceAvailability = dsiBuildSourceAvailability;
	}
	else
	{
		const int_t ccx0 = JavaArithmetic::intShr(x0 - 1, 4);
		const int_t ccx1 = JavaArithmetic::intShr(x1 + 1, 4);
		const int_t ccz0 = JavaArithmetic::intShr(z0 - 1, 4);
		const int_t ccz1 = JavaArithmetic::intShr(z1 + 1, 4);
		unsigned int sourceBit = 1u;
		for (int_t ccx = ccx0; ccx <= ccx1; ++ccx)
		{
			for (int_t ccz = ccz0; ccz <= ccz1; ++ccz, sourceBit <<= 1)
			{
				if (worldObj->chunkExists(ccx, ccz))
					sourceAvailability |= sourceBit;
			}
		}

		if (dsiBuildSourceAvailabilityValid &&
			dsiBuildSourceAvailability != sourceAvailability)
		{
			dsiBeginBuildState();
			dsiBuildSourceAvailability = sourceAvailability;
			dsiBuildSourceAvailabilityValid = true;
			return false;
		}

		int_t requestedDependencies = 0;
		sourceBit = 1u;
		for (int_t ccx = ccx0; ccx <= ccx1; ++ccx)
		{
			for (int_t ccz = ccz0; ccz <= ccz1; ++ccz, sourceBit <<= 1)
			{
				if ((sourceAvailability & sourceBit) != 0u ||
					!worldObj->isChunkInLoadRadius(ccx, ccz))
					continue;

				worldObj->getChunkFromChunkCoords(ccx, ccz);
				++requestedDependencies;
				if (requestedDependencies >= kDsiRendererDependencyRequestsPerStep)
				{
					dsiWaitTopology = dsiTopology;
					return false;
				}
			}
		}
		if (requestedDependencies > 0)
		{
			dsiWaitTopology = dsiTopology;
			return false;
		}
	}

	// What the viewer's eye decides in this step (and would in a rebuild
	// now): the wider greedy merges and the two-plane crops below.
	float dsiEyeX = 0.0f, dsiEyeY = 0.0f, dsiEyeZ = 0.0f;
	const bool dsiHaveEye = dsiBuildEye(dsiEyeX, dsiEyeY, dsiEyeZ);
	const std::uint8_t dsiStepEyeKey = dsiEyeDecisions(dsiHaveEye, dsiEyeX, dsiEyeY, dsiEyeZ, x0, y0, z0, x1, y1, z1);
	if (!dsiBuildActive)
	{
#if defined(DSI_EMU_TEST)
		// Why the check below may not skip this rebuild (bits): 1 the published
		// build saw writes while it ran, 2 the eye's decisions changed while it
		// ran, 4 its digest was forgotten, 8 they differ now; 16 << part: that
		// part of the digest changed.
		dsiEmuCheck = 0;
		if (isInitialized && !dsiInputDigestValid)
			dsiEmuCheck |= dsiEmuWritten ? 1u : 4u;
		if (isInitialized && !dsiEyeSameDecisions(dsiInputEyeKey, dsiStepEyeKey))
			dsiEmuCheck |= (dsiInputEyeKey & kDsiEyeMixed) != 0 ? 2u : 8u;
#endif
		// Nothing this build would read has changed since the published mesh's
		// build started: it would make that same mesh again. Light marks a box
		// around every cell a flood fill touches (darkened and refilled to the
		// same level included) and edits mark the 27 sections around them, so
		// many marks change nothing a section shows.
		if (DSI_SKIP_UNCHANGED_REBUILDS && isInitialized && dsiInputDigestValid &&
			dsiEyeSameDecisions(dsiInputEyeKey, dsiStepEyeKey))
		{
			std::uint32_t digest[2];
			dsiComputeInputDigest(digest, dsiBuildWriteSum);
			dsiBuildInputDigest[0] = digest[0];
			dsiBuildInputDigest[1] = digest[1];
			dsiDigestPrecomputed = true; // dsiBeginBuildState() below takes it
#if defined(DSI_EMU_TEST)
			for (int part = 0; part < 7; ++part)
				if (g_dsiEmuDigestParts[part] != dsiEmuParts[part])
					dsiEmuCheck |= static_cast<std::uint16_t>(16u << part);
			dsiEmuPredictedSame = false;
			if (g_emuVerifySkips != 0 && digest[0] == dsiInputDigest[0] && digest[1] == dsiInputDigest[1])
				dsiEmuPredictedSame = true;
			else
#endif
			if (digest[0] == dsiInputDigest[0] && digest[1] == dsiInputDigest[1])
			{
				dsiDigestPrecomputed = false;
				++g_dsiBuildsSkipped;
				dsiDirtyReasons = 0;
				needsUpdate = false;
				return true;
			}
		}
		dsiBeginBuildState();
		dsiBuildSourceAvailability = sourceAvailability;
		dsiBuildSourceAvailabilityValid = true;
	}
	// The eye's decisions, the same in every step of the build or mixed.
	if (dsiBuildEyeKey == kDsiEyeUnset)
		dsiBuildEyeKey = dsiStepEyeKey;
	else if (((dsiBuildEyeKey ^ dsiStepEyeKey) & kDsiEyeDecided) != 0 || (dsiStepEyeKey & kDsiEyeMixed) != 0)
		dsiBuildEyeKey |= kDsiEyeMixed;
	// The slabs this step fills leave out faces under a fluid as the build
	// started out doing (other sections' builds may have run in between).
	g_dsiCullSubmerged = dsiBuildCullSubmerged;
	dsiSetupTopology = dsiTopology;

	const int_t totalBlocks = sizeWidth * sizeHeight * sizeDepth;
	if (blockBudget <= 0)
		blockBudget = totalBlocks;

	// Decorative-only distance cull: grass/flowers/crops etc. (the purely
	// decorative crossed-quad render types -- never a full face a neighbour
	// needs for its own occlusion) are hard to make out once DSi's short-
	// range fog has mostly obscured them anyway (EntityRenderer.cpp's
	// PLATFORM_CONSOLE_LOW formula puts fogStart at ~55% of the loaded
	// edge -- see DsiWorldTuning.h's DSI_DECORATIVE_CULL_DISTANCE_SQ), so
	// this skips baking their geometry into the mesh near that edge instead
	// of building faces nobody can really see. Computed once per build step
	// (not per block): cheap, and a build step's geometry decisions only
	// need to be approximately right, not synced to the sub-tick
	// interpolated eye position an actual frame's draw uses.
	//
	// Same gating as RenderGlobal.cpp's dsiSectionBeyondFog() call (isNether),
	// and a smaller threshold than that function's own full render-edge
	// distance: dsiSectionBeyondFog() already drops a section's ENTIRE mesh
	// once nothing in it could possibly show; this only thins what a still-
	// submitted section bakes, well before that point, for the specific
	// shapes fog hides first. Solid blocks (every other render type) are
	// never skipped by this.
	//
	// No longer gated on !Config::isFogOff(), by explicit request: this (and
	// the greedy-mesh-far-LOD override right below, which shares this same
	// gate) now applies purely by distance regardless of the Fog On/Off
	// setting -- previously both silently turned themselves off the moment
	// fog did, since the condition lived here unconditionally. Real trade-
	// off, accepted on purpose: with fog manually turned off, grass/flowers
	// thinning out and terrain merging more aggressively past
	// DSI_DECORATIVE_CULL_DISTANCE_SQ is now visible instead of hidden by
	// haze, in exchange for keeping the performance win in that case too.
	const bool dsiCullDecorationByFog = dsiHaveEye;
	const float dsiDecorEyeX = dsiEyeX, dsiDecorEyeY = dsiEyeY, dsiDecorEyeZ = dsiEyeZ;
	(void)dsiCullDecorationByFog;
	(void)dsiDecorEyeX;
	(void)dsiDecorEyeY;
	(void)dsiDecorEyeZ;

	// Greedy-mesh LOD experiment (dsi_set_greedy_max_merge_override()'s own
	// comment, DsiGreedyMesh.h): reuses the exact same eye position and fog
	// gate just computed above, measured against the NEAREST point of this
	// section's AABB to the eye (clamp each axis into [x0,x1)/[y0,y1)/[z0,z1)
	// then measure from there) rather than the section's centre. Real-
	// hardware evidence this corrects: a centre check requires the WHOLE 16-
	// block-wide section to sit beyond DSI_DECORATIVE_CULL_DISTANCE_SQ before
	// the override ever applies, and DSi's own render edge sits at only
	// PLATFORM_VISIBLE_CHUNK_RADIUS*16 (16) blocks -- dsiSectionBeyondFog()
	// drops a section entirely once NOTHING in it could show, so there is
	// barely any room left for a section's CENTRE specifically to clear the
	// threshold first. The first build confirmed this: greedyFaces/greedyQuads
	// stayed flat at ~1.85-1.94 (exactly DSI_GREEDY_MAX_MERGE=2's own range)
	// for an entire session, never once showing the wider merges
	// DSI_GREEDY_MAX_MERGE_FAR=4 should produce -- the override was never
	// actually firing. The nearest-point form instead fires the moment ANY
	// part of the section first crosses into the fog-hidden band, matching
	// what an aggregate faces/quads ratio could not show.
	// Both distances are measured once, in dsiEyeDecisions(), which the skip
	// check above compares too.
	dsi_set_greedy_max_merge_override((dsiStepEyeKey & kDsiEyeFarMerge) != 0 ? DSI_GREEDY_MAX_MERGE_FAR : -1);
	g_dsiCropLod = (dsiStepEyeKey & kDsiEyeFarCrops) != 0;
	g_dsiCropLodUsed = false;
	g_dsiCropSeen = false;
	// Whatever this step built with a far-form crop marks the section for a
	// rebuild when the viewer comes near (drawCapturedTerrain()); any crop
	// makes the crop form one of the build's decisions.
	struct CropLodNote
	{
		WorldRenderer *self;
		~CropLodNote()
		{
			if (g_dsiCropLodUsed)
				self->dsiCropLod = true;
			if (g_dsiCropSeen && self->dsiBuildEyeKey != kDsiEyeUnset)
				self->dsiBuildEyeKey |= kDsiEyeCropsSeen;
			g_dsiCropLodUsed = false;
			g_dsiCropSeen = false;
		}
	} cropLodNote{this};

	const uint64_t stepStartUs = PlatformCompat::getMonotonicMicros();
	// The last clock read of the per-block loop: a drawn block's time runs
	// from there (one read a block instead of two; the cells skipped between
	// two drawn blocks are a few instructions each).
	std::uint64_t dsiLastBlockUs = stepStartUs;
	g_dsiMeshBuildProfile.setupUs += stepStartUs - dsiStepEntryUs;
	// The repack at the end of this step runs on this step's clock.
	struct DsiStepClock
	{
		explicit DsiStepClock(std::uint64_t startUs) { g_dsiMeshStepStartUs = startUs; }
		~DsiStepClock() { g_dsiMeshStepStartUs = 0; }
	} dsiStepClock(stepStartUs);
	int_t processed = 0;

	while (dsiBuildPass < 2)
	{
		if (dsiBuildPass == 1 && !dsiBuildHasPass1)
		{
			dsiBuildPass = 2;
			dsiBuildCursor = 0;
			dsiDeferredCells.clear();
			dsiDeferredPos = 0;
			dsiDeferredSorted = false;
			break;
		}
		if (dsiBuildFluidOnly && dsiBuildPass == 0)
		{
			// Translucent pass only. Its row tables come from the section's
			// slab, which may hold the blocks of an earlier build: read
			// again (a few percent of a full build), the faces and the opaque
			// block walk skipped. Pass 1 always runs: water may have just
			// arrived in a section that had none.
			if (DSI_GREEDY_MESH_RUNTIME_ENABLED && !Config::isConnectedTextures() && !Config::isNaturalTextures() &&
				!dsiBuildSlabReady)
			{
				DsiProfileScope prepScope(g_dsiMeshBuildProfile.prepUs, "prep");
				ChunkCache &slabCache = dsiAcquireChunkCache(worldObj, dsiBuildSerial, x0, y0, z0, x1, y1, z1);
				// The biome state a kept slab's tints are checked against.
				dsi_fluid_color_context(worldObj, worldObj->getChunkTopologyVersion(), g_dsiSectionLayoutEpoch,
					RenderEngine::textureEpoch());
				const bool done = dsi_greedy_prepare_section(slabCache, (int)x0, (int)y0, (int)z0, !dsiBuildSlabStarted);
				dsiBuildSlabStarted = true;
				++processed;
				dsiStepDidWork = true;
				if (!done)
					return false; // the other half on the next step
				dsiBuildSlabReady = true;
			}
			dsiBuildHasPass1 = true;
			dsiBuildHasIce = true; // the end-of-pass ice/water merges find what is there
			dsiRepackStage[0] = 2;
			dsiRepackStageFast[0] = 2;
			dsiBuildPass = 1;
			dsiBuildCursor = 0;
			dsiDeferredCells.clear();
			dsiDeferredPos = 0;
			dsiDeferredSorted = false;
			dsiBuildWaterLayer = 0;
			++g_dsiFluidOnlyBuilds;
		}

		const std::uint64_t dsiPrepStartUs = PlatformCompat::getMonotonicMicros();
		Chunk::isLit = false;
		ChunkCache &chunkcache = dsiAcquireChunkCache(worldObj, dsiBuildSerial, x0, y0, z0, x1, y1, z1);
		RenderBlocks renderblocks(&chunkcache);
		renderblocks.fluidHeightMemoEnabled = true; // one build step: the world holds still
		Tessellator *tessellator = &Tessellator::instance;
		tessellator->startDrawingQuads();
		tessellator->setTranslationD(-(double)posX, -(double)posY, -(double)posZ);
		// Disarmed again right after captureFastPreconverted() below, the
		// only consumer of what this lets through -- see the flag's own
		// comment (Tessellator.h). No return sits between the two.
		tessellator->dsiTerrainFastEmit = true;
		// Non-cube faces merged across this step (RenderBlocks.cpp), opaque pass.
		RenderBlocks::dsiFaceMergeBegin(dsiBuildPass == 0);
#if PLATFORM_ENABLE_GREEDY_MESH
		dsi_greedy_new_step();
		dsi_fluid_color_context(worldObj, worldObj->getChunkTopologyVersion(), g_dsiSectionLayoutEpoch,
			RenderEngine::textureEpoch());
#endif
		// The fast stream compiled to GX records as it is emitted, inside the
		// loops below so their deadline checks see the compile's cost too.
#if !defined(DSI_BENCH_NO_FASTCOMPILE)
		tessellator->dsiFastCompileTarget = &dsiBuildFastAcc[dsiBuildPass];
		tessellator->dsiFastCompileCount = &dsiBuildVertexCountFast[dsiBuildPass];
		tessellator->dsiFastCompileExpected = dsiLiveMeshFast[dsiBuildPass].captured.vertexCount;
		tessellator->dsiFastCompileCullable = DSI_TERRAIN_FACE_CULL && !DSI_NO_EXTRA_CULLING && dsiBuildPass == 0;
#endif
		auto dsiDrainFastStream = [&]() { tessellator->drainFastToTarget(Tessellator::kDsiFastCompileBatchVertices); };

		bool stepDrew = false;
		const std::uint64_t dsiPhaseStartUs = PlatformCompat::getMonotonicMicros();
		g_dsiMeshBuildProfile.prepUs += dsiPhaseStartUs - dsiPrepStartUs;
		g_dsiMeshStepPhase = "blocks";
		bool dsiPhaseGreedy = false;
		bool dsiBuriedSkip = false; // set by the greedy block below; always declared
#if PLATFORM_ENABLE_GREEDY_MESH
		// Greedy pass: a bounded run of independent planes from one face
		// direction per build step, not all six directions at once -- mirrors
		// WorldRendererPs2.cpp's own identically-shaped guard (see its comment
		// there on why: the whole-section-in-one-step version is what produced
		// PS2's original build-time spikes). A plane lies on exactly one face
		// direction's slice, so planes can never merge across directions, which
		// is what makes slicing safe to pause/resume without ever re-emitting
		// or skipping a merge. DsiGreedyMesh.cpp's own header comment covers
		// the one deviation from PS2's version (merged-quad UV does not scale
		// with width/height -- no DS hardware region-repeat to tile against).
		//
		// Config::isConnectedTextures()/isNaturalTextures() mirror PS2's own
		// allowOptiFineGreedyMesh guard: both features vary a block's texture
		// per-neighbour/per-position, which the greedy pass's FaceKey (one
		// texture id per merged run) cannot represent.
		// DSI_GREEDY_MESH_RUNTIME_ENABLED (DsiWorldTuning.h): emergency kill
		// switch. The first real-hardware run with the greedy path actually
		// reachable (isConnectedTextures() used to default to true on DSi,
		// which forced dsiAllowGreedyMesh off below -- now fixed) hit a
		// catastrophic steady-state regression (~4-5 fps). That turned out
		// to be a build-budget accounting bug in this file, not the greedy
		// algorithm; see the macro's own comment in DsiWorldTuning.h for the
		// full account. Fixed and re-enabled (currently 1) -- still worth
		// re-reading that comment before assuming this path is at fault if
		// a similar regression ever shows up again. Independent of the
		// (correct, staying fixed) isConnectedTextures()/isNaturalTextures()
		// checks below.
		const bool dsiAllowGreedyMesh = DSI_GREEDY_MESH_RUNTIME_ENABLED &&
			!Config::isConnectedTextures() && !Config::isNaturalTextures();
		// A section with no blocks at all (the open air above the terrain, a
		// third of the ones a chunk builds) has no cube for the greedy pass to
		// emit: it only emits the faces of cubes inside the section. Skip the
		// six directions outright -- an ARM-emulated profile put the slab fill
		// and the empty slices at ~400k instructions a section otherwise. The
		// per-block pass below reaches the same conclusion on its own
		// (sectionConfirmedEmpty) with the same test.
		// A section that is solid rock inside and has solid rock (or unloaded
		// chunks) on all six sides has every face hidden: skipped the same way,
		// with the opacity map the full build would have recorded (all 4096
		// cells opaque cubes) so the published visibility is the same.
		if (dsiAllowGreedyMesh && dsiBuildPass == 0 && dsiBuildGreedyFace == 0 && dsiBuildGreedySlice == 0 &&
			dsiBuildCursor == 0)
		{
			Chunk *dsiEmptyCheckChunk = worldObj->getChunkIfExists(
				JavaArithmetic::intShr(x0, 4), JavaArithmetic::intShr(z0, 4));
			if (dsiEmptyCheckChunk != nullptr)
			{
				const ExtendedBlockStorage *dsiEmptyCheckSection =
					dsiEmptyCheckChunk->getBlockStorage(JavaArithmetic::intShr(y0, 4));
				if (dsiEmptyCheckSection == nullptr || dsiEmptyCheckSection->getIsEmpty())
					dsiBuildGreedyFace = RENDER_TERRAIN_GREEDY_FACE_COUNT;
				else if (dsiEmptyCheckSection->getBlockCount() == 4096 &&
					dsi_section_buried(chunkcache, (int)x0, (int)y0, (int)z0))
				{
					dsiBuildGreedyFace = RENDER_TERRAIN_GREEDY_FACE_COUNT;
					dsiBuriedSkip = true;
#if DSI_CPU_SECTION_OCCLUSION
					dsiBuildOpaqueBits.fill(~std::uint64_t{0});
					dsiBuildOpaqueCount = 4096;
#endif
				}
			}
		}
		if (dsiAllowGreedyMesh && dsiBuildPass == 0 && dsiBuildGreedyFace < RENDER_TERRAIN_GREEDY_FACE_COUNT)
		{
			// Real-hardware evidence (memtrend's rebuilds= counter climbing
			// tens of times a second while chunks/entities/heap stayed
			// completely flat): a fixed one-slice-batch-per-call budget meant
			// the whole 6-face greedy phase needed dozens of separate
			// dsiBuildRendererStep() calls -- dozens of FRAMES -- to finish
			// for one section. dsiResetBuildState() discards a build's entire
			// progress, greedy phase included, the moment anything marks the
			// section dirty during that window (fluid flow, a scheduled
			// tick, anything -- completely ordinary, ever-present world
			// activity). Stretching the greedy phase across that many frames
			// made hitting that window on every single attempt close to
			// certain, so sections never finished: an interrupted restart
			// discards even the greedy geometry already computed and starts
			// the whole phase over, forever.
			//
			// Fix: process several slice-batches back-to-back within THIS
			// call instead of unconditionally yielding after exactly one.
			// PLATFORM_CHUNK_BUILD_STEP_US (the elapsed-time budget the
			// per-block loop below checks) is 0 or DSi -- inherited from PS2
			// unmodified, confirmed by grep, meaning that check is already a
			// permanent no-op here and was never actually bounding per-call
			// cost on this platform to begin with -- so this uses a fixed
			// batch-count bound instead of leaning on a mechanism that would
			// not fire. DSI_GREEDY_BATCHES_PER_CALL batches (each
			// DSI_GREEDY_SLICES_PER_STEP slices) run per call, cutting the
			// number of frames a section's greedy phase needs to finish by
			// the same factor -- shrinking the dirty-during-build interrupt
			// window that was causing the restart loop -- without going all
			// the way to "the whole 6-face phase in one call", which risks
			// reintroducing the single-frame spike slicing existed to avoid
			// in the first place (see Ps2GreedyMesh.h's own history of that
			// exact problem on PS2, whose CPU has no FPU gap to DSi's at
			// all). Picking the right multiplier without a real per-step
			// timing measurement is still a judgement call; this errs
			// conservative over "finish instantly, risk a new stutter".
			int_t dsiGreedyBatchesThisCall = 0;
			int_t dsiGreedyBatchLimit = DSI_GREEDY_BATCHES_PER_CALL < 1 ? 1 : DSI_GREEDY_BATCHES_PER_CALL;
			// The section's blocks are read before its first face, in two
			// halves with the deadline looked at after each
			// (dsi_greedy_prepare_section()). The first face call used to do
			// the whole read itself and then its own slice before any clock
			// was read: 4-9 ms in one piece against a 3 ms step in an
			// emulated run, and "mesh call ran 4-7 ms past its deadline" on
			// nearly every call of log 9f0daca5.
			if (PLATFORM_CHUNK_BUILD_STEP_US > 0 && !dsiBuildSlabReady &&
				dsiBuildGreedyFace == 0 && dsiBuildGreedySlice == 0)
			{
				uint64_t dsiSlabStartUs = PlatformCompat::getMonotonicMicros();
				for (;;)
				{
					const bool dsiSlabDone = dsi_greedy_prepare_section(chunkcache, (int)x0, (int)y0, (int)z0,
						!dsiBuildSlabStarted);
					dsiBuildSlabStarted = true;
					++processed;
					if (dsiSlabDone)
						dsiBuildSlabReady = true;
					// As much again (the other half, or the first face) only
					// where it fits in what is left of the step.
					const uint64_t dsiSlabNowUs = PlatformCompat::getMonotonicMicros();
					if (dsiMeshStepExpired(stepStartUs, dsiSlabNowUs + (dsiSlabNowUs - dsiSlabStartUs),
							(uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
					{
						dsiGreedyBatchLimit = 0; // the faces start on the next step
						break;
					}
					if (dsiSlabDone)
						break;
					dsiSlabStartUs = dsiSlabNowUs;
				}
			}
			uint64_t dsiBatchStartUs = PLATFORM_CHUNK_BUILD_STEP_US > 0 ? PlatformCompat::getMonotonicMicros() : 0;
			while (dsiBuildGreedyFace < RENDER_TERRAIN_GREEDY_FACE_COUNT &&
				dsiGreedyBatchesThisCall < dsiGreedyBatchLimit)
			{
				++dsiGreedyBatchesThisCall;
				const int_t slicesPerStep = DSI_GREEDY_SLICES_PER_STEP < 1 ? 1 :
					(DSI_GREEDY_SLICES_PER_STEP > 16 ? 16 : DSI_GREEDY_SLICES_PER_STEP);
				const int_t sliceBegin = dsiBuildGreedySlice;
				int_t sliceEnd = sliceBegin + slicesPerStep;
				if (sliceEnd > 16)
					sliceEnd = 16;

				int_t greedyX0 = x0, greedyY0 = y0, greedyZ0 = z0;
				int_t greedyX1 = x1, greedyY1 = y1, greedyZ1 = z1;
				if (dsiBuildGreedyFace <= 1)
				{
					greedyY0 = y0 + sliceBegin;
					greedyY1 = y0 + sliceEnd;
				}
				else if (dsiBuildGreedyFace <= 3)
				{
					greedyZ0 = z0 + sliceBegin;
					greedyZ1 = z0 + sliceEnd;
				}
				else
				{
					greedyX0 = x0 + sliceBegin;
					greedyX1 = x0 + sliceEnd;
				}

				g_dsiGreedyBuildSerial = dsiBuildSerial;
				stepDrew |= renderTerrainGreedyMeshFace(chunkcache, (int)dsiBuildGreedyFace,
					(int)greedyX0, (int)greedyY0, (int)greedyZ0, (int)greedyX1, (int)greedyY1, (int)greedyZ1);
				// Out of time part-way through the slice: the same slice goes on
				// from where it stopped on the next step (DsiGreedyMesh.cpp).
				if (g_dsiGreedyPaused)
				{
					g_dsiGreedyPaused = false;
					break;
				}

				dsiDrainFastStream();
				dsiBuildGreedySlice = sliceEnd;
				if (dsiBuildGreedySlice >= 16)
				{
					dsiBuildGreedySlice = 0;
					dsiBuildGreedyFace++;
				}

				// The batch-count bound above predates PLATFORM_CHUNK_BUILD_STEP_US
				// being non-zero on DSi (3000 now): with it alone one call ran up
				// to DSI_GREEDY_BATCHES_PER_CALL batches regardless of time, the
				// only build step left without a clock. Real-hardware evidence:
				// vblank-slack work calls averaged ~29 ms against a <= 11.7 ms cap
				// (vblankslack used=18796us/frame over 39 calls in 60 frames) with
				// 22 overruns, each costing a whole extra display period. The
				// state is already saved per batch, so stopping here resumes
				// cleanly on the next call, same as the per-block loop below.
				if (PLATFORM_CHUNK_BUILD_STEP_US > 0)
				{
					const uint64_t nowUs = PlatformCompat::getMonotonicMicros();
					if (dsiMeshStepExpired(stepStartUs, nowUs, (uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
						break;
					// A batch is a whole slice (0.1-2.3 ms): one more the size
					// of this one is not started where it would end past the
					// step or the frame's deadline.
					const uint64_t dsiBatchUs = nowUs - dsiBatchStartUs;
					dsiBatchStartUs = nowUs;
					if (dsiMeshStepExpired(stepStartUs, nowUs + dsiBatchUs, (uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
						break;
				}
			}

			// Real root cause of the catastrophic steady-state regression this
			// emergency-disabled path was blamed for (see
			// DSI_GREEDY_MESH_RUNTIME_ENABLED's own comment in
			// DsiWorldTuning.h): `processed` is what RenderGlobal.cpp's
			// MeshBudget::run() uses (via lastTerrainBuildStepDidWork(), set
			// from dsiStepDidWork below, which is `processed > 0`) to decide
			// whether this call's real measured wall-clock cost counts toward
			// the per-frame build budget (PLATFORM_CHUNK_BUILD_BUDGET_MS,
			// ~6ms) and the per-frame update-count cap (~10). The greedy
			// branch above does real, non-trivial work -- up to
			// DSI_GREEDY_BATCHES_PER_CALL batches of DSI_GREEDY_SLICES_PER_STEP
			// 16-wide mask slices each, every cell running several block-
			// registry/texture/brightness lookups -- but never touched
			// `processed`, so every one of those calls looked like "did
			// nothing" to the scheduler. Nothing ever capped how many
			// sections' worth of greedy work could run in one frame: up to
			// PLATFORM_RENDERER_UPDATE_CANDIDATES_PER_FRAME (32) candidates
			// could each get a full, uncapped greedy call the same frame,
			// which is exactly the "render time pinned at a scene-independent
			// constant, rebuilds frozen" signature the incident report
			// describes -- not a real per-vertex replay cost regression.
			// Charging the batch count actually run restores the same
			// accounting the per-block loop's `++processed` above already
			// gives the scheduler, so the existing 6ms/10-update caps apply
			// to greedy calls too.
			processed += dsiGreedyBatchesThisCall;
			dsiPhaseGreedy = true;
			g_dsiMeshStepPhase = "greedy";
		}
		else
#endif
		{
			// Fast reject for a section with no blocks at all. Every position
			// the loop below would visit calls chunkcache.getBlockId() and,
			// for a fully-air section, always finds id<=0 -- a no-op per the
			// `if (id > 0)` guard a few lines down -- so the outcome is
			// already identical to running the loop; this only reaches that
			// same outcome without paying for 4096 chunk-cache lookups per
			// pass. blockRefCount (ExtendedBlockStorage::getIsEmpty(), also
			// how Chunk's own random-tick scan already skips empty sections,
			// see World.cpp) is already maintained on every block set/clear,
			// so this is a cheap existing counter, not new bookkeeping.
			//
			// Pass 1 is not checked here: it only ever starts at all when
			// some pass-0 block already set dsiBuildHasPass1 above (see the
			// bail a few lines up this same while(dsiBuildPass<2) loop), which
			// by construction means this section is not empty by the time
			// pass 1 runs -- so the check would never fire there anyway.
			//
			// processed must still advance by the full skipped span, not just
			// a token amount: dsiStepDidWork (lastTerrainBuildStepDidWork(),
			// `processed > 0`) only needs it to be positive, but MeshBudget's
			// caller-side accounting treats a call that reports no processed
			// work as regression bait -- see 588e5b6's history on exactly
			// that class of bug (the greedy branch above was once fixed for
			// the identical mistake). An empty section still has to report
			// a full pass worth of "work" this call so the scheduler does not
			// misread it as spinning without progress.
			bool sectionConfirmedEmpty = false;
			if (dsiBuildPass == 0)
			{
				Chunk *selfChunk = worldObj->getChunkFromChunkCoords(
					JavaArithmetic::intShr(x0, 4), JavaArithmetic::intShr(z0, 4));
				const ExtendedBlockStorage *selfSection = selfChunk != nullptr
					? selfChunk->getBlockStorage(JavaArithmetic::intShr(y0, 4))
					: nullptr;
				sectionConfirmedEmpty = selfSection == nullptr || selfSection->getIsEmpty() || dsiBuriedSkip;
			}

			if (sectionConfirmedEmpty)
			{
				processed += totalBlocks - dsiBuildCursor;
				dsiBuildCursor = totalBlocks;
			}
			else
			{
#if PLATFORM_ENABLE_GREEDY_MESH
			// The ids the greedy pass of THIS build just read, when it ran: the
			// loop below walks all 4096 cells (twice, once per pass) and each
			// used to be a ChunkCache lookup, almost all of them air or a cube
			// the greedy pass already emitted. See DsiGreedySectionView.
			DsiGreedySectionView dsiSectionView = {};
			const bool dsiHaveSectionView = dsiAllowGreedyMesh &&
				dsi_greedy_section_view((int)x0, (int)y0, (int)z0, dsiSectionView);
#endif
			// Drawn cells (water, plants, torches, smooth-lit odd shapes) cost
			// from tens of microseconds to milliseconds each and were bounded
			// only by the block count: single steps ran 17-21 ms past a 1-8 ms
			// deadline (log 5dabf491). The clock is read every few of them.
			unsigned dsiCellsSinceClock = 0;
			dsiLastBlockUs = PlatformCompat::getMonotonicMicros(); // the per-block loop starts
			while (dsiBuildCursor < totalBlocks && processed < blockBudget)
			{
#if PLATFORM_ENABLE_GREEDY_MESH
				// A whole row (x = 0..15 at one y, z) with nothing for this pass
				// to draw -- air, cubes the greedy pass already emitted (pass 0),
				// blocks of the other pass -- is settled at once from the section
				// view: the only thing its cells do below is pass 0's opaque-cell
				// bookkeeping, done here as one row of bits. Same outcome as the
				// cell-by-cell walk, which was ~230k instructions a section in an
				// ARM-emulated profile, nearly all of it on such cells.
				if (dsiHaveSectionView && (dsiBuildCursor & 15) == 0 && dsiBuildCursor + 16 <= totalBlocks)
				{
					const int_t rowZ = (dsiBuildCursor >> 4) & 15;
					const int_t rowY = dsiBuildCursor >> 8;
					// Worked out per row while the slab was filled.
					const std::uint32_t drawable = dsiSectionView.rowDrawable[dsiBuildPass == 0 ? 0 : 1][rowY][rowZ];
					const std::uint32_t opaqueRow = dsiSectionView.rowSimpleOpaque[rowY][rowZ];
					if (drawable == 0)
					{
#if DSI_CPU_SECTION_OCCLUSION
						if (dsiBuildPass == 0 && opaqueRow != 0)
						{
							dsiBuildOpaqueBits[static_cast<std::size_t>(dsiBuildCursor >> 6)] |=
								static_cast<std::uint64_t>(opaqueRow) << (dsiBuildCursor & 63);
							{
								// SWAR popcount: __builtin_popcount was a libgcc call here.
								std::uint32_t v = static_cast<std::uint32_t>(opaqueRow);
								v = v - ((v >> 1) & 0x55555555u);
								v = (v & 0x33333333u) + ((v >> 2) & 0x33333333u);
								v = (v + (v >> 4)) & 0x0F0F0F0Fu;
								dsiBuildOpaqueCount += static_cast<int_t>((v * 0x01010101u) >> 24);
							}
						}
#endif
						dsiBuildCursor += 16;
						// One unit, not sixteen, toward the step's block budget:
						// a settled row costs a table read, and charging it as 16
						// cells split even an all-stone section's pass into 8+8
						// steps of almost pure step overhead.
						++processed;
						if ((processed & 15) == 0 && PLATFORM_CHUNK_BUILD_STEP_US > 0)
						{
							const uint64_t nowUs = PlatformCompat::getMonotonicMicros();
							if (dsiMeshStepExpired(stepStartUs, nowUs, (uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
								break;
						}
						continue;
					}
				}
#endif
				// The clock every few drawn cells; a settled row above (a table
				// read) has its own check every 16 rows and no longer counts
				// here: with it, three of four clock reads in a mostly empty
				// pass were for rows that cost a few instructions.
				if (PLATFORM_CHUNK_BUILD_STEP_US > 0 && ++dsiCellsSinceClock >= DSI_BLOCK_CELLS_PER_CLOCK)
				{
					dsiCellsSinceClock = 0;
					if (dsiMeshStepExpired(stepStartUs, PlatformCompat::getMonotonicMicros(),
							(uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
						break;
				}
				const int_t cursor = dsiBuildCursor++;
				// sizeWidth/sizeDepth are always exactly 16: RenderGlobal.cpp's
				// only WorldRenderer constructor call hardcodes size=16, and
				// sizeWidth/sizeHeight/sizeDepth are all set from that single
				// parameter (WorldRenderer.cpp). The ARM946E-S has no hardware
				// integer divide, so cursor % sizeWidth / cursor / sizeWidth
				// each compiled to a software-division library call here --
				// this loop's own cursor decomposition, run up to 4096 times
				// per pass. & 15 / >> 4 are the same result for a divisor
				// that is always exactly 16, at a single shift/mask each.
				const int_t lx = cursor & 15;
				const int_t yz = cursor >> 4;
				const int_t lz = yz & 15;
				const int_t ly = yz >> 4;
				const int_t x = x0 + lx;
				const int_t y = y0 + ly;
				const int_t z = z0 + lz;
				++processed;

#if PLATFORM_ENABLE_GREEDY_MESH
				int_t id;
				bool dsiGreedyCubeKnown = false;
				if (dsiHaveSectionView)
				{
					const unsigned char raw = dsiSectionView.ids[((ly + 1) * 18 + (lz + 1)) * 18 + (lx + 1)];
					if (raw != 255)
					{
						id = raw;
						dsiGreedyCubeKnown = true;
					}
					else
					{
						id = chunkcache.getBlockId(x, y, z);
					}
				}
				else
				{
					id = chunkcache.getBlockId(x, y, z);
				}
#else
				const int_t id = chunkcache.getBlockId(x, y, z);
#endif
				if (id > 0)
				{
					Block *block = Block::blocksList[id];
					if (block == nullptr)
						continue;

#if DSI_CPU_SECTION_OCCLUSION
					// Feeds dsiBuildOpaqueBits/dsiBuildOpaqueCount (see those
					// fields' own comment, WorldRenderer.h) for
					// DsiSectionVisibility::build() at publish time below.
					// Placed BEFORE the greedy-skip continue just below so
					// this sees every opaque cell regardless of whether the
					// greedy pass or this per-block path ends up emitting
					// that cell's actual geometry -- cursor is already
					// exactly the (y<<8)|(z<<4)|x local index
					// DsiSectionVisibility expects, same layout PS2's own
					// equivalent tracking (WorldRendererPs2.cpp) uses.
					if (dsiBuildPass == 0 && dsiGetBlockRenderInfo(id).simpleOpaqueCube)
					{
						dsiBuildOpaqueBits[static_cast<std::size_t>(cursor >> 6)] |=
							std::uint64_t{1} << (cursor & 63);
						++dsiBuildOpaqueCount;
					}
#endif

#if PLATFORM_ENABLE_GREEDY_MESH
					// Already emitted by the greedy pass above for the opaque pass.
					if (dsiAllowGreedyMesh && dsiBuildPass == 0 &&
						(dsiGreedyCubeKnown ? dsiSectionView.greedy[id] : renderTerrainIsGreedyCube(block)))
						continue;
#endif

					if (dsiBuildPass == 0 && Block::isBlockContainer[id])
					{
						TileEntity *te = chunkcache.getBlockTileEntity(x, y, z);
						if (te != nullptr && TileEntityRenderer::instance.hasSpecialRenderer(te) &&
							std::find(dsiBuildTileEntityRenderers.begin(), dsiBuildTileEntityRenderers.end(), te) == dsiBuildTileEntityRenderers.end())
							dsiBuildTileEntityRenderers.push_back(te);
					}

					const int_t blockPass = block->getRenderBlockPass();
					if (dsiBuildPass == 0 && blockPass != 0)
					{
						dsiBuildHasPass1 = true;
						if (block == Block::ice || id == 8 || id == 9)
							dsiBuildHasIce = true; // ice or water: pass 1 merges at its end
					}
					if (blockPass != dsiBuildPass)
						continue;
#if PLATFORM_ENABLE_GREEDY_MESH
					// Merged at the end of this pass instead (below).
					if (dsiBuildPass == 1 && dsiAllowGreedyMesh &&
						(block == Block::ice || ((id == 8 || id == 9) &&
							dsi_water_top_mergeable(chunkcache, (int)x, (int)y, (int)z,
								dsiHaveSectionView ? &dsiSectionView : nullptr, (int)x0, (int)y0, (int)z0))))
						continue;
#endif

#if PLATFORM_SKIP_ENCLOSED_OPAQUE_CUBES
					// Reaches here whenever the greedy pass didn't already claim this
					// block above -- either dsiAllowGreedyMesh is off this build
					// (connected/natural textures, or the kill switch), or it is a
					// simpleOpaqueCube block the greedy pass itself excludes (grass,
					// for its side-tint path). Either way a fully buried instance is
					// exactly the same wasted tessellate-six-invisible-faces work the
					// greedy pass's own per-face neighbour check already avoids for
					// its own blocks, so give this one the same cheap reject.
					if (dsiBuildPass == 0 && dsiGetBlockRenderInfo(id).simpleOpaqueCube &&
						dsiFullyEnclosedOpaqueCube(chunkcache, x, y, z))
						continue;
#endif

					if (DSI_DECORATION_DISTANCE_CULL && dsiCullDecorationByFog)
					{
						const int_t renderType = block->getRenderType();
						if (renderType == 1 || renderType == 6)
						{
							const float dx = dsiDecorEyeX - (static_cast<float>(x) + 0.5f);
							const float dy = dsiDecorEyeY - (static_cast<float>(y) + 0.5f);
							const float dz = dsiDecorEyeZ - (static_cast<float>(z) + 0.5f);
							if (dx * dx + dy * dy + dz * dz > DSI_DECORATIVE_CULL_DISTANCE_SQ)
							{
								continue;
							}
						}
					}

					{
						const int_t dsiType = block->getRenderType();
						const int dsiSlot = dsiType >= 0 && dsiType <= 6 ? (int)dsiType : 7;
						const std::uint64_t dsiTypeStartUs = dsiLastBlockUs;
#if PLATFORM_ENABLE_GREEDY_MESH
						if (id == 78 && dsiAllowGreedyMesh &&
							dsi_fast_snow_layer(chunkcache, (int)x, (int)y, (int)z,
								dsiHaveSectionView ? &dsiSectionView : nullptr, (int)x0, (int)y0, (int)z0,
								dsiBuildPass == 0))
						{
							stepDrew = true;
							if (dsiBuildPass == 0)
							{
								dsi_note_snow_top((int)x0, (int)y0, (int)z0, (int)lx, (int)ly, (int)lz, !dsiBuildHasSnow);
								dsiBuildHasSnow = true;
							}
						}
						else
#endif
						if (dsiBuildPass == 0 && dsiType != 0)
						{
							// Drawn after the walk, with the other cells of its shape.
							// type << 24 | id << 16 | cell: sorted, each shape's cells
							// come together and, within it, each block's.
							dsiDeferredCells.push_back(static_cast<std::uint32_t>(dsiType & 0xFF) << 24 |
								static_cast<std::uint32_t>(id & 0xFF) << 16 | static_cast<std::uint32_t>(cursor));
							continue;
						}
						else
						stepDrew |= renderblocks.renderBlockByRenderType(block, x, y, z);
						dsiDrainFastStream();
						const std::uint64_t dsiTypeEndUs = PlatformCompat::getMonotonicMicros();
						dsiLastBlockUs = dsiTypeEndUs;
						g_dsiMeshBuildProfile.typeUs[dsiSlot] += dsiTypeEndUs - dsiTypeStartUs;
						++g_dsiMeshBuildProfile.typeCount[dsiSlot];
						// The deadline after every block that was drawn (with
						// the time just read), not only every 16 cells: a
						// smooth-lit cube or a fluid block is 0.3-0.9 ms, and
						// a row of them ran 4-15 ms past a 3 ms step.
						if (PLATFORM_CHUNK_BUILD_STEP_US > 0 &&
							dsiMeshStepExpired(stepStartUs, dsiTypeEndUs, (uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
							break;
					}
				}

				if ((processed & 15) == 0 && PLATFORM_CHUNK_BUILD_STEP_US > 0)
				{
					const uint64_t nowUs = PlatformCompat::getMonotonicMicros();
					if (dsiMeshStepExpired(stepStartUs, nowUs, (uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
						break;
				}
			}
			// The cells the walk listed, shape by shape (see dsiDeferredCells).
			if (dsiBuildCursor >= totalBlocks && dsiDeferredPos < dsiDeferredCells.size())
			{
				if (!dsiDeferredSorted)
				{
					std::sort(dsiDeferredCells.begin(), dsiDeferredCells.end());
					dsiDeferredSorted = true;
				}
				while (dsiDeferredPos < dsiDeferredCells.size() && processed < blockBudget)
				{
					const std::uint32_t entry = dsiDeferredCells[dsiDeferredPos++];
					const int_t cursor = static_cast<int_t>(entry & 0xFFFFu);
					const int_t dsiType = static_cast<int_t>(entry >> 24);
					const int_t x = x0 + (cursor & 15);
					const int_t y = y0 + (cursor >> 8);
					const int_t z = z0 + ((cursor >> 4) & 15);
					++processed;
					Block *block = Block::blocksList[(entry >> 16) & 0xFFu];
					if (block == nullptr)
						continue;
					const int dsiSlot = dsiType >= 0 && dsiType <= 6 ? (int)dsiType : 7;
					const std::uint64_t dsiTypeStartUs = dsiLastBlockUs;
					stepDrew |= renderblocks.renderBlockByRenderType(block, x, y, z);
					dsiDrainFastStream();
					const std::uint64_t dsiTypeEndUs = PlatformCompat::getMonotonicMicros();
					dsiLastBlockUs = dsiTypeEndUs;
					g_dsiMeshBuildProfile.typeUs[dsiSlot] += dsiTypeEndUs - dsiTypeStartUs;
					++g_dsiMeshBuildProfile.typeCount[dsiSlot];
					if (PLATFORM_CHUNK_BUILD_STEP_US > 0 &&
						dsiMeshStepExpired(stepStartUs, dsiTypeEndUs, (uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
						break;
				}
			}
			const bool dsiCellsDone = dsiBuildCursor >= totalBlocks && dsiDeferredPos >= dsiDeferredCells.size();
#if PLATFORM_ENABLE_GREEDY_MESH
			// The ice the loop above left out, merged in one go once the pass
			// has walked every cell (dsi_greedy_mesh_ice()).
			//
			// The water tops go four layers a step with the deadline looked
			// at in between: a section of open sea merged all sixteen in one
			// go, 25-31 ms past a 5-7 ms step (log bd981759).
			// The snow tops the loop left out, merged once it has walked
			// every cell (dsi_greedy_mesh_snow()).
			// Four layers a step, as the water: a snowy section merged all
			// sixteen in one go, 8-16 ms past its deadline on the DS (log
			// 9cd97a76, "blocks=22978" in a 4.6 ms step).
			while (dsiBuildPass == 0 && dsiBuildHasSnow && dsiCellsDone && dsiBuildWaterLayer < 16)
			{
				const int_t layerEnd = dsiBuildWaterLayer + 4;
				stepDrew |= dsi_greedy_mesh_snow(chunkcache, (int)x0, (int)y0, (int)z0,
					dsiHaveSectionView ? &dsiSectionView : nullptr, (int)dsiBuildWaterLayer, (int)layerEnd);
				dsiDrainFastStream();
				dsiBuildWaterLayer = layerEnd;
				if (dsiBuildWaterLayer < 16 && PLATFORM_CHUNK_BUILD_STEP_US > 0 &&
					dsiMeshStepExpired(stepStartUs, PlatformCompat::getMonotonicMicros(),
						(uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
					break;
			}
			if (dsiBuildPass == 1 && dsiBuildHasIce && dsiAllowGreedyMesh && dsiCellsDone)
			{
				if (dsiBuildWaterLayer == 0)
				{
					stepDrew |= dsi_greedy_mesh_ice(chunkcache, (int)x0, (int)y0, (int)z0,
						dsiHaveSectionView ? &dsiSectionView : nullptr);
					dsiDrainFastStream();
				}
				while (dsiBuildWaterLayer < 16)
				{
					const int_t layerEnd = dsiBuildWaterLayer + 4;
					stepDrew |= dsi_greedy_mesh_water(chunkcache, (int)x0, (int)y0, (int)z0,
						dsiHaveSectionView ? &dsiSectionView : nullptr, (int)dsiBuildWaterLayer, (int)layerEnd);
					dsiDrainFastStream();
					dsiBuildWaterLayer = layerEnd;
					if (dsiBuildWaterLayer < 16 && PLATFORM_CHUNK_BUILD_STEP_US > 0 &&
						dsiMeshStepExpired(stepStartUs, PlatformCompat::getMonotonicMicros(),
							(uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
						break;
				}
			}
#endif
			}
		}

		{
			const std::uint64_t dsiPhaseUs = PlatformCompat::getMonotonicMicros() - dsiPhaseStartUs;
			if (dsiPhaseGreedy)
				g_dsiMeshBuildProfile.greedyUs += dsiPhaseUs;
			else
				g_dsiMeshBuildProfile.blocksUs += dsiPhaseUs;
		}
		RenderBlocks::dsiFaceMergeFlush(); // the held faces, before the step's capture
		DsiProfileScope captureScope(g_dsiMeshBuildProfile.captureUs, "capture");
		tessellator->captureTextureGroups(dsiBuildExtraTextureMeshes[dsiBuildPass], true);
		dsiBuildDrew[dsiBuildPass] = dsiBuildDrew[dsiBuildPass] || stepDrew;
		// RenderBlocks is reconstructed fresh every call to this function (see
		// this call's own `RenderBlocks renderblocks(&chunkcache);` above), so
		// its usedAlphaTestedTexture has to be OR'd into the pass-wide
		// accumulator before it goes out of scope -- same reason and same
		// shape as Wii's own wiiBuildNeedsAlphaTest accumulation
		// (WorldRendererWii.cpp). Feeds terrainPassNeedsAlphaTest() (publish
		// time, below) for dsi/minecraft/RenderList.cpp's early-depth split.
		dsiBuildNeedsAlphaTest[dsiBuildPass] |= renderblocks.usedAlphaTestedTexture;

		static RenderCapturedMesh stepMesh;
		stepMesh.clear();
		// Build buffers start at the size this section's last mesh was:
		// grown from empty they were reallocated and copied over and over
		// (memmove led the data-cache misses of an emulated build).
		auto reserveBuild = [](std::vector<std::int32_t> &buffer, int_t previousVertices)
		{
			if (buffer.capacity() == 0 && previousVertices > 0)
			{
				std::size_t words = static_cast<std::size_t>(previousVertices) * 8u + 512u;
				if (words > 32768u)
					words = 32768u;
				// The one block of a build that was not asked of the heap
				// first: V101 stopped on it (log 4f1d9928, operator
				// new(17024) with 224 KB free in pieces of 12 KB at most).
				// Without it in one piece the buffer grows by the capture's
				// own probed steps instead.
				if (dsiHeapProbe(words * sizeof(std::int32_t) + 256u))
					buffer.reserve(words);
			}
		};
		reserveBuild(dsiBuildRawBuffer[dsiBuildPass], dsiLiveMesh[dsiBuildPass].captured.vertexCount);
#if defined(DSI_BENCH_NO_FASTCOMPILE)
		reserveBuild(dsiBuildRawBufferFast[dsiBuildPass], dsiLiveMeshFast[dsiBuildPass].captured.vertexCount);
#endif
		bool dsiCapturedDirect = false;
		if (dsiBuildPass == 0)
		{
			// Opaque pass: the step's vertices go straight onto the end of the
			// build buffer (one copy) instead of into stepMesh and then onto it
			// (two). The translucent pass keeps stepMesh: its water merge
			// works on one step's quads at a time.
			stepMesh.raw.swap(dsiBuildRawBuffer[0]);
			const std::size_t dsiStepStartWord = stepMesh.raw.size();
			const unsigned captureOomBefore = g_dsiCaptureOomFails;
			if (tessellator->capture(stepMesh, true))
			{
#if PLATFORM_ENABLE_GREEDY_MESH
				// Still-lava tops, merged like the water ones below: a lava
				// sea's surface was one quad per block (the Nether's at y 31
				// alone filled the GPU's vertices at two chunks of view).
				if ((renderblocks.dsiFlatFluidTops & 2u) != 0 && Block::lavaStill != nullptr &&
					stepMesh.primitive == RenderPrimitive::Quads &&
					stepMesh.hasTexture && stepMesh.hasColor && stepMesh.hasBrightness &&
					stepMesh.raw.size() > dsiStepStartWord)
				{
					const unsigned mergedQuads = dsi_merge_water_top_pairs(stepMesh.raw,
						Block::lavaStill->getBlockTextureFromSideAndMetadata(1, 0), chunkcache, x0, y0, z0,
						Block::lavaStill->blockID, dsiStepStartWord);
					if (mergedQuads != 0)
						stepMesh.vertexCount -= (int_t)(mergedQuads * 4u);
				}
#endif
				dsiBuildVertexCount[0] += stepMesh.vertexCount;
				dsiBuildHasTexture[0] |= stepMesh.hasTexture;
				dsiBuildHasColor[0] |= stepMesh.hasColor;
				dsiBuildHasBrightness[0] |= stepMesh.hasBrightness;
			}
			stepMesh.raw.swap(dsiBuildRawBuffer[0]);
			stepMesh.clear();
			dsiCapturedDirect = true;
			if (g_dsiCaptureOomFails != captureOomBefore)
			{
				// The step's quads did not fit (renderCaptureInterleaved()
				// found no block to grow into): a mesh built without them
				// would show holes. Dropped like the translucent pass's
				// growth below; the old mesh stays shown and it is retried.
				++g_dsiMeshOomDrops;
				MC_LOG_WARN("dsi", "mesh build dropped: capture found no block for section %d,%d,%d\n",
					(int)x0, (int)y0, (int)z0);
				std::vector<std::int32_t>().swap(stepMesh.raw);
				dsiResetBuildState();
				needsUpdate = true;
				return false;
			}
		}
		if (!dsiCapturedDirect && tessellator->capture(stepMesh))
		{
#if PLATFORM_ENABLE_GREEDY_MESH
			// Still-water top-face merge, scoped to this step's own quads only
			// (not the whole accumulated dsiBuildRawBuffer) -- same bounded-
			// per-step cost shape as the greedy pass above, and mirrors
			// WorldRendererPs2.cpp's own hook point for the fork's water merge
			// this was ported from (right after capture, before the quads are
			// appended to the persistent build buffer). See DsiWaterMerge.h's
			// header comment for the full design (must run before
			// dsiRepackCapturedMeshStep() converts this data to fixed-point).
			if (dsiBuildPass == 1 && (renderblocks.dsiFlatFluidTops & 1u) != 0 && Block::waterStill != nullptr &&
				stepMesh.primitive == RenderPrimitive::Quads &&
				stepMesh.hasTexture && stepMesh.hasColor && stepMesh.hasBrightness)
			{
				const int_t waterTile = Block::waterStill->getBlockTextureFromSideAndMetadata(1, 0);
				const unsigned mergedQuads = dsi_merge_water_top_pairs(stepMesh.raw, waterTile,
					chunkcache, x0, y0, z0, Block::waterStill->blockID);
				if (mergedQuads != 0)
					stepMesh.vertexCount -= (int_t)(mergedQuads * 4u);
			}
#endif
			// Grown by a quarter, not doubled, and only once the heap holds
			// the new block in one piece: log 2d236a40 ended the game on a
			// new(198912) here -- an ocean section's water layer doubling --
			// with 365 KB free in smaller pieces. When it does not fit, this
			// build is dropped (the old mesh stays shown) and retried later.
			std::vector<std::int32_t> &acc = dsiBuildRawBuffer[dsiBuildPass];
			const std::size_t need = acc.size() + stepMesh.raw.size();
			if (need > acc.capacity())
			{
				std::size_t grown = need + (need >> 2);
				grown = (grown + 255u) & ~static_cast<std::size_t>(255u);
				if (!dsiHeapProbe(grown * sizeof(std::int32_t) + 256u))
				{
					++g_dsiMeshOomDrops;
					MC_LOG_WARN("dsi", "mesh build dropped: no %u KB block for section %d,%d,%d pass %d\n",
						static_cast<unsigned>((grown * 4u) >> 10), (int)x0, (int)y0, (int)z0, (int)dsiBuildPass);
					stepMesh.clear();
					std::vector<std::int32_t>().swap(stepMesh.raw);
					dsiResetBuildState();
					needsUpdate = true;
					return false;
				}
				acc.reserve(grown);
			}
			acc.insert(acc.end(), stepMesh.raw.begin(), stepMesh.raw.end());
			dsiBuildVertexCount[dsiBuildPass] += stepMesh.vertexCount;
			dsiBuildHasTexture[dsiBuildPass] |= stepMesh.hasTexture;
			dsiBuildHasColor[dsiBuildPass] |= stepMesh.hasColor;
			dsiBuildHasBrightness[dsiBuildPass] |= stepMesh.hasBrightness;
		}
		// Terrain-fast-path quads this step's blocks emitted already-converted
		// to v16/t16 (Tessellator::addAxisAlignedUnitFaceWithUVFast() and
		// friends, when the terrain texture was resident -- see
		// dsiPackFastTerrainVertex()) -- a separate stream from stepMesh
		// above, accumulated into its own buffer so it can publish as its
		// own mesh that skips dsiRepackCapturedMeshStep()'s stage 0 entirely.
		// See dsiLiveMeshFast's own comment (WorldRenderer.h) for why this
		// cannot just be merged into stepMesh/dsiBuildRawBuffer instead.
#if defined(DSI_BENCH_NO_FASTCOMPILE)
		tessellator->appendFastPreconverted(dsiBuildRawBufferFast[dsiBuildPass],
			dsiBuildVertexCountFast[dsiBuildPass]);
#else
		tessellator->drainFastToTarget(); // the rest of this step's quads
		tessellator->dsiFastCompileTarget = nullptr;
		tessellator->dsiFastCompileCount = nullptr;
#endif
		tessellator->dsiTerrainFastEmit = false;
		tessellator->setTranslationD(0.0, 0.0, 0.0);
		dsiBuildChunkLit |= Chunk::isLit;
		dsiStepDidWork |= processed > 0;

		if (dsiBuildCursor < totalBlocks || dsiDeferredPos < dsiDeferredCells.size())
			return false;
		if (dsiBuildWaterLayer > 0 && dsiBuildWaterLayer < 16 && (dsiBuildPass == 1 || dsiBuildHasSnow))
			return false; // the water (or snow) tops go on next step

		// This pass's whole block loop is done: compile whatever it emitted
		// into the DSi captured-mesh backend (RenderStaticMesh, generic --
		// see the file banner). Not published to dsiLiveMesh yet: that only
		// happens once BOTH passes finish, below, so a section never shows an
		// updated pass 0 next to a stale pass 1.
		if (dsiBuildVertexCount[dsiBuildPass] > 0 && !dsiBuildRawBuffer[dsiBuildPass].empty())
		{
			const RenderPrimitive primitive = Tessellator::convertQuadsToTriangles
				? RenderPrimitive::Triangles : RenderPrimitive::Quads;

			// The build buffer becomes the staging mesh's raw (moved, not
			// copied: renderStaticMeshCompile() would copy it whole).
			RenderStaticMesh &staging = dsiStagingMesh[dsiBuildPass];
			staging.persistentReady = false;
			RenderCapturedMesh &captured = staging.captured;
			captured.clear();
			std::vector<std::int32_t> &built = dsiBuildRawBuffer[dsiBuildPass];
			const std::size_t words = static_cast<std::size_t>(dsiBuildVertexCount[dsiBuildPass]) * 8u;
			if (built.size() > words)
				built.resize(words);
			captured.raw = std::move(built);
			captured.vertexCount = dsiBuildVertexCount[dsiBuildPass];
			captured.stride = 32;
			captured.primitive = primitive;
			captured.hasTexture = dsiBuildHasTexture[dsiBuildPass];
			captured.texCoordOffset = 12;
			captured.hasColor = dsiBuildHasColor[dsiBuildPass];
			captured.colorOffset = 20;
			captured.hasBrightness = dsiBuildHasBrightness[dsiBuildPass];
			captured.brightnessOffset = 28;
			// Fixed-point repack (position/texcoord -> v16/t16, plus the GX
			// command compile) no longer happens here -- see the budgeted
			// dsiRepackCapturedMeshStep() phase right after this while loop
			// for why running it unconditionally at this point used to be a
			// real-hardware "build" spike source (up to 172ms in one call,
			// unbounded by blockBudget) and why it is now spread across
			// several calls instead.
		}
		else
		{
			renderStaticMeshDestroy(dsiStagingMesh[dsiBuildPass]);
		}

		// Same publish step for the fast-preconverted stream, but assigned
		// directly instead of through renderStaticMeshCompile()/
		// renderCaptureInterleaved(): those assume float input and would not
		// know to set positionIsV16/texCoordIsT16, which this stream already
		// has. dsiRepackStageFast starts at 1 (not 0, dsiRepackStage's own
		// starting value): stage 0 would have nothing to convert here, so
		// skip straight to stage 1 (FIFO compile) the first time this mesh
		// is ever repacked -- the one scheduler call stage 0 would otherwise
		// still cost just walking an all-no-op loop and yielding.
#if !defined(DSI_BENCH_NO_FASTCOMPILE)
		if (dsiBuildVertexCountFast[dsiBuildPass] > 0 && dsiBuildFastAcc[dsiBuildPass].dsiPrecompiled)
		{
			// Already compiled quad by quad as the pass emitted it: only the
			// group sizing is left before the write sweep.
			RenderCapturedMesh &fastMesh = dsiStagingMeshFast[dsiBuildPass].captured;
			fastMesh.clear();
			std::swap(fastMesh, dsiBuildFastAcc[dsiBuildPass]);
			dsiBuildFastAcc[dsiBuildPass].clear();
			RenderWordVector().swap(dsiBuildFastAcc[dsiBuildPass].compileRecords);
			std::vector<std::uint16_t>().swap(dsiBuildFastAcc[dsiBuildPass].compileQuadMeta);
			RenderWordVector().swap(dsiBuildFastAcc[dsiBuildPass].compiledCommands);
			dsiFastCompileSeal(fastMesh, dsiRepackStageFast[dsiBuildPass], dsiRepackCursorFast[dsiBuildPass]);
			dsiRepackRetryCountFast[dsiBuildPass] = 0;
		}
		else
#endif
		if (dsiBuildVertexCountFast[dsiBuildPass] > 0 && !dsiBuildRawBufferFast[dsiBuildPass].empty())
		{
			RenderCapturedMesh &fastMesh = dsiStagingMeshFast[dsiBuildPass].captured;
			fastMesh.clear();
			// The build buffer is the mesh's own element type, so the words move
			// over instead of being copied one by one (and are not held twice).
			fastMesh.raw = std::move(dsiBuildRawBufferFast[dsiBuildPass]);
			fastMesh.vertexCount = dsiBuildVertexCountFast[dsiBuildPass];
			fastMesh.stride = 32;
			fastMesh.primitive = RenderPrimitive::Quads;
			fastMesh.hasTexture = true;
			fastMesh.texCoordOffset = 12;
			fastMesh.hasColor = true;
			fastMesh.colorOffset = 20;
			fastMesh.hasBrightness = true;
			fastMesh.brightnessOffset = 28;
			fastMesh.positionIsV16 = true;
			fastMesh.texCoordIsT16 = true;
			// Same stream Tessellator::captureFastPreconverted() flags: word 6
			// carries the tile tag of tiled greedy merges, zero otherwise.
			fastMesh.tileTagged = true;
			dsiRepackStageFast[dsiBuildPass] = 1;
			dsiRepackCursorFast[dsiBuildPass] = 0;
			dsiRepackRetryCountFast[dsiBuildPass] = 0;
		}
		else
		{
			renderStaticMeshDestroy(dsiStagingMeshFast[dsiBuildPass]);
			dsiRepackStageFast[dsiBuildPass] = 2;
			dsiRepackCursorFast[dsiBuildPass] = 0;
		}

		std::vector<std::int32_t>().swap(dsiBuildRawBuffer[dsiBuildPass]);
		std::vector<std::int32_t>().swap(dsiBuildRawBufferFast[dsiBuildPass]);
		// dsiBuildVertexCountFast[] is deliberately NOT reset here: the
		// publish block below reads it to decide _skipRenderPass. It used to
		// be zeroed right here, so every section whose geometry had all gone
		// through the fast stream published as empty -- skipped by
		// RenderGlobal, never even frustum-tested (skipAllRenderPasses()).
		// Harmless while the fast stream never filled (terrain id 0 until
		// e58e61d); once it did, it is most of the terrain. Real-hardware log
		// 07e9bd4a: in 442 of 662 perf windows no terrain was drawn at all
		// (opaque=0ms, meshreplay down to the HUD's own 220/4160v), and what
		// did show was the odd section that also had plain-stream geometry
		// (tall grass, flowers, water). dsiResetBuildState() clears it when
		// the next build starts.
		dsiBuildPass++;
		dsiBuildCursor = 0;
		dsiDeferredCells.clear();
		dsiDeferredPos = 0;
		dsiDeferredSorted = false;
		dsiBuildWaterLayer = 0;
		if (processed >= blockBudget)
			return false;
		if (PLATFORM_CHUNK_BUILD_STEP_US > 0)
		{
			const uint64_t nowUs = PlatformCompat::getMonotonicMicros();
			if (dsiMeshStepExpired(stepStartUs, nowUs, (uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
				return false;
		}
	}

	// Both passes' block loops are done and both dsiStagingMesh[p] are
	// compiled (or destroyed, if that pass drew nothing) -- but not yet
	// converted to the DS GPU's native v16/t16 fixed-point layout or
	// compiled into a GX FIFO command stream. That conversion used to run
	// unconditionally, for a whole pass's mesh in one shot, the instant its
	// block loop crossed its last block (see the comment above where that
	// call used to sit): real-hardware evidence (the renderphase log's
	// "build" column) showed single dsiBuildRendererStep() calls spiking as
	// high as 172ms on a section with enough visible geometry -- several
	// full per-vertex passes over however many thousand vertices that
	// section's pass accumulated, each vertex paying multiple soft-float
	// multiplies (floattov16()/floattot16(), ARM9 has no FPU at all), with
	// nothing bounding it: PLATFORM_CHUNK_BUILD_BLOCKS_PER_STEP only ever
	// bounded the per-block loop above, never this repack work, and
	// PLATFORM_CHUNK_BUILD_STEP_US (the elapsed-time budget that would
	// otherwise have caught it) is 0 for DSi, inherited from PS2 unmodified.
	//
	// dsiRepackCapturedMeshStep() below is the same conversion, budgeted and
	// resumable across several calls via dsiRepackStage/dsiRepackCursor.
	// Safe to spread across multiple frames because it only ever touches
	// dsiStagingMesh (not yet published to dsiLiveMesh -- see the per-pass
	// compile block above): a section simply keeps drawing its OLD published
	// mesh, unconverted meshes are always safe to draw via the plain float
	// path (RenderCapturedMesh::positionIsV16/texCoordIsT16 default false),
	// for a few more frames while this finishes, exactly like the per-block
	// loop above already lets the rest of a build take several frames.
	// A step that has just used its time on the last blocks of a pass does not
	// start the repack as well (the repack times itself from its own start:
	// blocks 2.4 ms + repack 3 ms was one 5.4 ms step in an emulated run).
	if (dsiStepDidWork && PLATFORM_CHUNK_BUILD_STEP_US > 0 &&
		(dsiRepackStage[0] < 2 || dsiRepackStage[1] < 2 || dsiRepackStageFast[0] < 2 || dsiRepackStageFast[1] < 2) &&
		dsiMeshStepExpired(stepStartUs, PlatformCompat::getMonotonicMicros(), (uint64_t)PLATFORM_CHUNK_BUILD_STEP_US))
		return false;
	for (int p = 0; p < 2; ++p)
	{
		if (dsiRepackStage[p] >= 2)
			continue;
		DsiProfileScope repackScope(g_dsiMeshBuildProfile.repackUs, "repack");
		// This call always does real, budgeted conversion work (up to
		// DSI_MESH_REPACK_VERTICES_PER_STEP vertices, or a command-compile
		// pass) whether or not it finishes the stage -- same real CPU cost
		// as the per-block loop above, which charges `processed` for the
		// scheduler's benefit. Unlike that loop, nothing here ever touched
		// `processed`/dsiStepDidWork, so RenderGlobal.cpp's MeshBudget::run()
		// (via lastTerrainBuildStepDidWork()) saw every repack-only call as
		// "did nothing": not charged against PLATFORM_CHUNK_BUILD_BUDGET_MS
		// or the per-frame update-count cap, which also meant it never
		// tripped meshBudget.exhausted() -- the exact same accounting gap
		// DSI_GREEDY_MESH_RUNTIME_ENABLED's own comment (DsiWorldTuning.h)
		// already found and fixed for the greedy branch above, just in the
		// repack phase instead of the greedy one.
		dsiStepDidWork = true;
		if (!dsiRepackCapturedMeshStep(dsiStagingMesh[p].captured, ConnectedTextures::peekTerrainTextureId(),
				DSI_MESH_REPACK_VERTICES_PER_STEP, dsiRepackStage[p], dsiRepackCursor[p], dsiRepackRetryCount[p],
				DSI_TERRAIN_FACE_CULL && !DSI_NO_EXTRA_CULLING && p == 0))
			return false;
	}
	for (int p = 0; p < 2; ++p)
	{
		if (dsiRepackStageFast[p] >= 2)
			continue;
		DsiProfileScope repackFastScope(g_dsiMeshBuildProfile.repackUs, "repack");
		// Same budgeted call as above, for dsiStagingMeshFast[p]. Starts at
		// stage 1 (see the publish block's own comment), so this is almost
		// always just the FIFO-compile pass -- stage 0 was already done at
		// build time (dsiPackFastTerrainVertex()), not deferred to here.
		dsiStepDidWork = true;
		if (!dsiRepackCapturedMeshStep(dsiStagingMeshFast[p].captured, ConnectedTextures::peekTerrainTextureId(),
				DSI_MESH_REPACK_VERTICES_PER_STEP, dsiRepackStageFast[p], dsiRepackCursorFast[p], dsiRepackRetryCountFast[p],
				DSI_TERRAIN_FACE_CULL && !DSI_NO_EXTRA_CULLING && p == 0))
			return false;
	}

	DsiProfileScope publishScope(g_dsiMeshBuildProfile.publishUs, "publish");
	// Linear scans instead of hash sets -- see the PS2/Wii build paths in
	// net/minecraft/src/WorldRenderer.cpp for why (small lists, called rarely
	// relative to the per-block loop above).
	// (A translucent-only build collected no tile entities: the published
	// list stands, as nothing but air and water changed.)
	if (!dsiBuildFluidOnly)
	{
	DSI_EMU_SCOPE("publish:te");
	for (TileEntity *te : dsiBuildTileEntityRenderers)
	{
		if (std::find(tileEntityRenderers.begin(), tileEntityRenderers.end(), te) == tileEntityRenderers.end())
			pushUniqueTileEntityRef(tileEntities, te);
	}
	for (TileEntity *te : tileEntityRenderers)
	{
		if (std::find(dsiBuildTileEntityRenderers.begin(), dsiBuildTileEntityRenderers.end(), te) == dsiBuildTileEntityRenderers.end())
			eraseAllTileEntityRefs(tileEntities, te);
	}
	}

	// What the visibility walk and the depth pass read from this section
	// (RenderGlobalDsi.cpp): whether it is initialized, which passes draw and
	// -- below -- its published face connectivity and occluders. A rebuild
	// that changes none of them (relighting under a moving torch, a block
	// swapped for another of the same opacity) leaves their answers as they
	// were, so the graph epoch is moved only when one of them changed.
	const bool graphWasInitialized = isInitialized;
	const bool graphOldSkip0 = _skipRenderPass[0], graphOldSkip1 = _skipRenderPass[1];
	bool graphChanged = !graphWasInitialized;
	// Publish: swap each pass's freshly compiled staging mesh into the live
	// slot drawCapturedTerrain() reads, then free what used to be live (now
	// sitting in the staging slot after the swap). Both passes swap together,
	// here, after the loop above has finished both -- never one at a time.
	if (dsiLiveRetryPtr && dsiLiveRetryPtr[0].stage >= 2 && dsiLiveRetryPtr[1].stage >= 2)
		dsiLiveRetryPtr.reset();
	// Which of the 3 x 3 source columns this mesh was built without.
	{
		const int_t ccx0 = JavaArithmetic::intShr(posX - 1, 4);
		const int_t ccz0 = JavaArithmetic::intShr(posZ - 1, 4);
		const int_t ccx1 = JavaArithmetic::intShr(posX + sizeWidth + 1, 4);
		const int_t ccz1 = JavaArithmetic::intShr(posZ + sizeDepth + 1, 4);
		unsigned int missing = 0u;
		if (dsiBuildSourceAvailabilityValid)
		{
			unsigned int sourceBit = 1u;
			for (int_t ccx = ccx0; ccx <= ccx1; ++ccx)
				for (int_t ccz = ccz0; ccz <= ccz1; ++ccz, sourceBit <<= 1)
					if ((dsiBuildSourceAvailability & sourceBit) == 0u && ccx - ccx0 < 3 && ccz - ccz0 < 3)
						missing |= 1u << ((ccx - ccx0) * 3 + (ccz - ccz0));
		}
		dsiMissingSources = missing;
		dsiMissingSourceX0 = (int)ccx0;
		dsiMissingSourceZ0 = (int)ccz0;
	}
#if defined(DSI_EMU_TEST)
	{
		// The words of the meshes about to be published, hashed before any
		// daylight or held-light recolour touches them, against the hash taken
		// at this section's previous publish.
		std::uint32_t h = 0x811C9DC5u;
		std::uint32_t meshParts[4];
		auto hashMesh = [&h](const RenderStaticMesh &m) -> std::uint32_t
		{
			const RenderCapturedMesh &x = m.captured;
			std::uint32_t one = 0x811C9DC5u;
			one = (one ^ static_cast<std::uint32_t>(x.vertexCount)) * 0x01000193u;
			one = (one ^ static_cast<std::uint32_t>(x.compiledCommands.size())) * 0x01000193u;
			for (std::uint32_t w : x.compiledCommands)
				one = (one ^ w) * 0x01000193u;
			h = (h ^ one) * 0x01000193u;
			return one;
		};
		for (int_t p = 0; p < 2; ++p)
		{
			meshParts[p * 2] = hashMesh(dsiStagingMesh[p]);
			meshParts[p * 2 + 1] = hashMesh(dsiStagingMeshFast[p]);
			h = (h ^ static_cast<std::uint32_t>(dsiBuildExtraTextureMeshes[p].size())) * 0x01000193u;
		}
		h |= 1u;
		std::uint32_t gen = 0x811C9DC5u;
		for (int_t p = 0; p < 2; ++p)
		{
			gen = (gen ^ dsiStagingMesh[p].captured.dsiLightGen) * 0x01000193u;
			gen = (gen ^ dsiStagingMeshFast[p].captured.dsiLightGen) * 0x01000193u;
		}
		g_dsiEmuSameMesh = !isInitialized || dsiBuildFluidOnly || dsiEmuMeshHash == 0 || gen != dsiEmuMeshGen ? 2 :
			(h == dsiEmuMeshHash ? 1 : 0);
		if (dsiEmuPredictedSame)
		{
			if (g_dsiEmuSameMesh == 1)
				++g_dsiEmuVerifySame;
			else if (g_dsiEmuSameMesh == 2 && isInitialized && !dsiBuildFluidOnly && dsiEmuMeshHash != 0)
				++g_dsiEmuVerifyUnknown; // the daylight moved in between
			else if (dsiInputWriteSum() != dsiBuildWriteSum)
				++g_dsiEmuVerifyUnknown; // written while this build ran: it read the new state in part
			else
			{
				++g_dsiEmuVerifyDiffer;
				MC_LOG_WARN("dsi.perf", "digest skip check: section %d %d %d made another mesh (lightmaps %08x); meshes differing %d%d%d%d, vertices now %u %u %u %u; by value since the shown mesh's build: ids/meta %s, light %s, biomes %s, heights %s; reasons %x\n",
					(int)posX, (int)posY, (int)posZ, (unsigned)gen, (int)(meshParts[0] != dsiEmuMeshParts[0]),
					(int)(meshParts[1] != dsiEmuMeshParts[1]), (int)(meshParts[2] != dsiEmuMeshParts[2]),
					(int)(meshParts[3] != dsiEmuMeshParts[3]), (unsigned)dsiStagingMesh[0].captured.vertexCount,
					(unsigned)dsiStagingMeshFast[0].captured.vertexCount, (unsigned)dsiStagingMesh[1].captured.vertexCount,
					(unsigned)dsiStagingMeshFast[1].captured.vertexCount,
					dsiEmuBuildFull[0] != dsiEmuFull[0] ? "CHANGED" : "same", dsiEmuBuildFull[1] != dsiEmuFull[1] ? "CHANGED" : "same",
					dsiEmuBuildFull[2] != dsiEmuFull[2] ? "CHANGED" : "same", dsiEmuBuildFull[3] != dsiEmuFull[3] ? "CHANGED" : "same",
					(unsigned)dsiBuildReasons);
				// Which of the 27 sections changed by value, and whether its uid
				// or block serial moved with it.
				if (g_dsiEmuSlotOwner != this)
					MC_LOG_WARN("dsi.perf", "digest skip check: sections not recorded for this build\n");
				else
					for (int slot = 0; slot < 27; ++slot)
						if (g_dsiEmuSlotBuildIds[slot] != dsiEmuSlotIds[slot] || g_dsiEmuSlotBuildKey[slot] != dsiEmuSlotKey[slot])
							MC_LOG_WARN("dsi.perf", "digest skip check:   section dx %d dz %d dy %d: ids %08x -> %08x, uid/serial key %08x -> %08x; eye %02x -> %02x\n",
								slot / 9 - 1, (slot / 3) % 3 - 1, slot % 3 - 1, (unsigned)dsiEmuSlotIds[slot],
								(unsigned)g_dsiEmuSlotBuildIds[slot], (unsigned)dsiEmuSlotKey[slot],
								(unsigned)g_dsiEmuSlotBuildKey[slot], (unsigned)dsiInputEyeKey, (unsigned)dsiBuildEyeKey);
			}
			dsiEmuPredictedSame = false;
		}
		dsiEmuMeshHash = h;
		dsiEmuMeshGen = gen;
		std::memcpy(dsiEmuMeshParts, meshParts, sizeof dsiEmuMeshParts);
	}
#endif
	for (int_t p = 0; p < 2; ++p)
	{
		DSI_EMU_SCOPE("publish:swap");
		if (dsiBuildFluidOnly && p == 0)
			continue; // the opaque pass stays published as it is
		std::swap(dsiLiveMesh[p], dsiStagingMesh[p]);
		dsiReleaseStaticMesh(dsiStagingMesh[p]);
		std::swap(dsiLiveMeshFast[p], dsiStagingMeshFast[p]);
		dsiReleaseStaticMesh(dsiStagingMeshFast[p]);
		dsiReleaseCompiledRaw(dsiLiveMesh[p]);
		dsiReleaseCompiledRaw(dsiLiveMeshFast[p]);
		// A fresh build just replaced this pass's live mesh outright. Any
		// dsiRetryStuckLiveMesh() retry still in flight for it was working
		// from the OLD mesh (copied before this rebuild started) -- left
		// alone, it would finish later and stomp this brand-new mesh with
		// its stale copy. The new mesh just came straight off the normal
		// build pipeline, so it has nothing to retry; abandon it outright.
		if (dsiLiveRetryPtr)
		{
			dsiLiveRetryPtr[p].stage = 2;
			dsiLiveRetryPtr[p].staging.captured.clear();
		}
		g_dsiExtraTextureMeshPasses -= extraTextureMeshes[p].empty() ? 0u : 1u;
		extraTextureMeshes[p].swap(dsiBuildExtraTextureMeshes[p]);
		dsiBuildExtraTextureMeshes[p].clear();
		g_dsiExtraTextureMeshPasses += extraTextureMeshes[p].empty() ? 0u : 1u;
		// What terrainPassNeedsAlphaTest(p) answers from here on, until this
		// pass's next build publishes again -- see dsiBuildNeedsAlphaTest's
		// own comment (WorldRenderer.h) and the accumulation site above
		// (dsiBuildRendererStep()'s per-call RenderBlocks OR-in).
		dsiPassNeedsAlphaTest[p] = dsiBuildNeedsAlphaTest[p];
		// dsiBuildVertexCountFast[p] > 0 matters here: a section built
		// entirely of fast-path-eligible full-cube faces (common for plain
		// stone/ore sections with no decorations) has dsiBuildVertexCount[p]
		// == 0 -- all of its geometry lives in dsiLiveMeshFast instead --
		// and would otherwise be wrongly marked skip-this-pass, the same
		// empty-looking-but-not-empty gap dsiBuildDrew exists to avoid for
		// the ordinary mesh.
		_skipRenderPass[p] = !(dsiBuildDrew[p] &&
			(dsiBuildVertexCount[p] > 0 || dsiBuildVertexCountFast[p] > 0 || !extraTextureMeshes[p].empty()));
			DSI_RENDERER_FLAGS_CHANGED();
	}
	if (!dsiBuildFluidOnly)
		tileEntityRenderers = dsiBuildTileEntityRenderers;
	const bool dirtyDuringBuild = dsiBuildDirtyDuringBuild;
	isChunkLit = dsiBuildFluidOnly ? (isChunkLit || dsiBuildChunkLit) : dsiBuildChunkLit;
#if DSI_CPU_SECTION_OCCLUSION
	// Water is never opaque: a translucent-only build keeps the opacity graph
	// and occluders it would rebuild identically.
	if (!dsiBuildFluidOnly)
	{
	DSI_EMU_SCOPE("publish:graph");
	// Ported from PS2's identically-placed publish-time call
	// (WorldRendererPs2.cpp, right before its own isInitialized = true) --
	// see dsiBuildOpaqueBits's own comment (WorldRenderer.h) for how the
	// per-block loop above filled this section's opacity map, and
	// dsiVisibleFacesFrom()'s own comment for what dsiPublishedVisibility
	// means to this renderer's callers.
	// Both are worked out from the opacity map alone: the same map as the
	// published one's (by digest), at the same place, keeps them.
	std::uint32_t digest0 = 0x811C9DC5u ^ static_cast<std::uint32_t>(dsiBuildOpaqueCount);
	std::uint32_t digest1 = 0x9E3779B9u + static_cast<std::uint32_t>(dsiBuildOpaqueCount);
	for (std::size_t w = 0; w < dsiBuildOpaqueBits.size(); ++w)
	{
		const std::uint32_t lo = static_cast<std::uint32_t>(dsiBuildOpaqueBits[w]);
		const std::uint32_t hi = static_cast<std::uint32_t>(dsiBuildOpaqueBits[w] >> 32);
		digest0 = ((digest0 << 5 | digest0 >> 27) ^ lo) * 0x01000193u;
		digest0 = ((digest0 << 5 | digest0 >> 27) ^ hi) * 0x01000193u;
		digest1 = (digest1 ^ lo ^ (hi << 7 | hi >> 25)) * 0x85EBCA77u;
		digest1 ^= digest1 >> 15;
	}
	const bool opacitySame = DSI_KEEP_SAME_OPACITY && dsiOpacityDigestValid && isInitialized &&
		dsiOpacityDigest[0] == digest0 && dsiOpacityDigest[1] == digest1
#if DSI_DEPTH_OCCLUSION
		&& dsiOccluderOriginX == posX && dsiOccluderOriginY == posY && dsiOccluderOriginZ == posZ &&
		dsiOccluderCount == dsiOpacityOccluders
#endif
		;
	if (opacitySame)
		++g_dsiOpacityKept;
	else
	{
	graphChanged = true;
	dsiOpacityDigest[0] = digest0;
	dsiOpacityDigest[1] = digest1;
	dsiOpacityDigestValid = true;
	DsiSectionVisibility sectionVisibility;
	sectionVisibility.build(dsiBuildOpaqueBits, dsiBuildOpaqueCount);
	for (int_t face = 0; face < DsiSectionVisibility::kFaceCount; ++face)
		dsiPublishedVisibility[face] = sectionVisibility.visibleFacesFrom(face);
#if DSI_DEPTH_OCCLUSION
	{
		// Solid opaque boxes for the per-frame depth test (sections in front
		// of others hide them). Same opacity map, so the same blocks.
		std::uint32_t boxes[DsiDepthOcclusion::kMaxOccludersPerSection];
		const int n = dsiBuildOpaqueCount >= 8 ? DsiDepthOcclusion::buildOccluders(dsiBuildOpaqueBits.data(), boxes) : 0;
		if (n != dsiOccluderCount)
		{
			std::free(dsiOccluders);
			dsiOccluders = n > 0 ? static_cast<std::uint32_t *>(std::malloc(sizeof(std::uint32_t) * n)) : nullptr;
			dsiOccluderCount = dsiOccluders != nullptr ? static_cast<std::uint8_t>(n) : 0;
		}
		if (dsiOccluderCount > 0)
			std::memcpy(dsiOccluders, boxes, sizeof(std::uint32_t) * dsiOccluderCount);
		dsiOccluderOriginX = posX;
		dsiOccluderOriginY = posY;
		dsiOccluderOriginZ = posZ;
		dsiOpacityOccluders = static_cast<std::uint8_t>(n);
	}
#endif
	}
	}
#else
	for (int_t face = 0; face < 6; ++face)
		dsiPublishedVisibility[face] = 0x3f;
#endif
	if (graphOldSkip0 != _skipRenderPass[0] || graphOldSkip1 != _skipRenderPass[1])
		graphChanged = true;
	isInitialized = true;
#if PLATFORM_ENABLE_GREEDY_MESH
	// What the opaque pass just published holds of the faces under fluids
	// (a translucent-only build kept the opaque pass, and with it these).
	if (!dsiBuildFluidOnly)
	{
		DSI_EMU_SCOPE("publish:greedyView");
		DsiGreedySectionView dsiView = {};
		if (dsi_greedy_section_view((int)posX, (int)posY, (int)posZ, dsiView))
		{
			dsiSubmergedCulled = dsiView.submergedCover && dsiView.cullSubmerged;
			dsiSubmergedUnculled = dsiView.submergedCover && !dsiView.cullSubmerged;
		}
		else
		{
			dsiSubmergedCulled = dsiBuildCullSubmerged; // unknown: may lack some
			dsiSubmergedUnculled = false;
		}
	}
	// The camera went into a fluid while this build left such faces out: again.
	const bool dsiSubmergedStale = dsiSubmergedCulled && !g_dsiViewCullsSubmerged;
	if (dsiSubmergedStale)
		dsiDirtyReasons |= World::DsiMarkView;
#else
	const bool dsiSubmergedStale = false;
#endif
	// Nothing written to the 27 sections while the build ran: the mesh is
	// the one its starting inputs make.
	dsiInputDigestValid = DSI_SKIP_UNCHANGED_REBUILDS && dsiInputWriteSum() == dsiBuildWriteSum;
	dsiInputDigest[0] = dsiBuildInputDigest[0];
	dsiInputDigest[1] = dsiBuildInputDigest[1];
	{
		// The eye's decisions behind the published mesh (this step's crops
		// included). A translucent-only build keeps the opaque pass an earlier
		// build made: their decisions must agree.
		std::uint8_t eyeKey = dsiBuildEyeKey;
		if (g_dsiCropSeen)
			eyeKey |= kDsiEyeCropsSeen;
		if (dsiBuildFluidOnly)
		{
			if (((eyeKey ^ dsiInputEyeKey) & kDsiEyeDecided) != 0)
				eyeKey |= kDsiEyeMixed;
			eyeKey |= dsiInputEyeKey & (kDsiEyeCropsSeen | kDsiEyeMixed);
		}
		dsiInputEyeKey = eyeKey;
	}
#if defined(DSI_EMU_TEST)
	std::memcpy(dsiEmuFull, dsiEmuBuildFull, sizeof dsiEmuFull);
	if (g_dsiEmuSlotOwner == this)
	{
		std::memcpy(dsiEmuSlotIds, g_dsiEmuSlotBuildIds, sizeof dsiEmuSlotIds);
		std::memcpy(dsiEmuSlotKey, g_dsiEmuSlotBuildKey, sizeof dsiEmuSlotKey);
	}
	else
	{
		std::memset(dsiEmuSlotIds, 0xFF, sizeof dsiEmuSlotIds);
		std::memset(dsiEmuSlotKey, 0xFF, sizeof dsiEmuSlotKey);
	}
	dsiEmuWritten = dsiInputWriteSum() != dsiBuildWriteSum;
	std::memcpy(dsiEmuParts, dsiEmuBuildParts, sizeof dsiEmuParts);
#endif
	if (graphChanged)
		++g_dsiSectionGraphEpoch;
	needsUpdate = dirtyDuringBuild || dsiSubmergedStale;
	chunksUpdated++;
	++g_dsiTotalRendererRebuilds;
	dsiResetBuildState();
	return true;
}

void WorldRenderer::renderExtraTerrainMeshes(int_t pass)
{
	if (pass < 0 || pass > 1 || _skipRenderPass[pass] || extraTextureMeshes[pass].empty())
		return;

	renderPushMatrix();
	// RenderList already applied the coarser origin-bucket-to-viewer
	// translate; captured CTM vertices are section-local (Tessellator's
	// setTranslationD(-posX,-posY,-posZ) during the build), so this adds the
	// same clip-origin translate drawCapturedTerrain() uses for the main mesh.
	dsiRenderTranslateInt(posXClip, posYClip, posZClip);
	for (const TessellatorTextureMesh &group : extraTextureMeshes[pass])
	{
		renderBindTexture(group.textureId);
		(void)renderDrawCaptured(group.mesh);
	}
	renderPopMatrix();

	// Terrain state assumes /terrain.png is still bound after each section.
	renderBindTexture(ConnectedTextures::getTerrainTextureId());
}

bool WorldRenderer::drawCapturedTerrain(int_t pass)
{
	if (pass < 0 || pass > 1)
		return false;
	if (!isInFrustum || !isInitialized || _skipRenderPass[pass])
		return false;
	// Geometry nearly used up: sections beyond the ring around the viewer
	// wait for a frame with room (the list is drawn nearest first), so what
	// comes after the terrain -- entities, hand, HUD, menus -- always fits.
	bool nearViewer = true;
	if (g_dsiTerrainViewerValid)
	{
		// Section centre to eye in 1/256 blocks (was soft-float doubles).
		// A centre more than 24 blocks out on one axis is out of the ring
		// anyway; within them both squares sum below 2^27, so the test is
		// 32-bit (was two 64-bit products and a 64-bit compare).
		const std::int32_t cx = ((posX + 8 - g_dsiFrustumBaseX) << 8) - g_dsiEyeQ8[0];
		const std::int32_t cz = ((posZ + 8 - g_dsiFrustumBaseZ) << 8) - g_dsiEyeQ8[2];
		constexpr std::int32_t kRing = 24 << 8;
		nearViewer = static_cast<std::uint32_t>(cx + kRing) <= static_cast<std::uint32_t>(2 * kRing) &&
			static_cast<std::uint32_t>(cz + kRing) <= static_cast<std::uint32_t>(2 * kRing) &&
			cx * cx + cz * cz <= kRing * kRing;
		if (!nearViewer && dsiTerrainGeometryFull())
		{
			++g_dsiTerrainSectionsShed;
			return false;
		}
	}
	if (dsiCropLod && !dsiBuildActive && g_dsiTerrainViewerValid && worldObj != nullptr)
	{
		// Its crops were built in their far form: rebuild once the viewer is
		// near enough to tell (a soft mark, coalesced like a lighting change).
		const double nx = std::max((double)posX, std::min(g_dsiTerrainViewerX, (double)(posX + 16)));
		const double ny = std::max((double)posY, std::min(g_dsiTerrainViewerY, (double)(posY + 16)));
		const double nz = std::max((double)posZ, std::min(g_dsiTerrainViewerZ, (double)(posZ + 16)));
		const double dx = g_dsiTerrainViewerX - nx, dy = g_dsiTerrainViewerY - ny, dz = g_dsiTerrainViewerZ - nz;
		if (dx * dx + dy * dy + dz * dz < DSI_CROP_LOD_DISTANCE_SQ * 0.6)
		{
			dsiCropLod = false;
			worldObj->markBlocksDirty(posX + 1, posY + 1, posZ + 1, posX + 14, posY + 14, posZ + 14);
		}
	}

	renderPushMatrix();
	dsiRenderTranslateInt(posXClip, posYClip, posZClip);
#if DSI_TERRAIN_FACE_CULL
	// Opaque pass only: its meshes are the face-grouped ones (see the
	// groupFaces argument in dsiBuildRendererStep()), and only it draws with
	// back-face culling on -- pass 1 (water/ice) is double-sided by design.
	// Vertices are local to posX/Y/Z (the build's setTranslationD), so the
	// eye goes into that same space; posXClip only differs by the RenderList
	// bucket origin, which the matrix stack already accounts for.
	const bool sectionCull = pass == 0 && g_dsiTerrainViewerValid && !DSI_NO_EXTRA_CULLING;
	if (sectionCull)
	{
		// The rest of the slot was filled for the frame by
		// dsiSetTerrainViewerPosition().
		DsiSectionCull& cull = dsiArmSectionCull();
		cull.eye[0] = dsiEyeToSectionV16Fast(0, g_dsiFrustumBaseX, posX);
		cull.eye[1] = dsiEyeToSectionV16Fast(1, g_dsiFrustumBaseY, posY);
		cull.eye[2] = dsiEyeToSectionV16Fast(2, g_dsiFrustumBaseZ, posZ);
		for (int axis = 0; axis < 3; ++axis)
		{
			cull.faceThr[2 * axis] = cull.eye[axis] + cull.eyeMargin;
			cull.faceThr[2 * axis + 1] = ~(cull.eye[axis] - cull.eyeMargin);
		}
		cull.sectionKnown = false;
		if (g_dsiTerrainFrustumValid)
		{
			// Section-local v16 point p is world point origin + p/16, so in
			// the fixed-point plane: (a/16)*p + (a*origin + d'), with d' the
			// eye-relative offset captured above. Clamped: a section that far
			// away is either fully in or fully out of every plane anyway.
			const std::int32_t dx = posX - g_dsiFrustumBaseX;
			const std::int32_t dy = posY - g_dsiFrustumBaseY;
			const std::int32_t dz = posZ - g_dsiFrustumBaseZ;
			constexpr std::int32_t kClamp = 1 << 30;
			if (g_dsiPlane32Valid && static_cast<std::uint32_t>(dx + 4095) <= 8190u &&
				static_cast<std::uint32_t>(dy + 4095) <= 8190u && static_cast<std::uint32_t>(dz + 4095) <= 8190u)
			{
				// 32 bits (see g_dsiPlane32): the same integers as the
				// 64-bit sum below. Was ~75 instructions a plane.
				for (int i = 0; i < 6; ++i)
				{
					const DsiSection16Plane& p = g_dsiPlane32[i];
					const std::int32_t d = p.e + p.a * dx + p.b * dy + p.c * dz;
					cull.planeD[i] = d < -kClamp ? -kClamp : (d > kClamp ? kClamp : d);
				}
#if defined(DSI_EMU_TEST)
				// Emulator test builds: the 64-bit sum, compared (one section
				// in 64).
				static unsigned s_turn = 0, s_checked = 0, s_mismatches = 0;
				if ((++s_turn & 63u) == 0u)
				{
					++s_checked;
					for (int i = 0; i < 6; ++i)
					{
						const std::int64_t d = g_dsiFrustumD[i] + g_dsiFrustumA[i] * dx + g_dsiFrustumB[i] * dy +
							g_dsiFrustumC[i] * dz;
						const std::int32_t ref = static_cast<std::int32_t>(std::max<std::int64_t>(-kClamp, std::min<std::int64_t>(kClamp, d)));
						if (ref != cull.planeD[i] && ++s_mismatches <= 8u)
							MC_LOG_INFO("dsi.perf", "plane32 MISMATCH i=%d ref=%ld got=%ld", i, (long)ref, (long)cull.planeD[i]);
					}
					if ((s_checked & 1023u) == 0u)
						MC_LOG_INFO("dsi.perf", "plane32 checked=%u mismatches=%u", s_checked, s_mismatches);
				}
#endif
			}
			else
			{
				for (int i = 0; i < 6; ++i)
				{
					const std::int64_t d = g_dsiFrustumD[i] + g_dsiFrustumA[i] * dx + g_dsiFrustumB[i] * dy +
						g_dsiFrustumC[i] * dz;
					cull.planeD[i] = static_cast<std::int32_t>(std::max<std::int64_t>(-kClamp, std::min<std::int64_t>(kClamp, d)));
				}
			}
			// The section box against the planes, once for both meshes: the
			// cluster test of a mesh inside it starts from here. 32 bits
			// hold it: |planeD| <= 2^30, each corner part under 272 * 3 *
			// 4140 < 2^22.
			const std::int32_t limit = -cull.frustumMargin;
			unsigned straddle = 0;
			bool out = false;
			for (int i = 0; i < 6; ++i)
			{
				const std::int32_t d = cull.planeD[i];
				if (d + cull.sectionHi[i] < limit)
					out = true;
				else if (d + cull.sectionLo[i] < limit)
					straddle |= 1u << i;
			}
			cull.sectionStraddle = static_cast<std::uint8_t>(straddle);
			cull.sectionOut = out;
			cull.sectionKnown = true;
		}
	}
#endif
	// Group by group, no section may push the geometry buffers past what the
	// HUD (and, for far sections, the entities) need: one big section --
	// a mineshaft's rails and fences, a dungeon -- used to overshoot the
	// section-level check above and take the HUD with it.
	dsiTerrainGuardBegin(nearViewer);
	dsiSetDrawOrigin(posX, posY, posZ);
	// Both meshes under one vertex scale, inside the push above.
	dsiBeginSectionMeshes();
	bool drew = renderStaticMeshDraw(dsiLiveMesh[pass]);
	// Second mesh, same section-local transform: terrain-fast-path quads
	// that were already v16/t16-converted at build time -- see
	// dsiLiveMeshFast's own comment (WorldRenderer.h). A section built
	// entirely from the fast path (common underground) draws only this one.
	drew = renderStaticMeshDraw(dsiLiveMeshFast[pass]) || drew;
	dsiEndSectionMeshes();
	dsiClearDrawOrigin();
	dsiTerrainGuardEnd();
#if DSI_TERRAIN_FACE_CULL
	if (sectionCull)
		dsiSetSectionCull(nullptr);
#endif
	renderPopMatrix();
	return drew;
}

int WorldRenderer::dsiLiveQuadCount() const
{
	return (dsiLiveMesh[0].captured.vertexCount + dsiLiveMesh[1].captured.vertexCount +
		dsiLiveMeshFast[0].captured.vertexCount + dsiLiveMeshFast[1].captured.vertexCount) >> 2;
}

bool WorldRenderer::dsiHasStaleTileParts() const
{
	const std::uint16_t epoch = dsiTerrainTileEpoch();
	const RenderCapturedMesh *meshes[2] = { &dsiLiveMesh[0].captured, &dsiLiveMeshFast[0].captured };
	for (const RenderCapturedMesh *mesh : meshes)
	{
		if (const std::uint32_t *table = dsiDrawnTable(*mesh))
		{
			const std::uint32_t flags = DsiDrawTable::flags(table);
			if ((flags & DsiDrawTable::kDroppedTiles) != 0u ||
				((flags & DsiDrawTable::kHasTilePart) != 0u && DsiDrawTable::tileEpoch(table) != epoch))
				return true;
			continue;
		}
		// A table still in its compile-time form: an aborted compile.
		if (!dsiHasCompileTable(*mesh))
			continue;
		const DsiCompiledGroups &table = dsiCompileTable(*mesh);
		if (table.droppedTiles || (table.hasTilePart && table.tileEpoch != epoch))
			return true;
	}
	return false;
}

void WorldRenderer::dsiRetryStuckLiveMesh()
{
	for (int p = 0; p < 2; ++p)
	{
		if (!dsiLiveRetryPtr || dsiLiveRetryPtr[p].stage >= 2)
		{
			// Not already mid-retry: only start one if this pass's
			// published mesh actually gave up on texcoord conversion (see
			// this field's own comment, WorldRenderer.h). Checked on
			// dsiLiveMesh directly -- cheap, just reading flags already set.
			RenderCapturedMesh &live = dsiLiveMesh[p].captured;
			if (!live.hasTexture || live.texCoordIsT16 || live.empty())
				continue;
			if (!dsiLiveRetryPtr)
				dsiLiveRetryPtr.reset(new DsiMeshRepackState[2]);
		}
		DsiMeshRepackState &retry = dsiLiveRetryPtr[p];
		if (retry.stage >= 2)
		{
			retry.staging.captured = dsiLiveMesh[p].captured;
			retry.stage = 0;
			retry.cursor = 0;
			retry.retryCount = 0;
		}
		// Not dsiAdvanceMeshRepack(): that helper's vertexBudget=0 ("whole
		// mesh in one call") is only safe for the few-dozen-vertex meshes
		// it was built for (HUD/entities), not a terrain section that can
		// hold thousands -- same budgeted call dsiBuildRendererStep() uses,
		// and dsiGetBoundTexture() would read whatever happens to be bound
		// at this arbitrary point in the frame instead of terrain.png
		// specifically.
		if (dsiRepackCapturedMeshStep(retry.staging.captured, ConnectedTextures::peekTerrainTextureId(),
				DSI_MESH_REPACK_VERTICES_PER_STEP, retry.stage, retry.cursor, retry.retryCount,
				DSI_TERRAIN_FACE_CULL && !DSI_NO_EXTRA_CULLING && p == 0))
		{
			// Finished, one way or the other. Publish only if this attempt
			// actually got texcoord conversion to stick -- if it gave up
			// again (texture still not resident), leave dsiLiveMesh alone,
			// still correctly drawable via its existing slow-path fallback,
			// and try again on a later sweep pass.
			if (retry.staging.captured.texCoordIsT16)
				dsiLiveMesh[p].captured = retry.staging.captured;
			retry.staging.captured.clear();
		}
	}
}

bool WorldRenderer::terrainPassNeedsAlphaTest(int_t pass) const
{
	if (pass < 0 || pass > 1)
		return true;
	return dsiPassNeedsAlphaTest[pass];
}

std::uint8_t WorldRenderer::dsiVisibleFacesFrom(int_t face) const
{
	if (face < 0 || face >= DsiSectionVisibility::kFaceCount)
		return DsiSectionVisibility::kAllFaces;
	return dsiPublishedVisibility[face];
}

#endif // DSI_PLATFORM

std::size_t WorldRenderer::dsiMeshRamBytes() const
{
	auto meshBytes = [](const RenderCapturedMesh &m) -> std::size_t
	{
		return m.raw.capacity() * sizeof(std::int32_t) + m.compiledCommands.capacity() * sizeof(std::uint32_t) +
			m.compileRecords.capacity() * sizeof(std::uint32_t) + m.compileQuadMeta.capacity() * sizeof(std::uint16_t) +
			m.dsiTable.capacity() * sizeof(std::uint32_t);
	};
	std::size_t total = 0;
	for (int p = 0; p < 2; ++p)
		total += meshBytes(dsiLiveMesh[p].captured) + meshBytes(dsiLiveMeshFast[p].captured);
	return total;
}

void WorldRenderer::dsiForgetBuildTileEntity(TileEntity *te)
{
	dsiBuildTileEntityRenderers.erase(
		std::remove(dsiBuildTileEntityRenderers.begin(), dsiBuildTileEntityRenderers.end(), te),
		dsiBuildTileEntityRenderers.end());
}

namespace
{
// The light nibbles of one of the 27 sections around a build that the build
// can read, fed to `mix`: of the section itself all of them, of the others
// the two layers next to it on each axis where they touch (smooth lighting
// reads a cell beyond a face; a slab, stair or farmland there reads its own
// neighbours, one further). The held bytes by rows (two cells of x share a
// byte, and the rows' x ranges are byte-aligned); a compact array by its
// form, which covers every nibble.
template <class Mix>
inline void dsiMixLightRegion(const NibbleArray &n, int dx, int dy, int dz, Mix &mix)
{
	if (n.data.empty())
	{
		mix(n.dsiFormKey());
		for (std::uint8_t bits : n.twoBits)
			mix(bits);
		return;
	}
	const std::uint8_t *bytes = reinterpret_cast<const std::uint8_t *>(n.data.data());
	// Word reads need an aligned array of the usual size (an unaligned
	// ARMv5 load reads the aligned word around it); anything else goes byte
	// by byte, all of it.
	if (n.data.size() != 2048u || (reinterpret_cast<std::uintptr_t>(bytes) & 3u) != 0u)
	{
		mix(static_cast<std::uint32_t>(n.data.size()));
		for (std::size_t i = 0; i < n.data.size(); ++i)
			mix(bytes[i]);
		return;
	}
	const std::uint32_t *words = reinterpret_cast<const std::uint32_t *>(bytes);
	const int y0 = dy < 0 ? 14 : 0, y1 = dy > 0 ? 1 : 15;
	const int z0 = dz < 0 ? 14 : 0, z1 = dz > 0 ? 1 : 15;
	if (dx == 0)
	{
		// Rows of 16 cells: 8 bytes, two words at (y << 5 | z << 1).
		if (dz == 0)
		{
			for (int i = y0 << 5, e = (y1 + 1) << 5; i < e; ++i)
				mix(words[i]);
			return;
		}
		for (int y = y0; y <= y1; ++y)
			for (int z = z0; z <= z1; ++z)
			{
				mix(words[y << 5 | z << 1]);
				mix(words[y << 5 | z << 1 | 1]);
			}
		return;
	}
	// x 14-15 or 0-1: one byte a row.
	const int xb = dx < 0 ? 7 : 0;
	for (int y = y0; y <= y1; ++y)
		for (int z = z0; z <= z1; ++z)
			mix(bytes[y << 7 | z << 3 | xb]);
}
}

void WorldRenderer::dsiComputeInputDigest(std::uint32_t out[2], std::uint32_t &writeSum) const
{
	std::uint32_t a = 0x811C9DC5u, b = 0x9E3779B9u;
#if defined(DSI_EMU_TEST)
	for (std::uint32_t &p : g_dsiEmuDigestParts)
		p = 0x811C9DC5u;
	std::uint32_t *part = &g_dsiEmuDigestParts[0];
#endif
	auto mix = [&](std::uint32_t v)
	{
		a = ((a << 5 | a >> 27) ^ v) * 0x01000193u;
		b = (b ^ v ^ (a >> 7)) * 0x85EBCA77u;
		b ^= b >> 13;
#if defined(DSI_EMU_TEST)
		*part = (*part ^ v) * 0x01000193u;
#endif
	};
	mix(static_cast<std::uint32_t>(posX));
	mix(static_cast<std::uint32_t>(posY));
	mix(static_cast<std::uint32_t>(posZ));
	mix(RenderEngine::textureEpoch());
	mix(static_cast<std::uint32_t>(ConnectedTextures::peekTerrainTextureId()));
	mix(g_dsiViewCullsSubmerged ? 1u : 2u); // faces under fluids left out or not
	if (worldObj != nullptr)
	{
		const int_t cx0 = JavaArithmetic::intShr(posX, 4), cz0 = JavaArithmetic::intShr(posZ, 4);
		const int_t sy0 = JavaArithmetic::intShr(posY, 4);
		for (int_t dx = -1; dx <= 1; ++dx)
			for (int_t dz = -1; dz <= 1; ++dz)
			{
				Chunk *c = worldObj->getChunkIfExists(cx0 + dx, cz0 + dz);
				if (c == nullptr || c->isEmptyChunk())
				{
					mix(c == nullptr ? 1u : 2u);
					continue;
				}
				mix(static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(c)));
				const Chunk *cc = c;
				for (int_t dy = -1; dy <= 1; ++dy)
				{
					const int_t sy = sy0 + dy;
					if (sy < 0 || sy >= Chunk::SECTION_COUNT)
					{
						mix(5u);
						continue;
					}
					const ExtendedBlockStorage *st = cc->getBlockStorage(sy);
					if (st == nullptr)
					{
						mix(0u);
						continue;
					}
#if defined(DSI_EMU_TEST)
					const bool own = dx == 0 && dy == 0 && dz == 0;
					part = &g_dsiEmuDigestParts[own ? 1 : 2];
#endif
					mix(st->dsiUid);
					mix(st->dsiBlockSerial);
#if defined(DSI_EMU_TEST)
					part = &g_dsiEmuDigestParts[own ? 3 : 5];
#endif
					dsiMixLightRegion(st->skylightNibbles(), (int)dx, (int)dy, (int)dz, mix);
#if defined(DSI_EMU_TEST)
					part = &g_dsiEmuDigestParts[own ? 4 : 6];
#endif
					dsiMixLightRegion(st->blocklightNibbles(), (int)dx, (int)dy, (int)dz, mix);
#if defined(DSI_EMU_TEST)
					part = &g_dsiEmuDigestParts[0];
#endif
				}
			}
	}
	out[0] = a;
	out[1] = b;
	writeSum = dsiInputWriteSum();
}

#if defined(DSI_EMU_TEST)
// Emulator test builds checking the digest (g_emuVerifySkips): the values the
// digest stands for, cell by cell, over the 3x3 chunks' 27 sections: 0 ids
// and metadata, 1 light, 2 biomes, 3 height maps.
void WorldRenderer::dsiEmuSlots(std::uint32_t ids[27], std::uint32_t key[27]) const
{
	for (int i = 0; i < 27; ++i)
		ids[i] = key[i] = 0;
	if (worldObj == nullptr)
		return;
	const int_t cx0 = JavaArithmetic::intShr(posX, 4), cz0 = JavaArithmetic::intShr(posZ, 4);
	const int_t sy0 = JavaArithmetic::intShr(posY, 4);
	for (int_t dx = -1; dx <= 1; ++dx)
		for (int_t dz = -1; dz <= 1; ++dz)
		{
			Chunk *c = worldObj->getChunkIfExists(cx0 + dx, cz0 + dz);
			for (int_t dy = -1; dy <= 1; ++dy)
			{
				const int slot = (int)((dx + 1) * 9 + (dz + 1) * 3 + (dy + 1));
				const int_t sy = sy0 + dy;
				if (c == nullptr || c->isEmptyChunk())
				{
					ids[slot] = key[slot] = c == nullptr ? 1u : 2u;
					continue;
				}
				const Chunk *cc = c;
				const ExtendedBlockStorage *st = sy < 0 || sy >= Chunk::SECTION_COUNT ? nullptr : cc->getBlockStorage(sy);
				if (st == nullptr)
				{
					ids[slot] = key[slot] = 3u;
					continue;
				}
				std::uint32_t h = 0x811C9DC5u;
				for (int_t y = 0; y < 16; ++y)
					for (int_t z = 0; z < 16; ++z)
						for (int_t x = 0; x < 16; ++x)
							h = (h ^ (static_cast<std::uint32_t>(st->getExtBlockID(x, y, z)) |
								static_cast<std::uint32_t>(st->getExtBlockMetadata(x, y, z)) << 16)) * 0x01000193u;
				ids[slot] = h;
				key[slot] = st->dsiUid * 0x9E3779B1u ^ st->dsiBlockSerial;
			}
		}
}

void WorldRenderer::dsiEmuFullDigest(std::uint32_t out[4]) const
{
	for (int i = 0; i < 4; ++i)
		out[i] = 0x811C9DC5u;
	auto mix = [out](int i, std::uint32_t v) { out[i] = (out[i] ^ v) * 0x01000193u; };
	if (worldObj == nullptr)
		return;
	const int_t cx0 = JavaArithmetic::intShr(posX, 4), cz0 = JavaArithmetic::intShr(posZ, 4);
	const int_t sy0 = JavaArithmetic::intShr(posY, 4);
	for (int_t dx = -1; dx <= 1; ++dx)
		for (int_t dz = -1; dz <= 1; ++dz)
		{
			Chunk *c = worldObj->getChunkIfExists(cx0 + dx, cz0 + dz);
			if (c == nullptr || c->isEmptyChunk())
			{
				mix(0, 7u);
				continue;
			}
			const Chunk *cc = c;
			for (byte_t b : cc->getBiomeArray())
				mix(2, static_cast<std::uint8_t>(b));
			for (int i = 0; i < 256; ++i)
				mix(3, static_cast<std::uint32_t>(cc->heightMap[i]));
			for (int_t dy = -1; dy <= 1; ++dy)
			{
				const int_t sy = sy0 + dy;
				if (sy < 0 || sy >= Chunk::SECTION_COUNT)
					continue;
				const ExtendedBlockStorage *st = cc->getBlockStorage(sy);
				if (st == nullptr)
				{
					mix(0, 9u);
					mix(1, 9u);
					continue;
				}
				for (int_t y = 0; y < 16; ++y)
					for (int_t z = 0; z < 16; ++z)
						for (int_t x = 0; x < 16; ++x)
						{
							mix(0, static_cast<std::uint32_t>(st->getExtBlockID(x, y, z)) |
								static_cast<std::uint32_t>(st->getExtBlockMetadata(x, y, z)) << 16);
							mix(1, static_cast<std::uint32_t>(st->getExtSkylightValue(x, y, z)) |
								static_cast<std::uint32_t>(st->getExtBlocklightValue(x, y, z)) << 8);
						}
			}
		}
}
#endif

// The chunks and sections around the build and every write to them, light
// included: changes whenever any input can have changed.
std::uint32_t WorldRenderer::dsiInputWriteSum() const
{
	std::uint32_t s = 0x9E3779B9u;
	if (worldObj == nullptr)
		return s;
	const int_t cx0 = JavaArithmetic::intShr(posX, 4), cz0 = JavaArithmetic::intShr(posZ, 4);
	const int_t sy0 = JavaArithmetic::intShr(posY, 4);
	for (int_t dx = -1; dx <= 1; ++dx)
		for (int_t dz = -1; dz <= 1; ++dz)
		{
			Chunk *c = worldObj->getChunkIfExists(cx0 + dx, cz0 + dz);
			s = (s ^ static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(c))) * 0x01000193u;
			if (c == nullptr || c->isEmptyChunk())
				continue;
			for (int_t dy = -1; dy <= 1; ++dy)
			{
				const int_t sy = sy0 + dy;
				const Chunk *cc = c;
				const ExtendedBlockStorage *st =
					sy < 0 || sy >= Chunk::SECTION_COUNT ? nullptr : cc->getBlockStorage(sy);
				s = (s ^ (st == nullptr ? 0u : st->dsiUid)) * 0x01000193u;
				s = (s ^ (st == nullptr ? 0u : st->dsiWriteSerial)) * 0x01000193u;
			}
		}
	return s;
}

