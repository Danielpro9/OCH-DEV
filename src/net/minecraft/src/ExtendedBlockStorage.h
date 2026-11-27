#pragma once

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
		if (packedIds != nullptr)
			return nullptr; // see packIds(): readers fall back to getExtBlockID()/unpackRow()
#endif
		return blockMSBArray == nullptr ? blockLSBArray.data() : nullptr;
	}
	int_t getExtBlockID(int_t x, int_t y, int_t z) const
	{
#if defined(DSI_NTR_BUILD)
		if (packedIds != nullptr)
		{
			const int_t index = getStorageIndex(x, y, z);
			const unsigned nibble = (packedIds[(size_t)(index >> 1)] >> ((index & 1) << 2)) & 15u;
			return (int_t)idPalette[nibble];
		}
#endif
		int_t blockId = blockLSBArray[(size_t)getStorageIndex(x, y, z)] & 0xff;
		if (blockMSBArray != nullptr)
			blockId |= blockMSBArray->get(x, y, z) << 8;
		return normalizeStoredBlockId(blockId);
	}
	// The id of storage cell `index` ([y << 8 | z << 4 | x]), either form.
	int_t idAtIndex(int_t index) const
	{
		return getExtBlockID(index & 15, index >> 8, (index >> 4) & 15);
	}
	// Whether every id in the section has table[id] set: the 4096 bytes of a
	// plain section, or just the palette of a packed one (a palette may hold an
	// id no cell uses any more, which can only make this answer false).
	bool allIdsIn(const bool table[256]) const;
	void setExtBlockID(int_t x, int_t y, int_t z, int_t blockId);
#if defined(DSI_NTR_BUILD)
	// Plain DS (4 MB): a section of at most 16 distinct block ids (every one the
	// memdiag of log 6bdffa56 saw) keeps them as a 16-entry palette plus 4 bits a
	// block, 2 KB instead of 4 KB. Reads go through getExtBlockID(); writes use the
	// palette while it has room; anything that needs the plain byte array (the
	// non-const func_48692_g(), an id above 255) unpacks the section first.
	bool packIds();
	static unsigned s_packFailures; // sections packIds() self-check refused (memdiag idPackFail)
	bool isPacked() const { return packedIds != nullptr; }
	// Bytes the packed ids hold (0 if not packed).
	size_t packedIdBytes() const { return packedIds != nullptr ? 2048u : 0u; }
	// The 16 ids of row `row` (index y << 4 | z) of a packed section.
	void unpackRow(int_t row, byte_t *dst16) const;
	// Row `row` of a packed section when its 16 cells hold one id: true and
	// that id, from two word loads (no decode). Most rows underground and at
	// the top of the terrain are one id (stone, air).
	bool packedRowUniform(int_t row, int_t &id) const
	{
		const std::uint32_t *w = reinterpret_cast<const std::uint32_t *>(packedIds.get() + (size_t)(row << 3));
		const std::uint32_t a = w[0];
		if (a != w[1] || ((a ^ (a >> 4)) & 0x0F0F0F0Fu) != 0u || ((a ^ (a >> 8)) & 0x00FF00FFu) != 0u ||
			((a ^ (a >> 16)) & 0x0000FFFFu) != 0u)
			return false;
		id = idPalette[a & 15u];
		return true;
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
	}

	bool getIsEmpty() const;
	// Non-air cells (maintained on every set); 4096 for a section with no air.
	int_t getBlockCount() const { return blockRefCount; }
	bool getNeedsRandomTick() const;
	int_t getYLocation() const;

	void setExtSkylightValue(int_t x, int_t y, int_t z, int_t value)
	{
		skylightArray.set(x, y, z, value);
	}
	int_t getExtSkylightValue(int_t x, int_t y, int_t z) const
	{
		return skylightArray.get(x, y, z);
	}

	void setExtBlocklightValue(int_t x, int_t y, int_t z, int_t value)
	{
		blocklightArray.set(x, y, z, value);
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

	void setBlockLSBArray(std::vector<byte_t> bytes);
	void setBlockMSBArray(std::unique_ptr<NibbleArray> array);
	void setBlockMetadataArray(NibbleArray array);
	void setBlocklightArray(NibbleArray array);
	void setSkylightArray(NibbleArray array);
	NibbleArray *createBlockMSBArray();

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
	std::unique_ptr<ubyte_t[]> packedIds; // 2048 bytes when packed (blockLSBArray is then empty); UNSIGNED: byte_t is int8_t and >> 4 on it goes negative
	ubyte_t idPalette[16] = {};
	ubyte_t idPaletteSize = 0;
#endif
	std::unique_ptr<NibbleArray> blockMSBArray;
	NibbleArray blockMetadataArray;
	NibbleArray blocklightArray;
	NibbleArray skylightArray;
};
