#ifdef DSI_PLATFORM

#include "dsi/world/DsiChunkBlockLight.h"

#include <cstring>
#include <new>
#include <utility>

#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/EnumSkyBlock.h"
#include "net/minecraft/src/ExtendedBlockStorage.h"
#include "net/minecraft/src/NibbleArray.h"

namespace
{
// What a cell takes off the light entering it: its opacity, at least 1.
std::uint8_t g_opacity[256];
// Its own emission.
std::uint8_t g_emission[256];
// Four ids of a column that cannot emit: air, and netherrack (most of a
// Nether chunk), read as one word.
std::uint32_t g_darkWord = 0u;
bool g_tablesReady = false;
typedef std::uint32_t __attribute__((__may_alias__)) IdWord;

void buildTables()
{
	for (int id = 0; id < 256; ++id)
	{
		int opacity = id < Block::BLOCK_REGISTRY_SIZE ? Block::lightOpacity[id] : 255;
		if (opacity < 1) opacity = 1;
		if (opacity > 15) opacity = 15;
		g_opacity[id] = static_cast<std::uint8_t>(opacity);
		int emission = id < Block::BLOCK_REGISTRY_SIZE ? Block::lightValue[id] : 0;
		if (emission < 0) emission = 0;
		if (emission > 15) emission = 15;
		g_emission[id] = static_cast<std::uint8_t>(emission);
	}
	g_darkWord = 0x01010101u * static_cast<std::uint32_t>(Block::netherrack->blockID & 0xff);
	g_tablesReady = true;
}
}

void DsiChunkBlockLight::begin()
{
	if (!g_tablesReady)
		buildTables();
	light.assign(32768u, 0);
	for (CellList &cells : level)
		cells.clear();
	scanColumn = 0;
	current = 15;
	cursor = 0;
	sectionLit = 0;
}

void DsiChunkBlockLight::release()
{
	std::vector<std::uint8_t>().swap(light);
	for (CellList &cells : level)
		cells.release();
}

void DsiChunkBlockLight::CellList::swap(CellList &other) noexcept
{
	std::swap(cells, other.cells);
	std::swap(count, other.count);
	std::swap(room, other.room);
}

void DsiChunkBlockLight::CellList::release()
{
	::operator delete(cells);
	cells = nullptr;
	count = 0;
	room = 0;
}

void DsiChunkBlockLight::CellList::grow()
{
	const std::uint32_t larger = room != 0u ? room * 2u : 64u;
	std::uint16_t *const moved = static_cast<std::uint16_t *>(::operator new(larger * sizeof(std::uint16_t)));
	if (count != 0u)
		std::memcpy(moved, cells, count * sizeof(std::uint16_t));
	::operator delete(cells);
	cells = moved;
	room = larger;
}

// Lights an emitting cell, and queues it when a neighbour can take light
// from it (opacity below its emission): the flood would find nothing to
// raise around it otherwise. In the Nether that is the lava sea -- thousands
// of lava cells a chunk between lava and netherrack, each read with its six
// neighbours for nothing (HellLight, 8 ms a chunk in log 97f835a0).
inline __attribute__((always_inline)) void DsiChunkBlockLight::seed(const std::uint8_t *column, int_t x, int_t z,
	int_t y, int_t emission)
{
	const int_t cell = y << 8 | z << 4 | x;
	light[static_cast<std::size_t>(cell)] = static_cast<std::uint8_t>(emission);
	sectionLit |= 1u << (y >> 4);
	const auto passes = [&](const std::uint8_t *at) __attribute__((always_inline)) {
		return g_opacity[*at] < emission;
	};
	if ((y < 127 && passes(column + y + 1)) || (y > 0 && passes(column + y - 1)) ||
		(z < 15 && passes(column + 128 + y)) || (z > 0 && passes(column - 128 + y)) ||
		(x < 15 && passes(column + 2048 + y)) || (x > 0 && passes(column - 2048 + y)))
		level[emission].push(static_cast<std::uint16_t>(cell));
}

// The emitting blocks of a word of a column, y its lowest block's. Out of
// line: few words hold one, and the scan keeps its registers.
#if defined(__arm__)
__attribute__((target("arm"), noinline))
#else
__attribute__((noinline))
#endif
void DsiChunkBlockLight::seedWord(const std::uint8_t *column, int_t x, int_t z, int_t y, std::uint32_t word)
{
	do
	{
		const int_t emission = g_emission[word & 0xffu];
		if (emission != 0)
			seed(column, x, z, y, emission);
		++y;
		word >>= 8;
	} while (word != 0u); // the rest is air, which emits nothing
}

