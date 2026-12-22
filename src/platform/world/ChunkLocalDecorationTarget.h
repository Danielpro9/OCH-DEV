#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "java/Type.h"
#include "net/minecraft/src/StructureBoundingBox.h"

// Block access for decorating a chunk that does not exist yet.
//
// With PLATFORM_CHUNK_LOCAL_DECORATION the vegetation and ore passes of
// BiomeDecorator run inside chunk generation, against the generator's flat
// block buffer, instead of in the deferred 2x2 populate against live chunks.
// While a target is bound, World routes its block reads and writes here:
// reads outside the chunk answer air, writes outside it are dropped, so a
// tree on the border is clipped the way early Pocket Edition clipped them,
// and nothing ever touches the chunk provider. Nothing is lit or meshed per
// block; the chunk gets its skylight once, after decoration, like any other
// generated chunk.
//
// Buffer layout is the generator's: index = (x << 11 | z << 7 | y), one byte
// per block for ids and one for metadata. The buffer is 128 blocks tall (the
// Beta column layout ChunkProviderGenerate still emits), NOT WorldHeight::HEIGHT:
// with y >= 128 the OR would fold y's bit 7 onto z's bit 0 and every write
// would land in an odd column. Everything above BUFFER_HEIGHT is air here.
class ChunkLocalDecorationTarget
{
public:
    static constexpr int_t BUFFER_HEIGHT = 128;
    static constexpr std::size_t BLOCK_COUNT = 16 * 16 * BUFFER_HEIGHT;

    bool isActive() const { return blocks != nullptr; }
    // structureBounds must stay as it is until reset().
    void bind(int_t chunkX, int_t chunkZ, byte_t *blockIds, byte_t *blockMetadata,
              const std::vector<StructureBoundingBox> *structureBounds = nullptr);
    void reset();
    // A decoration pass sliced over several ticks keeps its binding, but the
    // buffer must only answer while a slice runs: left active in between, every
    // world read of that tick (an arrow checking the block it is stuck in, a
    // mob's sky check, the player's water test, falling sand) got this chunk's
    // scratch buffer instead of the world -- air everywhere outside it.
    void suspend()
    {
        if (blocks != nullptr)
        {
            suspendedBlocks = blocks;
            blocks = nullptr;
        }
    }
    void resume()
    {
        if (suspendedBlocks != nullptr)
        {
            blocks = suspendedBlocks;
            suspendedBlocks = nullptr;
        }
    }
    void setStructureAvoidanceEnabled(bool enabled) { structureAvoidanceEnabled = enabled; }

    bool contains(int_t x, int_t z) const;

    // Inline (World::getBlockId() answers every decorator read from it): one
    // unsigned compare per axis, the reservation walk only with avoidance on.
    int_t getBlockId(int_t x, int_t y, int_t z) const
    {
        const std::uint32_t lx = static_cast<std::uint32_t>(x - baseX);
        const std::uint32_t lz = static_cast<std::uint32_t>(z - baseZ);
        if (blocks == nullptr || static_cast<std::uint32_t>(y) >= static_cast<std::uint32_t>(BUFFER_HEIGHT) ||
            (lx | lz) >= 16u)
            return 0;
        if (isStructureReserved(x, y, z))
            return reservedBlockId();
        return blocks[index(static_cast<int_t>(lx), y, static_cast<int_t>(lz))] & 0xff;
    }
    int_t getBlockMetadata(int_t x, int_t y, int_t z) const;
    // False when the position lies outside the chunk (write dropped).
    bool setBlock(int_t x, int_t y, int_t z, int_t blockId, int_t metadata);

    // Direct access for generators hot enough that the per-block calls above
    // dominate their cost (WorldGenMinable's ore veins: ~70 of a chunk's ~80 ms
    // of decoration on DSi, log e7e9c666). The buffer, its layout index() and
    // its world origin; valid only while bound. A caller writing through it
    // must first ask reservationMayIntersect() for the box it will touch and
    // take the per-block path when that is true.
    struct RawWindow
    {
        byte_t *blocks = nullptr;
        byte_t *metadata = nullptr;
        int_t baseX = 0;
        int_t baseZ = 0;
    };
    bool rawWindow(RawWindow &out) const
    {
        if (blocks == nullptr)
            return false;
        out.blocks = blocks;
        out.metadata = metadata;
        out.baseX = baseX;
        out.baseZ = baseZ;
        return true;
    }
    // A block other than air written straight into rawWindow()'s buffer at
    // height y: keeps highestNonAirY() what setBlock() would leave.
    void noteRawBlockAt(int_t y) const
    {
        if (cachedHighestY != -2 && y > cachedHighestY)
            cachedHighestY = y;
    }
    // WorldGenSand/WorldGenClay's disc: every cell of id `from` or `orFrom`
    // within `radius` of (x, z) (squared distance) and `vertical` of y becomes
    // `to` (metadata 0), straight on the buffer -- what their reads and
    // replaceBlockForPopulation() calls do here, cells outside the chunk
    // reading as air. False (nothing done) when a reserved structure may lie
    // in the disc's box or the chunk is near the world border: the caller
    // takes the per-block path then.
    bool replaceDisc(int_t x, int_t y, int_t z, int_t radius, int_t vertical, int_t from, int_t orFrom, int_t to) const;
    // True when structure avoidance is on and a reserved box overlaps the
    // inclusive world-space box given.
    bool reservationMayIntersect(int_t minX, int_t minY, int_t minZ, int_t maxX, int_t maxY, int_t maxZ) const;

