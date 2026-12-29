#include "Frustrum.h"

#include "AxisAlignedBB.h"
#include "ClippingHelper.h"
#include "ClippingHelperImpl.h"
#include "platform/PlatformConfig.h"

#if PLATFORM_DSI
#include <cstdint>
#include <cstring>
#include "dsi/DsiEmuScope.h"
#include "platform/Log.h"

// isBoxInFrustum() on the DS is ~37 us a box: six double subtractions, six
// conversions and up to six planes of single-precision soft-float. The same
// answer comes first from integers for nearly every box: each plane's value
// for the box's selected corner, in 1/16 blocks times the plane in 1/16384s,
// decides it when it is further from zero than everything the integers leave
// out could move it -- the coordinates truncated (under 1/8 block an axis),
// the plane rounded (1/32768 of each coordinate) and the float test's own
// roundings (under 2^-21 of the terms' sum). A box any plane cannot decide
// that way takes the float test, which is then the answer.
namespace
{
// x * 16 truncated toward zero (|x * 16 - out| < 1), from the double's high
// word; false for |x| >= 2^17 (and infinities, NaNs). Inline, like everything
// on this path: the DS code cache must not take any of it for cold code.
__attribute__((always_inline)) inline bool dsiTruncQ4(double x, int &out)
{
	std::uint64_t bits;
	std::memcpy(&bits, &x, sizeof(bits));
	const std::uint32_t hi = static_cast<std::uint32_t>(bits >> 32);
	const int e = static_cast<int>((hi >> 20) & 0x7ffu) - 1019; // exponent of x * 16
	if (e < 0)
	{
		out = 0;
		return true;
	}
	if (e > 20)
		return false;
	const int v = static_cast<int>(((hi & 0xfffffu) | 0x100000u) >> (20 - e));
	out = (hi >> 31) != 0u ? -v : v;
	return true;
}

__attribute__((always_inline)) inline bool dsiFloatPositive(float v)
{
	std::int32_t bits;
	std::memcpy(&bits, &v, sizeof(bits));
	return bits > 0;
}

__attribute__((always_inline)) inline int dsiAbs(int v)
{
	return v < 0 ? -v : v;
}

struct DsiQuickPlanes
{
	unsigned serial;
	int a[6], b[6], c[6], w[6]; // the plane * 2^14, its offset * 2^18
	int slack[6];               // what the truncated coordinates can move the value
	int wSlack[6];
	bool usable[6];
	bool aPos[6], bPos[6], cPos[6]; // the corner isBoxInFrustum() takes
};
DsiQuickPlanes g_dsiQuickPlanes;

__attribute__((always_inline)) inline int dsiRoundQ(float v, float scale)
{
	const float x = v * scale; // a power of two: exact
	return static_cast<int>(x >= 0.0f ? x + 0.5f : x - 0.5f);
}

__attribute__((always_inline)) inline void dsiQuickPlanesUpdate(const ClippingHelper &ch, unsigned serial)
{
	DsiQuickPlanes &p = g_dsiQuickPlanes;
	p.serial = serial;
	for (int i = 0; i < 6; ++i)
	{
		const float a = ch.frustum[i][0], b = ch.frustum[i][1], c = ch.frustum[i][2], w = ch.frustum[i][3];
		p.aPos[i] = dsiFloatPositive(a);
		p.bPos[i] = dsiFloatPositive(b);
		p.cPos[i] = dsiFloatPositive(c);
		// A unit normal (normalize() in ClippingHelperImpl) and an offset well
		// inside the integer range; anything else is left to the float test.
		const bool sane = a >= -1.001f && a <= 1.001f && b >= -1.001f && b <= 1.001f && c >= -1.001f && c <= 1.001f &&
			w > -512.0f && w < 512.0f;
		p.usable[i] = sane;
		if (!sane)
			continue;
		p.a[i] = dsiRoundQ(a, 16384.0f);
		p.b[i] = dsiRoundQ(b, 16384.0f);
		p.c[i] = dsiRoundQ(c, 16384.0f);
		p.w[i] = dsiRoundQ(w, 262144.0f);
		// Coordinates off by under 2/16 block each: (|a|+|b|+|c|) / 8 blocks,
		// in 2^-18 units 2 * (|A|+|B|+|C|) for A = a * 2^14 (+3 for the
		// rounding of A, B and C, +61 to spare).
		p.slack[i] = 2 * (dsiAbs(p.a[i]) + dsiAbs(p.b[i]) + dsiAbs(p.c[i])) + 64;
		p.wSlack[i] = (dsiAbs(p.w[i]) >> 20) + 8;
	}
}

// 1: inside every plane, 0: outside one, -1: undecided here (the float test).
__attribute__((always_inline)) inline int dsiQuickBoxInFrustum(const ClippingHelper &ch, const AxisAlignedBB &bb, double camX,
	double camY, double camZ)
{
	const unsigned serial = ClippingHelperImpl::planeSerial();
	if (g_dsiQuickPlanes.serial != serial)
		dsiQuickPlanesUpdate(ch, serial);
	// One call site, so one inlined copy.
	const double in[9] = {camX, camY, camZ, bb.minX, bb.minY, bb.minZ, bb.maxX, bb.maxY, bb.maxZ};
	int q[9];
	for (int k = 0; k < 9; ++k)
		if (!dsiTruncQ4(in[k], q[k]))
			return -1;
	const int x0 = q[3] - q[0], y0 = q[4] - q[1], z0 = q[5] - q[2];
	const int x1 = q[6] - q[0], y1 = q[7] - q[1], z1 = q[8] - q[2];
	// Up to 256 blocks away on each axis keeps every sum below 2^30.
	constexpr int kLimit = 4096;
	if (dsiAbs(x0) > kLimit || dsiAbs(x1) > kLimit || dsiAbs(y0) > kLimit || dsiAbs(y1) > kLimit ||
		dsiAbs(z0) > kLimit || dsiAbs(z1) > kLimit)
		return -1;
	const DsiQuickPlanes &p = g_dsiQuickPlanes;
	bool undecided = false;
	for (int i = 0; i < 6; ++i)
	{
		if (!p.usable[i])
		{
			undecided = true;
			continue;
		}
		const int px = p.aPos[i] ? x1 : x0;
		const int py = p.bPos[i] ? y1 : y0;
		const int pz = p.cPos[i] ? z1 : z0;
		const int value = p.a[i] * px + p.b[i] * py + p.c[i] * pz + p.w[i];
		const int mag = dsiAbs(px) + dsiAbs(py) + dsiAbs(pz);
		// The plane's rounding moves the value by under mag/2 + 1, the float
		// test's own roundings by under mag/128 + |w|/8 + 1 (2^-18 units, w in
		// blocks; both float terms are given twice that here).
		const int margin = p.slack[i] + (mag >> 1) + (mag >> 6) + p.wSlack[i];
		if (value < -margin)
			return 0;
		if (value <= margin)
			undecided = true;
	}
	return undecided ? -1 : 1;
}
}
#endif

