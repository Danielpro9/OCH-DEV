#pragma once
#if defined(DSI_PLATFORM)
#include "dsi/system/DsiMeshArena.h"
#endif

#include <cstddef>
#include <cstdint>
#include <vector>
#include "platform/PlatformConfig.h"
#include <memory>
#include <new>
#include <utility>

// std::allocator, except that value-less construction (vector::resize(n))
// leaves the words uninitialised: the compiled-command buffers are always
// written in full before they are read, and zero-filling them first was
// ~3% of a section build in an ARM-emulated profile.
template <typename T>
struct RenderNoInitAllocator : std::allocator<T>
{
    template <typename U>
    struct rebind
    {
        using other = RenderNoInitAllocator<U>;
    };
    RenderNoInitAllocator() noexcept = default;
    template <typename U>
    RenderNoInitAllocator(const RenderNoInitAllocator<U>&) noexcept {}
    template <typename U>
    void construct(U* p) noexcept
    {
        ::new (static_cast<void*>(p)) U;
    }
    template <typename U, typename... Args>
    void construct(U* p, Args&&... args)
    {
        ::new (static_cast<void*>(p)) U(std::forward<Args>(args)...);
    }
#if defined(DSI_PLATFORM)
    // Section meshes come and go in every size from 2 to 70 KB; blocks of
    // arbitrary sizes left holes no later mesh fitted (log 03064703: a 68 KB
    // request failing with 213 KB free in pieces). Rounded up to size
    // classes -- 1 KB steps to 32 KB, 4 KB above -- a freed mesh leaves a
    // block the next mesh of about its size can take whole.
    static std::size_t roundedBytes(std::size_t bytes) noexcept
    {
        if (bytes < 2048)
            return bytes;
        const std::size_t step = bytes >= 32768 ? 4096 : 1024;
        return (bytes + step - 1) & ~(step - 1);
    }
    // Mesh-sized blocks come from the mesh arena (DsiMeshArena.h) while it
    // has room, so their holes never break up the general heap.
    T* allocate(std::size_t n)
    {
        const std::size_t bytes = roundedBytes(n * sizeof(T));
        if (bytes >= 2048)
            if (void* p = dsiMeshArenaAlloc(bytes))
                return static_cast<T*>(p);
        return static_cast<T*>(::operator new(bytes));
    }
    void deallocate(T* p, std::size_t) noexcept
    {
        if (!dsiMeshArenaFree(p))
            ::operator delete(p);
    }
#endif
};
using RenderWordVector = std::vector<std::uint32_t, RenderNoInitAllocator<std::uint32_t>>;


enum class RenderPrimitive
{
    Points = 0x0000,
    Lines = 0x0001,
    LineLoop = 0x0002,
    LineStrip = 0x0003,
    Triangles = 0x0004,
    TriangleStrip = 0x0005,
    TriangleFan = 0x0006,
    Quads = 0x0007
};

enum class RenderCapability
{
    Texture2D,
    ColorMaterial,
    CullFace,
    AlphaTest,
    Blend,
    DepthTest,
    Fog,
    Lighting,
    Normalize,
    RescaleNormal,
    Light0,
    Light1,
    PolygonOffsetFill
};

enum class RenderCompare
{
    Never,
    Less,
    Equal,
    LessEqual,
    Greater,
    NotEqual,
    GreaterEqual,
    Always
};

enum class RenderBlendFactor
{
    Zero,
    One,
    SrcColor,
    OneMinusSrcColor,
    SrcAlpha,
    OneMinusSrcAlpha,
    DstAlpha,
    OneMinusDstAlpha,
    DstColor,
    OneMinusDstColor
};

enum class RenderFace
{
    Front,
    Back,
    FrontAndBack
};

enum class RenderFogParameter
{
    Density,
    Start,
    End,
    Mode,
    Color,
    DistanceMode
};

enum class RenderFogMode
{
    Exp,
    Exp2,
    Linear,
    EyeRadial
};

enum class RenderLightParameter
{
    Ambient,
    Diffuse,
    Specular,
    Position
};


enum class RenderColorMaterialMode
{
    Ambient,
    AmbientAndDiffuse
};

enum class RenderShadeModel
{
    Flat,
    Smooth
};

enum class RenderMatrixQuery
{
    ModelView,
    Projection,
    Texture
};

enum class RenderStringQuery
{
    Vendor,
    Renderer,
    Version,
    Extensions
};

enum class RenderHintMode
{
    Fastest,
    Nicest
};

enum class RenderFeature
{
    FancyFogDistance,
    OcclusionQuery,
    Mipmaps,
    AnisotropicFiltering,
    MultisampleAntialiasing
};


enum class RenderMatrixMode
{
    ModelView,
    Projection,
    Texture
};

