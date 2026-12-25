#ifdef DSI_PLATFORM

#include <cstring>
#include <cstdlib>
#include "net/minecraft/src/RenderGlobal.h"
#include "net/minecraft/src/WorldRenderer.h"

#include "java/Arithmetic.h"
#include "net/minecraft/src/EntityLiving.h"
#include "net/minecraft/src/MathHelper.h"
#include "platform/PlatformTuning.h"
#include "dsi/render/DsiSectionOcclusion.h"
#include "dsi/render/DsiDepthOcclusion.h"
#include "dsi/DsiEarlyInit.h"
#include "net/minecraft/src/ClippingHelperImpl.h"
#include "platform/PlatformCompat.h"
#include <algorithm>
#include "dsi/tuning/DsiWorldTuning.h"

#include <array>
#include <cstdint>

// The perf log reads these whether or not depth occlusion is built in.
unsigned g_dsiDepthMemoHits = 0;
long g_dsiDepthTested = 0, g_dsiDepthHidden = 0, g_dsiDepthOccluders = 0, g_dsiDepthPixels = 0, g_dsiDepthFrames = 0;
#if defined(DSI_EMU_TEST)
long g_dsiDepthPasses = 0, g_dsiDepthPassUs = 0, g_dsiDepthParts = 0, g_dsiDepthEdgeLines = 0;
// Whole passes recorded for a replay on a host (the flight script sets
// g_emuOccRecPasses and dumps the words at the end): one pass in
// g_emuOccRecGap, its matrices, eye and every section it visits in order.
extern "C" {
volatile int g_emuOccRecPasses = 0;
volatile int g_emuOccRecGap = 30;
std::uint32_t *volatile g_emuOccBuf = nullptr;
volatile int g_emuOccWords = 0;
}
namespace
{
constexpr int kEmuOccRecWords = 24 * 1024;
int s_emuOccRecSkip = 0;
}
#endif


// PS2's section-to-section visibility graph culling (Ps2SectionVisibility.cpp/
// Ps2SectionOcclusion.cpp, RenderGlobalPs2.cpp's updatePs2SectionVisibility()),
// ported to DSi. The per-SECTION flood-fill (which of a section's 6 faces
// connect to which others through open air) lives in DsiSectionVisibility.h/
// .cpp and is built once per section at publish time (WorldRendererDsi.cpp);
// this file is the per-FRAME piece: a BFS from the camera's own section,
// through only the open connections each section's own graph already found,
// to decide which sections are even reachable this frame. A section the BFS
// never reaches -- a cave sealed behind solid rock, the far side of a hill --
// is fully hidden and gets skipped from the draw list (RenderGlobal.cpp's
// cpuOccluded check) without ever costing a draw call, on top of whatever
// frustum culling already allowed through.
//
// DSI_CPU_SECTION_OCCLUSION (DsiWorldTuning.h) gates the whole feature.
// Unmeasured whether the flood-fill's own CPU cost (new per-build work, on
// top of an already-tight ~3ms/frame build budget on an FPU-less ARM9) nets
// positive here -- see that macro's own comment for the full account. This
// is the experiment, not a confirmed win yet, same status as Wii's alpha-
// test draw-order split.
namespace
{
    constexpr int kFaceCount = DsiSectionOcclusion::kFaceCount;

    struct SectionVisibilityFrameScratch
    {
        std::array<std::array<std::int16_t, kFaceCount>, DsiSectionOcclusion::kMaxSections> neighbours{};
        std::array<std::array<std::uint8_t, kFaceCount>, DsiSectionOcclusion::kMaxSections> visibleFaces{};
        std::array<bool, DsiSectionOcclusion::kMaxSections> visible{};
    };

    SectionVisibilityFrameScratch s_sectionVisibilityFrameScratch;
    // updateDsiSectionVisibility()'s inputs as of the last walk.
    unsigned s_layoutEpoch = 0, s_graphEpoch = 0;
    int s_cameraIndex = -1, s_total = -1;
    WorldRenderer **s_renderers = nullptr;
    constexpr int kOffsetX[kFaceCount] = {0, 0, 0, 0, -1, 1};
    constexpr int kOffsetY[kFaceCount] = {-1, 1, 0, 0, 0, 0};
    constexpr int kOffsetZ[kFaceCount] = {0, 0, -1, 1, 0, 0};

