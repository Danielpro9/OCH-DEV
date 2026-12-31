// Shaders option (Video settings, DS and DSi): what a shader pack does, made
// of what this GPU has -- no shaders, no per-vertex alpha, no additive blend.
//
//   * The light table (EntityRenderer::updateLightmap()): warm torch light,
//     gold sunrises and sunsets, blue nights, cooler shade under cover.
//   * The sun and the moon with a soft glow (the sky here never drew them):
//     opaque discs whose colour runs out to the sky's own, beyond the
//     terrain, so the terrain hides them and their rim melts into the sky;
//     and the sunrise colour in the sky when facing it (updateFogColor()).
//   * Glare when looking at a sun the terrain does not hide: the 3D layer
//     brightened at scan-out (no polygons, no CPU), and three lens spots.
//   * Wind in grass, flowers, saplings and leaves: their texels moved a
//     column or two in the terrain atlas (RenderAPI_DSI.cpp), so no mesh
//     changes and nothing is drawn twice.
//
// Off, none of this runs: the callers test the setting first.
#include "dsi/render/DsiShaders.h"

#include "net/minecraft/src/Minecraft.h"
#include "net/minecraft/src/EntityRenderer.h"
#include "net/minecraft/src/World.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/WorldProvider.h"
#include "net/minecraft/src/EntityLiving.h"
#include "net/minecraft/src/Material.h"
#include "net/minecraft/src/MathHelper.h"
#include "net/minecraft/src/Vec3D.h"
#include "net/minecraft/src/GameSettings.h"
#include "net/minecraft/src/RenderEngine.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/BlockLeaves.h"
#include "net/minecraft/src/Config.h"
#include "net/minecraft/src/ClippingHelperImpl.h"
#include "platform/RenderAPI.h"
#include "dsi/java/DsiPngStream.h"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include <memory>

#include <nds/arm9/math.h>
#include <nds/arm9/trig_lut.h>
#include <nds/arm9/video.h>

bool g_dsiShaderWindOn = false;
bool g_dsiShaderGlareOn = false;

namespace
{
// dsiShaderSky() ran since the last dsiShaderGlareFrame().
bool g_skyDrawn = false;
}

