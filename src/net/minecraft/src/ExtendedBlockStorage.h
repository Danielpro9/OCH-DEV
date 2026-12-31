#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "java/Type.h"
#include "NibbleArray.h"

// net.minecraft.src.ExtendedBlockStorage
class ExtendedBlockStorage
{
public:
	static constexpr int_t BLOCK_COUNT = 16 * 16 * 16;
	static constexpr int_t NIBBLE_DEPTH_BITS = 4;

	explicit ExtendedBlockStorage(int_t yBase);
	ExtendedBlockStorage(int_t yBase, std::vector<byte_t> blockLSB,
		std::unique_ptr<NibbleArray> blockMSB, NibbleArray metadata,
		NibbleArray blocklight, NibbleArray skylight);

	// The per-block readers and light writers are inline: lighting jobs,
	// collision and mesh building call them for every cell they touch, and as
	// out-of-line functions each was a call around a single nibble or byte load.
	// The id bytes, indexed [y << 8 | z << 4 | x], when every id fits in one
	// byte (no MSB nibbles), so that getExtBlockID() is just that byte; null
	// otherwise. For readers that walk many cells of one section.
	const byte_t *plainBlockIds() const
	{
#if defined(DSI_NTR_BUILD)
		if (packLog >= 0)
			return nullptr; // see packIds(): readers fall back to getExtBlockID()/unpackRow()
#endif
		return blockMSBArray == nullptr ? blockLSBArray.data() : nullptr;
	}
	int_t getExtBlockID(int_t x, int_t y, int_t z) const
	{
#if defined(DSI_NTR_BUILD)
		if (packLog >= 0)
			return packedIdAtHot(getStorageIndex(x, y, z));
#endif
		int_t blockId = blockLSBArray[(size_t)getStorageIndex(x, y, z)] & 0xff;
		if (blockMSBArray != nullptr)
			blockId |= blockMSBArray->get(x, y, z) << 8;
		return normalizeStoredBlockId(blockId);
	}
	// The 16 ids at (x, y, z = 0..15), clamped to 0..254 -- what the section
	// mesher's slab stores for its x-border cells, decoded in one loop with
	// the packed layout's shifts and masks read once instead of per cell.
	void idColumnZ(int_t x, int_t y, std::uint8_t out[16]) const
	{
#if defined(DSI_NTR_BUILD)
		if (packLog >= 0)
		{
			const ubyte_t *const read = packedRead;
			const unsigned div = packDiv, cellMask = packCellMask, shift = packShift, valMask = packValMask;
			const ubyte_t *const high = packHigh;
			unsigned index = (unsigned)(y << 8 | x);
			for (int_t z = 0; z < 16; ++z, index += 16u)
			{
				unsigned slot = ((unsigned)read[index >> div] >> ((index & cellMask) << shift)) & valMask;
				if (high != nullptr)
					slot |= (((unsigned)high[index >> 3] >> (index & 7u)) & 1u) << 2;
				const unsigned id = idPalette[slot];
				out[z] = (std::uint8_t)(id > 254u ? 254u : id);
			}
			return;
		}
#endif
		for (int_t z = 0; z < 16; ++z)
		{
			const int_t v = getExtBlockID(x, y, z);
			out[z] = (std::uint8_t)(v < 0 ? 0 : (v > 254 ? 254 : v));
		}
	}
	// Cells (x, y0 .. y0 + n - 1, z) of this section (y0 + n <= 16) as
	// getExtBlockID() | getExtBlockMetadata() << 12, with the packed layout's
	// fields read once: along y every step is the same bit of a byte
	// 256 >> packDiv further on (0 for one id, which reads its zero byte).
	void cellsAlongY(int_t x, int_t y0, int_t z, int_t n, std::uint16_t *out) const
	{
		const unsigned index0 = (unsigned)(y0 << 8 | z << 4 | x);
#if defined(DSI_NTR_BUILD)
		if (packLog >= 0)
		{
			const ubyte_t *const read = packedRead + (index0 >> packDiv);
			const unsigned step = 256u >> packDiv;
			const unsigned bit = (index0 & packCellMask) << packShift;
			const unsigned valMask = packValMask;
			if (packHigh == nullptr)
			{
				for (int_t i = 0; i < n; ++i)
					out[i] = (std::uint16_t)idPalette[((unsigned)read[(unsigned)i * step] >> bit) & valMask];
			}
			else
			{
				const ubyte_t *const high = packHigh + (index0 >> 3);
				const unsigned highBit = index0 & 7u;
				for (int_t i = 0; i < n; ++i)
				{
					const unsigned slot = (((unsigned)read[(unsigned)i * step] >> bit) & valMask) |
						((((unsigned)high[(unsigned)i * 32u] >> highBit) & 1u) << 2);
					out[i] = (std::uint16_t)idPalette[slot];
				}
			}
		}
		else
#endif
		if (blockMSBArray == nullptr)
		{
			const byte_t *const ids = blockLSBArray.data() + index0;
			for (int_t i = 0; i < n; ++i)
				out[i] = (std::uint16_t)(std::uint8_t)ids[(unsigned)i * 256u];
		}
		else
		{
			for (int_t i = 0; i < n; ++i)
				out[i] = (std::uint16_t)getExtBlockID(x, y0 + i, z);
		}
		blockMetadataArray.orColumnY(x, y0, z, n, out, 12);
	}
	// The id of storage cell `index` ([y << 8 | z << 4 | x]), either form.
	int_t idAtIndex(int_t index) const
	{
		return getExtBlockID(index & 15, index >> 8, (index >> 4) & 15);
	}
	// idAtIndex() decoded in the caller, for the flood fills' reads of
	// thousands of cells of a few sections: there getExtBlockID() was a
	// call, and on the DS a second one to packedIdAtHot().
	__attribute__((always_inline)) int_t idAtIndexInline(int_t index) const
	{
#if defined(DSI_NTR_BUILD)
		if (packLog >= 0)
		{
			// packedSlotAt(), which -Os keeps out of line.
			const unsigned i = (unsigned)index;
			unsigned slot = ((unsigned)packedRead[i >> packDiv] >> ((i & packCellMask) << packShift)) & packValMask;
			if (packHigh != nullptr)
				slot |= (((unsigned)packHigh[i >> 3] >> (i & 7u)) & 1u) << 2;
			return idPalette[slot];
		}
#endif
		int_t blockId = blockLSBArray[(size_t)index] & 0xff;
		if (blockMSBArray != nullptr)
			blockId |= blockMSBArray->get(index & 15, index >> 8, (index >> 4) & 15) << 8;
		return normalizeStoredBlockId(blockId);
	}
	// Whether every id in the section has table[id] set: the 4096 bytes of a
	// plain section, or just the palette of a packed one (a palette may hold an
	// id no cell uses any more, which can only make this answer false).
	bool allIdsIn(const bool table[256]) const;
	void setExtBlockID(int_t x, int_t y, int_t z, int_t blockId);
	// setExtBlockID() for a caller that has just read the cell:
	// oldBlockId must be getExtBlockID(x, y, z). The read inside the
	// setter was a second packed decode of the same cell for every block a
	// structure or a player places.
	void setExtBlockIDFrom(int_t x, int_t y, int_t z, int_t blockId, int_t oldBlockId);
#if defined(DSI_PLATFORM)
	// Whether a write of newId over oldId (neither of them air) leaves the
	// counts of blocks and of randomly ticking blocks as they are.
	static bool sameTickClass(int_t oldId, int_t newId);
	// The plain ids, for writes that keep the counts (sameTickClass()) and the
	// metadata at 0; null unless every id is a byte and every metadata is 0.
	// The caller notes the writes (dsiNoteWrite()).
	ubyte_t *plainIdsWithoutMetadata();
#endif
#if defined(DSI_NTR_BUILD)
	// Plain DS (4 MB): a section of at most 16 distinct block ids keeps them as
	// a palette plus 0, 1, 2 or 4 bits a block -- as few as the palette needs:
	// one id (solid stone, a layer of water) 0 bytes, two ids 512, three or
	// four 1 KB, up to sixteen 2 KB, instead of 4 KB. Reads go through
	// getExtBlockID(); writes use the palette, widening the cells when it
	// fills; anything that needs the plain byte array (the non-const
	// func_48692_g(), an id above 255, a 17th id) unpacks the section first.
	bool packIds();
	static unsigned s_packFailures; // sections packIds() self-check refused (memdiag idPackFail)
	bool isPacked() const { return packLog >= 0; }
	// Whether a packed section's palette holds an id with table[id] > 0 (an id
	// no cell uses any more can only make this true).
	bool paletteHasPositive(const int_t table[256]) const
	{
		for (unsigned k = 0; k < idPaletteSize; ++k)
			if (table[idPalette[k]] > 0)
				return true;
		return false;
	}
	// Bytes the packed ids hold (0 if not packed, or one id).
	size_t packedIdBytes() const
	{
		return packLog == 4 ? (size_t)(BLOCK_COUNT * 3 / 8) : packLog >= 0 && packLog < 3 ? (size_t)(BLOCK_COUNT >> (3 - packLog)) : 0u;
	}
	// The 16 ids of row `row` (index y << 4 | z) of a packed section.
	void unpackRow(int_t row, byte_t *dst16) const;
	// All BLOCK_COUNT ids of a packed section, in order (dst at any alignment;
	// only dst .. dst + BLOCK_COUNT - 1 are written).
	void unpackAll(byte_t *dst) const;
	// Row `row` of a packed section when its 16 cells hold one id: true and
	// that id, from at most two word loads (no decode). Most rows underground
	// and at the top of the terrain are one id (stone, air).
	bool packedRowUniform(int_t row, int_t &id) const
	{
		switch (packLog)
		{
		case 3:
			id = idPalette[0];
			return true;
		case 2:
		{
			const std::uint32_t *w = reinterpret_cast<const std::uint32_t *>(packedIds.get() + (size_t)(row << 3));
			const std::uint32_t a = w[0];
			if (a != w[1] || a != (a & 15u) * 0x11111111u)
				return false;
			id = idPalette[a & 15u];
			return true;
		}
		case 1:
		{
			const std::uint32_t a = *reinterpret_cast<const std::uint32_t *>(packedIds.get() + (size_t)(row << 2));
			if (a != (a & 3u) * 0x55555555u)
				return false;
			id = idPalette[a & 3u];
			return true;
		}
		case 4:
		{
			const std::uint32_t a = *reinterpret_cast<const std::uint32_t *>(packedIds.get() + (size_t)(row << 2));
			const std::uint16_t h = *reinterpret_cast<const std::uint16_t *>(packedIds.get() + kPlanarHighOffset + (size_t)(row << 1));
			if (a != (a & 3u) * 0x55555555u || (h != 0 && h != 0xFFFFu))
				return false;
			id = idPalette[(a & 3u) | ((h & 1u) << 2)];
			return true;
		}
		default:
		{
			const std::uint16_t a = *reinterpret_cast<const std::uint16_t *>(packedIds.get() + (size_t)(row << 1));
			if (a != 0 && a != 0xFFFFu)
				return false;
			id = idPalette[a & 1u];
			return true;
		}
		}
	}
	// The plain array for reading: the section's own, or a scratch decoded from
	// the packed form (valid until the next call, one section at a time).
	const std::vector<byte_t> &readBlockIds() const;
	void unpackIds();
#endif

