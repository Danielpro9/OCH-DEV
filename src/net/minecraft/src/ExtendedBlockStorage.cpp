#include "ExtendedBlockStorage.h"

#include <cstring>
#include <stdexcept>
#include <utility>

#include "Block.h"
#include "platform/PlatformCompat.h"
#ifdef DSI_PLATFORM
#include "dsi/system/DsiCopyBytes.h"
#endif
#include "platform/PlatformTuning.h"
#if defined(DSI_EMU_TEST)
#include "platform/Log.h"
#endif

namespace
{
	constexpr int_t kCurrentBlockRegistrySize =
		(int_t)(sizeof(Block::blocksList) / sizeof(Block::blocksList[0]));
}

#if defined(PS2_PLATFORM) || defined(WII_PLATFORM) || defined(DSI_PLATFORM)
// The inline normalizeStoredBlockId() in the header hardcodes this bound.
static_assert(Block::BLOCK_REGISTRY_SIZE == 256,
              "ExtendedBlockStorage::normalizeStoredBlockId assumes a 256-entry console registry");
#endif

static std::uint32_t s_dsiNextStorageUid = 1;

ExtendedBlockStorage::ExtendedBlockStorage(int_t yBaseIn)
	: yBase(yBaseIn)
	, blockRefCount(0)
	, tickRefCount(0)
	, blockLSBArray((size_t)BLOCK_COUNT, 0)
	, blockMSBArray(nullptr)
#if defined(DSI_PLATFORM)
	// All zero, and holding no bytes until something else is written (see
	// NibbleArray::isUniform()): 6 KB a new section did not allocate.
	, blockMetadataArray(NibbleArray::uniform(BLOCK_COUNT, NIBBLE_DEPTH_BITS, 0))
	, blocklightArray(NibbleArray::uniform(BLOCK_COUNT, NIBBLE_DEPTH_BITS, 0))
	, skylightArray(NibbleArray::uniform(BLOCK_COUNT, NIBBLE_DEPTH_BITS, 0))
#else
	, blockMetadataArray(BLOCK_COUNT, NIBBLE_DEPTH_BITS)
	, blocklightArray(BLOCK_COUNT, NIBBLE_DEPTH_BITS)
	, skylightArray(BLOCK_COUNT, NIBBLE_DEPTH_BITS)
#endif
{
	dsiUid = s_dsiNextStorageUid++;
}

int_t ExtendedBlockStorage::compactNibbleArrays()
{
	int_t uniform = 0;
	if (blockMetadataArray.compact())
		++uniform;
	else
		blockMetadataArray.compactTwoValues(); // 512 B instead of 2 KB when it holds two values
	uniform += blocklightArray.compact() ? 1 : 0;
	uniform += skylightArray.compact() ? 1 : 0;
	return uniform;
}

ExtendedBlockStorage::ExtendedBlockStorage(int_t yBaseIn, std::vector<byte_t> blockLSB,
	std::unique_ptr<NibbleArray> blockMSB, NibbleArray metadata,
	NibbleArray blocklight, NibbleArray skylight)
	: yBase(yBaseIn)
	, blockRefCount(0)
	, tickRefCount(0)
	, blockLSBArray(std::move(blockLSB))
	, blockMSBArray(std::move(blockMSB))
	, blockMetadataArray(std::move(metadata))
	, blocklightArray(std::move(blocklight))
	, skylightArray(std::move(skylight))
{
	dsiUid = s_dsiNextStorageUid++;
	validateBlockArraySize(blockLSBArray);
	if (blockMSBArray != nullptr)
		validateNibbleArraySize(*blockMSBArray);
	validateNibbleArraySize(blockMetadataArray);
	validateNibbleArraySize(blocklightArray);
	validateNibbleArraySize(skylightArray);
}

bool ExtendedBlockStorage::allIdsIn(const bool table[256]) const
{
#if defined(DSI_NTR_BUILD)
	if (packLog >= 0)
	{
		for (unsigned k = 0; k < idPaletteSize; ++k)
			if (!table[idPalette[k]])
				return false;
		return true;
	}
#endif
	if (const byte_t *ids = plainBlockIds())
	{
		// 16 cells per test, their flags ANDed without a branch each: a
		// buried section passes all 4096, and the per-cell compare and
		// branch were half of what that cost.
		const ubyte_t *c = reinterpret_cast<const ubyte_t *>(ids);
		for (int_t i = 0; i < BLOCK_COUNT; i += 16, c += 16)
		{
			unsigned all = 1u;
			for (int_t k = 0; k < 16; k += 4)
				all &= static_cast<unsigned>(table[c[k]]) & static_cast<unsigned>(table[c[k + 1]]) &
					static_cast<unsigned>(table[c[k + 2]]) & static_cast<unsigned>(table[c[k + 3]]);
			if (all == 0u)
				return false;
		}
		return true;
	}
	for (int_t i = 0; i < BLOCK_COUNT; ++i)
	{
		const int_t id = idAtIndex(i);
		if (id < 0 || id > 255 || !table[id])
			return false;
	}
	return true;
}

#if defined(DSI_NTR_BUILD)
#include <cstdlib>
#include <new>

unsigned ExtendedBlockStorage::s_packFailures = 0;
const ubyte_t ExtendedBlockStorage::s_zeroCell[1] = {0};

namespace
{
// Smallest packLog whose cells hold `count` palette slots: 3 (no cells) for one.
int packLogFor(unsigned count)
{
	return count <= 1 ? 3 : count <= 2 ? 0 : count <= 4 ? 1 : count <= 8 ? 4 : 2;
}
// Bytes of a packed array of width lg (packLog 3 has none).
size_t packBytesFor(int lg)
{
	return lg == 4 ? (size_t)(4096 * 3 / 8) : lg < 3 ? (size_t)(4096 >> (3 - lg)) : 0u;
}
}

