#include "ExtendedBlockStorage.h"

#include <cstring>
#include <stdexcept>
#include <utility>

#include "Block.h"
#include "platform/PlatformTuning.h"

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
}

int_t ExtendedBlockStorage::compactNibbleArrays()
{
	int_t uniform = 0;
	uniform += blockMetadataArray.compact() ? 1 : 0;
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
	if (packedIds != nullptr)
	{
		for (unsigned k = 0; k < idPaletteSize; ++k)
			if (!table[idPalette[k]])
				return false;
		return true;
	}
#endif
	if (const byte_t *ids = plainBlockIds())
	{
		for (int_t i = 0; i < BLOCK_COUNT; ++i)
			if (!table[static_cast<ubyte_t>(ids[i])])
				return false;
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

bool ExtendedBlockStorage::packIds()
{
	if (packedIds != nullptr || blockMSBArray != nullptr || blockLSBArray.size() != (size_t)BLOCK_COUNT)
		return false;
	ubyte_t palette[16];
	unsigned count = 0;
	ubyte_t slotOf[256];
	std::memset(slotOf, 0xff, sizeof(slotOf));
	// byte_t is int8_t: every id goes through ubyte_t before it indexes anything.
	const ubyte_t *ids = reinterpret_cast<const ubyte_t *>(blockLSBArray.data());
	for (int_t i = 0; i < BLOCK_COUNT; ++i)
	{
		const ubyte_t id = ids[i];
		if (slotOf[id] == 0xff)
		{
			if (count == 16)
				return false;
			slotOf[id] = (ubyte_t)count;
			palette[count++] = id;
		}
	}
	// 2 KB, or leave the section as it is.
	std::unique_ptr<ubyte_t[]> packed(new (std::nothrow) ubyte_t[BLOCK_COUNT / 2]);
	if (!packed)
		return false;
	for (int_t i = 0; i < BLOCK_COUNT; i += 2)
		packed[(size_t)(i >> 1)] = (ubyte_t)(slotOf[ids[i]] | (slotOf[ids[i + 1]] << 4));
	std::memcpy(idPalette, palette, count);
	for (unsigned k = count; k < 16; ++k)
		idPalette[k] = 0;
	idPaletteSize = (ubyte_t)count;
	packedIds = std::move(packed);
	// Self-check before the plain bytes are let go: every row through unpackRow() and a
	// stride of cells through getExtBlockID() must read back what was packed. A section
	// that does not stays plain (and the failures are counted for the memdiag line).
	bool ok = true;
	byte_t row[16];
	for (int_t r = 0; r < BLOCK_COUNT / 16 && ok; ++r)
	{
		unpackRow(r, row);
		ok = std::memcmp(row, blockLSBArray.data() + (size_t)r * 16u, 16u) == 0;
	}
	for (int_t i = 0; i < BLOCK_COUNT && ok; i += 7)
		ok = getExtBlockID(i & 15, i >> 8, (i >> 4) & 15) == (int_t)ids[i];
	if (!ok)
	{
		packedIds.reset();
		idPaletteSize = 0;
		++s_packFailures;
		return false;
	}
	std::vector<byte_t>().swap(blockLSBArray);
	return true;
}

void ExtendedBlockStorage::unpackIds()
{
	if (packedIds == nullptr)
		return;
	std::vector<byte_t> plain((size_t)BLOCK_COUNT);
	for (int_t i = 0; i < BLOCK_COUNT; ++i)
		plain[(size_t)i] = (byte_t)idPalette[(packedIds[(size_t)(i >> 1)] >> ((i & 1) << 2)) & 15u];
	blockLSBArray = std::move(plain);
	packedIds.reset();
	idPaletteSize = 0;
}

void ExtendedBlockStorage::unpackRow(int_t row, byte_t *dst16) const
{
	const ubyte_t *src = packedIds.get() + (size_t)(row << 3);
	for (int_t k = 0; k < 8; ++k)
	{
		const unsigned b = src[k]; // unsigned: a signed byte >> 4 indexed the palette negatively
		dst16[k * 2] = (byte_t)idPalette[b & 15u];
		dst16[k * 2 + 1] = (byte_t)idPalette[(b >> 4) & 15u];
	}
}

const std::vector<byte_t> &ExtendedBlockStorage::readBlockIds() const
{
	if (packedIds == nullptr)
		return blockLSBArray;
	static std::vector<byte_t> s_scratch;
	if (s_scratch.size() != (size_t)BLOCK_COUNT)
		s_scratch.assign((size_t)BLOCK_COUNT, 0);
	for (int_t i = 0; i < BLOCK_COUNT; ++i)
		s_scratch[(size_t)i] = (byte_t)idPalette[(packedIds[(size_t)(i >> 1)] >> ((i & 1) << 2)) & 15u];
	return s_scratch;
}
#endif

void ExtendedBlockStorage::setExtBlockID(int_t x, int_t y, int_t z, int_t blockId)
{
	blockId = normalizeStoredBlockId(blockId);
	int_t oldBlockId = getExtBlockID(x, y, z);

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
	if (packedIds != nullptr)
	{
		// A packed section takes the write into its palette while there is room.
		if (blockId <= 255)
		{
			unsigned slot = 0;
			while (slot < idPaletteSize && idPalette[slot] != (ubyte_t)blockId)
				++slot;
			if (slot == idPaletteSize && idPaletteSize < 16)
				idPalette[idPaletteSize++] = (ubyte_t)blockId;
			if (slot < idPaletteSize)
			{
				const int_t index = getStorageIndex(x, y, z);
				ubyte_t &cell = packedIds[(size_t)(index >> 1)];
				const unsigned shift = (index & 1) << 2;
				cell = (ubyte_t)((cell & ~(15u << shift)) | (slot << shift));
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

void ExtendedBlockStorage::func_48715_h()
{
	blockMSBArray.reset();
}

NibbleArray *ExtendedBlockStorage::getBlockMSBArray()
{
	return blockMSBArray.get();
}

const NibbleArray *ExtendedBlockStorage::getBlockMSBArray() const
{
	return blockMSBArray.get();
}

NibbleArray &ExtendedBlockStorage::func_48697_j()
{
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
#if defined(DSI_NTR_BUILD)
	packedIds.reset();
	idPaletteSize = 0;
#endif
	validateBlockArraySize(bytes);
	blockLSBArray = std::move(bytes);
}

void ExtendedBlockStorage::setBlockMSBArray(std::unique_ptr<NibbleArray> array)
{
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
	validateNibbleArraySize(array);
	blockMetadataArray = std::move(array);
}

void ExtendedBlockStorage::setBlocklightArray(NibbleArray array)
{
	validateNibbleArraySize(array);
	blocklightArray = std::move(array);
}

void ExtendedBlockStorage::setSkylightArray(NibbleArray array)
{
	validateNibbleArraySize(array);
	skylightArray = std::move(array);
}

NibbleArray *ExtendedBlockStorage::createBlockMSBArray()
{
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
	if (array.data.size() != (size_t)(BLOCK_COUNT >> 1) && !array.isUniform())
		throw std::invalid_argument("ExtendedBlockStorage nibble array must contain 2048 bytes");
}
