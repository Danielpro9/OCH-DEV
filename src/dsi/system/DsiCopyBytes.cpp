#include "dsi/system/DsiCopyBytes.h"

#include <cstdint>
#include <cstring>

namespace
{
typedef std::uint32_t __attribute__((may_alias)) DsiCopyWord;
}

// ARM state (Thumb-1 has no shifted-register operands: twice the
// instructions for the same loop). No loop here is a byte-copy loop the
// compiler could turn back into a memcpy call.
extern "C" __attribute__((target("arm"), noinline)) void dsiCopyBytes(void *dst, const void *src, size_t n)
{
	unsigned char *d = static_cast<unsigned char *>(dst);
	const unsigned char *s = static_cast<const unsigned char *>(src);
	if (n < 16 || ((reinterpret_cast<std::uintptr_t>(d) ^ reinterpret_cast<std::uintptr_t>(s)) & 3u) == 0)
	{
		std::memcpy(d, s, n);
		return;
	}
	// Up to three bytes, until the destination is word-aligned.
	const unsigned head = static_cast<unsigned>(-reinterpret_cast<std::uintptr_t>(d)) & 3u;
	if (head >= 1)
		d[0] = s[0];
	if (head >= 2)
		d[1] = s[1];
	if (head >= 3)
		d[2] = s[2];
	d += head;
	s += head;
	n -= head;

	// The source is now 1, 2 or 3 bytes past a word boundary (the two
	// addresses differ in their low bits, and the destination's are 0).
	// Little-endian: output word i is the top bytes of source word i and the
	// bottom bytes of word i + 1. The last word read can reach past the
	// source's end, never past the word holding its last byte.
	const unsigned off = static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(s)) & 3u;
	const unsigned sh = off * 8u, rsh = 32u - sh;
	const DsiCopyWord *sw = reinterpret_cast<const DsiCopyWord *>(s - off);
	DsiCopyWord *dw = reinterpret_cast<DsiCopyWord *>(d);
	std::uint32_t w = *sw++;
	size_t words = n >> 2;
	for (; words >= 4; words -= 4)
	{
		const std::uint32_t a = sw[0], b = sw[1], c = sw[2], e = sw[3];
		sw += 4;
		dw[0] = (w >> sh) | (a << rsh);
		dw[1] = (a >> sh) | (b << rsh);
		dw[2] = (b >> sh) | (c << rsh);
		dw[3] = (c >> sh) | (e << rsh);
		dw += 4;
		w = e;
	}
	for (; words != 0; --words)
	{
		const std::uint32_t a = *sw++;
		*dw++ = (w >> sh) | (a << rsh);
		w = a;
	}
	// The last 0-3 bytes: the next source byte is the one after the last
	// word's bytes used, `off` bytes into the word last read.
	d = reinterpret_cast<unsigned char *>(dw);
	s = reinterpret_cast<const unsigned char *>(sw) - 4 + off;
	const unsigned tail = static_cast<unsigned>(n) & 3u;
	if (tail >= 1)
		d[0] = s[0];
	if (tail >= 2)
		d[1] = s[1];
	if (tail >= 3)
		d[2] = s[2];
}