// Fills `out` (BLOCK_COUNT << lg >> 3 bytes) with the slot of each id.
static void packCells(ubyte_t *out, int lg, const ubyte_t *slots /* one per block */, int_t blockCount)
{
	const unsigned perByteLog = 3u - (unsigned)lg;
	const int_t perByte = 1 << perByteLog;
	for (int_t i = 0, o = 0; i < blockCount; i += perByte, ++o)
	{
		unsigned v = 0;
		for (int_t k = 0; k < perByte; ++k)
			v |= (unsigned)slots[i + k] << (k << lg);
		out[o] = (ubyte_t)v;
	}
}

// Packs 256 slots (cells base..base+255) into `out` of width lg, planar for 4.
static void packSlots(ubyte_t *out, int lg, const ubyte_t *slots, int_t base)
{
	if (lg == 4)
	{
		ubyte_t low[256], high[256];
		for (int_t k = 0; k < 256; ++k)
		{
			low[k] = (ubyte_t)(slots[k] & 3u);
			high[k] = (ubyte_t)((slots[k] >> 2) & 1u);
		}
		packCells(out + (size_t)(base >> 2), 1, low, 256);
		packCells(out + (size_t)(4096 >> 2) + (size_t)(base >> 3), 0, high, 256);
		return;
	}
	packCells(out + (size_t)(base >> (3 - lg)), lg, slots, 256);
}

// The rows of a packed array of width LG (the layout packSlots() writes,
// cells base..base+15 of row r at base = r * 16), from what the palette scan
// in packIds() recorded: a row of one id -- most rows: stone under the
// terrain, air above it -- is the one pattern its slot makes, written from
// that slot alone (its sixteen bytes are not read again); any other row is
// read as four words and packed a word at a time, every shift a constant.
// The byte-at-a-time form (sixteen byte loads, an add and a table load a
// cell, a byte store a packed byte) re-read every row, uniform or not, and
// was half of packIds(); with the scan, a quarter of the frame-time
// generation phase (emulator U27e).
typedef std::uint32_t __attribute__((__may_alias__)) PackWord;
typedef std::uint16_t __attribute__((__may_alias__)) PackHalf;
template <int LG>
static void packRows(ubyte_t *out, const PackWord *words, const ubyte_t *rowSlot, const ubyte_t *slotOf,
                     const ubyte_t *lowOf, const ubyte_t *highOf)
{
	for (int_t r = 0; r < ExtendedBlockStorage::BLOCK_COUNT / 16; ++r)
	{
		const std::uint32_t s = rowSlot[r];
		if (s != 0xffu)
		{
			switch (LG)
			{
			case 2:
			{
				PackWord *o = reinterpret_cast<PackWord *>(out + (size_t)(r << 3));
				o[0] = o[1] = s * 0x11111111u;
				break;
			}
			case 1:
				*reinterpret_cast<PackWord *>(out + (size_t)(r << 2)) = s * 0x55555555u;
				break;
			case 4:
				*reinterpret_cast<PackWord *>(out + (size_t)(r << 2)) = (s & 3u) * 0x55555555u;
				*reinterpret_cast<PackHalf *>(out + (size_t)(4096 >> 2) + (size_t)(r << 1)) =
					(s & 4u) != 0u ? 0xffffu : 0u;
				break;
			default:
				*reinterpret_cast<PackHalf *>(out + (size_t)(r << 1)) = s != 0u ? 0xffffu : 0u;
				break;
			}
			continue;
		}
		const PackWord *q = words + (size_t)r * 4u;
		const std::uint32_t q0 = q[0], q1 = q[1], q2 = q[2], q3 = q[3];
		// Cell 4j + k of the row is byte k (little-endian) of word j.
		switch (LG)
		{
		case 2:
		{
			// Four cells to four nibbles, cell c at bit 4c.
			const auto nibbles = [slotOf](std::uint32_t w) __attribute__((always_inline)) {
				return (std::uint32_t)slotOf[w & 0xffu] | (std::uint32_t)slotOf[(w >> 8) & 0xffu] << 4 |
					(std::uint32_t)slotOf[(w >> 16) & 0xffu] << 8 | (std::uint32_t)slotOf[w >> 24] << 12;
			};
			PackWord *o = reinterpret_cast<PackWord *>(out + (size_t)(r << 3));
			o[0] = nibbles(q0) | nibbles(q1) << 16;
			o[1] = nibbles(q2) | nibbles(q3) << 16;
			break;
		}
		case 1:
		case 4:
		{
			// packLog 4: lowOf/highOf are the slot's two low bits and its third.
			const ubyte_t *const t = LG == 1 ? slotOf : lowOf;
			const auto pairs = [t](std::uint32_t w) __attribute__((always_inline)) {
				return (std::uint32_t)t[w & 0xffu] | (std::uint32_t)t[(w >> 8) & 0xffu] << 2 |
					(std::uint32_t)t[(w >> 16) & 0xffu] << 4 | (std::uint32_t)t[w >> 24] << 6;
			};
			*reinterpret_cast<PackWord *>(out + (size_t)(r << 2)) =
				pairs(q0) | pairs(q1) << 8 | pairs(q2) << 16 | pairs(q3) << 24;
			if (LG == 1)
				break;
			const auto bits = [highOf](std::uint32_t w) __attribute__((always_inline)) {
				return (std::uint32_t)highOf[w & 0xffu] | (std::uint32_t)highOf[(w >> 8) & 0xffu] << 1 |
					(std::uint32_t)highOf[(w >> 16) & 0xffu] << 2 | (std::uint32_t)highOf[w >> 24] << 3;
			};
			*reinterpret_cast<PackHalf *>(out + (size_t)(4096 >> 2) + (size_t)(r << 1)) =
				(PackHalf)(bits(q0) | bits(q1) << 4 | bits(q2) << 8 | bits(q3) << 12);
			break;
		}
		default:
		{
			const auto bits = [slotOf](std::uint32_t w) __attribute__((always_inline)) {
				return (std::uint32_t)slotOf[w & 0xffu] | (std::uint32_t)slotOf[(w >> 8) & 0xffu] << 1 |
					(std::uint32_t)slotOf[(w >> 16) & 0xffu] << 2 | (std::uint32_t)slotOf[w >> 24] << 3;
			};
			*reinterpret_cast<PackHalf *>(out + (size_t)(r << 1)) =
				(PackHalf)(bits(q0) | bits(q1) << 4 | bits(q2) << 8 | bits(q3) << 12);
			break;
		}
		}
	}
}