constexpr int renderPrimitiveValue(RenderPrimitive primitive) { return static_cast<int>(primitive); }

struct RenderInterleavedMesh
{
    const void* data = nullptr;
    int stride = 0;
    int first = 0;
    int count = 0;
    RenderPrimitive primitive = RenderPrimitive::Triangles;
    bool positionShort = false;

    bool hasTexture = false;
    int texCoordOffset = 0;

    bool hasColor = false;
    int colorOffset = 0;

    bool hasNormals = false;
    int normalOffset = 0;

    bool hasBrightness = false;
    int brightnessOffset = 0;

};

#ifdef DSI_PLATFORM
// DSi-only layout of an opaque terrain section's compiled GX command stream
// (RenderCapturedMesh::compiledCommands): contiguous runs ("groups") of whole,
// self-contained quad records -- each opens with its own COLOR and a full
// VTX_16, so a DMA burst may start at any group boundary. Ordered
// part -> face -> cluster:
//   part    0 = quads textured from the bound atlas; 1 = quads that switch to
//             their own per-tile repeating texture (tiled greedy merges --
//             each such group opens with a TEX_FORMAT switch)
//   face    0..5 = outward normal +X,-X,+Y,-Y,+Z,-Z; 6 = not axis-aligned;
//           7 = two-sided (crossed plants: one quad per plane, drawn with
//           back-face culling off for just that run)
//   cluster 0..7 = 2x2x2 octant of the section the quad's min corner is in
// so drawCapturedMeshFast() can drop whole groups that face away from the
// eye or whose cluster lies outside the view frustum before any DMA. Face
// before cluster: the face test rejects whole directions, so the kept
// groups stay contiguous and merge into few DMA bursts.
struct DsiCompiledGroups
{
    static const int kFaceCount = 8;
    static const int kClusterCount = 8;
    static const int kCellCount = kFaceCount * kClusterCount; // face * kClusterCount + cluster
    static const int kGroupCount = 2 * kCellCount;            // part * kCellCount + cell

    std::uint32_t endWord[kGroupCount];  // group g spans [g ? endWord[g-1] : 0, endWord[g])
    // Plane extents (v16 units, along the face axis) of each cell's faces,
    // shared by both parts; meaningless for face 6 and for empty cells.
    std::int16_t planeMin[kCellCount];
    std::int16_t planeMax[kCellCount];
    // Exact v16 bounds of every quad assigned to each cluster (min > max = empty).
    std::int16_t clusterMin[kClusterCount][3];
    std::int16_t clusterMax[kClusterCount][3];
    // Compile-time scratch: last tile switched to in each part-1 cell.
    std::uint16_t lastTile[kCellCount];
    // RenderAPI_DSI.cpp's per-tile texture epoch the part-1 TEX_FORMAT words
    // were compiled against; a mismatch means those textures are gone.
    std::uint16_t tileEpoch;
    bool hasTilePart;
    // Some per-tile quads were tagged under an older epoch and left out:
    // the section must be rebuilt to get them back.
    bool droppedTiles;
    // false: grouped only to keep the tile part separate -- never cull.
    bool cullable;
    // Plain DS: the final command list could not be allocated (heap fragmented): the groups
    // are left empty, the write sweep copies nothing, and droppedTiles asks for a rebuild.
    bool aborted;
};

// The drawn form of a grouped mesh's table (RenderCapturedMesh::dsiTable): the
// clusters' bounds and only the groups that hold words, in group order. The
// compile-time DsiCompiledGroups (~1 KB a section, its 128 slots mostly
// empty) is freed when the compile ends; this is ~100 bytes plus 8 a kept
// group, read front to back by every frame's draw. Group k spans
// [end of group k-1 (0 for the first), end of group k). Words:
//   [0, 12)   clusterMin[8][3]  int16 (min > max: empty cluster)
//   [12, 24)  clusterMax[8][3]  int16
//   24        tileEpoch | count << 16 | flags << 24
//   25        clusters holding quads (bit c) | index of the first part-1 group << 8
//   26 + 2k   end word of group k | its group index (part * 64 + cell) << 24
//   27 + 2k   its face-test key (low 16 bits, int16: its cell's planeMin for
//             a +direction face, ~planeMax for a -direction one, 0 for faces
//             6 and 7; kept while key < DsiSectionCull::faceThr[face]) | its
//             quad estimate << 16 (its words / 13, rounded down, at most
//             0xFFFF: what the draw's geometry guard and cull counters add)
// Flag kInSection: every used cluster lies inside the section's box grown by
// a block, [kBoxLo, kBoxHi]^3 (quads reach a little past [0, 256]: by up to
// 3/16 block in the flights' meshes).
namespace DsiDrawTable
{
    constexpr int kHeaderWords = 26;
    constexpr std::int32_t kBoxLo = -16, kBoxHi = 256 + 16;
    constexpr int kMaxWords = kHeaderWords + 2 * DsiCompiledGroups::kGroupCount;
    constexpr std::uint32_t kHasTilePart = 1u, kDroppedTiles = 2u, kCullable = 4u, kInSection = 8u;
    inline const std::int16_t *clusterMin(const std::uint32_t *t, int c)
    {
        return reinterpret_cast<const std::int16_t *>(t) + 3 * c;
    }
    inline const std::int16_t *clusterMax(const std::uint32_t *t, int c)
    {
        return reinterpret_cast<const std::int16_t *>(t) + 24 + 3 * c;
    }
    inline std::uint16_t tileEpoch(const std::uint32_t *t) { return static_cast<std::uint16_t>(t[24] & 0xFFFFu); }
    inline int count(const std::uint32_t *t) { return static_cast<int>((t[24] >> 16) & 0xFFu); }
    inline std::uint32_t flags(const std::uint32_t *t) { return t[24] >> 24; }
    inline unsigned usedClusters(const std::uint32_t *t) { return t[25] & 0xFFu; }
    inline int part1First(const std::uint32_t *t) { return static_cast<int>((t[25] >> 8) & 0xFFu); }
    inline const std::uint32_t *entries(const std::uint32_t *t) { return t + kHeaderWords; }
}
#endif

