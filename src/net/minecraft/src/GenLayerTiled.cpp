#include "GenLayerTiled.h"

#if defined(DSI_PLATFORM) && !defined(DSI_NTR_BUILD)

#include <algorithm>
#include <stdexcept>

#include "IntCache.h"
#include "java/Arithmetic.h"

GenLayerTiled::GenLayerTiled(Ptr source, int_t slotCount) : GenLayer(0), tiles(static_cast<std::size_t>(slotCount))
{
    parent = std::move(source);
}

void GenLayerTiled::initWorldGenSeed(long_t worldSeed)
{
    parent->initWorldGenSeed(worldSeed);
    for (Tile &tile : tiles)
        tile.lastUse = 0;
}

GenLayerTiled::Tile *GenLayerTiled::find(int_t tileX, int_t tileZ)
{
    for (Tile &tile : tiles)
        if (tile.lastUse != 0 && tile.x == tileX && tile.z == tileZ)
            return &tile;
    return nullptr;
}

GenLayerTiled::Tile &GenLayerTiled::fill(int_t tileX, int_t tileZ)
{
    Tile *oldest = &tiles[0];
    for (Tile &tile : tiles)
        if (tile.lastUse < oldest->lastUse)
            oldest = &tile;
    const IntArray &ids = parent->getInts(JavaArithmetic::intShl(tileX, SHIFT), JavaArithmetic::intShl(tileZ, SHIFT),
                                          SIZE, SIZE);
    for (int_t i = 0; i < SIZE * SIZE; ++i)
        oldest->ids[i] = static_cast<std::uint8_t>(ids[static_cast<std::size_t>(i)]);
    oldest->x = tileX;
    oldest->z = tileZ;
    oldest->lastUse = ++clock;
    return *oldest;
}

GenLayer::IntArray &GenLayerTiled::getInts(int_t x, int_t z, int_t width, int_t height)
{
    const std::size_t count = static_cast<std::size_t>(IntCache::checkedAreaSize(width, height));
    if (area.size() < count)
        area.resize(count);
    const int_t lastTileX = JavaArithmetic::intShr(JavaArithmetic::intAdd(x, width - 1), SHIFT);
    const int_t lastTileZ = JavaArithmetic::intShr(JavaArithmetic::intAdd(z, height - 1), SHIFT);
    for (int_t tileZ = JavaArithmetic::intShr(z, SHIFT); tileZ <= lastTileZ; ++tileZ)
    {
        for (int_t tileX = JavaArithmetic::intShr(x, SHIFT); tileX <= lastTileX; ++tileX)
        {
            Tile *tile = find(tileX, tileZ);
            if (tile == nullptr)
                tile = &fill(tileX, tileZ);
            tile->lastUse = ++clock;

            // The part of the area inside this tile, in the area's cells.
            const int_t left = JavaArithmetic::intSub(JavaArithmetic::intShl(tileX, SHIFT), x);
            const int_t top = JavaArithmetic::intSub(JavaArithmetic::intShl(tileZ, SHIFT), z);
            const int_t fromX = std::max<int_t>(left, 0), toX = std::min<int_t>(left + SIZE, width);
            const int_t toZ = std::min<int_t>(top + SIZE, height);
            for (int_t row = std::max<int_t>(top, 0); row < toZ; ++row)
            {
                const std::uint8_t *from = tile->ids + ((row - top) << SHIFT) + (fromX - left);
                int_t *to = area.data() + row * width + fromX;
                for (int_t n = toX - fromX; n > 0; --n)
                    *to++ = *from++;
            }
        }
    }
    return area;
}

bool GenLayerTiled::warm(int_t x, int_t z, int_t width, int_t height)
{
    const int_t lastTileX = JavaArithmetic::intShr(JavaArithmetic::intAdd(x, width - 1), SHIFT);
    const int_t lastTileZ = JavaArithmetic::intShr(JavaArithmetic::intAdd(z, height - 1), SHIFT);
    for (int_t tileZ = JavaArithmetic::intShr(z, SHIFT); tileZ <= lastTileZ; ++tileZ)
        for (int_t tileX = JavaArithmetic::intShr(x, SHIFT); tileX <= lastTileX; ++tileX)
            if (find(tileX, tileZ) == nullptr)
            {
                fill(tileX, tileZ);
                return true;
            }
    return false;
}

#endif