bool ExtendedBlockStorage::packIds()
{
	if (packLog >= 0 || blockMSBArray != nullptr || blockLSBArray.size() != (size_t)BLOCK_COUNT)
		return false;
	ubyte_t palette[16];
	unsigned count = 0;
	ubyte_t slotOf[256];
	std::memset(slotOf, 0xff, sizeof(slotOf));
	// Per row (16 cells), the slot of its one id, or 0xff for a row of more.
	ubyte_t rowSlot[BLOCK_COUNT / 16];
	// byte_t is int8_t: every id goes through ubyte_t before it indexes anything.
	const ubyte_t *ids = reinterpret_cast<const ubyte_t *>(blockLSBArray.data());
	const PackWord *words = reinterpret_cast<const PackWord *>(ids); // the vector's storage is malloc-aligned
	// The palette in the order the ids first occur (it decides the slots),
	// a row (four words, one load-multiple) at a time. A row of one id
	// takes its id's slot, and the row before's when it is the same word
	// (runs of stone, air); in any other row a word equal to the last one
	// looked at holds no id not seen yet, and a word whose four ids all have
	// a slot (bit 7 of the 0xff an unseen id reads clear in all four) has
	// nothing to add either: one test instead of four. Cells are visited in
	// index order either way, so the slots are the ones the cell-by-cell
	// scan gave.
	// (Byte by byte, then the slots as a second pass and the cells as a
	// third, this and the self-check below were ~240K instructions a section
	// -- 46% of what loading a Breeze chunk cost on the DS, more than
	// generating it.)
	std::uint32_t previous = words[0] ^ 1u;
	std::uint32_t lastUniform = words[0] ^ 1u; // never a row's word before the first uniform row
	std::uint32_t lastUniformSlot = 0;
	for (int_t r = 0; r < BLOCK_COUNT / 16; ++r)
	{
		const PackWord *q = words + (size_t)r * 4u;
		const std::uint32_t q0 = q[0], q1 = q[1], q2 = q[2], q3 = q[3];
		if (((q0 ^ lastUniform) | (q1 ^ lastUniform) | (q2 ^ lastUniform) | (q3 ^ lastUniform)) == 0u)
		{
			rowSlot[r] = (ubyte_t)lastUniformSlot;
			continue;
		}
		if (((q0 ^ q1) | (q0 ^ q2) | (q0 ^ q3)) == 0u && q0 == (q0 & 0xffu) * 0x01010101u)
		{
			const unsigned id = q0 & 0xffu;
			unsigned s = slotOf[id];
			if (s == 0xffu)
			{
				if (count == 16)
					return false;
				s = count;
				slotOf[id] = (ubyte_t)s;
				palette[count++] = (ubyte_t)id;
			}
			rowSlot[r] = (ubyte_t)s;
			lastUniform = q0;
			lastUniformSlot = s;
			continue;
		}
		rowSlot[r] = 0xff;
		const std::uint32_t quad[4] = {q0, q1, q2, q3};
#pragma GCC unroll 4
		for (int_t j = 0; j < 4; ++j)
		{
			const std::uint32_t word = quad[j];
			if (word == previous)
				continue;
			previous = word;
			if (((slotOf[word & 0xffu] | slotOf[(word >> 8) & 0xffu] | slotOf[(word >> 16) & 0xffu] | slotOf[word >> 24]) &
			     0x80u) == 0u)
				continue;
			for (int_t k = 0; k < 4; ++k)
			{
				const ubyte_t id = (ubyte_t)(word >> (k * 8)); // little-endian: cell 16r + 4j + k
				if (slotOf[id] == 0xff)
				{
					if (count == 16)
						return false;
					slotOf[id] = (ubyte_t)count;
					palette[count++] = id;
				}
			}
		}
	}
	const int lg = packLogFor(count);
	std::unique_ptr<ubyte_t[]> packed;
	if (lg != 3)
	{
		// 512 B, 1 KB, 1.5 KB or 2 KB, or leave the section as it is.
		packed.reset(new (std::nothrow) ubyte_t[packBytesFor(lg)]);
		if (!packed)
			return false;
	}
	std::memcpy(idPalette, palette, count);
	for (unsigned k = count; k < 16; ++k)
		idPalette[k] = 0;
	idPaletteSize = (ubyte_t)count;
	packedIds = std::move(packed);
	setPackLog(lg);
	// packLog 4 (three bits, two planes): each palette id's low two bits
	// and third bit. Only ids of the palette are ever read from these.
	ubyte_t lowOf[256], highOf[256];
	if (lg == 4)
		for (unsigned k = 0; k < count; ++k)
		{
			lowOf[palette[k]] = (ubyte_t)(k & 3u);
			highOf[palette[k]] = (ubyte_t)((k >> 2) & 1u);
		}
	ubyte_t *const out = packedIds.get();
	switch (lg)
	{
	case 0:
		packRows<0>(out, words, rowSlot, slotOf, lowOf, highOf);
		break;
	case 1:
		packRows<1>(out, words, rowSlot, slotOf, lowOf, highOf);
		break;
	case 2:
		packRows<2>(out, words, rowSlot, slotOf, lowOf, highOf);
		break;
	case 4:
		packRows<4>(out, words, rowSlot, slotOf, lowOf, highOf);
		break;
	default: // one id: no cells
		break;
	}
	// Self-check before the plain bytes are let go: the rows checked must
	// read back what was packed -- a row of one id through packedRowUniform()
	// (all of its cells' bits and the palette entry), any other through
	// unpackRow(), against the plain bytes. One row in sixteen, a different
	// sixteenth each section: the packer is the same code for every row of a
	// width, so a fault in it shows within a few sections, and reading every
	// row back cost as much as packing it (with the palette scan, packIds()
	// was 40% of the frame-time generation phase, emulator U23e; idPackFail
	// has stayed 0 in every flight and lab run).
	bool ok = true;
	alignas(4) byte_t row[16];
	const PackWord *rowWords = reinterpret_cast<const PackWord *>(row);
	static unsigned s_checkPhase = 0;
	for (int_t r = (int_t)(s_checkPhase++ & 15u); r < BLOCK_COUNT / 16 && ok; r += 16)
	{
		const PackWord *plain = words + (size_t)r * 4u;
		const std::uint32_t w0 = plain[0];
		if (w0 == plain[1] && w0 == plain[2] && w0 == plain[3] && w0 == (w0 & 0xffu) * 0x01010101u)
		{
			int_t id = -1;
			ok = rowSlot[r] != 0xffu && packedRowUniform(r, id) && id == (int_t)(w0 & 0xffu);
			continue;
		}
		unpackRow(r, row);
		ok = rowSlot[r] == 0xffu && rowWords[0] == plain[0] && rowWords[1] == plain[1] && rowWords[2] == plain[2] &&
			rowWords[3] == plain[3];
	}
	// And the cells through getExtBlockID(), whose decode (the fields
	// setPackLog() derives from the width) does not depend on the cells:
	// every cell of the first section packed at each width. It was a stride
	// of 586 cells of every section, each an out-of-line packedSlotAt() --
	// as much as the rest of this function (U18 sampler: a quarter of the
	// frame-time generation phase).
	static bool s_cellDecodeChecked[5] = {};
	if (ok && !s_cellDecodeChecked[lg])
	{
		for (int_t i = 0; i < BLOCK_COUNT && ok; ++i)
			ok = getExtBlockID(i & 15, i >> 8, (i >> 4) & 15) == (int_t)ids[i];
		s_cellDecodeChecked[lg] = ok;
	}
	if (!ok)
	{
		packedIds.reset();
		setPackLog(-1);
		idPaletteSize = 0;
		++s_packFailures;
		return false;
	}
	std::vector<byte_t>().swap(blockLSBArray);
	return true;
}