struct RenderCapturedMesh
{
    std::vector<std::int32_t> raw;
    int vertexCount = 0;
    int stride = 0;
    RenderPrimitive primitive = RenderPrimitive::Triangles;
    bool positionShort = false;
    bool hasTexture = false;
    int texCoordOffset = 0;
    bool hasColor = false;
    int colorOffset = 0;
    bool hasNormals = false;
    int normalOffset = 0;
    bool hasBrightness = false;
    int brightnessOffset = 0;

    // DSi-only (RenderAPI_DSI.cpp's dsiRepackCapturedMeshStep()): true once
    // this mesh's position field has been converted from float3 to the DS
    // GPU's native v16 fixed-point format in place. Every other backend
    // leaves this at its default (false) and ignores it; harmless dead
    // weight there (one bool per captured mesh), same as positionShort
    // already is for backends that never set it.
    bool positionIsV16 = false;

    // DSi-only, same precedent as positionIsV16 immediately above: true once
    // this mesh's texcoord field has been pre-converted from normalized
    // float2 to the DS GPU's native t16 texel-space fixed-point format
    // (glTexCoord2t16()), skipping the per-frame float multiply-by-texture-
    // size glTexCoord2f() does internally on every vertex, every frame a
    // section replays. Only ever set for a mesh dsiRepackCapturedMeshStep()
    // confirmed is always drawn against a specific, already-resident texture
    // (main terrain sections against terrain.png) -- never safe to bake in
    // generally, since a captured mesh drawn against different textures on
    // different frames needs the actual bound texture's size at draw time,
    // which is what the float path still correctly provides. Ignored on
    // every other backend, same as positionIsV16.
    bool texCoordIsT16 = false;

    // DSi-only (RenderAPI_DSI.cpp's dsiRepackCapturedMeshStep()): a
    // pre-packed GX FIFO command stream -- built once, same "pay the cost
    // at build time, not on every one of the hundreds of frames this mesh
    // replays before its next rebuild" precedent as positionIsV16/
    // texCoordIsT16 above, just one step further (skips the per-vertex
    // libnds wrapper-function calls entirely, not just the float math
    // inside them: see that function's own comment, and
    // drawCapturedMeshFast()'s, for the real-hardware reference this is
    // modelled on). Empty means "not compiled" -- raw is always kept as the
    // fallback, so an empty list here just means drawCapturedMeshFast()
    // uses its ordinary per-vertex path, the same as if this field did not
    // exist. Ignored on every other backend, same as positionIsV16/
    // texCoordIsT16.
    RenderWordVector compiledCommands;

#ifdef DSI_PLATFORM
    // DSi-only (RenderAPI_DSI.cpp's dsiRepackCapturedMeshStep()/
    // drawCapturedMeshFast()): how compiledCommands is laid out. Empty means
    // "one undivided run, replay it whole" -- every mesh that is not opaque
    // terrain, and every mesh compiled in the legacy fixed-size format.
    // Otherwise (kept on the heap so the many small entity/HUD meshes do not
    // pay for it) the run is split into DsiCompiledGroups' groups, and this
    // holds their table in one of two forms:
    //  - while the mesh compiles (dsiTableDrawn false): one DsiCompiledGroups
    //    (dsiCompileTable(), ~1 KB);
    //  - once compiled (dsiTableDrawn true): its drawn form, DsiDrawTable
    //    (~100 bytes plus 8 a group that holds words).
    // A compile that ends aborted keeps the first form and no words: nothing
    // is drawn, and droppedTiles asks for a rebuild.
    std::vector<std::uint32_t> dsiTable;