    // Own copy of the same small helper PS2's and PC-legacy's equivalent
    // files each already keep privately (Ps2SectionOcclusion's caller,
    // RenderGlobalPcLegacyVisibility.cpp) rather than sharing one -- same
    // established convention this codebase already follows for this exact
    // helper.
    int positiveModulo(int value, int modulus)
    {
        const int remainder = value % modulus;
        return remainder < 0 ? remainder + modulus : remainder;
    }
}

int_t RenderGlobal::dsiRendererIndexAtSection(int_t sectionX, int_t sectionY, int_t sectionZ) const
{
    if (worldRenderers == nullptr || renderChunksWide <= 0 || renderChunksTall <= 0 || renderChunksDeep <= 0)
        return -1;

    const int_t ySlot = sectionY - verticalStartSection;
    if (ySlot < 0 || ySlot >= renderChunksTall)
        return -1;

    const int_t xSlot = positiveModulo(sectionX, renderChunksWide);
    const int_t zSlot = positiveModulo(sectionZ, renderChunksDeep);
    const int_t index = (zSlot * renderChunksTall + ySlot) * renderChunksWide + xSlot;
    WorldRenderer *renderer = worldRenderers[index];
    if (renderer == nullptr ||
        JavaArithmetic::intShr(renderer->posX, 4) != sectionX ||
        JavaArithmetic::intShr(renderer->posY, 4) != sectionY ||
        JavaArithmetic::intShr(renderer->posZ, 4) != sectionZ)
    {
        return -1;
    }
    return index;
}