PLATFORM_NTR_HOT_CODE __attribute__((noinline)) int_t ExtendedBlockStorage::packedIdAtHot(int_t index) const
{
	return idPalette[packedSlotAt(index)];
}

// The palette outgrew the cells (packLog 3 -> 0 -> 1 -> 2): re-pack the same
// slots one width up. False (and nothing changed) if the bigger array cannot be had.
bool ExtendedBlockStorage::widenPacked()
{
	// 3 -> 0 -> 1 -> 4 (three bits) -> 2.
	const int lg = packLog == 3 ? 0 : packLog == 0 ? 1 : packLog == 1 ? 4 : packLog == 4 ? 2 : 5;
	if (lg > 4)
		return false;
	std::unique_ptr<ubyte_t[]> packed(new (std::nothrow) ubyte_t[packBytesFor(lg)]);
	if (!packed)
		return false;
	// Whole words at a time, the bytes the cell-by-cell re-encode wrote
	// (packedSlotAt() and packSlots() for each of the 4096 cells, ~1 ms of
	// ARM9 time a step; a mineshaft piece adds planks, fences, webs and rails
	// to its sections' palettes and widened each of them two or three times).
	// Cell i of a width-w array is at bit i * w, little-endian.
	ubyte_t *const out = packed.get();
	const ubyte_t *const in = packedIds.get();
	switch (packLog)
	{
	case 3: // every cell slot 0 -> one bit each
		std::memset(out, 0, packBytesFor(0));
		break;
	case 0: // one bit -> two: bit k of 16 cells to bit 2k
		for (int_t h = 0; h < BLOCK_COUNT / 16; ++h)
		{
			std::uint32_t x = reinterpret_cast<const PackHalf *>(in)[h];
			x = (x | (x << 8)) & 0x00FF00FFu;
			x = (x | (x << 4)) & 0x0F0F0F0Fu;
			x = (x | (x << 2)) & 0x33333333u;
			x = (x | (x << 1)) & 0x55555555u;
			reinterpret_cast<PackWord *>(out)[h] = x;
		}
		break;
	case 1: // two bits -> planar three: the same low plane, no high bits
		std::memcpy(out, in, kPlanarHighOffset);
		std::memset(out + kPlanarHighOffset, 0, (size_t)(BLOCK_COUNT >> 3));
		break;
	default: // planar three -> four: a nibble of (low 2 bits | high bit << 2) for 8 cells
		for (int_t g = 0; g < BLOCK_COUNT / 8; ++g)
		{
			std::uint32_t lo = reinterpret_cast<const PackHalf *>(in)[g];
			lo = (lo | (lo << 8)) & 0x00FF00FFu;
			lo = (lo | (lo << 4)) & 0x0F0F0F0Fu;
			lo = (lo | (lo << 2)) & 0x33333333u;
			std::uint32_t hi = in[kPlanarHighOffset + (size_t)g];
			hi = (hi | (hi << 12)) & 0x000F000Fu;
			hi = (hi | (hi << 6)) & 0x03030303u;
			hi = (hi | (hi << 3)) & 0x11111111u;
			reinterpret_cast<PackWord *>(out)[g] = lo | (hi << 2);
		}
		break;
	}
#if defined(DSI_EMU_TEST)
	{
		// Emulator test builds: the cell-by-cell encode as well, byte for byte,
		// one call in 16 (every call would put the old cost back in the
		// flights' structure timings).
		static unsigned s_calls = 0, s_checked = 0, s_mismatches = 0;
		std::unique_ptr<ubyte_t[]> reference((++s_calls & 15u) == 1u ? new (std::nothrow) ubyte_t[packBytesFor(lg)] : nullptr);
		if (reference)
		{
			ubyte_t slots[256];
			for (int_t base = 0; base < BLOCK_COUNT; base += 256)
			{
				for (int_t k = 0; k < 256; ++k)
					slots[k] = (ubyte_t)packedSlotAt(base + k); // packLog 3 reads slot 0
				packSlots(reference.get(), lg, slots, base);
			}
			++s_checked;
			if (std::memcmp(reference.get(), out, packBytesFor(lg)) != 0 && ++s_mismatches <= 8u)
				MC_LOG_INFO("dsi.perf", "widen MISMATCH %d -> %d", (int)packLog, lg);
			if ((s_checked & 63u) == 0u)
				MC_LOG_INFO("dsi.perf", "widen checked=%u of %u mismatches=%u", s_checked, s_calls, s_mismatches);
		}
	}
#endif
	packedIds = std::move(packed);
	setPackLog(lg);
	return true;
}

