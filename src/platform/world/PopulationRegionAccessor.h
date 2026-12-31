#pragma once

#include "java/Type.h"
#include "net/minecraft/src/WorldHeight.h"

class Chunk;
class ExtendedBlockStorage;

class PopulationRegionAccessor
{
public:
    static constexpr int_t CHUNK_AXIS = 2;
    static constexpr int_t CHUNK_COUNT = CHUNK_AXIS * CHUNK_AXIS;

    void reset();
    void bind(int_t baseChunkX, int_t baseChunkZ, Chunk *const chunks[CHUNK_COUNT]);

    Chunk *getChunk(int_t x, int_t y, int_t z) const;
    // Inline, so a world read outside a population pass pays one byte test
    // instead of an out-of-line call (it was 0.6% of all samples, log 3953964e).
    bool isActive() const { return active; }
    // Defined in PopulationRegionAccessorInline.h (World.cpp, its one
    // caller, inlines it: ~55 instructions out of line per population read).
    inline bool tryGetBlockId(int_t x, int_t y, int_t z, int_t &blockId);
    // The same, only for a cell of a section already looked up (its id, plain
    // or packed); -1 for any other (ask tryGetBlockId()). While active.
    inline int_t plainBlockIdAt(int_t x, int_t y, int_t z) const;
    // plainBlockIdAt() decoded in the caller (always inline): for a
    // generator's thousands of reads of a few sections. Also -1 while
    // unbound.
    inline int_t blockIdAtInline(int_t x, int_t y, int_t z) const;

private:
    int_t blockIndex(int_t x, int_t y, int_t z, int_t &chunkIndex,
                     int_t &sectionIndex, int_t &localX, int_t &localY, int_t &localZ) const;

    bool active = false;
    int_t baseBlockX = 0;
    int_t baseBlockZ = 0;
    Chunk *chunks[CHUNK_COUNT] = {};
    ExtendedBlockStorage *sections[CHUNK_COUNT][WorldHeight::SECTION_COUNT] = {};
};