	int_t getExtBlockMetadata(int_t x, int_t y, int_t z) const
	{
		return blockMetadataArray.get(x, y, z);
	}
	void setExtBlockMetadata(int_t x, int_t y, int_t z, int_t metadata)
	{
		blockMetadataArray.set(x, y, z, metadata);
		dsiNoteWrite(x, y, z);
	}

	bool getIsEmpty() const;
	// Non-air cells (maintained on every set); 4096 for a section with no air.
	int_t getBlockCount() const { return blockRefCount; }
	bool getNeedsRandomTick() const;
	int_t getYLocation() const;

	void setExtSkylightValue(int_t x, int_t y, int_t z, int_t value)
	{
		skylightArray.set(x, y, z, value);
		dsiNoteLightWrite();
	}
	int_t getExtSkylightValue(int_t x, int_t y, int_t z) const
	{
		return skylightArray.get(x, y, z);
	}

	void setExtBlocklightValue(int_t x, int_t y, int_t z, int_t value)
	{
		blocklightArray.set(x, y, z, value);
		dsiNoteLightWrite();
	}
	int_t getExtBlocklightValue(int_t x, int_t y, int_t z) const
	{
		return blocklightArray.get(x, y, z);
	}

	void func_48708_d();
	void recalculateBlockCounts();
	void setBulkBlockCounts(int_t blockCount, int_t randomTickCount);
	void func_48711_e();
	int_t func_48700_f() const;