void ExtendedBlockStorage::unpackIds()
{
	if (packLog < 0)
		return;
	std::vector<byte_t> plain((size_t)BLOCK_COUNT);
	unpackAll(plain.data());
	blockLSBArray = std::move(plain);
	packedIds.reset();
	setPackLog(-1);
	idPaletteSize = 0;
}

// One or two word loads a row, every cell's shift a constant (the loops are
// unrolled): the mesher's slab fill reads packed sections through here too.
// The cells come out in the order the byte-at-a-time decode gave them.
void ExtendedBlockStorage::unpackRow(int_t row, byte_t *dst16) const
{
	const ubyte_t *const pal = idPalette;
	switch (packLog)
	{
	case 3:
		std::memset(dst16, (int)idPalette[0], 16);
		return;
	case 4:
	{
		const std::uint32_t low = *reinterpret_cast<const PackWord *>(packedIds.get() + (size_t)(row << 2));
		const std::uint32_t high =
			*reinterpret_cast<const PackHalf *>(packedIds.get() + kPlanarHighOffset + (size_t)(row << 1));
#pragma GCC unroll 16
		for (int_t k = 0; k < 16; ++k)
			dst16[k] = (byte_t)pal[((low >> (2 * k)) & 3u) | (((high >> k) & 1u) << 2)];
		return;
	}
	case 2:
	{
		const PackWord *src = reinterpret_cast<const PackWord *>(packedIds.get() + (size_t)(row << 3));
		const std::uint32_t a = src[0], b = src[1];
#pragma GCC unroll 8
		for (int_t k = 0; k < 8; ++k)
			dst16[k] = (byte_t)pal[(a >> (4 * k)) & 15u];
#pragma GCC unroll 8
		for (int_t k = 0; k < 8; ++k)
			dst16[8 + k] = (byte_t)pal[(b >> (4 * k)) & 15u];
		return;
	}
	case 1:
	{
		const std::uint32_t a = *reinterpret_cast<const PackWord *>(packedIds.get() + (size_t)(row << 2));
#pragma GCC unroll 16
		for (int_t k = 0; k < 16; ++k)
			dst16[k] = (byte_t)pal[(a >> (2 * k)) & 3u];
		return;
	}
	default:
	{
		const std::uint32_t a = *reinterpret_cast<const PackHalf *>(packedIds.get() + (size_t)(row << 1));
		const byte_t p0 = (byte_t)pal[0], p1 = (byte_t)pal[1];
#pragma GCC unroll 16
		for (int_t k = 0; k < 16; ++k)
			dst16[k] = ((a >> k) & 1u) ? p1 : p0;
		return;
	}
	}
}

// The whole section at once (save, readBlockIds(), unpackIds()): unpackRow()
// 256 times was a call, a switch and a palette read for every id (~5.6
// instructions an id, lab). The cells are laid out in id order (row r holds
// ids 16r..16r+15, the bits of a word from the low end), so the packed bytes
// are walked straight through, each turned into the ids it holds by a table
// made from the palette: one load per 2 ids (4 bits), 4 ids (2 bits), a pair
// (the planar three bits) or 4 ids (1 bit). Same bytes as unpackRow().
//
// dst need not be aligned (the save appends the ids right after an NBT tag):
// the words are stored at the aligned address below it, each one merged with
// what the previous one spilled past its end; the bytes before dst are kept
// and the last spill is stored a byte at a time, so nothing past dst +
// BLOCK_COUNT is written.
namespace
{
struct UnpackSink
{
	PackWord *p;
	std::uint32_t carry;
	unsigned sl, sr1;
	explicit UnpackSink(byte_t *dst)
	{
		const unsigned m = (unsigned)(reinterpret_cast<std::uintptr_t>(dst) & 3u);
		p = reinterpret_cast<PackWord *>(dst - m);
		sl = 8u * m;
		sr1 = 31u - 8u * m; // (v >> 1) >> sr1: v >> (32 - 8m), and 0 when aligned
		carry = m != 0u ? (std::uint32_t)(*p) & ((1u << sl) - 1u) : 0u;
	}
	void put(std::uint32_t v)
	{
		*p++ = carry | (v << sl);
		carry = (v >> 1) >> sr1;
	}
	void finish()
	{
		ubyte_t *b = reinterpret_cast<ubyte_t *>(p);
		for (unsigned i = 0; i < sl; i += 8u)
			*b++ = (ubyte_t)(carry >> i);
	}
};
}

