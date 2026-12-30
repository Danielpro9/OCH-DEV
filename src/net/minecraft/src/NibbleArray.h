#pragma once

#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "java/Type.h"
#ifdef DSI_PLATFORM
#include "dsi/system/DsiCopyBytes.h"
#endif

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
	bool isUniform() const { return data.empty() && byteCount != 0 && twoBits.empty(); }
	int_t uniformValue() const { return uniformByte & 15; }
	// Two-value mode (compactTwoValues()): no bytes either, one bit a nibble
	// in twoBits -- clear for the low nibble of uniformByte, set for
	// secondValue. Metadata sections are mostly two values (stone 0 and a
	// few grass/flower/leaf states): 512 bytes instead of 2 KB.
	bool isTwoValue() const { return !twoBits.empty(); }
	// Gives a uniform or two-value array its bytes.
	void materialize()
	{
		if (!data.empty() || byteCount == 0)
			return;
		if (twoBits.empty())
		{
			data.assign((size_t)byteCount, uniformByte);
			return;
		}
		expandTwoValues(data);
		std::vector<std::uint8_t>().swap(twoBits);
	}
	// Two values exactly (and not uniform): keeps one bit a nibble instead of
	// the bytes. True when it did.
	bool compactTwoValues()
	{
		if (data.empty() || data.size() != (size_t)byteCount)
			return false;
		const unsigned v0 = (unsigned char)data[0] & 15u;
		unsigned v1 = 16;
		const std::uint32_t *words = reinterpret_cast<const std::uint32_t *>(data.data());
		const bool wordWise = (byteCount & 3u) == 0u && (reinterpret_cast<std::uintptr_t>(words) & 3u) == 0u;
		if (wordWise)
		{
			// Eight nibbles a word (little-endian: nibble k of a word is the
			// low then the high nibble of its bytes, the order of the byte
			// loop below): a word of v0 is one compare, and in any other the
			// nibbles that are not v0 must all be the first such nibble's
			// value. A section's metadata is mostly v0 (stone, dirt, air).
			const std::uint32_t splat0 = v0 * 0x11111111u;
			std::uint32_t splat1 = 0;
			for (std::uint32_t i = 0, n = byteCount >> 2; i < n; ++i)
			{
				const std::uint32_t w = words[i];
				const std::uint32_t d = w ^ splat0;
				if (d == 0u)
					continue;
				if (v1 == 16)
				{
					v1 = (w >> (__builtin_ctz(d) & ~3u)) & 15u;
					splat1 = v1 * 0x11111111u;
				}
				std::uint32_t m = d | (d >> 1);
				m |= m >> 2;
				m = (m & 0x11111111u) * 15u; // the nibbles that are not v0
				if (((w ^ splat1) & m) != 0u)
					return false;
			}
		}
		else
		{
			for (byte_t b : data)
			{
				const unsigned lo = (unsigned char)b & 15u, hi = (unsigned char)b >> 4;
				if (lo != v0)
				{
					if (v1 == 16) v1 = lo;
					else if (lo != v1) return false;
				}
				if (hi != v0)
				{
					if (v1 == 16) v1 = hi;
					else if (hi != v1) return false;
				}
			}
		}
		if (v1 == 16)
			return false; // uniform: compact() is the one for that
		std::vector<std::uint8_t> bits((size_t)byteCount >> 2, 0);
		if (wordWise)
		{
			// Byte i of the bits is word i's eight nibbles, bit k set where
			// nibble k is v1: all four bits of ~(w ^ v1) set, gathered from
			// bit 4k to bit k.
			const std::uint32_t splat1 = v1 * 0x11111111u;
			for (std::uint32_t i = 0, n = byteCount >> 2; i < n; ++i)
			{
				std::uint32_t e = ~(words[i] ^ splat1);
				e &= e >> 1;
				e &= e >> 2;
				e &= 0x11111111u;
				e = (e | (e >> 3)) & 0x03030303u;
				e = (e | (e >> 6)) & 0x000F000Fu;
				e = (e | (e >> 12)) & 0xFFu;
				bits[i] = (std::uint8_t)e;
			}
		}
		else
		{
			for (std::uint32_t i = 0; i < byteCount; ++i)
			{
				const unsigned b = (unsigned char)data[i];
				const unsigned pair = ((b & 15u) == v1 ? 1u : 0u) | ((b >> 4) == v1 ? 2u : 0u);
				bits[i >> 2] = (std::uint8_t)(bits[i >> 2] | (pair << ((i & 3u) << 1)));
			}
		}
		twoBits.swap(bits);
		uniformByte = (byte_t)(v0 * 0x11);
		secondValue = (byte_t)v1;
		std::vector<byte_t>().swap(data);
		return true;
	}
	// Lets go of the bytes when every nibble is the same. True when uniform.
	bool compact()
	{
		if (data.empty())
			return byteCount != 0 && twoBits.empty();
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
#ifdef DSI_PLATFORM
	// The size bytes() has.
	std::size_t storedByteCount() const { return !data.empty() ? data.size() : (std::size_t)byteCount; }
	// bytes(), appended to `out` in place: a fill for a uniform array, the
	// expansion for a two-value one, a word-wise copy for the rest -- no
	// scratch array, and no copy of one at the odd offset the array has
	// behind its NBT tag header (a byte at a time in memcpy).
	void appendBytes(std::vector<byte_t> &out) const
	{
		const std::size_t pos = out.size();
		if (!data.empty())
		{
			out.resize(pos + data.size());
			dsiCopyBytes(out.data() + pos, data.data(), data.size());
		}
		else if (byteCount == 0)
			return;
		else if (!twoBits.empty())
		{
			out.resize(pos + (std::size_t)byteCount);
			expandTwoValuesInto(out.data() + pos);
		}
		else
			out.resize(pos + (std::size_t)byteCount, uniformByte);
	}
#endif
	// The bytes as stored (all of them, also when uniform), for writing out.
	const std::vector<byte_t> &bytes(std::vector<byte_t> &scratch) const
	{
		if (!data.empty() || byteCount == 0)
			return data;
		if (!twoBits.empty())
		{
			expandTwoValues(scratch);
			return scratch;
		}
		scratch.assign((size_t)byteCount, uniformByte);
		return scratch;
	}

	int_t getNibble(int_t i, int_t j, int_t k) const
	{
		if (data.empty())
			return twoBits.empty() ? (uniformByte & 15) : twoValueAt(i << 11 | k << 7 | j);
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
			if (!twoBits.empty() && setTwoValue(i << 11 | k << 7 | j, l))
				return;
			if (twoBits.empty() && (l & 15) == (uniformByte & 15))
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

	// Bit x (0-15) set where the row (y, z) holds 0: the sixteen nibbles of
	// a row are eight consecutive bytes (4-bit depth only; else -1u = ask
	// get() per cell).
	std::uint32_t zeroMaskRow(int_t y, int_t z) const
	{
		if (depthBits != 4)
			return 0xFFFFFFFFu;
		if (data.empty())
		{
			if (twoBits.empty())
				return (uniformByte & 15) == 0 ? 0xFFFFu : 0u;
			std::uint32_t mask = 0;
			for (int_t x = 0; x < 16; ++x)
				if (twoValueAt(y << depthBitsPlusFour | z << depthBits | x) == 0)
					mask |= 1u << x;
			return mask;
		}
		const byte_t *row = &data[(size_t)((y << depthBitsPlusFour | z << depthBits) >> 1)];
		std::uint32_t mask = 0;
		for (int_t b = 0; b < 8; ++b)
		{
			const unsigned v = (unsigned char)row[b];
			mask |= ((v & 15u) == 0u ? 1u : 0u) << (b * 2);
			mask |= ((v >> 4) == 0u ? 1u : 0u) << (b * 2 + 1);
		}
		return mask;
	}

	int_t get(int_t x, int_t y, int_t z) const
	{
		if (data.empty())
			return twoBits.empty() ? (uniformByte & 15) : twoValueAt(y << depthBitsPlusFour | z << depthBits | x);
		int_t index = y << depthBitsPlusFour | z << depthBits | x;
		int_t byteIndex = index >> 1;
		int_t nibbleIndex = index & 1;
		return nibbleIndex == 0
			? data[(size_t)byteIndex] & 0xf
			: (data[(size_t)byteIndex] >> 4) & 0xf;
	}

	// out[i] |= get(x, y0 + i, z) << shift for i < n: a short column along y
	// with the form tests and the index arithmetic done once (each step is
	// the same nibble of a byte 1 << (depthBitsPlusFour - 1) further on).
	void orColumnY(int_t x, int_t y0, int_t z, int_t n, std::uint16_t *out, int shift) const
	{
		if (data.empty())
		{
			if (twoBits.empty())
			{
				const std::uint16_t v = (std::uint16_t)((uniformByte & 15) << shift);
				for (int_t i = 0; i < n; ++i)
					out[i] = (std::uint16_t)(out[i] | v);
				return;
			}
			for (int_t i = 0; i < n; ++i)
				out[i] = (std::uint16_t)(out[i] | twoValueAt((y0 + i) << depthBitsPlusFour | z << depthBits | x) << shift);
			return;
		}
		const int_t index0 = y0 << depthBitsPlusFour | z << depthBits | x;
		const byte_t *p = data.data() + (size_t)(index0 >> 1);
		const unsigned nibbleShift = (unsigned)(index0 & 1) << 2;
		const int_t stride = (int_t)1 << (depthBitsPlusFour - 1);
		for (int_t i = 0; i < n; ++i)
			out[i] = (std::uint16_t)(out[i] | ((((unsigned)(std::uint8_t)p[i * stride]) >> nibbleShift) & 15u) << shift);
	}

	void set(int_t x, int_t y, int_t z, int_t value)
	{
		if (data.empty())
		{
			if (!twoBits.empty() && setTwoValue(y << depthBitsPlusFour | z << depthBits | x, value))
				return;
			if (twoBits.empty() && (value & 15) == (uniformByte & 15))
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

	// For content digests (WorldRenderer::dsiComputeInputDigest()): while
	// the bytes are not held, the compact form is this key (with twoBits);
	// two arrays with the same key and bits hold the same nibbles.
	std::uint32_t dsiFormKey() const
	{
		return (std::uint32_t)(unsigned char)uniformByte | (std::uint32_t)(unsigned char)secondValue << 8 |
			(twoBits.empty() ? 0u : 1u << 16) | byteCount << 17;
	}

	std::vector<byte_t> data;
	std::vector<std::uint8_t> twoBits; // two-value mode: bit per nibble index

private:
	int_t twoValueAt(int_t index) const
	{
		return ((twoBits[(size_t)index >> 3] >> (index & 7)) & 1) ? (int_t)secondValue : (uniformByte & 15);
	}
	// Writes `value` at nibble `index` if it is one of the two; false otherwise.
	bool setTwoValue(int_t index, int_t value)
	{
		value &= 15;
		std::uint8_t &cell = twoBits[(size_t)index >> 3];
		const std::uint8_t bit = (std::uint8_t)(1u << (index & 7));
		if (value == (uniformByte & 15))
			cell = (std::uint8_t)(cell & ~bit);
		else if (value == secondValue)
			cell = (std::uint8_t)(cell | bit);
		else
			return false;
		return true;
	}
	void expandTwoValues(std::vector<byte_t> &out) const
	{
		out.resize((size_t)byteCount);
		expandTwoValuesInto(out.data());
	}
	void expandTwoValuesInto(byte_t *out) const
	{
		const unsigned v0 = (unsigned char)uniformByte & 15u, v1 = (unsigned char)secondValue;
		for (std::uint32_t i = 0; i < byteCount; ++i)
		{
			const unsigned pair = (twoBits[i >> 2] >> ((i & 3u) << 1)) & 3u;
			out[i] = (byte_t)(((pair & 1u) ? v1 : v0) | (((pair & 2u) ? v1 : v0) << 4));
		}
	}
	byte_t secondValue = 0;

	int_t depthBits;
	int_t depthBitsPlusFour;
	std::uint32_t byteCount = 0; // the size the bytes have when held
	byte_t uniformByte = 0;      // both nibbles the value, while data is empty
};