namespace
{
// x * 4096 truncated towards zero, what static_cast<std::int32_t>(x *
// 4096.0f) gives for |x| < 2^19, from the float's bits: no soft-float call
// (the ARM9 has no FPU: ~50-100 cycles each).
std::int32_t toFixed12(float x)
{
	std::uint32_t bits;
	std::memcpy(&bits, &x, sizeof(bits));
	const int shift = 138 - static_cast<int>((bits >> 23) & 0xffu); // x * 4096 = mantissa >> shift
	if (shift > 23)
		return 0;
	if (shift < -7)
		return (bits >> 31) != 0 ? -0x7fffffff : 0x7fffffff; // out of range (or not a number)
	const std::int32_t mantissa = static_cast<std::int32_t>((bits & 0x7fffffu) | 0x800000u);
	const std::int32_t magnitude = shift >= 0 ? mantissa >> shift : mantissa << -shift;
	return (bits >> 31) != 0 ? -magnitude : magnitude;
}

std::int32_t clamp12(std::int32_t x)
{
	return x < 0 ? 0 : (x > 4096 ? 4096 : x);
}

// from + (to - from) * t, all 4.12.
std::int32_t mix12(std::int32_t from, std::int32_t to, std::int32_t t)
{
	return from + (((to - from) * t) >> 12);
}

// How much of the sun the eye sees (4.12), smoothed over a few frames.
std::int32_t g_sunSeen = 0;

// The sun's path is in the X-Y plane: walks the ray from the eye towards it
// (sx, sy, 0; 4.12) a block at a time and asks the height map whether it
// passes under the terrain (trees included; glass does not count) before it
// is above anything that could hide it.
bool dsiSunRayClear(World *world, double x, double y, double z, std::int32_t sx, std::int32_t sy)
{
	if (sy < 123) // 0.03
		return false;
	if (y >= 256.0)
		return true;
	const int zi = static_cast<int>(std::floor(z));
	// In 1/256 block from the eye's column: no float per step. The z row of
	// the height map is looked up again only in a new chunk (z stays), and
	// read straight (Chunk::getHeightValue() is a virtual call).
	const double fx = std::floor(x);
	const int x0 = static_cast<int>(fx);
	int px = static_cast<int>((x - fx) * 256.0);
	int py = static_cast<int>(std::floor(y * 256.0));
	const int dx = sx >> 4, dy = sy >> 4;
	int chunkX = 0;
	bool haveChunk = false;
	const std::int16_t *row = nullptr;
	for (int step = 0; step < 48; ++step, px += dx, py += dy)
	{
		if (py >= 256 * 256)
			return true;
		const int cx = x0 + (px >> 8);
		if (!haveChunk || (cx >> 4) != chunkX)
		{
			chunkX = cx >> 4;
			haveChunk = true;
			Chunk *chunk = world->dsiLoadedChunk(chunkX, zi >> 4);
			// An empty chunk's height is 0 (EmptyChunk::getHeightValue()).
			row = chunk != nullptr && !chunk->isEmpty() ? chunk->heightMap + ((zi & 15) << 4) : nullptr;
		}
		const int height = row != nullptr ? row[cx & 15] : 0;
		if (py < height * 256)
			return false;
	}
	return true;
}

// Whether a disc round (dx, dy, 0) * distance, of radius * distance, can
// reach inside this frame's four side planes (beyond the far plane it is not
// tested: the projection's own far plane lies further out). Planes as {x, y,
// w} (4.12), direction and radius 4.12, distance 24.8 (up to ~800 blocks).
bool dsiDiscOnScreen(const std::int32_t planes[4][3], std::int32_t dx, std::int32_t dy, std::int32_t distance8,
	std::int32_t radius)
{
	for (int i = 0; i < 4; ++i)
	{
		const std::int32_t *p = planes[i];
		const std::int32_t reach = ((p[0] * dx + p[1] * dy) >> 12) + radius;
		if (reach * distance8 + (p[2] << 8) < 0)
			return false;
	}
	return true;
}

// A colour (4.12 a channel) as RGB15, rounded as renderClearColor() rounds
// the sky: a rim of the sky's colour melts into it.
std::uint16_t rgb15(const std::int32_t c[3])
{
	unsigned out = 0;
	for (int i = 0; i < 3; ++i)
		out |= static_cast<unsigned>((clamp12(c[i]) * 31 + 2048) >> 12) << (5 * i);
	return static_cast<std::uint16_t>(out);
}

// v (4.12) scaled to unit length, with the hardware square root and divider.
void normalize12(std::int32_t v[3])
{
	int shift = 0;
	while (std::abs(v[0]) + std::abs(v[1]) + std::abs(v[2]) > (32767 << shift))
		++shift;
	const std::int32_t a = v[0] >> shift, b = v[1] >> shift, c = v[2] >> shift;
	const std::int32_t length = static_cast<std::int32_t>(
		sqrtf32(static_cast<std::uint32_t>((a * a + b * b + c * c) >> 12)));
	if (length < 4)
		return;
	const std::int32_t inverse = divf32(4096, length);
	v[0] = (a * inverse) >> 12;
	v[1] = (b * inverse) >> 12;
	v[2] = (c * inverse) >> 12;
}

// One lens spot, `along` (4.12) times the sun's offset from the middle of the
// view beyond it, on the line through both: the point Q = l + along (l - s)
// (l: the look, s: the sun, 4.12; its depth along l is 1 + along (1 -
// facing)). Drawn flat to the screen (right, up: the camera's axes, unit),
// round on it as a real lens spot: `radius` (4.12) the tangent from the
// middle of the view.
DSI_SHADER_CODE void dsiLensSpot(const std::int32_t l[3], const std::int32_t s[2], std::int32_t facing,
	const std::int32_t right[3], const std::int32_t up[3], std::int32_t along, std::int32_t radius,
	std::uint16_t colour, int alpha31, int polyId)
{
	if (alpha31 < 1)
		return;
	const std::int32_t depth = 4096 + ((along * (4096 - facing)) >> 12);
	const std::int32_t frame[9] = {(right[0] * depth) >> 12, (right[1] * depth) >> 12, (right[2] * depth) >> 12,
		(up[0] * depth) >> 12, (up[1] * depth) >> 12, (up[2] * depth) >> 12, l[0] + ((along * (l[0] - s[0])) >> 12),
		l[1] + ((along * (l[1] - s[1])) >> 12), l[2] + ((along * l[2]) >> 12)};
	const std::int32_t radii[3] = {radius, 0, 0};
	const std::uint16_t colours[3] = {colour, colour, colour};
	dsiDrawSkyDisc(frame, radii, colours, alpha31, polyId);
}

// The wind in fixed point: angles in libnds's units (DEGREES_IN_CIRCLE, 32768
// a turn), its 4.12 sines, the gust in 4.12. The ARM9 has no FPU: in floats,
// these ~60 sines and ~200 products a tick took ~1.5 ms on the DS.
inline int dsiWindSin(std::uint32_t angle)
{
	return sinLerp(static_cast<s16>(angle & (DEGREES_IN_CIRCLE - 1)));
}

// A plant's tile bends from the ground: rows move sideways more the higher
// they are (the square of the height), the top up to amplitude8 / 256 pixels,
// see-through behind. 36-tick sway, each kind at its own phase.
DSI_SHADER_CODE void dsiWindPlant(int atlas, std::uint32_t tick, int gust12, int tile, int amplitude8, std::uint32_t phase)
{
	alignas(4) signed char shift[16];
	// top * ((15 - y) / 15)^2, rounded: top in 4.12 times 2^16 / 225 (~291),
	// over 2^28. 0.1745 rad a tick.
	const int top12 = ((amplitude8 * gust12) >> 8) * dsiWindSin(tick * 910u + phase) >> 12;
	const int k = top12 * 291;
	// k d^2 for d = 15 - y, from the top row down by differences: d^2 -
	// (d - 1)^2 = 2d - 1. The same integers, without a product a row.
	int kdd = k * 225, step = k * 29; // k (2 * 15 - 1)
	for (int y = 0; y < 16; ++y)
	{
		shift[y] = static_cast<signed char>((kdd + (1 << 27)) >> 28);
		kdd -= step;
		step -= 2 * k;
	}
	dsiSwayTerrainTile(atlas, tile, shift, false);
}

// Leaves rustle: rows move a column one way or the other in a wave that runs
// down the tile, round the tile (it repeats across the block).
DSI_SHADER_CODE void dsiWindLeaves(int atlas, std::uint32_t tick, int gust12, int tile, std::uint32_t phase)
{
	alignas(4) signed char shift[16];
	const int a12 = (gust12 * 3686) >> 12; // 0.9 pixels at gust 1
	std::uint32_t angle = tick * 1170u + phase; // 0.2244 rad a tick
	// An eighth of a turn a row: two whole waves a tile, so it also repeats
	// from block to block upwards. Row y + 8 is a whole turn on: the same.
	for (int y = 0; y < 8; ++y, angle += 4096u)
		shift[y] = shift[y + 8] = static_cast<signed char>((a12 * dsiWindSin(angle) + (1 << 23)) >> 24);
	dsiSwayTerrainTile(atlas, tile, shift, true);
}
} // namespace