PLATFORM_NTR_ARM_CODE __attribute__((noinline)) void ExtendedBlockStorage::unpackAll(byte_t *dst) const
{
	const ubyte_t *const pal = idPalette;
	const ubyte_t *const src = packedIds.get();
	if (packLog == 3)
	{
		std::memset(dst, (int)pal[0], (size_t)BLOCK_COUNT);
		return;
	}
	UnpackSink out(dst);
	switch (packLog)
	{
	case 2:
	{
		// A packed byte: two ids (low nibble first) as a little-endian halfword.
		std::uint32_t t[256];
		for (unsigned b = 0; b < 256u; ++b)
			t[b] = (std::uint32_t)pal[b & 15u] | ((std::uint32_t)pal[b >> 4] << 8);
		const PackWord *w = reinterpret_cast<const PackWord *>(src);
		for (unsigned i = 0; i < (unsigned)BLOCK_COUNT / 8u; ++i)
		{
			const std::uint32_t a = w[i];
			out.put(t[a & 255u] | (t[(a >> 8) & 255u] << 16));
			out.put(t[(a >> 16) & 255u] | (t[a >> 24] << 16));
		}
		break;
	}
	case 1:
	{
		// A packed byte: four ids.
		std::uint32_t lo[16];
		for (unsigned n = 0; n < 16u; ++n)
			lo[n] = (std::uint32_t)pal[n & 3u] | ((std::uint32_t)pal[n >> 2] << 8);
		std::uint32_t t[256];
		for (unsigned b = 0; b < 256u; ++b)
			t[b] = lo[b & 15u] | (lo[b >> 4] << 16);
		const PackWord *w = reinterpret_cast<const PackWord *>(src);
		for (unsigned i = 0; i < (unsigned)BLOCK_COUNT / 16u; ++i)
		{
			const std::uint32_t a = w[i];
			out.put(t[a & 255u]);
			out.put(t[(a >> 8) & 255u]);
			out.put(t[(a >> 16) & 255u]);
			out.put(t[a >> 24]);
		}
		break;
	}
	case 4:
	{
		// Two ids from the planes: their four low bits and their two high
		// bits make a 6-bit index into a table of id pairs.
		std::uint32_t pr[64];
		for (unsigned i = 0; i < 64u; ++i)
			pr[i] = (std::uint32_t)pal[(i & 3u) | (((i >> 4) & 1u) << 2)] |
				((std::uint32_t)pal[((i >> 2) & 3u) | (((i >> 5) & 1u) << 2)] << 8);
		const PackWord *lowW = reinterpret_cast<const PackWord *>(src);
		const PackHalf *highH = reinterpret_cast<const PackHalf *>(src + kPlanarHighOffset);
		for (unsigned r = 0; r < (unsigned)BLOCK_COUNT / 16u; ++r)
		{
			const std::uint32_t a = lowW[r];
			const std::uint32_t h = highH[r];
#pragma GCC unroll 4
			for (unsigned q = 0; q < 4u; ++q)
			{
				const std::uint32_t i0 = ((a >> (8u * q)) & 15u) | (((h >> (4u * q)) & 3u) << 4);
				const std::uint32_t i1 = ((a >> (8u * q + 4u)) & 15u) | (((h >> (4u * q + 2u)) & 3u) << 4);
				out.put(pr[i0] | (pr[i1] << 16));
			}
		}
		break;
	}
	default:
	{
		// One bit an id: a nibble is four ids.
		const std::uint32_t p0 = pal[0], p1 = pal[1];
		std::uint32_t t[16];
		for (unsigned n = 0; n < 16u; ++n)
			t[n] = ((n & 1u) ? p1 : p0) | (((n & 2u) ? p1 : p0) << 8) | (((n & 4u) ? p1 : p0) << 16) |
				(((n & 8u) ? p1 : p0) << 24);
		const PackWord *w = reinterpret_cast<const PackWord *>(src);
		for (unsigned i = 0; i < (unsigned)BLOCK_COUNT / 32u; ++i)
		{
			const std::uint32_t a = w[i];
#pragma GCC unroll 8
			for (unsigned k = 0; k < 8u; ++k)
				out.put(t[(a >> (4u * k)) & 15u]);
		}
		break;
	}
	}
	out.finish();
}

const std::vector<byte_t> &ExtendedBlockStorage::readBlockIds() const
{
	if (packLog < 0)
		return blockLSBArray;
	static std::vector<byte_t> s_scratch;
	if (s_scratch.size() != (size_t)BLOCK_COUNT)
		s_scratch.assign((size_t)BLOCK_COUNT, 0);
	unpackAll(s_scratch.data());
	return s_scratch;
}
#endif

void ExtendedBlockStorage::setExtBlockID(int_t x, int_t y, int_t z, int_t blockId)
{
	setExtBlockIDFrom(x, y, z, blockId, getExtBlockID(x, y, z));
}

