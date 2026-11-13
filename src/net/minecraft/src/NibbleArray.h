#pragma once

#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "java/Type.h"

// net.minecraft.src.NibbleArray
class NibbleArray
{
public:
	// Beta 1.7.3 storage keeps Y as the least-significant coordinate. Existing
	// Chunk callers use getNibble()/setNibble(), which retain that layout.
	explicit NibbleArray(int_t size)
		: data((size_t)(size >> 1), 0)
		, depthBits(4)
		, depthBitsPlusFour(8)
		, byteCount((std::uint32_t)(size >> 1))
	{
	}

	// Every nibble `value`, with no bytes held (see isUniform()).
	static NibbleArray uniform(int_t size, int_t depthBitsIn, int_t value)
	{
		NibbleArray array(std::vector<byte_t>(), depthBitsIn);
		array.byteCount = (std::uint32_t)(size >> 1);
		array.uniformByte = (byte_t)((value & 15) * 0x11);
		return array;
	}

	explicit NibbleArray(std::vector<byte_t> bytes)
		: data(std::move(bytes))
		, depthBits(4)
		, depthBitsPlusFour(8)
		, byteCount((std::uint32_t)data.size())
	{
	}

	// Minecraft 1.2.5 section storage uses a configurable depth-bit layout.
	NibbleArray(int_t size, int_t depthBitsIn)
		: data((size_t)(size >> 1), 0)
		, depthBits(depthBitsIn)
		, depthBitsPlusFour(depthBitsIn + 4)
		, byteCount((std::uint32_t)(size >> 1))
	{
	}

	NibbleArray(std::vector<byte_t> bytes, int_t depthBitsIn)
		: data(std::move(bytes))
		, depthBits(depthBitsIn)
		, depthBitsPlusFour(depthBitsIn + 4)
		, byteCount((std::uint32_t)data.size())
	{
	}

	// A uniform array holds no bytes (data is empty): every nibble is the low
	// nibble of uniformByte. Most section arrays are -- block light 0 in all of
	// them above ground, sky light 0 underground and 15 in the open air,
	// metadata 0 in stone, dirt and air: 2 KB each of RAM, more than half of a
	// chunk's (emulated overworld: 45 of 45 block-light arrays, 36 sky light,
	// 37 metadata). Reads see the value, the first write of another value
	// gives the array its bytes. Code that works on the bytes themselves goes
	// through ExtendedBlockStorage's non-const accessors, which do that first.
	bool isUniform() const { return data.empty() && byteCount != 0; }
	int_t uniformValue() const { return uniformByte & 15; }
	// Gives a uniform array its bytes (all its value).
	void materialize()
	{
		if (data.empty() && byteCount != 0)
			data.assign((size_t)byteCount, uniformByte);
	}
	// Lets go of the bytes when every nibble is the same. True when uniform.
	bool compact()
	{
		if (data.empty())
			return byteCount != 0;
		if (data.size() != (size_t)byteCount || (byteCount & 3u) != 0u)
			return false;
		const byte_t first = data[0];
		if (((unsigned char)first >> 4) != ((unsigned char)first & 15u))
			return false;
		std::uint32_t word;
		std::memcpy(&word, data.data(), 4);
		const std::uint32_t *words = reinterpret_cast<const std::uint32_t *>(data.data());
		if ((reinterpret_cast<std::uintptr_t>(words) & 3u) != 0u)
		{
			for (byte_t b : data)
				if (b != first)
					return false;
		}
		else
		{
			for (std::uint32_t i = 0, n = byteCount >> 2; i < n; ++i)
				if (words[i] != word)
					return false;
		}
		uniformByte = first;
		std::vector<byte_t>().swap(data);
		return true;
	}
	// The bytes as stored (all of them, also when uniform), for writing out.
	const std::vector<byte_t> &bytes(std::vector<byte_t> &scratch) const
	{
		if (!data.empty() || byteCount == 0)
			return data;
		scratch.assign((size_t)byteCount, uniformByte);
		return scratch;
	}

	int_t getNibble(int_t i, int_t j, int_t k) const
	{
		if (data.empty())
			return uniformByte & 15;
		int_t l = i << 11 | k << 7 | j;
		int_t i1 = l >> 1;
		int_t j1 = l & 1;
		if (j1 == 0)
			return data[(size_t)i1] & 0xf;
		else
			return (data[(size_t)i1] >> 4) & 0xf;
	}

	void setNibble(int_t i, int_t j, int_t k, int_t l)
	{
		if (data.empty())
		{
			if ((l & 15) == (uniformByte & 15))
				return;
			materialize();
		}
		int_t i1 = i << 11 | k << 7 | j;
		int_t j1 = i1 >> 1;
		int_t k1 = i1 & 1;
		if (k1 == 0)
			data[(size_t)j1] = (byte_t)(data[(size_t)j1] & 0xf0 | l & 0xf);
		else
			data[(size_t)j1] = (byte_t)(data[(size_t)j1] & 0xf | (l & 0xf) << 4);
	}

	int_t get(int_t x, int_t y, int_t z) const
	{
		if (data.empty())
			return uniformByte & 15;
		int_t index = y << depthBitsPlusFour | z << depthBits | x;
		int_t byteIndex = index >> 1;
		int_t nibbleIndex = index & 1;
		return nibbleIndex == 0
			? data[(size_t)byteIndex] & 0xf
			: (data[(size_t)byteIndex] >> 4) & 0xf;
	}

	void set(int_t x, int_t y, int_t z, int_t value)
	{
		if (data.empty())
		{
			if ((value & 15) == (uniformByte & 15))
				return;
			materialize();
		}
		int_t index = y << depthBitsPlusFour | z << depthBits | x;
		int_t byteIndex = index >> 1;
		int_t nibbleIndex = index & 1;
		if (nibbleIndex == 0)
			data[(size_t)byteIndex] = (byte_t)(data[(size_t)byteIndex] & 0xf0 | value & 0xf);
		else
			data[(size_t)byteIndex] = (byte_t)(data[(size_t)byteIndex] & 0xf | (value & 0xf) << 4);
	}

	bool isValid() const { return true; }

	std::vector<byte_t> data;

private:
	int_t depthBits;
	int_t depthBitsPlusFour;
	std::uint32_t byteCount = 0; // the size the bytes have when held
	byte_t uniformByte = 0;      // both nibbles the value, while data is empty
};
