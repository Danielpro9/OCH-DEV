#pragma once

#include "GenLayer.h"

#if defined(DSI_PLATFORM) && !defined(DSI_NTR_BUILD)

// Another layer's output, kept in aligned 8x8 tiles. What a layer gives at a
// position does not depend on the area it is asked for (Java's own biome cache
// relies on it), so neighbouring chunks' areas -- and the two or three layers
// that read one -- are cut out of tiles the chain above is walked for once,
// instead of paying that walk and its margins each. Same ids, bit for bit;
// they must fit a byte.
class GenLayerTiled : public GenLayer
{
public:
    GenLayerTiled(Ptr source, int_t slotCount);

    void initWorldGenSeed(long_t worldSeed) override;
    // Valid until the next call.
    IntArray &getInts(int_t x, int_t z, int_t width, int_t height) override;
    // Walks the source for one tile the area needs and does not have yet: true
    // when it did, false when the area is ready.
    bool warm(int_t x, int_t z, int_t width, int_t height);

private:
    static constexpr int_t SHIFT = 3, SIZE = 1 << SHIFT;
    struct Tile
    {
        int_t x = 0, z = 0;
        unsigned lastUse = 0; // 0: empty
        std::uint8_t ids[SIZE * SIZE];
    };
    Tile *find(int_t tileX, int_t tileZ);
    Tile &fill(int_t tileX, int_t tileZ);

    std::vector<Tile> tiles;
    unsigned clock = 0;
    IntArray area;
};

#endif
