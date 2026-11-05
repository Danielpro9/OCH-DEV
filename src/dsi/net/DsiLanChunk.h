#pragma once

// Host side of "Open to LAN": turns a loaded chunk into a ready-to-send
// Packet51MapChunk (the stock 1.2.5 map-chunk packet, so the guest's existing
// multiplayer client decodes it unchanged).
//
// The payload is deflated with Z_RLE, i.e. run-length matches only: a stock
// zlib stream, but much cheaper on the CPU than normal deflate (a DSi has no
// time to spare), and chunk data -- long runs of identical blocks and light
// values -- compresses almost as well that way (about 2 KB per chunk).
//
// Encoding is sliced: begin() gathers the raw sections (cheap), step() then
// deflates a few KB at a time so one game tick never carries a whole chunk's
// compression.

#include <cstddef>
#include <cstdint>
#include <vector>
#include <zlib.h>

class Chunk;

class DsiLanChunkEncoder
{
public:
    ~DsiLanChunkEncoder() { abort(); }

    bool active() const { return running; }

    // Gathers the chunk's sections and starts compressing. False if the chunk
    // has nothing to send. Only one encode at a time.
    bool begin(Chunk *chunk);

    // Compresses up to maxInputBytes more. True once the packet is complete.
    bool step(std::size_t maxInputBytes);

    // The finished packet (id byte + fields), appended to `out`.
    bool take(std::vector<std::uint8_t> &out);

    void abort();

private:
    bool running = false;
    bool finished = false;
    bool deflateReady = false;
    int chunkX = 0, chunkZ = 0, mask = 0;
    std::vector<std::uint8_t> raw;
    std::vector<std::uint8_t> packed;
    std::size_t consumed = 0;
    z_stream zs;
};

// Whole-chunk convenience (used by tests): begin + step until done + take.
bool dsiLanBuildChunkPacket(Chunk *chunk, std::vector<std::uint8_t> &out);