Frustrum::Frustrum()
{
	clippingHelper = ClippingHelperImpl::getInstance();
	xPosition = 0.0;
	yPosition = 0.0;
	zPosition = 0.0;
}

void Frustrum::setPosition(double d, double d1, double d2)
{
	xPosition = d;
	yPosition = d1;
	zPosition = d2;
}

bool Frustrum::isBoxInFrustum(double d, double d1, double d2, double d3, double d4, double d5)
{
	return clippingHelper->isBoxInFrustum(d - xPosition, d1 - yPosition, d2 - zPosition, d3 - xPosition, d4 - yPosition, d5 - zPosition);
}

bool Frustrum::isBoundingBoxInFrustum(AxisAlignedBB *axisalignedbb)
{
#if PLATFORM_DSI
	const int quick = dsiQuickBoxInFrustum(*clippingHelper, *axisalignedbb, xPosition, yPosition, zPosition);
#if defined(DSI_EMU_TEST)
	// Emulator test builds: the first 4096 decided boxes, then one call in
	// 16, checked against the float test.
	{
		static unsigned s_calls = 0, s_checked = 0, s_mismatches = 0, s_undecided = 0;
		++s_calls;
		if (quick < 0)
			++s_undecided;
		else if (s_checked < 4096u || (s_calls & 15u) == 0u)
		{
			++s_checked;
			const bool ref = isBoxInFrustum(axisalignedbb->minX, axisalignedbb->minY, axisalignedbb->minZ,
				axisalignedbb->maxX, axisalignedbb->maxY, axisalignedbb->maxZ);
			if (ref != (quick != 0) && ++s_mismatches <= 8u)
				MC_LOG_INFO("dsi.perf", "quick frustum MISMATCH quick=%d ref=%d", quick, ref ? 1 : 0);
		}
		if ((s_calls & 1023u) == 0u)
			MC_LOG_INFO("dsi.perf", "quick frustum calls=%u checked=%u mismatches=%u undecided=%u", s_calls, s_checked,
				s_mismatches, s_undecided);
	}
#endif
	if (quick >= 0)
		return quick != 0;
#endif
	return isBoxInFrustum(axisalignedbb->minX, axisalignedbb->minY, axisalignedbb->minZ, axisalignedbb->maxX, axisalignedbb->maxY, axisalignedbb->maxZ);
}

int Frustrum::classifyBoundingBox(AxisAlignedBB *axisalignedbb)
{
	// The planes are camera-relative, so the box has to be too -- same shift
	// isBoxInFrustum applies.
	return clippingHelper->classifyBox(
		axisalignedbb->minX - xPosition, axisalignedbb->minY - yPosition, axisalignedbb->minZ - zPosition,
		axisalignedbb->maxX - xPosition, axisalignedbb->maxY - yPosition, axisalignedbb->maxZ - zPosition);
}
