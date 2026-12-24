#pragma once

#include "java/Type.h"

class Random
{
private:
	// java.util.Random's 48-bit state, kept shifted left by 16 (the low 16
	// bits zero): a step is then state * 0x5DEECE66D + (0xB << 16) modulo
	// 2^64, with no mask, and next(bits) is the top `bits` bits. On the ARM9
	// that is three instructions fewer a draw (the mask and half the shift).
	ulong_t seed16;

public:
	Random();
	Random(long_t set_seed);

	void setSeed(long_t set_seed);

	int_t next(int_t bits);
	// next(bits) in the caller (no call), for the hottest generation loops:
	// the same split step as Random.cpp's next(), the same seed after.
	__attribute__((always_inline)) inline int_t nextInline(int_t bits)
	{
		const unsigned int sl = static_cast<unsigned int>(seed16);
		const unsigned int sh = static_cast<unsigned int>(seed16 >> 32);
		// sl * ml + (sh * ml + sl * 5) * 2^32 + (0xB << 16) as one widening
		// multiply-accumulate (ARM UMLAL; the add and carry were three more).
		const unsigned long long full = static_cast<unsigned long long>(sl) * 0xDEECE66Du +
			((static_cast<unsigned long long>(sh * 0xDEECE66Du + sl * 5u) << 32) | 0xB0000u);
		seed16 = full;
		return static_cast<int_t>(static_cast<unsigned int>(full >> 32) >> (32 - bits));
	}

	// Applies seed = seed * mul + add (mod 2^48): the LCG state after any number
	// of next() calls in one step, for a (mul, add) pair built by lcgJump().
	void advance(ulong_t mul, ulong_t add);
	// The (mul, add) that advance() needs to skip `steps` calls of next().
	static void lcgJump(unsigned steps, ulong_t &mul, ulong_t &add);
#if defined(DSI_PLATFORM)
	// `count` calls of next(), 0..127, in one step (a shared table of jumps).
	void skipDraws(int_t count);
	// The state (48 bits), to take a few draws again.
	long_t currentState() const { return static_cast<long_t>(seed16 >> 16); }
	void restoreState(long_t state) { seed16 = static_cast<ulong_t>(state) << 16; }
	// The same as kept, no shifts: for a save and restore on a hot path.
	ulong_t rawState() const { return seed16; }
	void restoreRawState(ulong_t raw) { seed16 = raw; }
	// The whole state a setSeed() and some draws left, `state` being
	// currentState() after them: the same seed, no Gaussian pending.
	void restoreSeededState(long_t state)
	{
		restoreState(state);
		haveNextNextGaussian = false;
		nextNextGaussian = 0.0;
	}
#endif

	bool nextBoolean();

	int_t nextInt();
	int_t nextInt(int_t bound);

	long_t nextLong();

	float nextFloat();
	double nextDouble();
	float nextDoubleFloat();
	int_t nextInt5();
	// nextInt5() in the caller: the same draws (rejection included), the same
	// value. The draw is 31 bits, so the unsigned modulo is the signed one.
	__attribute__((always_inline)) inline int_t nextInt5Inline()
	{
		for (;;)
		{
			const std::uint32_t u = static_cast<std::uint32_t>(nextInline(31));
			const std::uint32_t r = u % 5u;
			if (((u - r + 4u) & 0x80000000u) == 0u)
				return static_cast<int_t>(r);
		}
	}
	// Takes `count` nextInt(5) draws whose values are not needed: the same
	// seed afterwards (rejected draws included), one LCG step each.
	void skipNextInt5(int_t count);
#if defined(DSI_PLATFORM) && defined(DSI_NTR_BUILD)
	// ChunkProviderHell's bedrock layers of a column: y = 127 down to 123,
	// then 4 down to 0, each bedrock where y >= 127 - nextInt(5) or, that
	// failing, y <= nextInt(5) -- the same draws in the same order. Bit
	// (y & 31) is set where it is. Out of line in ARM: the DS's Thumb code
	// has no long multiply, so its modulo by 5 was a library division a draw.
	std::uint32_t netherBedrockLayers();
#endif

	// C++ does not preserve Java's left-to-right evaluation order for every
	// expression. These helpers sequence common multi-draw Java expressions.
	int_t nextIntDifference(int_t bound);
	// base + nextInt(bound) - nextInt(bound). Inline for a power-of-two
	// bound (the decorators' 4, 8 and 16: ~14k calls a 25-chunk generation),
	// the same (bound * next(31)) >> 31 as nextInt(), twice.
	__attribute__((always_inline)) inline int_t nextIntOffset(int_t base, int_t bound)
	{
		if (bound > 0 && (bound & (bound - 1)) == 0)
		{
			const unsigned long long b = static_cast<unsigned int>(bound);
			const int_t first = static_cast<int_t>((b * static_cast<unsigned int>(nextInline(31))) >> 31);
			const int_t second = static_cast<int_t>((b * static_cast<unsigned int>(nextInline(31))) >> 31);
			return static_cast<int_t>(static_cast<unsigned int>(base) + static_cast<unsigned int>(first) -
				static_cast<unsigned int>(second));
		}
		return nextIntOffsetGeneral(base, bound);
	}
	int_t nextIntOffsetGeneral(int_t base, int_t bound);
	int_t nextIntSum(int_t bound);
	float nextFloatDifference();
	float nextFloatProduct();
	float nextFloatProduct3();
	float nextFloatDifferenceTimesNextFloat();
#if defined(DSI_PLATFORM)
	// nextFloatDifferenceTimesNextFloat() * 2^log2 (the caves' "* 2.0f" and
	// "* 4.0f"): the same value, with the power of two put in the exponent
	// instead of a soft-float multiply.
	float nextFloatDifferenceTimesNextFloatPow2(int log2);
#endif
	double nextDoubleDifference();

	// java.util.Random.nextGaussian() — polar Box-Muller, state-bearing.
	double nextGaussian();

private:
	bool   haveNextNextGaussian = false;
	double nextNextGaussian = 0.0;
};