    // Copying a mesh writes its compiled words into a new buffer: the copy
    // bumps g_dsiCompiledWriteSerial so the next DMA replay cleans the data
    // cache first (see DsiGxBurstWriter, RenderAPI_DSI.cpp). Moves do not.
    struct DsiCompiledWriteMark
    {
        DsiCompiledWriteMark() = default;
        DsiCompiledWriteMark(const DsiCompiledWriteMark &) { bump(); }
        DsiCompiledWriteMark(DsiCompiledWriteMark &&) = default;
        DsiCompiledWriteMark &operator=(const DsiCompiledWriteMark &) { bump(); return *this; }
        DsiCompiledWriteMark &operator=(DsiCompiledWriteMark &&) = default;
        static void bump();
    };
    DsiCompiledWriteMark dsiWriteMark;

    // POLY_ALPHA for this mesh, worked out from raw at compile time (first
    // and last vertex alpha, same approximation the per-vertex path uses at
    // draw time) so a compiled mesh never has to read raw again -- which is
    // what lets a published terrain mesh drop raw altogether.
    std::uint8_t compiledAlpha31 = 31;
    bool dsiTableDrawn = false; // dsiTable's form (see there)

    // dsiCompileCompactStep()'s working set between its two sweeps: every
    // quad's finished record in quad order, and per quad (group << 8 | words)
    // or kDsiQuadDropped. The sweep that measures the groups writes the
    // records once; the second only moves them into group order. Both are
    // released when the compile ends.
    RenderWordVector compileRecords;
    std::vector<std::uint16_t> compileQuadMeta;
    std::uint32_t compileRecordPos = 0;
    std::uint32_t compileRecordEnd = 0;

    // Word 6 of each vertex (the normal slot, unused by terrain) carries a
    // per-tile texture tag: 0 = textured from the bound atlas, t+1 = UVs are
    // relative to atlas tile t's own repeating texture (tiled greedy merges,
    // DsiGreedyMesh.cpp). Only ever set for the fast pre-converted terrain
    // stream, whose writer zero-fills that word for every other quad.
    bool tileTagged = false;
    // Clusters (DsiCompiledGroups) whose colours were left out of date: a
    // recolour came while the cluster was outside the view, so it is
    // recoloured whole the next time it is in view (RenderAPI_DSI.cpp,
    // dsiRelightCompiledMeshDyn()). Always 0 for an undivided mesh.
    std::uint8_t dsiDynStaleClusters = 0;

    // The lightmap generation (RenderAPI_DSI.cpp's g_lightmapGeneration) the
    // COLOR words of compiledCommands were worked out against. When the
    // daylight moves, a stale mesh has those words recoloured in place
    // (dsiRelightCompiledMesh()) instead of being rebuilt.
    std::uint32_t dsiLightGen = 0;
    // Dynamic light the colours carry (dsiSetDynamicLight()), 0 none.
    std::uint32_t dsiDynKey = 0;
    // Clusters (DsiCompiledGroups) whose colours carry it: a moved light
    // rewalks only these and the ones it reaches now.
    std::uint8_t dsiDynLitClusters = 0;
    // The dynamic light's walk, decoded once (RenderAPI_DSI.cpp,
    // dsiDynBuildSites()): per group, each COLOR word that gets a colour and
    // the position of the vertex it is worked out at -- a moved light then
    // only visits those instead of decoding every command again. Empty = not
    // built; cleared whenever compiledCommands is rebuilt.
    // Layout: kGroupCount + 1 words of each group's first site, then three
    // words a site: word index, x | y << 16, z. Not on the plain DS (its
    // per-face colours; it keeps the decoding walk and pays nothing here).
#if !defined(DSI_NTR_BUILD)
    std::vector<std::uint32_t> dsiDynSites;
#endif

    // Compiled as it was emitted (dsiFastCompileQuad()): every quad's record
    // went straight into compileRecords when its four vertices were written,
    // and raw was never kept. dsiCompileCompactStep() then only places the
    // records (its second sweep). The alpha of the first and last vertex
    // stand in for raw in dsiCompiledMeshAlpha31().
    bool dsiPrecompiled = false;
    std::uint8_t dsiPreAlphaFirst = 255;
    std::uint8_t dsiPreAlphaLast = 255;

