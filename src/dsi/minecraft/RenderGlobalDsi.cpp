#ifdef DSI_PLATFORM

#include "net/minecraft/src/RenderGlobal.h"
#include "net/minecraft/src/WorldRenderer.h"

#include "java/Arithmetic.h"
#include "net/minecraft/src/EntityLiving.h"
#include "net/minecraft/src/MathHelper.h"
#include "platform/PlatformTuning.h"
#include "dsi/render/DsiSectionOcclusion.h"
#include "dsi/tuning/DsiWorldTuning.h"

#include <array>
#include <cstdint>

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

    // The DSi renderer grid is tiny by construction (18 sections). If tuning
    // ever grows it past the fixed scratch capacity, fail open rather than
    // hiding terrain.
    if (total > DsiSectionOcclusion::kMaxSections || viewer == nullptr)
    {
        for (int_t i = 0; i < total; ++i)
        {
            if (worldRenderers[i] != nullptr)
                worldRenderers[i]->dsiCpuVisible = true;
        }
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
        }
        return;
    }

    auto &neighbours = s_sectionVisibilityFrameScratch.neighbours;
    auto &visibleFaces = s_sectionVisibilityFrameScratch.visibleFaces;
    auto &visible = s_sectionVisibilityFrameScratch.visible;
    visible.fill(false);

    for (int_t i = 0; i < total; ++i)
    {
        neighbours[static_cast<std::size_t>(i)].fill(-1);
        visibleFaces[static_cast<std::size_t>(i)].fill(DsiSectionOcclusion::kAllFaces);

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
            visibleFaces[static_cast<std::size_t>(i)][static_cast<std::size_t>(face)] =
                renderer->dsiVisibleFacesFrom(face);
        }
    }

    DsiSectionOcclusion::compute(total, cameraIndex, neighbours.data(), visibleFaces.data(), visible.data());
    for (int_t i = 0; i < total; ++i)
    {
        if (worldRenderers[i] != nullptr)
            worldRenderers[i]->dsiCpuVisible = visible[static_cast<std::size_t>(i)];
    }
#endif
}

#endif // DSI_PLATFORM
