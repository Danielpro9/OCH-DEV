#pragma once

#include "java/Type.h"
#include "java/Arithmetic.h"
#include "MathHelper.h"
#include <cstdint>

// net.minecraft.src.PathPoint
class PathPoint
{
public:
	PathPoint(int_t i, int_t j, int_t k)
		: xCoord(i), yCoord(j), zCoord(k),
		  hash(hashOf(i, j, k)), index(-1), isFirst(false),
		  totalPathDistance(0), distanceToNext(0), distanceToTarget(0),
		  previous(nullptr) {}

	static int_t hashOf(int_t i, int_t j, int_t k)
	{
		// Java int shifts/overflow wrap in two's complement. Build the same
		// 32-bit bit pattern with unsigned arithmetic to avoid C++ UB.
		uint32_t value = (uint32_t(j) & 0xffu)
			| ((uint32_t(i) & 0x7fffu) << 8)
			| ((uint32_t(k) & 0x7fffu) << 24)
			| (i >= 0 ? 0u : 0x80000000u)
			| (k >= 0 ? 0u : 0x8000u);
		return JavaArithmetic::intFromBits(value);
	}

	float squareDistanceTo(PathPoint *pathpoint) const
	{
		const int_t dx = JavaArithmetic::intSub(pathpoint->xCoord, xCoord);
		const int_t dy = JavaArithmetic::intSub(pathpoint->yCoord, yCoord);
		const int_t dz = JavaArithmetic::intSub(pathpoint->zCoord, zCoord);
		// Within 2047 on each axis every square is under 2^22 and the sum
		// under 2^24: each step of the float form below is exact, so the
		// integer sum, converted once, is the same float. Without an FPU that
		// is three conversions, three multiplies and two adds less, four or
		// more times for every node A* expands.
		if (static_cast<uint32_t>(dx + 2047) < 4095u && static_cast<uint32_t>(dy + 2047) < 4095u &&
		    static_cast<uint32_t>(dz + 2047) < 4095u)
			return static_cast<float>(dx * dx + dy * dy + dz * dz);
		float f  = (float)dx;
		float f1 = (float)dy;
		float f2 = (float)dz;
		return f * f + f1 * f1 + f2 * f2;
	}

	// Order of two path distances (totals, estimates, the heap's keys): all
	// are sums of square roots, so never negative, never -0 and never NaN,
	// and for such floats the order of their bit patterns as integers is
	// their order. An integer compare instead of a soft-float one.
	static int32_t distanceKey(float f)
	{
		int32_t bits;
		__builtin_memcpy(&bits, &f, sizeof(bits));
		return bits;
	}

	float distanceTo(PathPoint *pathpoint) const
	{
		const float distanceSq = squareDistanceTo(pathpoint);
		if (distanceSq == 1.0f)
			return 1.0f;
		return MathHelper::sqrt_float(distanceSq);
	}

	bool equals(const PathPoint &other) const
	{
		return hash == other.hash && xCoord == other.xCoord
		       && yCoord == other.yCoord && zCoord == other.zCoord;
	}

	int_t hashCode() const { return hash; }
	bool isAssigned() const { return index >= 0; }

	const int_t xCoord;
	const int_t yCoord;
	const int_t zCoord;

	int_t index;
	float totalPathDistance;
	float distanceToNext;
	float distanceToTarget;
	PathPoint *previous;
	bool isFirst;

private:
	const int_t hash;
};