    // drawCapturedMeshFast()'s per-vertex path, for a mesh whose positions
    // are already v16 (a repacked entity model part): per vertex the packed
    // texture coordinate glTexCoord2f() would compute against the bound
    // texture's size, then the packed normal glNormal3f() would, worked out
    // once instead of every frame. dsiVertexCacheKey: the texture size bits
    // they were made for (bit 31 set), 0 = not built.
    std::vector<std::uint32_t> dsiVertexCache;
    std::uint32_t dsiVertexCacheKey = 0;
#endif

    // A compiled mesh may have released raw (DSi publishes terrain that way)
    // and is still drawable from compiledCommands alone.
    bool empty() const { return vertexCount <= 0 || (raw.empty() && compiledCommands.empty()); }
    std::size_t byteSize() const
    {
        return raw.size() * sizeof(std::int32_t) + compiledCommands.size() * sizeof(std::uint32_t);
    }
    void clear()
    {
        raw.clear();
        vertexCount = 0;
        stride = 0;
        primitive = RenderPrimitive::Triangles;
        positionShort = false;
        hasTexture = false;
        texCoordOffset = 0;
        hasColor = false;
        colorOffset = 0;
        hasNormals = false;
        normalOffset = 0;
        hasBrightness = false;
        brightnessOffset = 0;
        positionIsV16 = false;
        // FIXED: texCoordIsT16 used to be left unreset here (positionIsV16
        // right above it was correctly reset, this one was just missed) --
        // a RenderCapturedMesh cleared and refilled in place (not every
        // caller replaces the object outright) would carry a stale "true"
        // into fresh raw data that is not actually t16-converted yet,
        // which drawCapturedMeshFast() would then misread as pre-converted
        // fixed-point ints instead of the floats actually there. Fixed
        // alongside adding compiledCommands below, since a stale compiled
        // command list surviving a clear() would be the same class of bug
        // one step further along -- replaying commands built from a
        // previous, unrelated fill of this same mesh object.
        texCoordIsT16 = false;
        compiledCommands.clear();
#ifdef DSI_PLATFORM
        dsiTable.clear();
        dsiTableDrawn = false;
        compiledAlpha31 = 31;
        tileTagged = false;
        dsiDynStaleClusters = 0;
        RenderWordVector().swap(compileRecords);
        std::vector<std::uint16_t>().swap(compileQuadMeta);
        compileRecordPos = 0;
        compileRecordEnd = 0;
        dsiPrecompiled = false;
        dsiPreAlphaFirst = 255;
        dsiPreAlphaLast = 255;
        std::vector<std::uint32_t>().swap(dsiVertexCache);
        dsiVertexCacheKey = 0;
#if !defined(DSI_NTR_BUILD)
        std::vector<std::uint32_t>().swap(dsiDynSites);
#endif
#endif
    }
};

#ifdef DSI_PLATFORM
// RenderCapturedMesh::dsiTable's two forms.
constexpr std::size_t kDsiCompileTableWords = sizeof(DsiCompiledGroups) / sizeof(std::uint32_t);
static_assert(sizeof(DsiCompiledGroups) % sizeof(std::uint32_t) == 0 &&
    alignof(DsiCompiledGroups) <= alignof(std::uint32_t), "DsiCompiledGroups held in a word vector");
inline bool dsiHasCompileTable(const RenderCapturedMesh &m)
{
    return !m.dsiTable.empty() && !m.dsiTableDrawn;
}
inline DsiCompiledGroups &dsiCompileTable(RenderCapturedMesh &m)
{
    return *reinterpret_cast<DsiCompiledGroups *>(m.dsiTable.data());
}
inline const DsiCompiledGroups &dsiCompileTable(const RenderCapturedMesh &m)
{
    return *reinterpret_cast<const DsiCompiledGroups *>(m.dsiTable.data());
}
// The drawn table, or nullptr (an undivided mesh, one still compiling or an aborted one).
inline const std::uint32_t *dsiDrawnTable(const RenderCapturedMesh &m)
{
    return m.dsiTableDrawn && !m.dsiTable.empty() ? m.dsiTable.data() : nullptr;
}
#endif

