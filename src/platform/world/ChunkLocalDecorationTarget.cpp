#include <cstring>
#include <cstdint>
#include "platform/world/ChunkLocalDecorationTarget.h"

#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/Material.h"
#include "platform/world/StructureReservation.h"

void ChunkLocalDecorationTarget::bind(int_t chunkX, int_t chunkZ, byte_t *blockIds, byte_t *blockMetadata,
                                      const std::vector<StructureBoundingBox> *reservedStructureBounds)
{
    baseX = chunkX << 4;
    baseZ = chunkZ << 4;
    blocks = blockIds;
    suspendedBlocks = nullptr;
    metadata = blockMetadata;
    structureBounds = reservedStructureBounds;
    structureAvoidanceEnabled = false;
    cachedHighestY = -2;
    unionKeyData = nullptr; // the generator refills the same vector each chunk
    unionKeySize = 0;
    // Decoration starts from all-zero metadata. The buffer bound last time
    // (the generator reuses one) only needs the columns that were written
    // non-zero cleared again, not all 32 KB: almost every column stays 0.
    if (blockMetadata != nullptr)
    {
        if (blockMetadata == metadataTracked)
        {
            for (int_t word = 0; word < 8; ++word)
            {
                std::uint32_t bits = metadataColumnBits[word];
                while (bits != 0u)
                {
                    const int_t column = (word << 5) | __builtin_ctz(bits);
                    bits &= bits - 1u;
                    std::memset(blockMetadata + (static_cast<std::size_t>(column) << 7), 0, BUFFER_HEIGHT);
                }
            }
        }
        else
        {
            std::memset(blockMetadata, 0, BLOCK_COUNT);
        }
        std::memset(metadataColumnBits, 0, sizeof(metadataColumnBits));
    }
    metadataTracked = blockMetadata;
}

void ChunkLocalDecorationTarget::reset()
{
    blocks = nullptr;
    suspendedBlocks = nullptr;
    metadata = nullptr;
    structureBounds = nullptr;
    structureAvoidanceEnabled = false;
    cachedHighestY = -2;
    unionKeyData = nullptr;
    unionKeySize = 0;
}

int_t ChunkLocalDecorationTarget::highestNonAirY() const
{
    if (blocks == nullptr)
        return -1;
    if (cachedHighestY != -2)
        return cachedHighestY;
    // Each column is 128 consecutive bytes (y lowest). Top-down per column a
    // word at a time, and only down to the best y found so far. Columns are
    // 128-byte aligned, so the words are aligned whenever the buffer is.
    int_t best = -1;
    const bool aligned = (reinterpret_cast<std::uintptr_t>(blocks) & 3u) == 0u;
    static_assert(BUFFER_HEIGHT % 16 == 0, "16-byte column groups");
    if (aligned)
    {
        // The highest 16-row band any column has a block in, found with the
        // whole band ORed across the 256 columns (four words, one LDM, a
        // column), then the highest block inside that band: the highest
        // block of the buffer, as the column-by-column walk found it, for
        // about a third of the loads (the bands above the terrain are read
        // once each, not once per column down to the best y found so far).
        const std::uint8_t *const base = reinterpret_cast<const std::uint8_t *>(blocks);
        for (int_t y = BUFFER_HEIGHT - 16; y >= 0; y -= 16)
        {
            std::uint32_t any = 0;
            for (int_t column = 0; column < 256; ++column)
            {
                const std::uint32_t *q = static_cast<const std::uint32_t *>(
                    __builtin_assume_aligned(base + ((static_cast<std::size_t>(column) << 7) + y), 4));
                any |= q[0] | q[1] | q[2] | q[3];
            }
            if (any == 0u)
                continue;
            for (int_t column = 0; column < 256 && best < y + 15; ++column)
            {
                const std::uint8_t *col = base + (static_cast<std::size_t>(column) << 7);
                const std::uint32_t *q = static_cast<const std::uint32_t *>(__builtin_assume_aligned(col + y, 4));
                if ((q[0] | q[1] | q[2] | q[3]) == 0u)
                    continue;
                int_t top = y + 15;
                while (col[top] == 0)
                    --top;
                if (top > best)
                    best = top;
            }
            break;
        }
        cachedHighestY = best;
        return best;
    }
    for (int_t column = 0; column < 256; ++column)
    {
        const std::uint8_t *col = reinterpret_cast<const std::uint8_t *>(blocks) + (static_cast<std::size_t>(column) << 7);
        for (int_t y = BUFFER_HEIGHT - 4; y + 3 > best; y -= 4)
        {
            std::uint32_t w;
            if (aligned)
                w = *reinterpret_cast<const std::uint32_t *>(col + y);
            else
                std::memcpy(&w, col + y, sizeof(w));
            if (w == 0u)
                continue;
            int_t top = y + 3;
            while (col[top] == 0)
                --top;
            if (top > best)
                best = top;
            break;
        }
    }
    cachedHighestY = best;
    return best;
}