void ExtendedBlockStorage::setExtBlockIDFrom(int_t x, int_t y, int_t z, int_t blockId, int_t oldBlockId)
{
	dsiNoteWrite(x, y, z);
	blockId = normalizeStoredBlockId(blockId);

	if (oldBlockId == 0 && blockId != 0)
	{
		++blockRefCount;
		if (isRandomTickBlock(blockId))
			++tickRefCount;
	}
	else if (oldBlockId != 0 && blockId == 0)
	{
		--blockRefCount;
		if (isRandomTickBlock(oldBlockId))
			--tickRefCount;
	}
	else
	{
		const bool oldNeedsRandomTick = isRandomTickBlock(oldBlockId);
		const bool newNeedsRandomTick = isRandomTickBlock(blockId);
		if (oldNeedsRandomTick && !newNeedsRandomTick)
			--tickRefCount;
		else if (!oldNeedsRandomTick && newNeedsRandomTick)
			++tickRefCount;
	}

#if defined(DSI_NTR_BUILD)
	if (packLog >= 0)
	{
		// A packed section takes the write into its palette while there is
		// room, widening the cells when the new slot does not fit them.
		if (blockId <= 255)
		{
			unsigned slot = paletteSlotOf((unsigned)blockId);
			bool fits = slot < idPaletteSize;
			if (!fits && idPaletteSize < 16)
			{
				const int need = packLogFor(idPaletteSize + 1u);
				fits = true;
				while (packLog != need && fits)
					fits = widenPacked();
				if (fits)
					idPalette[idPaletteSize++] = (ubyte_t)blockId;
			}
			if (fits)
			{
				if (packLog == 4)
				{
					const int_t index = getStorageIndex(x, y, z);
					ubyte_t &low = packedIds[(size_t)(index >> 2)];
					const unsigned lowShift = (unsigned)(index & 3) << 1;
					low = (ubyte_t)((low & ~(3u << lowShift)) | ((slot & 3u) << lowShift));
					ubyte_t &high = packedIds[kPlanarHighOffset + (size_t)(index >> 3)];
					const unsigned bit = 1u << (index & 7);
					high = (ubyte_t)(((slot >> 2) & 1u) ? (high | bit) : (high & ~bit));
				}
				else if (packLog < 3)
				{
					const int lg = packLog;
					const unsigned perByteLog = 3u - (unsigned)lg;
					const int_t index = getStorageIndex(x, y, z);
					ubyte_t &cell = packedIds[(size_t)(index >> perByteLog)];
					const unsigned shift = (unsigned)(index & ((1 << perByteLog) - 1)) << lg;
					const unsigned mask = ((1u << (1u << lg)) - 1u) << shift;
					cell = (ubyte_t)((cell & ~mask) | (slot << shift));
				}
				return;
			}
		}
		unpackIds();
	}
#endif
	blockLSBArray[(size_t)getStorageIndex(x, y, z)] = (byte_t)(blockId & 0xff);
	if (blockId > 255)
	{
		if (blockMSBArray == nullptr)
			createBlockMSBArray();
		blockMSBArray->set(x, y, z, (blockId & 0xf00) >> 8);
	}
	else if (blockMSBArray != nullptr)
	{
		blockMSBArray->set(x, y, z, 0);
	}
}

#if defined(DSI_PLATFORM)
bool ExtendedBlockStorage::sameTickClass(int_t oldId, int_t newId)
{
	return isRandomTickBlock(oldId) == isRandomTickBlock(newId);
}

ubyte_t *ExtendedBlockStorage::plainIdsWithoutMetadata()
{
	if (plainBlockIds() == nullptr || !blockMetadataArray.isUniform() || blockMetadataArray.uniformValue() != 0)
		return nullptr;
	return reinterpret_cast<ubyte_t *>(blockLSBArray.data());
}
#endif

bool ExtendedBlockStorage::getIsEmpty() const
{
	return blockRefCount == 0;
}

bool ExtendedBlockStorage::getNeedsRandomTick() const
{
	return tickRefCount > 0;
}

int_t ExtendedBlockStorage::getYLocation() const
{
	return yBase;
}

void ExtendedBlockStorage::func_48708_d()
{
	dsiNoteBulkWrite();
#if defined(DSI_NTR_BUILD)
	unpackIds();
#endif
	blockRefCount = 0;
	tickRefCount = 0;

#if PLATFORM_FAST_BLOCK_COUNT_SCAN
	if (blockMSBArray == nullptr)
	{
		// Anvil stores X contiguously; avoid coordinate lookups and strided reads.
		for (byte_t &value : blockLSBArray)
		{
			const int_t blockId = value & 0xff;
			if (blockId == 0)
				continue;
			if (blockId < kCurrentBlockRegistrySize && !isKnownBlockId(blockId))
			{
				value = 0;
				continue;
			}
			++blockRefCount;
			if (isRandomTickBlock(blockId))
				++tickRefCount;
		}
		return;
	}
#endif

	for (int_t x = 0; x < 16; ++x)
	{
		for (int_t y = 0; y < 16; ++y)
		{
			for (int_t z = 0; z < 16; ++z)
			{
				int_t blockId = getExtBlockID(x, y, z);
				if (blockId <= 0)
					continue;

				if (blockId < kCurrentBlockRegistrySize && !isKnownBlockId(blockId))
				{
					blockLSBArray[(size_t)getStorageIndex(x, y, z)] = 0;
					if (blockMSBArray != nullptr)
						blockMSBArray->set(x, y, z, 0);
					continue;
				}

				++blockRefCount;
				if (isRandomTickBlock(blockId))
					++tickRefCount;
			}
		}
	}
}

void ExtendedBlockStorage::setBulkBlockCounts(int_t blockCount, int_t randomTickCount)
{
	if (blockCount < 0 || blockCount > BLOCK_COUNT || randomTickCount < 0 || randomTickCount > blockCount)
		throw std::invalid_argument("ExtendedBlockStorage bulk block counts are out of range");
	blockRefCount = blockCount;
	tickRefCount = randomTickCount;
}

void ExtendedBlockStorage::recalculateBlockCounts()
{
#if defined(DSI_NTR_BUILD)
	unpackIds();
#endif
	blockRefCount = 0;
	tickRefCount = 0;

	if (blockMSBArray == nullptr)
	{
		for (byte_t value : blockLSBArray)
		{
			const int_t blockId = value & 0xff;
			if (blockId == 0)
				continue;

			++blockRefCount;
			if (isRandomTickBlock(blockId))
				++tickRefCount;
		}
		return;
	}

	for (int_t x = 0; x < 16; ++x)
	{
		for (int_t y = 0; y < 16; ++y)
		{
			for (int_t z = 0; z < 16; ++z)
			{
				const int_t blockId = getExtBlockID(x, y, z);
				if (blockId == 0)
					continue;

				++blockRefCount;
				if (isRandomTickBlock(blockId))
					++tickRefCount;
			}
		}
	}
}