#ifdef DSI_PLATFORM
// The fast pre-converted terrain stream (v16 positions, t16 texture
// coordinates, 32-byte vertices), compiled quad by quad as it is written
// instead of being kept whole and compiled at the end of the build: the same
// records in the same order as dsiCompileCompactStep()'s first sweep makes
// from the kept copy. Begin, one Quad call per quad (quadWords: its four
// vertices, writeFastTerrainVertex()'s layout), then Seal, which leaves the
// mesh at the compile's second sweep (stage 1, cursor = vertexCount).
void dsiFastCompileBegin(RenderCapturedMesh& acc, bool cullable, int expectedVertices);
void dsiFastCompileQuad(RenderCapturedMesh& acc, const std::int32_t* quadWords);
void dsiFastCompileQuads(RenderCapturedMesh& acc, const std::int32_t* quadWords, int vertexCount);
void dsiFastCompileSeal(RenderCapturedMesh& acc, int& stage, int& cursor);
// One untiled axis-aligned face compiled straight from its integer corners
// (Tessellator::addAxisAlignedFaceSixteenthsDsi()'s layouts), with no 32-word
// vertex copy written and read back, no corner min/max and no face
// classification: the record, group and bounds the Quad path would make
// from those words, bit for bit. side 0-5; x0..z1 v16 (already translated);
// u/v t16; colors/brights: one word per corner in written order, or null
// for color/brightness on all four.
struct DsiDirectQuad
{
	int side;
	std::int32_t x0, x1, y0, y1, z0, z1;
	std::int32_t u0, u1, v0, v1;
	std::int32_t color, brightness;
	const std::int32_t* colors;
	const std::int32_t* brights;
	std::uint32_t tileTag; // 0, or a tile tag dsiFastCompileDirectTiledReady() accepted
};
void dsiFastCompileDirect(RenderCapturedMesh& acc, const DsiDirectQuad& q);
// Whether a tiled face (tag != 0) with these corners can be compiled
// directly: its tile part continues the last one written to its cell (no
// texture switch) under the compile's epoch. Otherwise it goes the batch way.
bool dsiFastCompileDirectTiledReady(RenderCapturedMesh& acc, int side, std::int32_t x0, std::int32_t x1,
	std::int32_t y0, std::int32_t y1, std::int32_t z0, std::int32_t z1, std::uint32_t tag);
// Word 6 (the tile tag) of a fast-stream vertex whose quad is two-sided: a
// crossed plant's plane written once instead of once per side. Only written
// into a cullable (opaque, grouped) build, whose draw turns culling off for
// the two-sided face group (dsiDrawCompiledGroups()).
constexpr std::uint32_t kDsiTwoSidedQuadTag = 0x80000000u;
#endif

struct RenderStaticMesh
{
    int persistentHandle = 0;
    bool persistentReady = false;
    RenderCapturedMesh captured;
};

void renderStaticMeshCreate(RenderStaticMesh& mesh);
void renderStaticMeshDestroy(RenderStaticMesh& mesh);
bool renderStaticMeshCompile(RenderStaticMesh& mesh, const RenderInterleavedMesh& source);
bool renderStaticMeshDraw(const RenderStaticMesh& mesh);

// Per-face-direction split of an opaque section's quads, in the order a backend
// face sort emits them. A backend that can replay parts of a section separately
// uses it to skip the directions facing away from the eye; one that cannot
// ignores it and records the section whole.
struct RenderTerrainFaceGroups
{
    static const int kGroupCount = 7;
    int quadCount[kGroupCount] = {};
    float planeMin[kGroupCount] = {};
    float planeMax[kGroupCount] = {};
};

struct RenderTerrainCompileInfo
{
    float translateX = 0.0f;
    float translateY = 0.0f;
    float translateZ = 0.0f;
    float sectionSize = 16.0f;

    // Optional; null records the section as one undivided mesh. The plane
    // extents in it are section-local, so worldOrigin below is what a backend
    // needs to put the eye in the same space -- translateX/Y/Z cannot serve,
    // having been through WorldRenderer::setPosition()'s 1024-block wrap.
    const RenderTerrainFaceGroups* faceGroups = nullptr;
    float worldOriginX = 0.0f;
    float worldOriginY = 0.0f;
    float worldOriginZ = 0.0f;
};

// Submit one interleaved mesh using the fixed Minecraft vertex semantics:
// position=float3, texcoord=float2, color=RGBA8, normal=signed byte3.
// Returns false only when the backend cannot represent the supplied layout.
bool renderDrawInterleaved(const RenderInterleavedMesh& mesh);

// Capture/replay geometry without exposing a backend-specific mesh type to Minecraft.
// append=true is intended for bounded chunk-build steps that concatenate batches.
bool renderCaptureInterleaved(const RenderInterleavedMesh& mesh, RenderCapturedMesh& out, bool append);
bool renderDrawCaptured(const RenderCapturedMesh& mesh);

#if PLATFORM_PERSISTENT_RENDER_MESH || PLATFORM_MODEL_PERSISTENT_MESH
// Backend-owned immutable geometry. Wii maps this to native GX display lists;
// PS2 maps it to captured RAM meshes held in Ps2ModelGeometryCache. Model
// geometry is persistent on more backends than terrain is, which is why the
// model flag opens these declarations on its own.
int renderCreatePersistentMesh();
void renderDestroyPersistentMesh(int handle);
bool renderCompilePersistentMesh(int handle, const RenderInterleavedMesh& mesh);
bool renderDrawPersistentMesh(int handle);
#endif