DSI_SHADER_CODE void dsiShaderGlareFrame()
{
	if (!g_skyDrawn)
	{
		dsiSetSunGlare(0);
		g_dsiShaderGlareOn = false;
	}
	g_skyDrawn = false;
}

DSI_SHADER_CODE void dsiShaderSky(Minecraft *mc, const EntityRenderer *renderer, float partialTicks)
{
	g_skyDrawn = true;
	World *world = mc->theWorld;
	EntityLiving *eye = mc->renderViewEntity;
	int glare = 0;
	if (world != nullptr && eye != nullptr && world->worldProvider != nullptr && world->worldProvider->func_48217_e() &&
		Config::isSunMoonEnabled() && !renderer->dsiViewInFluid)
	{
		// This frame's frustum, worked out before the sky (camera relative, as
		// the sky is drawn): its near plane faces the way the camera looks.
		// All in fixed point from here (4.12 unless said).
		const ClippingHelper *frustum = ClippingHelperImpl::current();
		const float angle = world->getCelestialAngle(partialTicks) * 6.2831853f;
		const std::int32_t sx = toFixed12(-MathHelper::sin(angle)), sy = toFixed12(MathHelper::cos(angle));
		const std::int32_t clear = 4096 - toFixed12(world->getRainStrength(partialTicks));
		// Beyond the terrain (its corners are ~1.42 far planes away), inside
		// the projection's far plane (2): a glow rim is ~1.1 times as far.
		const std::int32_t distance8 = toFixed12(renderer->farPlaneDistance * 1.6f) >> 4;
		// Outer edges of the sun's and the moon's glow, times distance.
		constexpr std::int32_t kSunRim = 1843, kMoonRim = 901; // 0.45, 0.22
		bool sun = sy > -819 && clear > 204, moon = sy < 819 && clear > 204; // -0.2, 0.2, 0.05
		if (sun || moon)
		{
			std::int32_t planes[4][3];
			for (int i = 0; i < 4; ++i)
			{
				planes[i][0] = toFixed12(frustum->frustum[i][0]);
				planes[i][1] = toFixed12(frustum->frustum[i][1]);
				planes[i][2] = toFixed12(frustum->frustum[i][3]);
			}
			sun = sun && dsiDiscOnScreen(planes, sx, sy, distance8, kSunRim);
			moon = moon && dsiDiscOnScreen(planes, -sx, -sy, distance8, kMoonRim);
		}
		if (sun || moon)
		{
			// The frame across, across again and along: u = (sy, -sx, 0),
			// v = (0, 0, 1), dir = +-(sx, sy, 0), times distance (20.12).
			const std::int32_t sxd = (sx * distance8) >> 8, syd = (sy * distance8) >> 8, dd = distance8 << 4;
			const std::int32_t sky[3] = {toFixed12(renderer->fogColorRed), toFixed12(renderer->fogColorGreen),
				toFixed12(renderer->fogColorBlue)};
			const std::uint16_t rim = rgb15(sky);
			if (sun)
			{
				// White-gold high up, orange near the horizon.
				const std::int32_t low = clamp12(4096 - ((sy * 11703) >> 12)); // 1 - sy / 0.35
				std::int32_t core[3] = {4096, 3973 - ((1024 * low) >> 12), 3523 - ((1884 * low) >> 12)};
				std::int32_t glow[3];
				for (int c = 0; c < 3; ++c)
				{
					core[c] = mix12(sky[c], core[c], clear);
					glow[c] = mix12(sky[c], core[c], 1843); // 0.45
				}
				const std::int32_t frame[9] = {syd, -sxd, 0, 0, 0, dd, sxd, syd, 0};
				const std::int32_t radii[3] = {307, 696, kSunRim}; // 0.075, 0.17
				const std::uint16_t colours[3] = {rgb15(core), rgb15(glow), rim};
				dsiDrawSkyDisc(frame, radii, colours, 31, 0);
			}
			if (moon)
			{
				std::int32_t core[3] = {3441, 3564, 3850}; // 0.84, 0.87, 0.94
				std::int32_t glow[3];
				for (int c = 0; c < 3; ++c)
				{
					core[c] = mix12(sky[c], core[c], clear);
					glow[c] = mix12(sky[c], core[c], 901); // 0.22
				}
				const std::int32_t frame[9] = {syd, -sxd, 0, 0, 0, dd, -sxd, -syd, 0};
				const std::int32_t radii[3] = {205, 348, kMoonRim}; // 0.05, 0.085
				const std::uint16_t colours[3] = {rgb15(core), rgb15(glow), rim};
				dsiDrawSkyDisc(frame, radii, colours, 31, 0);
			}
		}

		// Glare: within ~20 degrees of a sun the eye can see.
		std::int32_t strength = 0;
		const float *lookF = frustum->frustum[5];
		const std::int32_t look[3] = {toFixed12(lookF[0]), toFixed12(lookF[1]), toFixed12(lookF[2])};
		const std::int32_t facing = (look[0] * sx + look[1] * sy) >> 12;
		if (sy > 0 && clear > 204 && facing > 3276) // 0.8
		{
			// Within ~37 degrees: the sun is about on the screen.
			const bool seen = dsiSunRayClear(world, eye->posX, eye->posY, eye->posZ, sx, sy);
			g_sunSeen += (((seen ? 4096 : 0) - g_sunSeen) * 1229) >> 12; // 0.3
			const std::int32_t shown = (((g_sunSeen * clamp12(sy * 3 + 2048)) >> 12) * clear) >> 12;
			// The glare, looking within ~20 degrees of it.
			strength = clamp12(((facing - 3850) * 68267) >> 12); // (facing - 0.94) / 0.06
			strength = (((strength * strength) >> 12) * shown) >> 12;
			// The lens spots as soon as it is on the screen, fullest ~8
			// degrees from the middle of the view.
			const std::int32_t flare = (clamp12(((facing - 3276) * 21558) >> 12) * shown) >> 12; // / 0.19
			if (flare > 409) // 0.1
			{
				// Flat to the screen: the camera's right and up axes, the rows
				// of its position matrix (which may be scaled).
				const float *m = frustum->modelviewMatrix;
				std::int32_t right[3] = {toFixed12(m[0]), toFixed12(m[4]), toFixed12(m[8])};
				std::int32_t up[3] = {toFixed12(m[1]), toFixed12(m[5]), toFixed12(m[9])};
				normalize12(right);
				normalize12(up);
				// On the line from the sun through the middle of the view; each
				// its own polygon ID, so they also blend over one another.
				const std::int32_t sun2[2] = {sx, sy};
				dsiLensSpot(look, sun2, facing, right, up, 2253, 205, RGB15(31, 27, 17),
					(3 * 4096 + 6 * flare + 2048) >> 12, 60); // 0.55, 0.05
				dsiLensSpot(look, sun2, facing, right, up, 4915, 348, RGB15(17, 28, 22),
					(2 * 4096 + 5 * flare + 2048) >> 12, 61); // 1.2, 0.085
				dsiLensSpot(look, sun2, facing, right, up, 7782, 143, RGB15(22, 19, 31),
					(3 * 4096 + 6 * flare + 2048) >> 12, 62); // 1.9, 0.035
			}
		}
		else if (sy > 0 && clear > 204)
			g_sunSeen = (g_sunSeen * 2867) >> 12; // 0.7: not near the view, fading as if hidden
		else
			g_sunSeen = 0;
		glare = (strength * 6 + 2048) >> 12;
	}
	if (glare != 0 || g_dsiShaderGlareOn)
	{
		dsiSetSunGlare(glare);
		g_dsiShaderGlareOn = glare != 0;
	}
}

