#include "DsiLanChunk.h"

#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/ExtendedBlockStorage.h"
#include "net/minecraft/src/NibbleArray.h"
#include "net/minecraft/src/Packet.h"
#include "net/minecraft/src/Packet51MapChunk.h"

#include <cstring>
#include <sstream>
#include <string>
#include <zlib.h>

namespace
{
constexpr std::size_t kNibblePlane = 2048;
constexpr std::size_t kLsbBytes = 4096;

void appendNibbles(std::vector<std::uint8_t> &raw, const NibbleArray &array, bool zeroIfMissing)
{
    const std::size_t at = raw.size();
    raw.resize(at + kNibblePlane, zeroIfMissing ? 0x00 : 0xFF);
    if (array.data.size() == kNibblePlane)
        std::memcpy(raw.data() + at, array.data.data(), kNibblePlane);
}
} // namespace

bool DsiLanChunkEncoder::begin(Chunk *chunk)
{
    abort();
    if (chunk == nullptr)
        return false;

    ExtendedBlockStorage *const *sections = chunk->getBlockStorageArray();
    mask = 0;
    int count = 0;
    for (int s = 0; s < Chunk::SECTION_COUNT; ++s)
    {
        if (sections[s] != nullptr)
        {
            mask |= 1 << s;
            ++count;
        }
    }
    if (count == 0)
        return false;
    chunkX = chunk->xPosition;
    chunkZ = chunk->zPosition;

    // The stock layout: every section's block ids, then metadata, block light,
    // sky light nibbles, then the biome array (this packet always initializes
    // the column).
    raw.clear();
    raw.reserve(static_cast<std::size_t>(count) * (kLsbBytes + 3 * kNibblePlane) + 256);
    for (int s = 0; s < Chunk::SECTION_COUNT; ++s)
    {
        if (sections[s] == nullptr)
            continue;
        const std::vector<byte_t> &lsb = sections[s]->func_48692_g();
        const std::size_t at = raw.size();
        raw.resize(at + kLsbBytes, 0);
        if (lsb.size() == kLsbBytes)
            std::memcpy(raw.data() + at, lsb.data(), kLsbBytes);
    }
    for (int plane = 0; plane < 3; ++plane)
    {
        for (int s = 0; s < Chunk::SECTION_COUNT; ++s)
        {
            if (sections[s] == nullptr)
                continue;
            if (plane == 0)
                appendNibbles(raw, sections[s]->func_48697_j(), true);
            else if (plane == 1)
                appendNibbles(raw, sections[s]->getBlocklightArray(), true);
            else
                appendNibbles(raw, sections[s]->getSkylightArray(), true);
        }
    }
    {
        const std::vector<byte_t> &biomes = chunk->getBiomeArray();
        const std::size_t at = raw.size();
        raw.resize(at + 256, 0);
        if (biomes.size() == 256)
            std::memcpy(raw.data() + at, biomes.data(), 256);
    }

    // windowBits 12 / memLevel 1: Z_RLE only ever matches the previous byte,
    // so the dictionary can be small (a few KB of state instead of ~268 KB),
    // but a window much smaller than this makes zlib spend most of its time
    // sliding it. The guest inflates with its normal 32 KB window, which
    // accepts any smaller one.
    std::memset(&zs, 0, sizeof(zs));
    if (deflateInit2(&zs, 1, Z_DEFLATED, 12, 1, Z_RLE) != Z_OK)
    {
        raw.clear();
        return false;
    }
    deflateReady = true;
    packed.assign(deflateBound(&zs, static_cast<uLong>(raw.size())) + 16, 0);
    zs.next_out = reinterpret_cast<Bytef *>(packed.data());
    zs.avail_out = static_cast<uInt>(packed.size());
    consumed = 0;
    running = true;
    finished = false;
    return true;
}

bool DsiLanChunkEncoder::step(std::size_t maxInputBytes)
{
    if (!running)
        return false;
    if (finished)
        return true;
    std::size_t take = raw.size() - consumed;
    if (take > maxInputBytes)
        take = maxInputBytes;
    const bool last = consumed + take >= raw.size();
    zs.next_in = raw.data() + consumed;
    zs.avail_in = static_cast<uInt>(take);
    const int rc = deflate(&zs, last ? Z_FINISH : Z_NO_FLUSH);
    consumed += take - zs.avail_in;
    if (rc == Z_STREAM_END)
    {
        finished = true;
        return true;
    }
    if (rc != Z_OK && rc != Z_BUF_ERROR)
        abort(); // cannot happen with a sized output buffer; drop the encode
    return false;
}

bool DsiLanChunkEncoder::take(std::vector<std::uint8_t> &out)
{
    if (!running || !finished)
        return false;
    std::vector<byte_t> payload(packed.begin(), packed.begin() + static_cast<std::ptrdiff_t>(zs.total_out));

    Packet51MapChunk packet;
    packet.xCh = chunkX;
    packet.zCh = chunkZ;
    packet.includeInitialize = true;
    packet.yChMin = mask;
    packet.yChMax = 0;
    packet.setCompressedData(std::move(payload), static_cast<int_t>(raw.size()));

    std::ostringstream os(std::ios::binary);
    Packet::writePacket(&packet, os);
    const std::string bytes = os.str();
    out.insert(out.end(), bytes.begin(), bytes.end());
    abort();
    return true;
}

void DsiLanChunkEncoder::abort()
{
    if (deflateReady)
    {
        deflateEnd(&zs);
        deflateReady = false;
    }
    running = false;
    finished = false;
    std::vector<std::uint8_t>().swap(raw);
    std::vector<std::uint8_t>().swap(packed);
    consumed = 0;
}

bool dsiLanBuildChunkPacket(Chunk *chunk, std::vector<std::uint8_t> &out)
{
    DsiLanChunkEncoder encoder;
    if (!encoder.begin(chunk))
        return false;
    while (!encoder.step(12 * 1024))
    {
        if (!encoder.active())
            return false;
    }
    return encoder.take(out);
}
