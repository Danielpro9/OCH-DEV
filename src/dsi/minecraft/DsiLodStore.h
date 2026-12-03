#pragma once

#ifdef DSI_PLATFORM

#include <cstdint>

class Chunk;
class World;

// Far terrain (LOD) summaries of chunks. A chunk's surface as 8 x 8 cells of
// 2 x 2 columns: the highest top block of the cell (id, metadata, tint), the
// ground under a tree crown and the tree's trunk column. 512 bytes a chunk
// against the ~80 KB of its blocks and light.
//
// DSi, render distance 4: the chunks of the outermost ring are never loaded
// (the window stays at 3 chunks, the ring the decoration of the inner ones
// needs); they are drawn from these. A summary is taken when a chunk leaves
// the window (Chunk::onChunkUnload()), or from the save / the generator for a
// chunk never loaded (ChunkProvider, in the frame's spare time).
struct DsiLodCell
{
	std::uint8_t top;    // y of the top block, 0xff: none
	std::uint8_t id;
	std::uint8_t meta;   // low 4 bits: metadata; bit 4-5: trunk log metadata; bit 6: trunk
	std::uint8_t ground; // a crown's ground (top of what is under the trunk), else top
	std::uint8_t trunk;  // trunk column in the chunk: x | z << 4
	std::uint8_t pad;
	std::uint16_t tint;  // RGB555 colour multiplier
};

constexpr int kDsiLodCells = 8;
typedef DsiLodCell DsiLodGrid[kDsiLodCells][kDsiLodCells];

// Summarises a loaded chunk into `out`.
void dsiLodSummarize(Chunk *chunk, World *world, DsiLodGrid &out);
// The chunk's cells: from the chunk when it is loaded (into `scratch`), else
// its stored summary, else nullptr.
const DsiLodGrid *dsiLodGridFor(World *world, int chunkX, int chunkZ, DsiLodGrid &scratch);
// Keeps a summary of the chunk (it is about to be unloaded).
void dsiLodCapture(Chunk *chunk);
// Stores a summary of a chunk read or generated only for it, and has the
// sections around it redrawn.
void dsiLodStoreFresh(Chunk *chunk, World *world);
// Marks a chunk that could not be read: an empty summary, not asked again.
void dsiLodStoreMissing(World *world, int chunkX, int chunkZ);
bool dsiLodHas(World *world, int chunkX, int chunkZ);
// Forgets every summary (the world is closed).
void dsiLodReset();
// Bumped on every store change (ChunkProvider's next-wanted cache).
unsigned dsiLodVersion();
// Rings drawn from summaries only: chunk distances (chebyshev) above
// dsiLodLoadRadius() and up to dsiViewRadius(). 0 when none.
int dsiLodSummaryFrom();

// Set while a chunk is read from the save only for its summary: the loader
// leaves out its entities, tile entities and scheduled ticks.
extern bool g_dsiLodPeek;

#endif