// One level's cells [list, end): each gives its six neighbours the level
// less their opacity where that raises them. Returns the lit sections. Out
// of line, so that the loop's values stay in registers.
#if defined(__arm__)
__attribute__((target("arm"), noinline))
#else
__attribute__((noinline))
#endif
std::uint32_t DsiChunkBlockLight::floodCells(const std::uint16_t *list, const std::uint16_t *end, int_t at,
	const std::uint8_t *ids, std::uint8_t *lightAt, const std::uint8_t *opacity, std::uint32_t lit)
{
#if defined(__arm__)
	// Kept in a register: given the table as a constant, GCC reloaded its
	// address for every neighbour.
	__asm__("" : "+r"(opacity));
#endif
	const int_t below = at - 1;
	for (; list != end; ++list)
	{
		const int_t cell = *list;
		if (lightAt[cell] != at)
			continue; // raised since by a brighter neighbour
		// cell: y << 8 | z << 4 | x; the block: x << 11 | z << 7 | y.
		const std::uint8_t *const block = ids + ((cell & 15) << 11 | (cell & 0xf0) << 3 | cell >> 8);
		const auto reach = [&](int_t neighbourCell, int_t neighbourOffset) __attribute__((always_inline))
		{
			// Every block takes at least 1 off: a neighbour already at the
			// level less 1 is not raised, whatever it is.
			const int_t current = lightAt[neighbourCell];
			if (current >= below)
				return;
			const int_t value = at - opacity[block[neighbourOffset]];
			if (value > current)
			{
				lightAt[neighbourCell] = static_cast<std::uint8_t>(value);
				level[value].push(static_cast<std::uint16_t>(neighbourCell));
				lit |= 1u << (neighbourCell >> 12);
			}
		};
		if (cell >= 256) reach(cell - 256, -1);           // y > 0
		if (cell < 127 << 8) reach(cell + 256, 1);        // y < 127
		if ((cell & 0xf0) != 0) reach(cell - 16, -128);   // z > 0
		if ((cell & 0xf0) != 0xf0) reach(cell + 16, 128); // z < 15
		if ((cell & 15) != 0) reach(cell - 1, -2048);     // x > 0
		if ((cell & 15) != 15) reach(cell + 1, 2048);     // x < 15
	}
	return lit;
}

#if defined(__arm__)
__attribute__((target("arm")))
#endif
bool DsiChunkBlockLight::step(const byte_t *blocks, int_t cellBudget)
{
	const std::uint8_t *const ids = reinterpret_cast<const std::uint8_t *>(blocks);
	std::uint8_t *const lightAt = light.data();

	// The emitters, a column at a time, four ids a word: a word of air or
	// netherrack (most of a Nether chunk) is passed over at once, one whose
	// four blocks do not emit (the bedrock layers, soul sand, gravel, the
	// edges of the openings) after four table reads, the others are read an
	// id at a time up to their last non-air one.
	while (scanColumn < 256)
	{
		if (cellBudget <= 0)
			return false;
		cellBudget -= 8;
		const int_t x = scanColumn >> 4;
		const int_t z = scanColumn & 15;
		const std::uint8_t *column = ids + (scanColumn << 7);
		if ((reinterpret_cast<std::uintptr_t>(column) & 3u) == 0u)
		{
			const IdWord *const first = reinterpret_cast<const IdWord *>(column);
			const IdWord *word = first;
			const std::uint32_t dark = g_darkWord;
			const std::uint8_t *const emits = g_emission;
			do
			{
				const std::uint32_t value = *word++;
				if (value == 0u || value == dark)
					continue;
				if ((emits[value & 0xffu] | emits[(value >> 8) & 0xffu] | emits[(value >> 16) & 0xffu] |
					emits[value >> 24]) != 0u)
					seedWord(column, x, z, static_cast<int_t>(word - 1 - first) << 2, value);
			} while (word != first + 32);
		}
		else
		{
			for (int_t y = 0; y < 128; ++y)
			{
				const int_t emission = g_emission[column[y]];
				if (emission != 0)
					seed(column, x, z, y, emission);
			}
		}
		++scanColumn;
	}

	// The flood, a level at a time. The level, the cursor and the lit
	// sections are kept in locals while it runs (stored back when the budget
	// ends a step): the cells' stores could alias the members, which made
	// every neighbour reload them.
	const std::uint8_t *const opacity = g_opacity;
	int_t at = current;
	std::uint32_t next = static_cast<std::uint32_t>(cursor);
	std::uint32_t lit = sectionLit;
	bool done = true;
	while (at >= 2)
	{
		// A level only ever pushes to lower ones, never to itself: its array
		// does not move or grow while it is read.
		const CellList &cells = level[at];
		const std::uint32_t count = cells.size();
		if (next < count)
		{
			if (cellBudget <= 0)
			{
				done = false;
				break;
			}
			// The cells the budget allows, one each.
			std::uint32_t stop = count;
			if (static_cast<std::uint32_t>(cellBudget) < count - next)
				stop = next + static_cast<std::uint32_t>(cellBudget);
			cellBudget -= static_cast<int_t>(stop - next);
			lit = floodCells(cells.data() + next, cells.data() + stop, at, ids, lightAt, opacity, lit);
			next = stop;
			if (next < count)
			{
				done = false;
				break;
			}
		}
		--at;
		next = 0;
	}
	current = at;
	cursor = next;
	sectionLit = lit;
	return done;
}

void DsiChunkBlockLight::apply(Chunk *chunk) const
{
	if (chunk == nullptr || light.size() != 32768u)
		return;
	for (int_t s = 0; s < 8; ++s)
	{
		if ((sectionLit >> s & 1u) == 0u)
			continue;
		const std::uint8_t *slab = light.data() + (s << 12);
		ExtendedBlockStorage *section = chunk->getBlockStorageArray()[s];
		if (section == nullptr)
		{
			// An all-air slab with light in it: the first lit cell makes the
			// chunk create the section, the rest is written below.
			for (int_t n = 0; n < 4096; ++n)
			{
				if (slab[n] == 0)
					continue;
				chunk->setLightValue(EnumSkyBlock::Block, n & 15, (s << 4) + (n >> 8), (n >> 4) & 15, slab[n]);
				break;
			}
			section = chunk->getBlockStorageArray()[s];
			if (section == nullptr)
				continue;
		}
		std::vector<byte_t> &nibbles = section->getBlocklightArray().data;
		if (nibbles.size() != 2048u)
			continue;
		std::uint8_t *out = reinterpret_cast<std::uint8_t *>(nibbles.data());
		for (int_t n = 0; n < 2048; ++n)
			out[n] = static_cast<std::uint8_t>(slab[n * 2] | (slab[n * 2 + 1] << 4));
	}
}

#endif // DSI_PLATFORM