void RenderGlobal::updateDsiSectionVisibility(EntityLiving *viewer)
{
#if !DSI_CPU_SECTION_OCCLUSION
    (void)viewer;
    return;
#else
    if (worldRenderers == nullptr)
        return;

    const int_t total = renderChunksWide * renderChunksTall * renderChunksDeep;
    if (total <= 0)
        return;
    for (int_t i = 0; i < total; ++i)
    {
        if (worldRenderers[i] != nullptr)
            worldRenderers[i]->dsiDepthOccluded = false;
            DSI_RENDERER_FLAGS_CHANGED();
    }

    // The DSi renderer grid is tiny by construction (18 sections). If tuning
    // ever grows it past the fixed scratch capacity, fail open rather than
    // hiding terrain.
    if (total > DsiSectionOcclusion::kMaxSections || viewer == nullptr)
    {
        for (int_t i = 0; i < total; ++i)
        {
            if (worldRenderers[i] != nullptr)
                worldRenderers[i]->dsiCpuVisible = true;
                DSI_RENDERER_FLAGS_CHANGED();
        }
        s_cameraIndex = -1; // the flags no longer hold a walk's answer
        return;
    }

    const int_t cameraSectionX = JavaArithmetic::intShr(MathHelper::floor_double(viewer->posX), 4);
    const int_t cameraSectionY = JavaArithmetic::intShr(MathHelper::floor_double(viewer->posY), 4);
    const int_t cameraSectionZ = JavaArithmetic::intShr(MathHelper::floor_double(viewer->posZ), 4);
    const int_t cameraIndex = dsiRendererIndexAtSection(cameraSectionX, cameraSectionY, cameraSectionZ);
    if (cameraIndex < 0)
    {
        for (int_t i = 0; i < total; ++i)
        {
            if (worldRenderers[i] != nullptr)
                worldRenderers[i]->dsiCpuVisible = true;
                DSI_RENDERER_FLAGS_CHANGED();
        }
        s_cameraIndex = -1; // the flags no longer hold a walk's answer
        return;
    }

    auto &neighbours = s_sectionVisibilityFrameScratch.neighbours;
    auto &visibleFaces = s_sectionVisibilityFrameScratch.visibleFaces;
    auto &visible = s_sectionVisibilityFrameScratch.visible;

    // The walk depends on the renderers' positions (the neighbour table), on
    // what each section published (its face connectivity) and on the camera's
    // section -- nothing else. While none of the three changed, last frame's
    // answer is this frame's, and every dsiCpuVisible still holds it: the
    // tables (6 neighbour lookups with modulo divisions per section) and the
    // walk itself are skipped. Most frames: the player turning or standing.
    if (s_renderers != worldRenderers || s_total != total || s_layoutEpoch != g_dsiSectionLayoutEpoch)
    {
        for (int_t i = 0; i < total; ++i)
        {
            neighbours[static_cast<std::size_t>(i)].fill(-1);
            WorldRenderer *renderer = worldRenderers[i];
            if (renderer == nullptr)
                continue;
            const int_t sectionX = JavaArithmetic::intShr(renderer->posX, 4);
            const int_t sectionY = JavaArithmetic::intShr(renderer->posY, 4);
            const int_t sectionZ = JavaArithmetic::intShr(renderer->posZ, 4);
            for (int face = 0; face < kFaceCount; ++face)
            {
                neighbours[static_cast<std::size_t>(i)][static_cast<std::size_t>(face)] =
                    static_cast<std::int16_t>(dsiRendererIndexAtSection(
                        sectionX + kOffsetX[face],
                        sectionY + kOffsetY[face],
                        sectionZ + kOffsetZ[face]));
            }
        }
        s_renderers = worldRenderers;
        s_total = total;
        s_layoutEpoch = g_dsiSectionLayoutEpoch;
        s_graphEpoch = g_dsiSectionGraphEpoch - 1; // the walk must run again
    }
    if (s_graphEpoch == g_dsiSectionGraphEpoch && s_cameraIndex == cameraIndex)
    {
#if DSI_DEPTH_OCCLUSION
        updateDsiDepthOcclusion(total);
#endif
        return;
    }
    for (int_t i = 0; i < total; ++i)
    {
        WorldRenderer *renderer = worldRenderers[i];
        for (int face = 0; face < kFaceCount; ++face)
            visibleFaces[static_cast<std::size_t>(i)][static_cast<std::size_t>(face)] =
                renderer != nullptr ? renderer->dsiVisibleFacesFrom(face) : DsiSectionOcclusion::kAllFaces;
    }

    DsiSectionOcclusion::compute(total, cameraIndex, neighbours.data(), visibleFaces.data(), visible.data());
    for (int_t i = 0; i < total; ++i)
    {
        if (worldRenderers[i] != nullptr)
            worldRenderers[i]->dsiCpuVisible = visible[static_cast<std::size_t>(i)];
            DSI_RENDERER_FLAGS_CHANGED();
    }
    s_graphEpoch = g_dsiSectionGraphEpoch;
    s_cameraIndex = cameraIndex;
#if DSI_DEPTH_OCCLUSION
    updateDsiDepthOcclusion(total);
#endif
#endif
}

#if DSI_DEPTH_OCCLUSION
// Totals since the last perf line (RenderAPI_DSI.cpp prints and clears them).

// The second, finer pass over what the BFS left (DsiDepthOcclusion.h):
// sections nearest first; each is tested against the occluders drawn so
// far, and if still visible draws its own occluders for those behind it.
namespace
{
// updateDsiDepthOcclusion()'s cost rule. A terrain quad costs ~2.6 us of the
// frame to draw (the 60 FPS flight: terrain0 3.3-4.5 ms for 1300-1560 quads,
// the GX FIFO and its DMA, the same 33 MHz geometry engine on both consoles):
// 2 us credited per hidden quad leaves the pass a margin to prove itself.
constexpr long kDepthQuadUs = 2;
constexpr int kDepthRestMin = 30;
constexpr int kDepthRestMax = 960;
// Occluder drawing per pass at most (the plain DS: ~50 us an occluder part).
#if defined(DSI_NTR_BUILD) && DSI_NTR_BUILD
constexpr long kDepthDrawCapUs60 = 2500;
constexpr long kDepthDrawCapUs30 = 6000;
#else
constexpr long kDepthDrawCapUs60 = 2000;
constexpr long kDepthDrawCapUs30 = 5000;
#endif
}