	std::vector<byte_t> &func_48692_g();
	const std::vector<byte_t> &func_48692_g() const;
#ifdef DSI_PLATFORM
	// The const func_48692_g()'s bytes, appended to `out` in place (a packed
	// section decoded straight into it): what the chunk save writes.
	std::size_t blockIdByteCount() const;
	void appendBlockIds(std::vector<byte_t> &out) const;
#endif
	void func_48715_h();

	NibbleArray *getBlockMSBArray();
	const NibbleArray *getBlockMSBArray() const;
	NibbleArray &func_48697_j();
	const NibbleArray &func_48697_j() const;
	NibbleArray &getBlocklightArray();
	const NibbleArray &getBlocklightArray() const;
	NibbleArray &getSkylightArray();
	const NibbleArray &getSkylightArray() const;

	// Metadata, block light and sky light arrays whose every nibble is the
	// same give up their bytes (NibbleArray::compact()). Returns how many of
	// the three are uniform now. The non-const array accessors below give
	// them their bytes back.
	int_t compactNibbleArrays();
	// The arrays without giving them bytes (for reading and saving).
	const NibbleArray &metadataNibbles() const { return blockMetadataArray; }
	const NibbleArray &blocklightNibbles() const { return blocklightArray; }
	const NibbleArray &skylightNibbles() const { return skylightArray; }
	// The light nibbles' bytes, indexed as getStorageIndex() >> 1 (low nibble
	// even), while the array holds them (null while uniform or two-value).
	// Writes through it are what setExt*lightValue() does to held bytes, less
	// dsiNoteWrite(): the caller notes them. For flood fills.
	byte_t *heldLightBytes(bool sky)
	{
		NibbleArray &array = sky ? skylightArray : blocklightArray;
		return array.data.empty() ? nullptr : array.data.data();
	}
	const byte_t *heldLightBytes(bool sky) const
	{
		const NibbleArray &array = sky ? skylightArray : blocklightArray;
		return array.data.empty() ? nullptr : array.data.data();
	}