#if PLATFORM_NATIVE_TERRAIN_PIPELINE
bool renderCompileTerrainMesh(int handle, const RenderInterleavedMesh& mesh,
                              const RenderTerrainCompileInfo& info);
#endif

namespace RenderClearMask { constexpr unsigned int Depth = 0x00000100u; constexpr unsigned int Color = 0x00004000u; }

void renderEnable(RenderCapability capability);
void renderDisable(RenderCapability capability);
void renderBlendFunc(RenderBlendFactor source, RenderBlendFactor destination);
void renderDepthMask(bool enabled);
void renderDepthFunc(RenderCompare function);
void renderAlphaFunc(RenderCompare function, float reference);
void renderCullFace(RenderFace face);
void renderColorMask(bool red, bool green, bool blue, bool alpha);
void renderBindTexture(int texture);
#ifdef DSI_PLATFORM
void renderReissueBoundTexture();
#endif
void renderSetActiveTextureUnit(int textureUnit);
void renderSetClientActiveTextureUnit(int textureUnit);
void renderSetMultiTextureCoord(int textureUnit, float u, float v);
void renderSetLightmapColors(const std::uint32_t* colors, int count);
void renderColor4f(float r, float g, float b, float a);
void renderColor3f(float r, float g, float b);
void renderNormal3f(float x, float y, float z);
void renderGenerateTextures(int count, int *textures);
void renderDeleteTextures(int count, const int *textures);
void renderTextureSubImageRgba(int level, int x, int y, int width, int height, const void *pixels);
void renderTextureImageRgba(int level, int width, int height, const void *pixels);
#if defined(DSI_PLATFORM)
// DS/DSi: level 0 converted inside the caller's RGBA buffer, which it gives up
// (see RenderAPI_DSI.cpp).
void renderTextureImageRgbaInPlace(int width, int height, void *pixels);
// DS/DSi: load level 0 scanline by scanline (see RenderAPI_DSI.cpp).
void renderTextureImageBeginRows(int width, int height);
void renderTextureImageRow(int y, const void *rgbaRow, int width);
void renderTextureImageEndRows(int width, int height);
// DS/DSi Shaders option (RenderAPI_DSI.cpp).
// A disc in the frame (u, v, dir) (world axes, 20.12: frame[0..2] u, [3..5]
// v, [6..8] dir; dir from the eye to its centre, u and v across it, as long
// as dir for a disc flat to the line from the eye): the circle round (0, 0,
// 1) in the u-v plane. Radii in 4.12, tangents of the angle from its centre
// for such a disc: colour[0] out to radius[0], then colour[1] at radius[1]
// and colour[2] at radius[2], all opaque; or, with alpha31 < 31, see-through
// colour[0] out to radius[0] alone, drawn with polygon ID polyId. Colours
// RGB15. Untextured, unlit, no fog.
void dsiDrawSkyDisc(const std::int32_t frame[9], const std::int32_t radius[3], const std::uint16_t colour[3],
	int alpha31, int polyId);
// The Sun/Moon option without Shaders: a square in the same frame, corners
// (+-half, +-half, 1) (half 4.12), one colour (RGB15), opaque or, with
// alpha31 < 31, see-through with polygon ID polyId. Untextured, unlit, no fog.
void dsiDrawSkyQuad(const std::int32_t frame[9], std::int32_t half, std::uint16_t colour, int alpha31, int polyId);
// The sky's depth (DS and DSi): until dsiSkyFarDepthEnd(), what is drawn has
// the camera's projection (the one read back last, this frame's) with every
// pixel at the depth of a point distance12 (20.12) straight ahead, however
// far it really is: nothing beyond the far plane is lost. False (nothing
// changed) before any projection has been read.
bool dsiSkyFarDepthBegin(std::int32_t distance12);
void dsiSkyFarDepthEnd();
// The Clouds option's texture: a mask (2 bits a texel, colour 0 clear, the
// others white) in texture VRAM under its own name, with no copy in RAM.
// Create replaces the one there is; Release gives its VRAM back.
bool dsiCloudTextureCreate(int width, int height, const std::uint8_t *texels2);
bool dsiCloudTextureReady();
void dsiCloudTextureRelease();
// The cloud layer: that texture (2048 blocks across) on the plane `height12`
// (20.12) over the eye, a grid of 8x8 cells to `radius` blocks round it, the
// texture's origin (u12, v12) blocks (20.12, 0 to 2048) behind the eye along
// x and z. Colour cloud5 (RGB, 0-31) fading to
// sky5 from 0.4 of the radius out; the cells past it (the corners) are left
// out. See-through alpha31 with polygon ID polyId, no fog. forward12 is the
// view direction (4096 = 1); the cells are cut where they come nearer than
// near12 blocks (20.12) in front of the eye.
void dsiDrawCloudLayer(int radius, std::int32_t height12, std::int32_t u12, std::int32_t v12,
	const std::uint8_t cloud5[3], const std::uint8_t sky5[3], int alpha31, int polyId, const std::int32_t forward12[3],
	std::int32_t near12);