void ExtendedBlockStorage::func_48711_e()
{
}

int_t ExtendedBlockStorage::func_48700_f() const
{
	return blockRefCount;
}

std::vector<byte_t> &ExtendedBlockStorage::func_48692_g()
{
	dsiNoteBulkWrite();
#if defined(DSI_NTR_BUILD)
	unpackIds(); // the caller may write the bytes
#endif
	return blockLSBArray;
}

const std::vector<byte_t> &ExtendedBlockStorage::func_48692_g() const
{
#if defined(DSI_NTR_BUILD)
	return readBlockIds();
#else
	return blockLSBArray;
#endif
}

#ifdef DSI_PLATFORM
std::size_t ExtendedBlockStorage::blockIdByteCount() const
{
#if defined(DSI_NTR_BUILD)
	if (packLog >= 0)
		return (std::size_t)BLOCK_COUNT;
#endif
	return blockLSBArray.size();
}

void ExtendedBlockStorage::appendBlockIds(std::vector<byte_t> &out) const
{
	const std::size_t pos = out.size();
#if defined(DSI_NTR_BUILD)
	if (packLog >= 0)
	{
		out.resize(pos + (std::size_t)BLOCK_COUNT);
		unpackAll(out.data() + pos);
		return;
	}
#endif
	out.resize(pos + blockLSBArray.size());
	dsiCopyBytes(out.data() + pos, blockLSBArray.data(), blockLSBArray.size());
}
#endif

void ExtendedBlockStorage::func_48715_h()
{
	blockMSBArray.reset();
}

NibbleArray *ExtendedBlockStorage::getBlockMSBArray()
{
	dsiNoteBulkWrite();
	return blockMSBArray.get();
}

const NibbleArray *ExtendedBlockStorage::getBlockMSBArray() const
{
	return blockMSBArray.get();
}

NibbleArray &ExtendedBlockStorage::func_48697_j()
{
	dsiNoteBulkWrite();
	// The caller may work on the bytes themselves.
	blockMetadataArray.materialize();
	return blockMetadataArray;
}

const NibbleArray &ExtendedBlockStorage::func_48697_j() const
{
	return blockMetadataArray;
}

NibbleArray &ExtendedBlockStorage::getBlocklightArray()
{
	dsiNoteLightWrite();
	// The caller may work on the bytes themselves.
	blocklightArray.materialize();
	return blocklightArray;
}

const NibbleArray &ExtendedBlockStorage::getBlocklightArray() const
{
	return blocklightArray;
}

NibbleArray &ExtendedBlockStorage::getSkylightArray()
{
	dsiNoteLightWrite();
	// The caller may work on the bytes themselves.
	skylightArray.materialize();
	return skylightArray;
}

const NibbleArray &ExtendedBlockStorage::getSkylightArray() const
{
	return skylightArray;
}

void ExtendedBlockStorage::setBlockLSBArray(std::vector<byte_t> bytes)
{
	dsiNoteBulkWrite();
#if defined(DSI_NTR_BUILD)
	packedIds.reset();
	setPackLog(-1);
	idPaletteSize = 0;
#endif
	validateBlockArraySize(bytes);
	blockLSBArray = std::move(bytes);
}

void ExtendedBlockStorage::setBlockMSBArray(std::unique_ptr<NibbleArray> array)
{
	dsiNoteBulkWrite();
#if defined(DSI_NTR_BUILD)
	if (array != nullptr)
		unpackIds();
#endif
	if (array != nullptr)
		validateNibbleArraySize(*array);
	blockMSBArray = std::move(array);
}

void ExtendedBlockStorage::setBlockMetadataArray(NibbleArray array)
{
	dsiNoteBulkWrite();
	validateNibbleArraySize(array);
	blockMetadataArray = std::move(array);
}

void ExtendedBlockStorage::setBlocklightArray(NibbleArray array)
{
	dsiNoteLightWrite();
	validateNibbleArraySize(array);
	blocklightArray = std::move(array);
}

void ExtendedBlockStorage::setSkylightArray(NibbleArray array)
{
	dsiNoteLightWrite();
	validateNibbleArraySize(array);
	skylightArray = std::move(array);
}

NibbleArray *ExtendedBlockStorage::createBlockMSBArray()
{
	dsiNoteBulkWrite();
#if defined(DSI_NTR_BUILD)
	unpackIds();
#endif
	blockMSBArray = std::make_unique<NibbleArray>(BLOCK_COUNT, NIBBLE_DEPTH_BITS);
	return blockMSBArray.get();
}

bool ExtendedBlockStorage::isRandomTickBlock(int_t blockId)
{
	return isKnownBlockId(blockId) && Block::tickOnLoad[blockId];
}

bool ExtendedBlockStorage::isKnownBlockId(int_t blockId)
{
	return blockId > 0
		&& blockId < kCurrentBlockRegistrySize
		&& Block::blocksList[blockId] != nullptr;
}

void ExtendedBlockStorage::validateBlockArraySize(const std::vector<byte_t> &bytes)
{
	if (bytes.size() != (size_t)BLOCK_COUNT)
		throw std::invalid_argument("ExtendedBlockStorage block array must contain 4096 entries");
}

void ExtendedBlockStorage::validateNibbleArraySize(const NibbleArray &array)
{
	if (array.data.size() != (size_t)(BLOCK_COUNT >> 1) && !array.isUniform() && !array.isTwoValue())
		throw std::invalid_argument("ExtendedBlockStorage nibble array must contain 2048 bytes");
}
