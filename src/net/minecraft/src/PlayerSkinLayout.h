#pragma once

// A player skin as the 64x64 sheet the player model reads
// (ModelBiped::createPlayer()), the way Minecraft 1.8 lays one out:
//  - a 64x64 skin keeps both layers; only the first layer's parts are made
//    opaque, the second layer (hat, jacket, sleeves, pants) keeps its
//    transparency and is drawn as boxes in front of the limbs;
//  - an old 64x32 skin goes in the top half, its right arm and leg copied
//    face by face, mirrored, into the left arm and leg slots (what the old
//    model's mirrored left limbs showed), the second layer left empty, and
//    its hat wiped when it has no transparent pixel at all (classic skins
//    ship it solid black).
// src: RGBA, 64 wide, srcHeight (32 or 64) rows. dst: RGBA, 64x64.

#include <cstring>

namespace PlayerSkinLayout
{
inline void toModern(const unsigned char *src, int srcHeight, unsigned char *dst)
{
	std::memset(dst, 0, 64 * 64 * 4);
	const int rows = srcHeight < 64 ? srcHeight : 64;
	std::memcpy(dst, src, static_cast<std::size_t>(64 * rows * 4));
	const auto alpha = [dst](int x, int y) -> unsigned char & { return dst[(y * 64 + x) * 4 + 3]; };
	const auto setOpaque = [&](int x0, int y0, int x1, int y1) {
		for (int y = y0; y < y1; ++y)
			for (int x = x0; x < x1; ++x)
				alpha(x, y) = 255;
	};
	if (rows == 32)
	{
		// copyAreaRGB(x, y, dx, dy, w, h, flipX = true): the rectangle at
		// (x, y) to (x + dx, y + dy), mirrored left to right.
		const auto copyMirrored = [dst](int x, int y, int dx, int dy, int w, int h) {
			for (int j = 0; j < h; ++j)
				for (int i = 0; i < w; ++i)
					std::memcpy(&dst[((y + dy + j) * 64 + (x + dx + w - 1 - i)) * 4],
						&dst[((y + j) * 64 + (x + i)) * 4], 4);
		};
		copyMirrored(4, 16, 16, 32, 4, 4);
		copyMirrored(8, 16, 16, 32, 4, 4);
		copyMirrored(0, 20, 24, 32, 4, 12);
		copyMirrored(4, 20, 16, 32, 4, 12);
		copyMirrored(8, 20, 8, 32, 4, 12);
		copyMirrored(12, 20, 16, 32, 4, 12);
		copyMirrored(44, 16, -8, 32, 4, 4);
		copyMirrored(48, 16, -8, 32, 4, 4);
		copyMirrored(40, 20, 0, 32, 4, 12);
		copyMirrored(44, 20, -8, 32, 4, 12);
		copyMirrored(48, 20, -16, 32, 4, 12);
		copyMirrored(52, 20, -8, 32, 4, 12);
		// The hat: wiped when no pixel of it is transparent.
		bool transparent = false;
		for (int y = 0; y < 16 && !transparent; ++y)
			for (int x = 32; x < 64; ++x)
				if (alpha(x, y) < 128)
				{
					transparent = true;
					break;
				}
		if (!transparent)
			for (int y = 0; y < 16; ++y)
				for (int x = 32; x < 64; ++x)
					alpha(x, y) = 0;
	}
	setOpaque(0, 0, 32, 16);   // head
	setOpaque(0, 16, 64, 32);  // body, right arm, right leg
	setOpaque(16, 48, 48, 64); // left leg, left arm
}
} // namespace PlayerSkinLayout