DSI_SHADER_CODE void dsiSkySunMoon(Minecraft *mc, const EntityRenderer *renderer, float partialTicks)
{
	World *world = mc->theWorld;
	if (world == nullptr || mc->renderViewEntity == nullptr || world->worldProvider == nullptr ||
		!world->worldProvider->func_48217_e() || !Config::isSunMoonEnabled() || renderer->dsiViewInFluid)
		return;
	// Where the sky would draw them (RenderGlobal::renderSky()), one side
	// along the world's z. The sky's squares are 30 wide at 100 for the sun
	// and 20 for the moon (tangents 0.3 and 0.2), but its textures light only
	// their middle; assets.pak's are one colour edge to edge, so the whole
	// square came out too big (user report). Half of each here: tangents
	// 0.15 and 0.1. The textures' own colours, untextured. Fading
	// out with rain, as the sky's do. 4.12 from here.
	const float angle = world->getCelestialAngle(partialTicks) * 6.2831853f;
	const std::int32_t sx = toFixed12(-MathHelper::sin(angle)), sy = toFixed12(MathHelper::cos(angle));
	const std::int32_t clear = 4096 - toFixed12(world->getRainStrength(partialTicks));
	const int alpha31 = (31 * clamp12(clear) + 2048) >> 12;
	constexpr std::int32_t kSunHalf = 614, kMoonHalf = 410; // 0.15, 0.1
	// Not wholly below the horizon, nor faded out.
	bool sun = sy > -kSunHalf && alpha31 > 0, moon = sy < kMoonHalf && alpha31 > 0;
	if (!sun && !moon)
		return;
	const std::int32_t distance8 = toFixed12(renderer->farPlaneDistance * 1.6f) >> 4; // see dsiShaderSky()
	const ClippingHelper *frustum = ClippingHelperImpl::current();
	std::int32_t planes[4][3];
	for (int i = 0; i < 4; ++i)
	{
		planes[i][0] = toFixed12(frustum->frustum[i][0]);
		planes[i][1] = toFixed12(frustum->frustum[i][1]);
		planes[i][2] = toFixed12(frustum->frustum[i][3]);
	}
	// The corners are half * sqrt(2) from the middle.
	sun = sun && dsiDiscOnScreen(planes, sx, sy, distance8, (kSunHalf * 5793) >> 12);
	moon = moon && dsiDiscOnScreen(planes, -sx, -sy, distance8, (kMoonHalf * 5793) >> 12);
	const std::int32_t sxd = (sx * distance8) >> 8, syd = (sy * distance8) >> 8, dd = distance8 << 4;
	if (sun)
	{
		const std::int32_t frame[9] = {syd, -sxd, 0, 0, 0, dd, sxd, syd, 0};
		dsiDrawSkyQuad(frame, kSunHalf, RGB15(31, 29, 15), alpha31, 59); // 255, 240, 120
	}
	if (moon)
	{
		const std::int32_t frame[9] = {syd, -sxd, 0, 0, 0, dd, -sxd, -syd, 0};
		dsiDrawSkyQuad(frame, kMoonHalf, RGB15(27, 27, 28), alpha31, 59); // 220, 220, 230
	}
}

