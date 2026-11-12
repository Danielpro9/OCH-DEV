#pragma once

#include "java/Type.h"

class Random
{
private:
	long_t seed;

public:
	Random();
	Random(long_t set_seed);

	void setSeed(long_t set_seed);

	int_t next(int_t bits);

	// Applies seed = seed * mul + add (mod 2^48): the LCG state after any number
	// of next() calls in one step, for a (mul, add) pair built by lcgJump().
	void advance(ulong_t mul, ulong_t add);
	// The (mul, add) that advance() needs to skip `steps` calls of next().
	static void lcgJump(unsigned steps, ulong_t &mul, ulong_t &add);

	bool nextBoolean();

	int_t nextInt();
	int_t nextInt(int_t bound);

	long_t nextLong();

	float nextFloat();
	double nextDouble();
	float nextDoubleFloat();
	int_t nextInt5();
	// Advances exactly as nextInt5() does, without working out the value.
	void skipInt5();

	// C++ does not preserve Java's left-to-right evaluation order for every
	// expression. These helpers sequence common multi-draw Java expressions.
	int_t nextIntDifference(int_t bound);
	int_t nextIntOffset(int_t base, int_t bound);
	int_t nextIntSum(int_t bound);
	float nextFloatDifference();
	float nextFloatProduct();
	float nextFloatProduct3();
	float nextFloatDifferenceTimesNextFloat();
	double nextDoubleDifference();

	// java.util.Random.nextGaussian() — polar Box-Muller, state-bearing.
	double nextGaussian();

private:
	bool   haveNextNextGaussian = false;
	double nextNextGaussian = 0.0;
};