bool ChunkLocalDecorationTarget::contains(int_t x, int_t z) const
{
    return blocks != nullptr &&
           x >= baseX && x < baseX + 16 &&
           z >= baseZ && z < baseZ + 16;
}

bool ChunkLocalDecorationTarget::isStructureReserved(int_t x, int_t y, int_t z) const
{
    if (!structureAvoidanceEnabled || structureBounds == nullptr)
        return false;
    const std::vector<StructureBoundingBox> &bounds = *structureBounds;
    if (bounds.data() != unionKeyData || bounds.size() != unionKeySize)
    {
        unionKeyData = bounds.data();
        unionKeySize = bounds.size();
        unionMinX = unionMinY = unionMinZ = 0;
        unionMaxX = unionMaxY = unionMaxZ = -1; // empty: rejects every cell
        bool first = true;
        for (const StructureBoundingBox &box : bounds)
        {
            if (first || box.minX < unionMinX) unionMinX = box.minX;
            if (first || box.minY < unionMinY) unionMinY = box.minY;
            if (first || box.minZ < unionMinZ) unionMinZ = box.minZ;
            if (first || box.maxX > unionMaxX) unionMaxX = box.maxX;
            if (first || box.maxY > unionMaxY) unionMaxY = box.maxY;
            if (first || box.maxZ > unionMaxZ) unionMaxZ = box.maxZ;
            first = false;
        }
    }
    if (y < unionMinY || y > unionMaxY || x < unionMinX || x > unionMaxX || z < unionMinZ || z > unionMaxZ)
        return false;
    return StructureReservation::contains(bounds, x, y, z);
}

bool ChunkLocalDecorationTarget::reservationMayIntersect(int_t minX, int_t minY, int_t minZ,
                                                         int_t maxX, int_t maxY, int_t maxZ) const
{
    if (!structureAvoidanceEnabled || structureBounds == nullptr)
        return false;
    for (const StructureBoundingBox &box : *structureBounds)
    {
        if (box.maxX >= minX && box.minX <= maxX && box.maxY >= minY && box.minY <= maxY &&
            box.maxZ >= minZ && box.minZ <= maxZ)
            return true;
    }
    return false;
}

int_t ChunkLocalDecorationTarget::reservedBlockId()
{
    return Block::stone->blockID;
}

int_t ChunkLocalDecorationTarget::getBlockMetadata(int_t x, int_t y, int_t z) const
{
    if (y < 0 || y >= BUFFER_HEIGHT || !contains(x, z))
        return 0;
    return metadata[index(x - baseX, y, z - baseZ)] & 0xf;
}

bool ChunkLocalDecorationTarget::setBlock(int_t x, int_t y, int_t z, int_t blockId, int_t blockMetadata)
{
    const std::uint32_t lx = static_cast<std::uint32_t>(x - baseX);
    const std::uint32_t lz = static_cast<std::uint32_t>(z - baseZ);
    if (blocks == nullptr || static_cast<std::uint32_t>(y) >= static_cast<std::uint32_t>(BUFFER_HEIGHT) ||
        (lx | lz) >= 16u)
        return false;
    if (static_cast<std::uint32_t>(blockId) >= static_cast<std::uint32_t>(Block::BLOCK_REGISTRY_SIZE) ||
        (structureAvoidanceEnabled && isStructureReserved(x, y, z)))
        return false;
    const std::size_t at = index(static_cast<int_t>(lx), y, static_cast<int_t>(lz));
    blocks[at] = static_cast<byte_t>(blockId);
    metadata[at] = static_cast<byte_t>(blockMetadata & 0xf);
    // highestNonAirY() stays the highest block of the buffer (trees grow
    // above the terrain it was worked out from).
    if (blockId != 0 && cachedHighestY != -2 && y > cachedHighestY)
        cachedHighestY = y;
    if ((blockMetadata & 0xf) != 0)
    {
        const std::uint32_t column = lx << 4 | lz;
        metadataColumnBits[column >> 5] |= 1u << (column & 31u);
    }
    return true;
}

int_t ChunkLocalDecorationTarget::getHeightValue(int_t x, int_t z) const
{
    if (!contains(x, z))
        return 0;
    const byte_t *column = blocks + index(x - baseX, 0, z - baseZ);
    for (int_t y = BUFFER_HEIGHT - 1; y >= 0; --y)
    {
        const int_t blockId = column[y] & 0xff;
        if (blockId != 0 && Block::lightOpacity[blockId] != 0)
            return y + 1;
    }
    return 0;
}

int_t ChunkLocalDecorationTarget::getTopSolidOrLiquidBlock(int_t x, int_t z) const
{
    if (!contains(x, z))
        return -1;
    const byte_t *column = blocks + index(x - baseX, 0, z - baseZ);
    for (int_t y = BUFFER_HEIGHT - 1; y > 0; --y)
    {
        const int_t blockId = column[y] & 0xff;
        if (blockId <= 0)
            continue;
        Block *block = Block::blocksList[blockId];
        if (block != nullptr && block->blockMaterial->getIsSolid() && block->blockMaterial != Material::leaves)
            return y + 1;
    }
    return -1;
}
