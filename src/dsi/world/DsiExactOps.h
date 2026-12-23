#pragma once

#include <cstdint>
#include <cstring>

// Single-precision float arithmetic worked out exactly in integers: a value is
// m * 2^e (m signed, exact), and each addition, subtraction, product and the
// division by 10 below is computed exactly, then rounded to 24 significant
// bits to nearest, ties to even -- what the float operation gives. Where a
// value leaves the ranges checked (an int64 alignment or product that would
// not fit), the function says so and the caller takes its float path.
//
// For the terrain shaping passes that turn the integer density sums into
// lattice values (ChunkProviderHell, ChunkProviderEnd): a soft-float call
// costs the DS/DSi 30 to 60 instructions, and those passes made ~20 a point.
// Header-only and free of game types so the host tests include it unchanged
// (tested against IEEE single on the host: 59M+ cases, no difference).
namespace DsiExactOps
{
struct Value
{
	std::int64_t m;
	int e;
};

inline int leadBit(std::uint64_t v)
{
	const std::uint32_t high = static_cast<std::uint32_t>(v >> 32);
	return high != 0u ? 63 - __builtin_clz(high) : 31 - __builtin_clz(static_cast<std::uint32_t>(v));
}

// Rounded to the 24 bits of a float, to nearest, ties to even.
inline Value round24(Value v)
{
	const bool negative = v.m < 0;
	std::uint64_t mag = static_cast<std::uint64_t>(negative ? -v.m : v.m);
	if (mag >= (static_cast<std::uint64_t>(1) << 24))
	{
		const int r = leadBit(mag) - 23;
		const std::uint64_t half = static_cast<std::uint64_t>(1) << (r - 1);
		const std::uint64_t rest = mag & ((half << 1) - 1u);
		mag >>= r;
		if (rest > half || (rest == half && (mag & 1u) != 0u))
			++mag;
		v.e += r;
	}
	v.m = negative ? -static_cast<std::int64_t>(mag) : static_cast<std::int64_t>(mag);
	return v;
}

// The exact sum; false where the alignment would not fit (|m| < 2^25 in).
inline bool sum(Value a, Value b, Value &out)
{
	if (a.m == 0)
	{
		out = b;
		return true;
	}
	if (b.m == 0)
	{
		out = a;
		return true;
	}
	if (a.e < b.e)
	{
		const Value t = a;
		a = b;
		b = t;
	}
	const int shift = a.e - b.e;
	if (shift > 37)
		return false;
	out.m = a.m * (static_cast<std::int64_t>(1) << shift) + b.m;
	out.e = b.e;
	return true;
}

inline bool add(Value a, Value b, Value &out)
{
	if (!sum(a, b, out))
		return false;
	out = round24(out);
	return true;
}

inline bool sub(Value a, Value b, Value &out)
{
	b.m = -b.m;
	return add(a, b, out);
}

// Both under 2^25 in magnitude (rounded values are).
inline Value mul(Value a, Value b)
{
	const Value p = {a.m * b.m, a.e + b.e};
	return round24(p);
}

inline bool fromFloat(float f, Value &out)
{
	std::uint32_t bits;
	std::memcpy(&bits, &f, sizeof bits);
	const int exponent = static_cast<int>((bits >> 23) & 0xffu);
	if (exponent == 255)
		return false;
	const std::uint32_t mantissa = (bits & 0x7fffffu) | (exponent != 0 ? 0x800000u : 0u);
	out.m = (bits >> 31) != 0u ? -static_cast<std::int64_t>(mantissa) : static_cast<std::int64_t>(mantissa);
	out.e = (exponent != 0 ? exponent : 1) - 150;
	return true;
}

// sum / 256 / 10 rounded as a float division rounds it, for |sum| under 2^30:
// the float (sum * (1/256)) / 10 when |sum| < 2^24 (float(sum) exact).
inline Value tenthOfQ8(std::int32_t sum)
{
	Value v = {0, 0};
	if (sum == 0)
		return v;
	const std::uint32_t a = static_cast<std::uint32_t>(sum < 0 ? -sum : sum);
	const int k = __builtin_clz(a) - 1;
	const std::uint32_t n = a << k;                 // in [2^30, 2^31)
	const std::uint32_t q = static_cast<std::uint32_t>((static_cast<std::uint64_t>(n) * 0xCCCCCCCDu) >> 34); // n / 5
	const std::uint32_t rem = n - q * 5u;
	const int r = (31 - __builtin_clz(q)) - 23;     // 4 or 5
	const std::uint32_t half = 1u << (r - 1);
	const std::uint32_t dropped = q & ((half << 1) - 1u);
	std::uint32_t kept = q >> r;
	if (dropped > half || (dropped == half && (rem != 0u || (kept & 1u) != 0u)))
		++kept;
	v.m = sum < 0 ? -static_cast<std::int64_t>(kept) : static_cast<std::int64_t>(kept);
	v.e = r - k - 9;
	return v;
}

// v > 1, exactly (v.m >= 0).
inline bool aboveOne(const Value &v)
{
	return v.e >= 0 ? v.m > 0 && (v.e > 0 || v.m > 1)
		: v.e > -62 && v.m > (static_cast<std::int64_t>(1) << -v.e);
}

// trunc(v * 256) as a float to int32 conversion gives it; false at or past
// the shaping clamp (|v * 256| > 8e6) or where v does not fit the shifts.
inline bool times256(Value v, std::int32_t &q)
{
	const int shift = v.e + 8;
	const bool negative = v.m < 0;
	std::uint64_t mag = static_cast<std::uint64_t>(negative ? -v.m : v.m);
	if (shift >= 0)
	{
		if (shift > 6 || mag >= (static_cast<std::uint64_t>(1) << 24))
			return false;
		mag <<= shift;
	}
	else
		mag = -shift >= 64 ? 0u : mag >> -shift;
	if (mag > 8000000u)
		return false;
	q = negative ? -static_cast<std::int32_t>(mag) : static_cast<std::int32_t>(mag);
	return true;
}
} // namespace DsiExactOps