namespace
{
struct CloudMask
{
	std::uint8_t *texels;
	int width, height;
};

// A row of clouds.png into the mask: 2 bits a texel (the leftmost in a byte's
// low bits), 1 where the texel is more than half opaque.
bool cloudMaskRow(void *user, int y, const unsigned char *rgba, int width, int height)
{
	CloudMask *mask = static_cast<CloudMask *>(user);
	if (width != mask->width || height != mask->height || y < 0 || y >= height)
		return false;
	std::uint8_t *row = mask->texels + static_cast<std::size_t>(y) * (width >> 2);
	for (int x = 0; x < width; x += 4)
	{
		unsigned bits = 0;
		for (int k = 0; k < 4; ++k)
			bits |= (rgba[(x + k) * 4 + 3] >= 128 ? 1u : 0u) << (k * 2);
		row[x >> 2] = static_cast<std::uint8_t>(bits);
	}
	return true;
}

// clouds.png of the texture pack in use, decoded a row at a time (the PNG
// reader's own rows and inflate window, ~40 KB, and the mask, 16 KB at
// 256x256, until it is uploaded): never the whole image in RGBA (256 KB).
DSI_SHADER_CODE bool dsiLoadCloudTexture(RenderEngine *engine)
{
	std::unique_ptr<std::istream> in(engine->getResourceAsStream("/environment/clouds.png"));
	if (in == nullptr || !*in)
		return false;
	int w = 0, h = 0;
	if (!dsiPngPeekSize(*in, w, h) || w < 8 || h < 8 || w > 256 || h > 256 || (w & (w - 1)) != 0 || (h & (h - 1)) != 0)
		return false;
	std::unique_ptr<std::uint8_t[]> texels(new (std::nothrow) std::uint8_t[static_cast<std::size_t>(w) * h / 4]);
	if (texels == nullptr)
		return false;
	CloudMask mask = {texels.get(), w, h};
	return dsiPngDecodeRows(*in, cloudMaskRow, &mask) && dsiCloudTextureCreate(w, h, texels.get());
}

inline std::uint8_t to5(float c)
{
	const int v = static_cast<int>(c * 31.0f + 0.5f);
	return static_cast<std::uint8_t>(v < 0 ? 0 : (v > 31 ? 31 : v));
}
} // namespace