	void setBlockLSBArray(std::vector<byte_t> bytes);
	void setBlockMSBArray(std::unique_ptr<NibbleArray> array);
	void setBlockMetadataArray(NibbleArray array);
	void setBlocklightArray(NibbleArray array);
	void setSkylightArray(NibbleArray array);
	NibbleArray *createBlockMSBArray();

	// Which section this is (unique for the program's run, never reused like an
	// address) and how many times its ids, metadata or light were written --
	// bumped by every setter and every accessor that hands out a writable
	// array. Together: "is this section still exactly what it was", for the
	// mesher's skip of rebuilds whose inputs did not change (WorldRendererDsi.cpp).
	std::uint32_t dsiUid;
	std::uint32_t dsiWriteSerial = 0;
	// The same, less the writes of light: bumped by every write that may
	// change an id or a metadata value. The mesher's digest takes the light
	// by its values instead (a flood fill darkens cells and fills them back
	// to the same levels, and each light change marks a box around it), so
	// a rebuild that would make the same mesh is seen as one.
	std::uint32_t dsiBlockSerial = 0;
	void dsiNoteWrite(int_t, int_t, int_t)
	{
		// One counter: the per-plane ones cost ~20% of the skylight pass and
		// a flood fill's writes, for skips real-hardware logs never saw.
		++dsiWriteSerial;
		++dsiBlockSerial;
	}
	void dsiNoteBulkWrite()
	{
		++dsiWriteSerial;
		++dsiBlockSerial;
	}
	// A write of sky or block light only.
	void dsiNoteLightWrite()
	{
		++dsiWriteSerial;
	}

private:
	static int_t getStorageIndex(int_t x, int_t y, int_t z)
	{
		return y << 8 | z << 4 | x;
	}
	// Console builds keep a 256-entry block registry (Block::BLOCK_REGISTRY_SIZE)
	// and drop stored ids outside it, matching the check in the .cpp before the
	// readers moved here.
	static int_t normalizeStoredBlockId(int_t blockId)
	{
#if defined(PS2_PLATFORM) || defined(WII_PLATFORM) || defined(DSI_PLATFORM)
		if (blockId < 0 || blockId >= 256)
			return 0;
#endif
		return blockId;
	}
	static bool isRandomTickBlock(int_t blockId);
	static bool isKnownBlockId(int_t blockId);
	static void validateBlockArraySize(const std::vector<byte_t> &bytes);
	static void validateNibbleArraySize(const NibbleArray &array);

