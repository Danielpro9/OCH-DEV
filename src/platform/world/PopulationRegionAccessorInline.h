#pragma once

#include "platform/world/PopulationRegionAccessor.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/ExtendedBlockStorage.h"

// The block id at (x, y, z) when it is inside the bound 2x2 chunks: true and
// blockId set; false outside them or while unbound. blockIndex()'s bounds as
// unsigned compares (the coordinates relative to the base wrap as
// JavaArithmetic::intSub() does).
inline bool PopulationRegionAccessor::tryGetBlockId(int_t x, int_t y, int_t z, int_t &blockId)
{
    const unsigned relativeX = static_cast<unsigned>(x) - static_cast<unsigned>(baseBlockX);
    const unsigned relativeZ = static_cast<unsigned>(z) - static_cast<unsigned>(baseBlockZ);
    if (!active || static_cast<unsigned>(y - WorldHeight::MIN_Y) >= static_cast<unsigned>(WorldHeight::HEIGHT - WorldHeight::MIN_Y) ||
        relativeX >= static_cast<unsigned>(CHUNK_AXIS * 16) || relativeZ >= static_cast<unsigned>(CHUNK_AXIS * 16))
        return false;

    const int_t chunkIndex = static_cast<int_t>((relativeZ >> 4) * CHUNK_AXIS + (relativeX >> 4));
    const int_t sectionIndex = y >> 4;
    ExtendedBlockStorage *section = sections[chunkIndex][sectionIndex];
    if (section == nullptr)
    {
        ExtendedBlockStorage *const *storage = chunks[chunkIndex]->getBlockStorageArray();
        section = storage[sectionIndex];
        sections[chunkIndex][sectionIndex] = section;
    }
    blockId = section != nullptr
        ? section->getExtBlockID(static_cast<int_t>(relativeX & 15u), y & 15, static_cast<int_t>(relativeZ & 15u))
        : 0;
    return true;
}

inline int_t PopulationRegionAccessor::plainBlockIdAt(int_t x, int_t y, int_t z) const
{
    static_assert(WorldHeight::MIN_Y == 0 && CHUNK_AXIS == 2, "one compare a coordinate");
    const unsigned relativeX = static_cast<unsigned>(x) - static_cast<unsigned>(baseBlockX);
    const unsigned relativeZ = static_cast<unsigned>(z) - static_cast<unsigned>(baseBlockZ);
    if ((relativeX | relativeZ) >= 32u || static_cast<unsigned>(y) >= static_cast<unsigned>(WorldHeight::HEIGHT))
        return -1;
    const ExtendedBlockStorage *const section = sections[(relativeZ >> 4) * 2 + (relativeX >> 4)][y >> 4];
    if (section == nullptr)
        return -1;
    const byte_t *const ids = section->plainBlockIds();
    if (ids != nullptr)
        return ids[(y & 15) << 8 | static_cast<int_t>(relativeZ & 15u) << 4 | static_cast<int_t>(relativeX & 15u)] & 0xff;
    // A packed (DS) or wide section: what tryGetBlockId() returns for this
    // same cached section, without World::getBlockIdGeneral() and a second
    // lookup on the way there (every population read of a packed section
    // went that way: structure pieces, trees, springs).
    return section->getExtBlockID(static_cast<int_t>(relativeX & 15u), y & 15, static_cast<int_t>(relativeZ & 15u));
}

__attribute__((always_inline)) inline int_t PopulationRegionAccessor::blockIdAtInline(int_t x, int_t y, int_t z) const
{
    const unsigned relativeX = static_cast<unsigned>(x) - static_cast<unsigned>(baseBlockX);
    const unsigned relativeZ = static_cast<unsigned>(z) - static_cast<unsigned>(baseBlockZ);
    if (!active || (relativeX | relativeZ) >= 32u || static_cast<unsigned>(y) >= static_cast<unsigned>(WorldHeight::HEIGHT))
        return -1;
    const ExtendedBlockStorage *const section = sections[(relativeZ >> 4) * 2 + (relativeX >> 4)][y >> 4];
    if (section == nullptr)
        return -1;
    return section->idAtIndexInline((y & 15) << 8 | static_cast<int_t>(relativeZ & 15u) << 4 | static_cast<int_t>(relativeX & 15u));
}