DSI_SHADER_CODE void dsiSkyClouds(Minecraft *mc, const EntityRenderer *renderer, int cloudTicks, float partialTicks)
{
	static bool s_failed = false;
	if (Config::isCloudsOff())
	{
		// Off: the texture's VRAM back, and a load that failed is tried again
		// when they are turned on.
		dsiCloudTextureRelease();
		s_failed = false;
		return;
	}
	World *world = mc->theWorld;
	EntityLiving *eye = mc->renderViewEntity;
	if (world == nullptr || eye == nullptr || world->worldProvider == nullptr || !world->worldProvider->func_48217_e() ||
		renderer->dsiViewInFluid)
		return;
	if (!dsiCloudTextureReady())
	{
		if (s_failed)
			return;
		if (!dsiLoadCloudTexture(mc->renderEngine))
		{
			s_failed = true;
			return;
		}
	}
	// As RenderGlobal::renderClouds() places them: the layer at the cloud
	// height (+ 0.33) over the eye, the texture 2048 blocks across and moving
	// 0.03 blocks a tick along x. Colour as the world gives it, alpha 0.8.
	const double ex = eye->prevPosX + (eye->posX - eye->prevPosX) * static_cast<double>(partialTicks);
	const double ez = eye->prevPosZ + (eye->posZ - eye->prevPosZ) * static_cast<double>(partialTicks);
	const float ey = static_cast<float>(eye->lastTickPosY + (eye->posY - eye->lastTickPosY) * static_cast<double>(partialTicks));
	double u = ex + static_cast<double>(static_cast<float>(cloudTicks) + partialTicks) * static_cast<double>(0.03f);
	double v = ez;
	u -= std::floor(u / 2048.0) * 2048.0;
	v -= std::floor(v / 2048.0) * 2048.0;
	const float height = world->worldProvider->getCloudHeight() - ey + 0.33f;
	Vec3D *colour = world->getCloudFogColor(partialTicks);
	const std::uint8_t cloud5[3] = {to5(static_cast<float>(colour->xCoord)), to5(static_cast<float>(colour->yCoord)),
		to5(static_cast<float>(colour->zCoord))};
	const std::uint8_t sky5[3] = {to5(renderer->fogColorRed), to5(renderer->fogColorGreen), to5(renderer->fogColorBlue)};
	// 256 blocks round (the 16x16 grid of 32 RenderGlobal draws elsewhere),
	// in 60 quads.
	constexpr int kRadius = 256;
	const std::int32_t u12 = static_cast<std::int32_t>(u * 4096.0), v12 = static_cast<std::int32_t>(v * 4096.0);
	// One depth for the whole layer: half a far plane distance beyond the
	// terrain's far corners (~1.42), short of the sun and the moon (1.6).
	if (!dsiSkyFarDepthBegin(toFixed12(renderer->farPlaneDistance * 1.5f)))
		return;
	// The view direction, as EntityRenderer::orientCamera() turns it (the
	// front view looks back). Cells are cut 1/4 of the height to the layer in
	// front of the eye (2 to 8 blocks): with the screen's corners under 50
	// degrees off the view, nothing that near is in view at that height. The
	// third-person cameras sit up to 4 blocks from the eye: 4 more.
	const float yawDeg = eye->prevRotationYaw + (eye->rotationYaw - eye->prevRotationYaw) * partialTicks +
		(mc->gameSettings->thirdPersonView == 2 ? 180.0f : 0.0f);
	float pitchDeg = eye->prevRotationPitch + (eye->rotationPitch - eye->prevRotationPitch) * partialTicks;
	if (mc->gameSettings->thirdPersonView == 2)
		pitchDeg = -pitchDeg;
	const float yaw = yawDeg * 0.017453292f, pitch = pitchDeg * 0.017453292f;
	const float cp = std::cos(pitch);
	const std::int32_t forward12[3] = {toFixed12(-std::sin(yaw) * cp), toFixed12(-std::sin(pitch)), toFixed12(std::cos(yaw) * cp)};
	float nearBlocks = std::fabs(height) * 0.25f;
	nearBlocks = nearBlocks < 2.0f ? 2.0f : (nearBlocks > 8.0f ? 8.0f : nearBlocks);
	if (mc->gameSettings->thirdPersonView != 0)
		nearBlocks += 4.0f;
	dsiDrawCloudLayer(kRadius, toFixed12(height), u12, v12, cloud5, sky5, 25, 58, forward12, toFixed12(nearBlocks));
	dsiSkyFarDepthEnd();
}