	int_t yBase;
	int_t blockRefCount;
	int_t tickRefCount;
	std::vector<byte_t> blockLSBArray;
#if defined(DSI_NTR_BUILD)
	// Packed cells: BLOCK_COUNT << packLog >> 3 bytes (null for packLog 3);
	// blockLSBArray is then empty. UNSIGNED: byte_t is int8_t and >> on it
	// goes negative.
	std::unique_ptr<ubyte_t[]> packedIds;
	// Word-aligned (it already was) for paletteSlotOf()'s word reads.
	alignas(4) ubyte_t idPalette[16] = {};
	ubyte_t idPaletteSize = 0;
	// The first slot below idPaletteSize holding id, else idPaletteSize: four
	// palette bytes a step (a zero byte of palette ^ id is a match; the
	// lowest byte the test flags is always a true zero) instead of one.
	unsigned paletteSlotOf(unsigned id) const
	{
		// Word loads of the (aligned) palette; may_alias keeps them legal
		// reads of the byte array. A memcpy() per word was a library call
		// with a byte loop on the DS.
		typedef std::uint32_t __attribute__((may_alias, aligned(4))) PaletteWord;
		const PaletteWord *const words = reinterpret_cast<const PaletteWord *>(idPalette);
		const unsigned n = idPaletteSize;
		const std::uint32_t pattern = id * 0x01010101u;
		for (unsigned w = 0; w * 4u < n; ++w)
		{
			const std::uint32_t v = words[w] ^ pattern;
			const std::uint32_t zero = (v - 0x01010101u) & ~v & 0x80808080u;
			if (zero != 0u)
			{
				const unsigned slot = w * 4u + ((unsigned)__builtin_ctz(zero) >> 3);
				return slot < n ? slot : n;
			}
		}
		return n;
	}
	// -1 plain; 0, 1, 2: log2 of the bits a cell (1, 2, 4); 3: one id, no cells;
	// 4: three bits a cell (5-8 ids, the commonest sections) as two planes --
	// the low two bits laid out as packLog 1 (1 KB), then the third bit as
	// packLog 0 (512 B): 1.5 KB instead of 2, still read with shifts.
	signed char packLog = -1;
	static constexpr size_t kPlanarHighOffset = (size_t)(BLOCK_COUNT >> 2);
	// Decode without a branch on the width: byte index >> packDiv, cell
	// (index & packCellMask) << packLog, value & packValMask. One id
	// (packLog 3): packDiv 12 / masks 0 read palette[0] through a zero byte.
	const ubyte_t *packedRead = nullptr;
	const ubyte_t *packHigh = nullptr; // packLog 4: the third-bit plane
	ubyte_t packDiv = 0, packCellMask = 0, packValMask = 0, packShift = 0;
	static const ubyte_t s_zeroCell[1];
	void setPackLog(int lg)
	{
		packLog = (signed char)lg;
		packHigh = nullptr;
		if (lg < 0)
		{
			packedRead = nullptr;
			return;
		}
		if (lg == 3)
		{
			packedRead = s_zeroCell;
			packDiv = 12;
			packCellMask = 0;
			packValMask = 0;
			packShift = 0;
			return;
		}
		const int plane = lg == 4 ? 1 : lg; // the low plane of packLog 4 is a packLog 1 array
		packedRead = packedIds.get();
		packDiv = (ubyte_t)(3 - plane);
		packCellMask = (ubyte_t)((1 << (3 - plane)) - 1);
		packValMask = (ubyte_t)((1u << (1u << plane)) - 1u);
		packShift = (ubyte_t)plane;
		if (lg == 4)
			packHigh = packedIds.get() + kPlanarHighOffset;
	}
	// The palette slot of cell `index` of a packed section.
	unsigned packedSlotAt(int_t index) const
	{
		unsigned slot = ((unsigned)packedRead[(unsigned)index >> packDiv] >> (((unsigned)index & packCellMask) << packShift)) & packValMask;
		if (packHigh != nullptr)
			slot |= (((unsigned)packHigh[(unsigned)index >> 3] >> ((unsigned)index & 7u)) & 1u) << 2;
		return slot;
	}
	int_t packedIdAt(int_t index) const
	{
		return idPalette[packedSlotAt(index)];
	}
	// packedIdAt() as ARM in ITCM (ExtendedBlockStorage.cpp), what
	// getExtBlockID() calls for a packed section: lighting, collision,
	// population and the mesher's border reads. The inline decode was
	// emitted once, as Thumb in main RAM (~38 instructions with the call),
	// and called from ARM and Thumb code alike. noinline: without it LTO
	// put the decode back into that Thumb copy (getExtBlockID().part.0 in
	// main RAM, 42 Thumb instructions; 1.8% of all samples in emulator U23e).
	__attribute__((noinline)) int_t packedIdAtHot(int_t index) const;
	bool widenPacked();
#endif
	std::unique_ptr<NibbleArray> blockMSBArray;
	NibbleArray blockMetadataArray;
	NibbleArray blocklightArray;
	NibbleArray skylightArray;
};