    // Chunk::getHeightValue equivalent: one above the highest block with a
    // non-zero light opacity, 0 for an empty column. Outside the chunk: 0.
    int_t getHeightValue(int_t x, int_t z) const;
    // World::getTopSolidOrLiquidBlock equivalent: one above the highest block
    // whose material is solid and not leaves. Outside the chunk: -1.
    int_t getTopSolidOrLiquidBlock(int_t x, int_t z) const;
    // Upper bound for the highest stone in the buffer: the highest y holding
    // any non-air block, -1 for an empty buffer. Worked out on the first call
    // after bind() and kept up to date by setBlock() (raised by any block
    // placed above it; never lowered, so it stays an upper bound). Ore veins
    // only ever replace stone, so one lying entirely above this changes
    // nothing.
    int_t highestNonAirY() const;
    // A y no block of the buffer lies above (the generator's highest column
    // top): highestNonAirY() answers it instead of scanning the buffer. Every
    // caller only skips work above the answer -- what lies above it is air --
    // so any bound at or above the real highest block gives the same blocks.
    void seedHighestBound(int_t y)
    {
        if (blocks != nullptr && cachedHighestY == -2)
            cachedHighestY = y;
    }
    // Whether a read can answer "stone" for air (a reserved structure cell,
    // see setStructureAvoidanceEnabled()): highestNonAirY() is then not the
    // highest block a read can see.
    bool readsReservedCells() const
    {
        return structureAvoidanceEnabled && structureBounds != nullptr && !structureBounds->empty();
    }

    // The columns (bit localX << 4 | localZ) of `buffer` that may hold
    // non-zero metadata: bind() clears the metadata buffer it is given, and
    // only setBlock() writes non-zero values into it (the ore veins' raw
    // writes store 0). nullptr when `buffer` is not the one last bound; the
    // caller must then treat every column as possibly non-zero. Kept across
    // reset(), so the chunk import after decoration can use it.
    const std::uint32_t *metadataColumns(const byte_t *buffer) const
    {
        return buffer != nullptr && buffer == metadataTracked ? metadataColumnBits : nullptr;
    }

private:
    std::size_t index(int_t localX, int_t y, int_t localZ) const
    {
        return static_cast<std::size_t>(localX << 11 | localZ << 7 | y);
    }

    // No block of the buffer lies above.
    int_t scanTop() const { return cachedHighestY != -2 ? cachedHighestY : BUFFER_HEIGHT - 1; }

    int_t baseX = 0;
    int_t baseZ = 0;
    byte_t *blocks = nullptr;
    byte_t *suspendedBlocks = nullptr;
    // Mineshafts lie below what decorates the surface: most cells are told
    // apart by their height alone.
    bool isStructureReserved(int_t x, int_t y, int_t z) const
    {
        return structureAvoidanceEnabled && y <= reservedMaxY && isInReservedBox(x, y, z);
    }
    bool isInReservedBox(int_t x, int_t y, int_t z) const;
    static int_t reservedBlockId(); // what a reserved cell reads as (stone)

    mutable int_t cachedHighestY = -2;
    byte_t *metadata = nullptr;
    const std::vector<StructureBoundingBox> *structureBounds = nullptr;
    bool structureAvoidanceEnabled = false;
    // The box around all of structureBounds, taken by bind() (nothing is
    // added while bound): a cell outside it is in none of them. Empty (no
    // cell is at or below reservedMaxY) without any.
    int_t reservedMinX = 0, reservedMinY = 0, reservedMinZ = 0;
    int_t reservedMaxX = -1, reservedMaxY = -1, reservedMaxZ = -1;
    std::uint32_t metadataColumnBits[8] = {};
    const byte_t *metadataTracked = nullptr;
};