void RenderGlobal::updateDsiDepthOcclusion(int_t total)
{
    // Only worth its CPU when the terrain in view is heavy (caves, mines,
    // mountains -- the frames that ran out of polygons): the quads drawn last
    // frame plus those it kept from being drawn. Switching it off or on never
    // changes the picture, only what is skipped.
    static int s_depthOnFrames = 0;
    static int s_depthSkippedQuads = 0;
    const int demand = g_dsiTerrainSentQuadsLastFrame + s_depthSkippedQuads;
    if (demand >= DSI_DEPTH_OCCLUSION_MIN_QUADS)
        s_depthOnFrames = 60;
    else if (s_depthOnFrames > 0)
        --s_depthOnFrames;
    s_depthSkippedQuads = 0;
    if (s_depthOnFrames == 0)
        return;
    // Cost against benefit. In the emulated 60 FPS flight a pass cost 9-12.5
    // ms of the plain DS's CPU on the frames the camera moved (most of them)
    // and hid 0-6 sections, ~110 quads: 0.3 ms of drawing, 35 times less than
    // it cost. So each pass is timed and the pass goes on only while what it
    // hides pays for it: hidden quads x kDepthQuadUs at least its time (four times
    // that allowance at 30 FPS, where a frame has room). One that does not
    // pay rests the next 30 frames, doubling up to 960 while passes keep not
    // paying; moving to another section starts the doubling again. Resting
    // only draws what a pass would have skipped: the picture is the same.
    static int s_restFrames = 0, s_restLength = kDepthRestMin;
    static int s_restSectionKey = 0;
    double eyeX, eyeY, eyeZ;
    if (!dsiGetTerrainViewerPosition(eyeX, eyeY, eyeZ))
        return;
    const int_t ex = MathHelper::floor_double(eyeX), ey = MathHelper::floor_double(eyeY), ez = MathHelper::floor_double(eyeZ);
    const int sectionKey = static_cast<int>((ex >> 4 & 0x3FF) | (ey >> 4 & 0x3FF) << 10 | (ez >> 4 & 0x3FF) << 20);
    if (sectionKey != s_restSectionKey)
    {
        s_restSectionKey = sectionKey;
        s_restLength = kDepthRestMin;
        s_restFrames = std::min(s_restFrames, kDepthRestMin);
    }
    if (s_restFrames > 0)
    {
        --s_restFrames;
        return;
    }
    const ClippingHelper *clip = ClippingHelperImpl::current();
    if (clip == nullptr)
        return;

    static std::uint32_t order[DsiSectionOcclusion::kMaxSections];
    int count = 0;
    for (int_t i = 0; i < total && count < DsiSectionOcclusion::kMaxSections; ++i)
    {
        WorldRenderer *r = worldRenderers[i];
        if (r == nullptr || !r->dsiIsInitialized() || !r->isInFrustum || !r->dsiCpuVisible)
            continue;
        const int_t dx = r->posX + 8 - ex, dy = r->posY + 8 - ey, dz = r->posZ + 8 - ez;
        const std::uint32_t d = std::min<std::uint32_t>(static_cast<std::uint32_t>(dx * dx + dy * dy + dz * dz), 0x3FFFFFu);
        order[count++] = d << 9 | static_cast<std::uint32_t>(i);
    }
    std::sort(order, order + count);

    // The pass reads only the matrices, the eye, the sections in this order
    // (which also says which are in the frustum and left by the walk) and
    // what they published (g_dsiSectionGraphEpoch moves on every publish).
    // All the same as last frame's -- the player standing still, mining,
    // in a menu over the world -- gives the same answer: it is set again
    // instead of rasterising every occluder again (~370k instructions a
    // frame in an emulated cave scene).
    struct DepthMemo
    {
        bool valid = false;
        DsiDepthOcclusion::FrameKey key;
        unsigned graphEpoch, layoutEpoch;
        int count;
        std::uint32_t order[DsiSectionOcclusion::kMaxSections];
        std::uint32_t hidden[(DsiSectionOcclusion::kMaxSections + 31) / 32];
    };
    static DepthMemo memo;
    // Compared on the fixed-point transform the pass would set up, not on
    // the float matrices: everything it reads from them (DsiDepthOcclusion's
    // FrameKey), so an equal key is the same answer bit for bit. The floats
    // themselves differ on almost every frame while standing still (view
    // bobbing settling: changes of 1e-9 and less), which kept this memo at
    // 0 hits in the log of a cave with a torch (6-7 ms a frame).
    DsiDepthOcclusion::FrameKey key;
    const bool keyOk = DsiDepthOcclusion::computeFrameKey(clip->modelviewMatrix, clip->projectionMatrix,
        eyeX, eyeY, eyeZ, key);
    if (keyOk && memo.valid && memo.count == count && memo.key == key &&
        memo.graphEpoch == g_dsiSectionGraphEpoch && memo.layoutEpoch == g_dsiSectionLayoutEpoch &&
        std::memcmp(memo.order, order, sizeof(std::uint32_t) * static_cast<std::size_t>(count)) == 0)
    {
        for (int_t i = 0; i < total && i < DsiSectionOcclusion::kMaxSections; ++i)
        {
            if ((memo.hidden[i >> 5] >> (i & 31)) & 1u)
            {
                worldRenderers[i]->dsiDepthOccluded = true;
                DSI_RENDERER_FLAGS_CHANGED();
                s_depthSkippedQuads += worldRenderers[i]->dsiLiveQuadCount();
            }
        }
        ++g_dsiDepthFrames;
        ++g_dsiDepthMemoHits;
        return;
    }
    memo.valid = false;
    const std::uint64_t passStartUs = PlatformCompat::getMonotonicMicros();
    if (!DsiDepthOcclusion::beginFrame(clip->modelviewMatrix, clip->projectionMatrix, eyeX, eyeY, eyeZ))
        return;
    std::memset(memo.hidden, 0, sizeof(memo.hidden));
#if defined(DSI_EMU_TEST)
    if (g_emuOccRecPasses > 0 && --s_emuOccRecSkip <= 0)
    {
        if (g_emuOccBuf == nullptr)
            g_emuOccBuf = static_cast<std::uint32_t *>(std::malloc(kEmuOccRecWords * sizeof(std::uint32_t)));
        int need = 1 + 16 + 16 + 6 + 1;
        for (int n = 0; n < count; ++n)
            need += 4 + worldRenderers[order[n] & 511u]->dsiOccluderCount;
        if (g_emuOccBuf != nullptr && g_emuOccWords + need <= kEmuOccRecWords)
        {
            std::uint32_t *w = g_emuOccBuf + g_emuOccWords;
            *w++ = 0xFFFFFFFFu;
            std::memcpy(w, clip->modelviewMatrix, 16 * sizeof(float));
            w += 16;
            std::memcpy(w, clip->projectionMatrix, 16 * sizeof(float));
            w += 16;
            const double eye[3] = {eyeX, eyeY, eyeZ};
            std::memcpy(w, eye, sizeof(eye));
            w += 6;
            *w++ = static_cast<std::uint32_t>(count);
            for (int n = 0; n < count; ++n)
            {
                WorldRenderer *r = worldRenderers[order[n] & 511u];
                const bool drawsMesh = !r->skipRenderPass(0) || !r->skipRenderPass(1);
                const bool originOk = r->dsiOccluderOriginX == r->posX && r->dsiOccluderOriginY == r->posY &&
                    r->dsiOccluderOriginZ == r->posZ;
                *w++ = static_cast<std::uint32_t>(r->posX);
                *w++ = static_cast<std::uint32_t>(r->posY);
                *w++ = static_cast<std::uint32_t>(r->posZ);
                *w++ = (drawsMesh ? 1u : 0u) | (originOk ? 2u : 0u) | static_cast<std::uint32_t>(r->dsiOccluderCount) << 2 |
                    static_cast<std::uint32_t>(r->dsiLiveQuadCount()) << 8;
                for (int b = 0; b < r->dsiOccluderCount; ++b)
                    *w++ = r->dsiOccluders[b];
            }
            g_emuOccWords = static_cast<int>(w - g_emuOccBuf);
            --g_emuOccRecPasses;
        }
        s_emuOccRecSkip = g_emuOccRecGap;
    }
#endif

    // The occluders stop at a time cap (the sections go nearest first, so the
    // ones that cover the most are drawn); the tests go on to the end. What
    // is hidden can only shrink by it, never be wrong.
    const bool fps60 = dsiGetFrameUnlock60();
    const std::uint64_t drawCapUs = passStartUs + static_cast<std::uint64_t>(fps60 ? kDepthDrawCapUs60 : kDepthDrawCapUs30);
    int budget = DSI_DEPTH_OCCLUDERS_PER_FRAME;
    int hiddenQuads = 0;
    for (int n = 0; n < count; ++n)
    {
        WorldRenderer *r = worldRenderers[order[n] & 511u];
        const bool drawsMesh = !r->skipRenderPass(0) || !r->skipRenderPass(1);
        if (drawsMesh && !DsiDepthOcclusion::testBoxVisible(r->posX, r->posY, r->posZ,
                r->posX + 16, r->posY + 16, r->posZ + 16))
        {
            r->dsiDepthOccluded = true;
            DSI_RENDERER_FLAGS_CHANGED();
            const int quads = r->dsiLiveQuadCount();
            s_depthSkippedQuads += quads;
            hiddenQuads += quads;
            memo.hidden[(order[n] & 511u) >> 5] |= 1u << ((order[n] & 511u) & 31u);
            continue;
        }
        if (budget > 0 && PlatformCompat::getMonotonicMicros() >= drawCapUs)
            budget = 0;
        if (r->dsiOccluderCount == 0 || budget <= 0 || r->dsiOccluderOriginX != r->posX ||
            r->dsiOccluderOriginY != r->posY || r->dsiOccluderOriginZ != r->posZ)
            continue;
        if (!drawsMesh && !DsiDepthOcclusion::testBoxVisible(r->posX, r->posY, r->posZ,
                r->posX + 16, r->posY + 16, r->posZ + 16))
            continue; // a buried section behind others: its boxes add nothing
        for (int b = 0; b < r->dsiOccluderCount && budget > 0; ++b, --budget)
        {
            const std::uint32_t box = r->dsiOccluders[b];
            const int x0 = r->posX + 2 * static_cast<int>(box & 7u);
            const int y0 = r->posY + 2 * static_cast<int>(box >> 3 & 7u);
            const int z0 = r->posZ + 2 * static_cast<int>(box >> 6 & 7u);
            DsiDepthOcclusion::drawOccluder(x0, y0, z0,
                x0 + 2 * static_cast<int>((box >> 9 & 7u) + 1u),
                y0 + 2 * static_cast<int>((box >> 12 & 7u) + 1u),
                z0 + 2 * static_cast<int>((box >> 15 & 7u) + 1u));
        }
    }
    memo.key = DsiDepthOcclusion::frameKey();
    memo.graphEpoch = g_dsiSectionGraphEpoch;
    memo.layoutEpoch = g_dsiSectionLayoutEpoch;
    memo.count = count;
    std::memcpy(memo.order, order, sizeof(std::uint32_t) * static_cast<std::size_t>(count));
    memo.valid = true;
    const DsiDepthOcclusion::Stats &st = DsiDepthOcclusion::stats();
    const long passUs = static_cast<long>(PlatformCompat::getMonotonicMicros() - passStartUs);
    const long savedUs = static_cast<long>(hiddenQuads) * (fps60 ? kDepthQuadUs : 4 * kDepthQuadUs);
    if (savedUs >= passUs)
        s_restLength = kDepthRestMin;
    else
    {
        s_restFrames = s_restLength;
        s_restLength = std::min(2 * s_restLength, kDepthRestMax);
    }
    g_dsiDepthTested += st.tested;
    g_dsiDepthHidden += st.hidden;
    g_dsiDepthOccluders += st.occluders;
    g_dsiDepthPixels += st.pixels;
    ++g_dsiDepthFrames;
#if defined(DSI_EMU_TEST)
    ++g_dsiDepthPasses;
    g_dsiDepthPassUs += passUs;
    g_dsiDepthParts += st.parts;
    g_dsiDepthEdgeLines += st.edgeLines;
#endif
}
#endif

#endif // DSI_PLATFORM
