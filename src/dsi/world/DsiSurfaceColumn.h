#pragma once

// What the surface passes (replaceBlocksForBiome()) of the Java, Beta and
// Nether terrains share: walking a 128-block column a word at a time, and
// their three "surface noise + random" tests in integers. ARM9 only.

#if defined(DSI_PLATFORM)

#include <cstdint>
#include <cstring>

#include "java/Arithmetic.h"
#include "java/Random.h"

namespace DsiSurface
{
// From y down: the first layer at 5 or above that is air (solid == true:
// skipping a run of blocks) or a block (solid == false: skipping air), else 4.
// Sixteen layers a round, then a word, then the byte. `column` is word-aligned
// and holds what a generator writes: ids under 128, so a byte plus 0x7f has
// its top bit set exactly when it is not zero, with no carry to the next one.
__attribute__((always_inline)) inline int_t skipDown(const byte_t *column, int_t y, bool solid)
{
	auto stops = [solid](byte_t id) { return solid ? id == 0 : id != 0; };
	while (y >= 5 && (y & 3) != 3)
	{
		if (stops(column[y]))
			return y;
		--y;
	}
	if (y < 5)
		return 4;
	// Words of layers 8 and up: 4..7 below holds one that is not to be read.
	const std::uint32_t *word = reinterpret_cast<const std::uint32_t *>(column + (y - 3));
	const std::uint32_t *const last = reinterpret_cast<const std::uint32_t *>(column + 8);
	// kLow a register operand: as a constant the compiler, short of
	// registers, rebuilt it with four adds at each use (Nether columns).
	std::uint32_t kLow = 0x7f7f7f7fu;
	__asm__("" : "+r"(kLow));
	constexpr std::uint32_t kTop = 0x80808080u;
	for (; word - 3 >= last; word -= 4)
	{
		const std::uint32_t a = word[0], b = word[-1], c = word[-2], d = word[-3];
		if (solid ? (((a + kLow) & (b + kLow) & (c + kLow) & (d + kLow) & kTop) != kTop) : ((a | b | c | d) != 0u))
			break;
	}
	for (; word >= last; --word)
	{
		const std::uint32_t w = *word;
		if (solid ? ((w + kLow) & kTop) == kTop : w == 0u)
			continue;
		y = static_cast<int_t>(reinterpret_cast<const byte_t *>(word) - column) + 3;
		while (!stops(column[y]))
			--y;
		return y;
	}
	for (y = 7; y >= 5; --y)
		if (stops(column[y]))
			return y;
	return 4;
}

// skipDown(column, y, true) for a column with a block in every layer from 5
// up to `floor` - 1, `floor` a multiple of 4, 8 or more: Java's and Beta's
// fill leaves no air under the sea level (stone, or water), so a run of
// blocks that gets there goes on down to 5. Only the layers from `floor` up
// are read; the solid scans below the surface layer were most of the reading.
__attribute__((always_inline)) inline int_t skipDownSolid(const byte_t *column, int_t y, int_t floor)
{
	while (y >= floor && (y & 3) != 3)
	{
		if (column[y] == 0)
			return y;
		--y;
	}
	if (y < floor)
		return 4;
	std::uint32_t kLow = 0x7f7f7f7fu;
	__asm__("" : "+r"(kLow));
	const std::uint32_t *const last = reinterpret_cast<const std::uint32_t *>(column + floor);
	for (const std::uint32_t *word = reinterpret_cast<const std::uint32_t *>(column + (y - 3)); word >= last; --word)
	{
		if (((*word + kLow) & 0x80808080u) == 0x80808080u)
			continue;
		y = static_cast<int_t>(reinterpret_cast<const byte_t *>(word) - column) + 3;
		while (column[y] != 0)
			--y;
		return y;
	}
	return 4;
}

// v * 65536 cut to an integer; false for |v| >= 256.
__attribute__((always_inline)) inline bool toQ16(float v, std::int32_t &q)
{
	std::uint32_t bits;
	std::memcpy(&bits, &v, sizeof(bits));
	const std::int32_t shift = 134 - static_cast<std::int32_t>((bits >> 23) & 0xffu);
	if (shift < 0)
		return false;
	const std::uint32_t magnitude = shift > 23 ? 0u : ((bits & 0x7fffffu) | 0x800000u) >> shift;
	q = (bits >> 31) != 0u ? -static_cast<std::int32_t>(magnitude) : static_cast<std::int32_t>(magnitude);
	return true;
}

// The draw of a nextDoubleFloat(): its top 26 bits (the other 27 are taken
// and dropped).
__attribute__((always_inline)) inline std::uint32_t drawTop26(Random &random)
{
	const std::uint32_t top = static_cast<std::uint32_t>(random.nextInline(26));
	random.nextInline(27);
	return top;
}

__attribute__((noinline, cold)) inline bool aboveInFloat(Random &random, ulong_t state, float noise, float limit)
{
	random.restoreRawState(state);
	return noise + random.nextDoubleFloat() * 0.2f > limit;
}

__attribute__((noinline, cold)) inline int_t depthInFloat(Random &random, ulong_t state, float noise)
{
	random.restoreRawState(state);
	return JavaArithmetic::floatToInt(noise / 3.0f + 3.0f + random.nextDoubleFloat() * 0.25f);
}

// noise + random.nextDoubleFloat() * 0.2f > limit. Five times both sides, in
// 1/65536: the cuts and the float roundings are worth a few units together,
// so a result nearer than 64 to the limit is asked of the float expression.
__attribute__((always_inline)) inline bool noiseAbove(Random &random, float noise, int_t limit)
{
	const ulong_t state = random.rawState();
	const std::uint32_t top = drawTop26(random);
	std::int32_t q;
	if (toQ16(noise, q))
	{
		const std::int32_t margin = 5 * (q - limit * 65536) + static_cast<std::int32_t>(top >> 10);
		if (margin >= 64)
			return true;
		if (margin <= -64)
			return false;
	}
	return aboveInFloat(random, state, noise, static_cast<float>(limit));
}

// floatToInt(noise / 3.0f + 3.0f + random.nextDoubleFloat() * 0.25f), the
// same way: twelve times it in 1/65536, cut to a multiple of 12 * 65536.
__attribute__((always_inline)) inline int_t surfaceDepth(Random &random, float noise)
{
	const ulong_t state = random.rawState();
	const std::uint32_t top = drawTop26(random);
	std::int32_t q;
	if (toQ16(noise, q) && q < (1 << 21) && q > -(1 << 21))
	{
		const std::int32_t value = 4 * (q + 9 * 65536) + static_cast<std::int32_t>((3u * top) >> 10);
		const std::uint32_t magnitude = static_cast<std::uint32_t>(value < 0 ? -value : value);
		const std::uint32_t whole = ((magnitude >> 18) * 171u) >> 9; // / 3, under 256
		const std::uint32_t rest = magnitude - whole * (12u * 65536u);
		if (rest - 64u < 12u * 65536u - 128u)
			return value < 0 ? -static_cast<int_t>(whole) : static_cast<int_t>(whole);
	}
	return depthInFloat(random, state, noise);
}
} // namespace DsiSurface

#endif // DSI_PLATFORM
