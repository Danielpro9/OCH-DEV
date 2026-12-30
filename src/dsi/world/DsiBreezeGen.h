#pragma once

// Breeze ("Brisa"), third form: the whole chunk written in the order the game keeps
// it, so nothing is transposed, scanned or recounted afterwards.
//
// The generation buffer (32768 bytes) is the chunk's eight lower sections one
// after another, each in ExtendedBlockStorage's order: cell (x, y, z) at
// y << 8 | z << 4 | x. The import copies a section at a time; the skylight is
// filled from the height map the generator keeps.
//
// The land is the plan of DsiBreeze.h unchanged (climate, biomes, heights and
// surface as before: the same landscape, the same biome of every column for the
// biome queries); the bedrock is drawn four columns a word. What is new is
// everything under and on it:
//   caves   short worms from the 5 x 5 source chunks around, started at Java's
//           heights, walked three blocks a node with a sine table, carved column
//           span by column span;
//   ores    small fixed shapes (coal, iron, gold, redstone, diamond, lapis,
//           dirt, gravel) set into stone;
//   plants  decided column by column from a hash (grass, flowers, dead bushes,
//           cacti, reeds, lily pads, mushrooms, pumpkins);
//   trees   oak, birch, spruce, pine, jungle (with vines), jungle bushes and
//           swamp oaks, with their trunks two blocks inside the chunk so that no
//           crown is cut at a border.
// Every cell written goes through the same small bookkeeping: the non-air and
// random-tick counts of each section and the highest light-blocking cell of each
// column, which the import hands to the chunk as they are, and which the
// skylight starts from. The structures' starts (mineshafts, villages,
// strongholds) come from a hash of their source chunk, region by region,
// instead of a walk over every chunk in range.
//
// Integers only, so the DS and the DSi build the same chunk.

#include <cstdint>

namespace DsiBreezeGen
{
constexpr int kLayers = 128;
constexpr int kSections = 8;
constexpr int kBufferBytes = kLayers * 256;

// Two layers the land never reaches (heights stop at 120, trees at 125) carry
// the generator's notes from one stage to the next, in the buffer itself: the
// stages of a chunk may run frames apart, and the synchronous paths hand the
// buffer from function to function the same way. The import clears them.
constexpr int kNotesLayer = 126;  // Notes
constexpr int kColumnsLayer = 127; // per column (z << 4 | x): the land's top y,
                                   // then (after the decoration) the height map
constexpr int kTreeTop = 125;

struct Notes
{
	std::uint16_t blocks[kSections]; // non-air cells of each section
	std::uint16_t ticks[kSections];  // of them, blocks ticked at random
	std::uint8_t metaSections;       // bit s: section s has metadata
	std::uint8_t decorated;          // the height map is in kColumnsLayer
	std::uint8_t lowest, highest;    // the height map's least and greatest (decorated)
};
static_assert(sizeof(Notes) <= 256, "Notes in one layer");

inline Notes &notes(std::uint8_t *blocks)
{
	return *reinterpret_cast<Notes *>(blocks + kNotesLayer * 256);
}
inline std::uint8_t *columns(std::uint8_t *blocks)
{
	return blocks + kColumnsLayer * 256;
}
// After the decoration, 32 bytes, bit c for column c (z << 4 | x): the highest
// cell there that dims the light still lets some through (water, ice, leaves),
// so the skylight goes on under it (Chunk::breezeSkylight()).
inline std::uint8_t *skyColumns(std::uint8_t *blocks)
{
	return blocks + kNotesLayer * 256 + 64;
}
static_assert(sizeof(Notes) <= 64, "Notes before skyColumns()");

// The metadata of the buffer: one nibble per cell, the same index (low nibble
// first), so section s is bytes s * 2048 .. s * 2048 + 2047 -- NibbleArray's own
// layout. Only sections marked in Notes::metaSections hold anything; the
// decoration clears a section's half-buffer the first time it writes there.
constexpr int kMetaBytes = kBufferBytes / 2;
}