DSI_SHADER_CODE void dsiShaderWindTick(Minecraft *mc)
{
	static bool s_waitRestore = false;
	static int s_leaves = -1;
	const bool on = mc->gameSettings != nullptr && mc->gameSettings->shaders && mc->theWorld != nullptr &&
		mc->renderEngine != nullptr && Block::leaves != nullptr;
	if (!on || (Block::leaves != nullptr && Block::leaves->blockIndexInTexture != s_leaves && g_dsiShaderWindOn))
	{
		// Off, or the leaves switched tiles (Fancy Graphics): every moved
		// tile goes back as it was, after the next swap.
		if (g_dsiShaderWindOn)
		{
			dsiSwayTerrainTile(0, -1, nullptr, false);
			g_dsiShaderWindOn = false;
			s_waitRestore = true;
		}
		return;
	}
	if (s_waitRestore)
	{
		if (g_dsiSwayPending)
			return;
		s_waitRestore = false;
	}
	static CachedTextureId s_terrain;
	const int atlas = s_terrain.get(mc->renderEngine, "/terrain.png");
	if (atlas <= 0)
		return;
	g_dsiShaderWindOn = true;
	s_leaves = Block::leaves->blockIndexInTexture;

	static std::uint32_t s_tick = 0;
	const std::uint32_t t = ++s_tick;
	// Gusts over 8 seconds (0.0393 rad a tick): 0.7 + 0.3 * sin, times
	// 1 + 0.6 * rain.
	const int rain12 = static_cast<int>(mc->theWorld->getRainStrength(1.0f) * 4096.0f);
	const int gust12 = ((2867 + ((1229 * dsiWindSin(t * 205u)) >> 12)) * (4096 + ((2458 * rain12) >> 12))) >> 12;
	// Amplitudes in 1/256 pixel, phases in 1/32768 turn.
	dsiWindPlant(atlas, t, gust12, 39, 563, 0);     // tall grass: 2.2 px
	dsiWindPlant(atlas, t, gust12, 56, 563, 6780);  // fern: 2.2 px, 1.3 rad
	dsiWindPlant(atlas, t, gust12, 55, 333, 10952); // dead shrub: 1.3 px, 2.1 rad
	dsiWindPlant(atlas, t, gust12, 13, 461, 3651);  // dandelion: 1.8 px, 0.7 rad
	dsiWindPlant(atlas, t, gust12, 12, 461, 13559); // rose: 1.8 px, 2.6 rad
	dsiWindPlant(atlas, t, gust12, 15, 333, 9909);  // saplings: oak, spruce, birch, jungle
	dsiWindPlant(atlas, t, gust12, 63, 282, 2086);
	dsiWindPlant(atlas, t, gust12, 79, 333, 15646);
	dsiWindPlant(atlas, t, gust12, 30, 282, 5737);
	dsiWindLeaves(atlas, t, gust12, s_leaves, 0);           // oak and birch
	dsiWindLeaves(atlas, t, gust12, s_leaves + 80, 10430);  // spruce: 2 rad
	dsiWindLeaves(atlas, t, gust12, s_leaves + 144, 20861); // jungle: 4 rad
}