// The 3D layer brightened towards white by level/16 (sun glare), on top of
// Legacy Look's own grade. 0 = off.
void dsiSetSunGlare(int level);
// Wind: the texels of terrain atlas tile `tile` moved by shift[row] columns
// (one entry per row, top first; wrap: round the tile, else see-through comes
// in; 16 entries, word aligned), written after the next swap and only when
// the shift changed. tile < 0 puts every moved tile back and frees what this
// keeps.
void dsiSwayTerrainTile(int atlas, int tile, const signed char *shift, bool wrap);
void dsiSwayForget(int atlas);
void dsiFlushSwayTiles();
extern bool g_dsiSwayPending;
#endif
void renderTextureParameters(bool blur, bool mipmaps, bool clamp);
#if PLATFORM_TEXTURE_QUALITY_CONTROLS
void renderApplyTextureQuality(bool blur, int mipmapLevel, bool mipmapLinear, int anisotropy);
#endif
int renderGetMaxAnisotropy();
int renderGetMaxSamples();
bool renderTextureBeginUpload(int texture, int width, int height, int maxLevel,
                              bool blur, bool clamp, bool tileAtlas = false, bool highPrecision = false);
bool renderTextureIsValid(int texture);
void renderResetResources();
void renderFogf(RenderFogParameter parameter, float value);
void renderFogi(RenderFogParameter parameter, RenderFogMode value);
void renderFogColor(const float* values);
void renderLightfv(int lightIndex, RenderLightParameter parameter, const float* values);
void renderLightModelAmbient(const float* values);
void renderColorMaterial(RenderFace face, RenderColorMaterialMode mode);
void renderShadeModel(RenderShadeModel model);
void renderClear(unsigned int mask);
void renderFinishGpu();

// Announce that nothing else will be drawn into this frame, without waiting for
// the GPU. Backends that present asynchronously use it to start the work a
// buffer swap would otherwise begin, so it overlaps whatever the game does
// between the last draw and the next swap -- on Wii, the EFB->XFB copy.
//
// Optional: a backend whose swap is already the only synchronisation point
// implements it as a no-op, and callers must still swap normally afterwards.
void renderSubmitFrame();
void renderClearColor(float r, float g, float b, float a);
void renderClearDepth(double depth);
void renderPolygonOffset(float factor, float units);
void renderLineWidth(float width);
void renderViewport(int x, int y, int width, int height);
void renderGetViewport(int* values);
void renderGetMatrix(RenderMatrixQuery query, float* values);
const unsigned char* renderGetString(RenderStringQuery query);
bool renderSupportsFeature(RenderFeature feature);
unsigned int renderGetError();
void renderFogHint(RenderHintMode mode);
void renderMatrixMode(RenderMatrixMode mode);
void renderLoadIdentity();
void renderPushMatrix();
void renderPopMatrix();
void renderTranslate(float x, float y, float z);
void renderRotate(float angle, float x, float y, float z);
void renderScale(float x, float y, float z);
void renderScaleDouble(double x, double y, double z);
void renderFrustum(double left, double right, double bottom, double top, double nearValue, double farValue);
void renderOrtho(double left, double right, double bottom, double top, double nearValue, double farValue);

#if PLATFORM_PC
// Desktop-only retained-mode compatibility used by the original 1.2.5 GL renderer.
int renderGenerateDisplayLists(int count);
void renderDeleteDisplayLists(int first, int count);
void renderBeginDisplayList(int list);
void renderEndDisplayList();
void renderCallDisplayList(int list);
void renderCallDisplayLists(int count, const int* lists);

// Desktop Advanced OpenGL occlusion queries. Native console terrain never uses them.
void renderGenerateOcclusionQueries(int count, int* queries);
void renderBeginOcclusionQuery(int query);
void renderEndOcclusionQuery();
bool renderOcclusionQueryResultAvailable(int query);
unsigned int renderOcclusionQueryResult(int query);
#endif

#if PLATFORM_FRAMEBUFFER_READBACK
// Framebuffer readback used by screenshot backends.
bool renderReadPixelsRgb(int x, int y, int width, int height, void* pixels);
#endif
bool renderCopyFramebufferToBoundTexture(int x, int y, int width, int height);
// Requests the cheapest platform-native Legacy Look presentation gamma for the current frame.
// Desktop ignores this because it runs the real framebuffer shader; Wii maps it to GX copy gamma;
// PS2 keeps the existing lightmap/fog/sky LUT fallback.
void renderSetLegacyPresentationGamma(bool enabled);
