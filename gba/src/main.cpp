// OptiCraft GBA -- experimental prototype.
//
// A 256 x 256 world (a height map: 64 KB of EWRAM), one chunk of it (16 x 16
// columns around the player) meshed into faces -- vertical runs of a column
// side merged into one quad -- and drawn by a software rasterizer that runs
// from IWRAM in ARM state: 120 x 80 pixels of 8-bit colour, which the GBA's
// mode 4 background scales up 2x in hardware. Textures are the game's,
// halved to 8 x 8 and reduced to 60 colours in 4 shades (assets.h, generated
// at build time). Everything on the one screen: the hotbar and crosshair are
// sprites. No sound. Below the player, at most 3 blocks are drawn.

#include <stdint.h>
#include "assets.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

#define REG16(a) (*(volatile u16 *)(a))
#define REG32(a) (*(volatile u32 *)(a))
#define DISPCNT REG16(0x04000000)
#define VCOUNT REG16(0x04000006)
#define BG2PA REG16(0x04000020)
#define BG2PB REG16(0x04000022)
#define BG2PC REG16(0x04000024)
#define BG2PD REG16(0x04000026)
#define BG2X REG32(0x04000028)
#define BG2Y REG32(0x0400002C)
#define TM0CNT_L REG16(0x04000100)
#define TM0CNT_H REG16(0x04000102)
#define KEYINPUT REG16(0x04000130)
#define WAITCNT REG16(0x04000204)

#define PAL_BG ((volatile u16 *)0x05000000)
#define PAL_OBJ ((volatile u16 *)0x05000200)
#define VRAM_PAGE0 ((volatile u32 *)0x06000000)
#define VRAM_PAGE1 ((volatile u32 *)0x0600A000)
#define OBJ_TILES ((volatile u32 *)0x06014000) // first OBJ tile usable in bitmap modes: 512
#define OAM ((volatile u16 *)0x07000000)

#define KEY_A 0x0001
#define KEY_B 0x0002
#define KEY_SELECT 0x0004
#define KEY_START 0x0008
#define KEY_RIGHT 0x0010
#define KEY_LEFT 0x0020
#define KEY_UP 0x0040
#define KEY_DOWN 0x0080
#define KEY_R 0x0100
#define KEY_L 0x0200

#define IWRAM_CODE __attribute__((section(".iwram.code"), target("arm"), noinline))
#define IWRAM_DATA __attribute__((section(".iwram.data")))
#define EWRAM_BSS __attribute__((section(".ewram_bss")))

extern "C" {
void *memcpy(void *d, const void *s, unsigned n)
{
	u8 *dd = (u8 *)d;
	const u8 *ss = (const u8 *)s;
	while (n--)
		*dd++ = *ss++;
	return d;
}
void *memset(void *d, int c, unsigned n)
{
	u8 *dd = (u8 *)d;
	while (n--)
		*dd++ = (u8)c;
	return d;
}
void *memmove(void *d, const void *s, unsigned n)
{
	u8 *dd = (u8 *)d;
	const u8 *ss = (const u8 *)s;
	if (dd < ss)
		while (n--)
			*dd++ = *ss++;
	else
		while (n--)
			dd[n] = ss[n];
	return d;
}
}

// ---------------------------------------------------------------- tables
static s16 g_sin[256]; // 1.14 fixed point; cos(a) = g_sin[(a + 64) & 255]
static inline s32 SIN(int a) { return g_sin[a & 255]; }
static inline s32 COS(int a) { return g_sin[(a + 64) & 255]; }

static void buildSinTable()
{
	// Angle addition from one step (soft-float doubles, once at boot).
	const double c1 = 0.99969881869620425, s1 = 0.024541228522912288;
	double c = 1.0, s = 0.0;
	for (int k = 0; k < 256; ++k)
	{
		g_sin[k] = (s16)(s * 16384.0 + (s >= 0 ? 0.5 : -0.5));
		const double nc = c * c1 - s * s1;
		s = s * c1 + c * s1;
		c = nc;
	}
}

IWRAM_DATA static u16 g_recip[128]; // 65536 / n (n >= 1), span gradients
static void buildRecip()
{
	g_recip[0] = 0xFFFF;
	for (int n = 1; n < 128; ++n)
		g_recip[n] = (u16)(65536 / n > 0xFFFF ? 0xFFFF : 65536 / n);
}

// ---------------------------------------------------------------- world
enum { WORLD = 256, SEA = 62 };
enum Surface : u8 { SURF_GRASS, SURF_SAND, SURF_STONE, SURF_SNOW };
EWRAM_BSS static u8 g_height[WORLD * WORLD]; // top solid block y per column

static inline u32 hash2(s32 x, s32 z, u32 seed)
{
	u32 h = (u32)x * 374761393u + (u32)z * 668265263u + seed * 2246822519u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return h ^ (h >> 16);
}

// Value noise 0..255 at lattice spacing 1 << shift, smoothstep-interpolated.
static int valueNoise(s32 x, s32 z, int shift, u32 seed)
{
	const s32 xi = x >> shift, zi = z >> shift;
	const s32 mask = (1 << shift) - 1;
	s32 fx = ((x & mask) << 8) >> shift, fz = ((z & mask) << 8) >> shift; // 0..255
	fx = (fx * fx * (768 - 2 * fx)) >> 16;
	fz = (fz * fz * (768 - 2 * fz)) >> 16;
	const s32 a = hash2(xi, zi, seed) & 255, b = hash2(xi + 1, zi, seed) & 255;
	const s32 c = hash2(xi, zi + 1, seed) & 255, d = hash2(xi + 1, zi + 1, seed) & 255;
	const s32 ab = a + (((b - a) * fx) >> 8);
	const s32 cd = c + (((d - c) * fx) >> 8);
	return ab + (((cd - ab) * fz) >> 8);
}

static inline int heightAt(int x, int z)
{
	if (x < 0 || z < 0 || x >= WORLD || z >= WORLD)
		return -1;
	return g_height[z * WORLD + x];
}

static inline Surface surfaceOf(int h)
{
	if (h <= SEA + 1)
		return SURF_SAND;
	if (h >= 98)
		return SURF_SNOW;
	if (h >= 90)
		return SURF_STONE;
	return SURF_GRASS;
}

static int topTexture(int h)
{
	switch (surfaceOf(h))
	{
	case SURF_SAND: return TEX_SAND;
	case SURF_STONE: return TEX_STONE;
	case SURF_SNOW: return TEX_SNOW;
	default: return TEX_GRASS_TOP;
	}
}

// Texture of the block at depth d (0 = the top block) of a column.
static int sideTexture(int h, int d, int y)
{
	if (y == 0)
		return TEX_BEDROCK;
	switch (surfaceOf(h))
	{
	case SURF_SAND: return d <= 3 ? TEX_SAND : TEX_STONE;
	case SURF_STONE: return TEX_STONE;
	case SURF_SNOW: return d == 0 ? TEX_SNOW_SIDE : TEX_STONE;
	default: return d == 0 ? TEX_GRASS_SIDE : (d <= 3 ? TEX_DIRT : TEX_STONE);
	}
}

// ---------------------------------------------------------------- screen
enum { FB_W = 120, FB_H = 80, CX = 60, CY = 40, FOCAL = 86 };
IWRAM_DATA static u8 g_fb[FB_W * FB_H] __attribute__((aligned(4)));
EWRAM_BSS static u8 g_menuBuf[240 * 160] __attribute__((aligned(4)));
static int g_backPage = 1;

static void waitVBlank()
{
	while (VCOUNT >= 160) {}
	while (VCOUNT < 160) {}
}

static volatile u32 *backPage() { return g_backPage ? VRAM_PAGE1 : VRAM_PAGE0; }

static void flip()
{
	waitVBlank();
	DISPCNT = (DISPCNT & ~0x0010) | (g_backPage ? 0x0010 : 0);
	g_backPage ^= 1;
}

static void drawChar(u8 *buf, int stride, int h, int x, int y, char ch, u8 color, int scale)
{
	if (ch < 32 || ch > 127)
		return;
	const u8 *g = g_font[ch - 32];
	for (int row = 0; row < 8; ++row)
		for (int col = 0; col < 8; ++col)
			if (g[row] & (1 << col))
				for (int sy = 0; sy < scale; ++sy)
					for (int sx = 0; sx < scale; ++sx)
					{
						const int px = x + col * scale + sx, py = y + row * scale + sy;
						if (px >= 0 && px < stride && py >= 0 && py < h)
							buf[py * stride + px] = color;
					}
}

static int textWidth(const char *s, int scale)
{
	int w = 0;
	for (; *s; ++s)
		w += (*s >= 32 && *s < 128 ? g_fontWidth[*s - 32] : 4) * scale;
	return w;
}

static void drawText(u8 *buf, int stride, int h, int x, int y, const char *s, u8 color, int scale, bool shadow)
{
	for (; *s; ++s)
	{
		if (shadow)
			drawChar(buf, stride, h, x + scale, y + scale, *s, 7, scale);
		drawChar(buf, stride, h, x, y, *s, color, scale);
		x += (*s >= 32 && *s < 128 ? g_fontWidth[*s - 32] : 4) * scale;
	}
}

static void drawTextCentered(u8 *buf, int y, const char *s, u8 color, int scale)
{
	drawText(buf, 240, 160, (240 - textWidth(s, scale)) / 2, y, s, color, scale, true);
}

static void presentMenu()
{
	volatile u32 *dst = backPage();
	const u32 *src = (const u32 *)g_menuBuf;
	for (int i = 0; i < 240 * 160 / 4; ++i)
		dst[i] = src[i];
	flip();
}

static void menuBackground()
{
	const u8 *dirt = g_texShaded[TEX_DIRT][3];
	for (int y = 0; y < 160; ++y)
		for (int x = 0; x < 240; ++x)
			g_menuBuf[y * 240 + x] = dirt[((y >> 1) & 7) * 8 + ((x >> 1) & 7)];
}

// ---------------------------------------------------------------- faces
// dir: 0 top, 1 +X, 2 -X, 3 +Z, 4 -Z. A side face covers blocks yLo..yHi.
struct Face
{
	s16 x, z, yLo, yHi;
	u8 dir, tex;
};
enum { MAX_FACES = 1400 };
EWRAM_BSS static Face g_faces[MAX_FACES];
static int g_faceCount = 0;

static void addFace(int x, int z, int yLo, int yHi, int dir, int tex)
{
	if (g_faceCount >= MAX_FACES)
		return;
	Face &f = g_faces[g_faceCount++];
	f.x = (s16)x; f.z = (s16)z; f.yLo = (s16)yLo; f.yHi = (s16)yHi;
	f.dir = (u8)dir; f.tex = (u8)tex;
}

// Exposed side of column (x, z) facing a neighbour of height hn: blocks from
// max(hn + 1, clipY) to h, split where the texture changes (top block, the 3
// below it, the rest), each run one face.
static void addSide(int x, int z, int h, int hn, int dir, int clipY)
{
	int from = hn + 1;
	if (hn < SEA && hn >= 0)
		from = from > SEA + 1 ? from : SEA + 1; // opaque water hides what is below it
	if (hn < 0)
		from = 0; // the world's edge
	if (from < clipY)
		from = clipY;
	int y = h;
	while (y >= from)
	{
		const int tex = sideTexture(h, h - y, y);
		int lo = y;
		while (lo - 1 >= from && sideTexture(h, h - (lo - 1), lo - 1) == tex)
			--lo;
		addFace(x, z, lo, y, dir, tex);
		y = lo - 1;
	}
}

// One chunk around the player: the 16 x 16 columns from (px - 8, pz - 8).
static void buildFaces(int px, int pz, int feetY)
{
	g_faceCount = 0;
	const int clipY = feetY - 3;
	for (int z = pz - 8; z < pz + 8; ++z)
		for (int x = px - 8; x < px + 8; ++x)
		{
			const int h = heightAt(x, z);
			if (h < 0)
				continue;
			if (h < SEA)
				addFace(x, z, SEA, SEA, 0, TEX_WATER); // the water surface
			else if (h >= clipY)
				addFace(x, z, h, h, 0, topTexture(h));
			if (h < SEA && h >= clipY)
				addFace(x, z, h, h, 0, topTexture(h)); // the floor (seen from the water's edge)
			addSide(x, z, h, heightAt(x + 1, z), 1, clipY);
			addSide(x, z, h, heightAt(x - 1, z), 2, clipY);
			addSide(x, z, h, heightAt(x, z + 1), 3, clipY);
			addSide(x, z, h, heightAt(x, z - 1), 4, clipY);
		}
}

// ---------------------------------------------------------------- camera
struct Camera
{
	s32 x, y, z;   // world, 1 block = 256
	s32 yaw;       // 256 = a full turn, 8 fractional bits
	s32 pitch;     // same units, clamped
	s32 cy, sy, cp, sp;
};
static Camera g_cam;

// ---------------------------------------------------------------- polygons
struct Vtx
{
	s32 x, y, z;   // camera space, block = 256
	s32 u, v;      // texels, 16.16
};
struct ScreenVtx
{
	s32 x, y;      // pixels * 16
	s32 u, v;      // texels, 16.16
};
struct Poly
{
	ScreenVtx v[6];
	u8 n;
	u8 shade;
	u8 tex;
	s16 next;
};
enum { MAX_POLYS = 1100, BUCKETS = 512, NEAR = 40 };
EWRAM_BSS static Poly g_polys[MAX_POLYS];
static int g_polyCount;
EWRAM_BSS static s16 g_bucket[BUCKETS];

static void transform(s32 wx, s32 wy, s32 wz, s32 u, s32 v, Vtx &out)
{
	const Camera &c = g_cam;
	const s32 dx = wx - c.x, dy = wy - c.y, dz = wz - c.z;
	const s32 x1 = (dx * c.cy - dz * c.sy) >> 14;
	const s32 z1 = (dx * c.sy + dz * c.cy) >> 14;
	out.x = x1;
	out.y = (dy * c.cp - z1 * c.sp) >> 14;
	out.z = (dy * c.sp + z1 * c.cp) >> 14;
	out.u = u;
	out.v = v;
}

// Clips against z >= NEAR, projects, and files the polygon in its depth bucket.
static void emitPoly(const Vtx *in, int n, int shade, int tex)
{
	Vtx clipped[8];
	int m = 0;
	for (int i = 0; i < n; ++i)
	{
		const Vtx &a = in[i];
		const Vtx &b = in[(i + 1) % n];
		const bool ain = a.z >= NEAR, bin = b.z >= NEAR;
		if (ain)
			clipped[m++] = a;
		if (ain != bin)
		{
			const s32 t = ((NEAR - a.z) << 15) / (b.z - a.z); // 0..1 in 1.15
			Vtx &o = clipped[m++];
			o.x = a.x + (s32)(((s64)(b.x - a.x) * t) >> 15);
			o.y = a.y + (s32)(((s64)(b.y - a.y) * t) >> 15);
			o.z = NEAR;
			o.u = a.u + (s32)(((s64)(b.u - a.u) * t) >> 15);
			o.v = a.v + (s32)(((s64)(b.v - a.v) * t) >> 15);
		}
	}
	if (m < 3 || g_polyCount >= MAX_POLYS)
		return;
	Poly &p = g_polys[g_polyCount];
	s32 zsum = 0;
	bool anyOn = false;
	s32 minX = 0x7FFFFFFF, maxX = -0x7FFFFFFF, minY = 0x7FFFFFFF, maxY = -0x7FFFFFFF;
	for (int i = 0; i < m; ++i)
	{
		const Vtx &a = clipped[i];
		const s32 sx = (CX << 4) + (a.x * (FOCAL << 4)) / a.z;
		const s32 sy = (CY << 4) - (a.y * (FOCAL << 4)) / a.z;
		p.v[i].x = sx;
		p.v[i].y = sy;
		p.v[i].u = a.u;
		p.v[i].v = a.v;
		zsum += a.z;
		if (sx < minX) minX = sx;
		if (sx > maxX) maxX = sx;
		if (sy < minY) minY = sy;
		if (sy > maxY) maxY = sy;
	}
	anyOn = maxX >= 0 && minX < (FB_W << 4) && maxY >= 0 && minY < (FB_H << 4);
	if (!anyOn)
		return;
	p.n = (u8)m;
	p.shade = (u8)shade;
	p.tex = (u8)tex;
	int key = (zsum / m) >> 5;
	if (key >= BUCKETS)
		key = BUCKETS - 1;
	p.next = g_bucket[key];
	g_bucket[key] = (s16)g_polyCount;
	++g_polyCount;
}

static void emitFace(const Face &f)
{
	const Camera &c = g_cam;
	const s32 X = f.x * 256, Z = f.z * 256;
	const s32 yTop = (f.yHi + 1) * 256, yBot = f.yLo * 256;
	const s32 T = 8 << 16;
	const s32 V = (s32)(f.yHi - f.yLo + 1) * T;
	Vtx q[4];
	int shade;
	switch (f.dir)
	{
	case 0:
		if (c.y <= yTop)
			return;
		transform(X, yTop, Z, 0, 0, q[0]);
		transform(X + 256, yTop, Z, T, 0, q[1]);
		transform(X + 256, yTop, Z + 256, T, T, q[2]);
		transform(X, yTop, Z + 256, 0, T, q[3]);
		shade = 0;
		break;
	case 1:
		if (c.x <= X + 256)
			return;
		transform(X + 256, yTop, Z + 256, 0, 0, q[0]);
		transform(X + 256, yTop, Z, T, 0, q[1]);
		transform(X + 256, yBot, Z, T, V, q[2]);
		transform(X + 256, yBot, Z + 256, 0, V, q[3]);
		shade = 2;
		break;
	case 2:
		if (c.x >= X)
			return;
		transform(X, yTop, Z, 0, 0, q[0]);
		transform(X, yTop, Z + 256, T, 0, q[1]);
		transform(X, yBot, Z + 256, T, V, q[2]);
		transform(X, yBot, Z, 0, V, q[3]);
		shade = 2;
		break;
	case 3:
		if (c.z <= Z + 256)
			return;
		transform(X, yTop, Z + 256, 0, 0, q[0]);
		transform(X + 256, yTop, Z + 256, T, 0, q[1]);
		transform(X + 256, yBot, Z + 256, T, V, q[2]);
		transform(X, yBot, Z + 256, 0, V, q[3]);
		shade = 1;
		break;
	default:
		if (c.z >= Z)
			return;
		transform(X + 256, yTop, Z, 0, 0, q[0]);
		transform(X, yTop, Z, T, 0, q[1]);
		transform(X, yBot, Z, T, V, q[2]);
		transform(X + 256, yBot, Z, 0, V, q[3]);
		shade = 1;
		break;
	}
	if (q[0].z < NEAR && q[1].z < NEAR && q[2].z < NEAR && q[3].z < NEAR)
		return;
	emitPoly(q, 4, shade, f.tex);
}

// ---------------------------------------------------------------- rasterizer
IWRAM_DATA static s32 g_lx[FB_H], g_lu[FB_H], g_lv[FB_H];
IWRAM_DATA static s32 g_rx[FB_H], g_ru[FB_H], g_rv[FB_H];

// A convex polygon: each edge walked over the rows whose centre it crosses,
// keeping the leftmost and rightmost crossing per row with its texel; then
// each row's span filled with the affine texel walk.
IWRAM_CODE static void rasterPoly(const Poly &p)
{
	const u8 *tex = g_texShaded[p.tex][p.shade];
	int yMin = FB_H, yMax = -1;
	for (int i = 0; i < p.n; ++i)
	{
		const ScreenVtx *a = &p.v[i];
		const ScreenVtx *b = &p.v[i + 1 < p.n ? i + 1 : 0];
		if (a->y == b->y)
			continue;
		if (a->y > b->y)
		{
			const ScreenVtx *t = a;
			a = b;
			b = t;
		}
		int ys = (a->y + 7) >> 4, ye = (b->y + 7) >> 4;
		if (ys < 0) ys = 0;
		if (ye > FB_H) ye = FB_H;
		if (ys >= ye)
			continue;
		const s32 dy = b->y - a->y;
		const s32 dxdy = (s32)(((s64)(b->x - a->x) << 16) / dy);
		const s32 dudy = (s32)(((s64)(b->u - a->u) << 4) / dy);
		const s32 dvdy = (s32)(((s64)(b->v - a->v) << 4) / dy);
		const s32 off = (ys << 4) + 8 - a->y; // 12.4, the first row centre past a
		s32 x = (a->x << 12) + (s32)(((s64)dxdy * off) >> 4);
		s32 u = a->u + (s32)(((s64)dudy * off) >> 4);
		s32 v = a->v + (s32)(((s64)dvdy * off) >> 4);
		if (ys < yMin) yMin = ys;
		if (ye - 1 > yMax) yMax = ye - 1;
		for (int y = ys; y < ye; ++y)
		{
			if (x < g_lx[y]) { g_lx[y] = x; g_lu[y] = u; g_lv[y] = v; }
			if (x > g_rx[y]) { g_rx[y] = x; g_ru[y] = u; g_rv[y] = v; }
			x += dxdy;
			u += dudy;
			v += dvdy;
		}
	}
	for (int y = yMin; y <= yMax; ++y)
	{
		s32 lx = g_lx[y], rx = g_rx[y];
		g_lx[y] = 0x7FFFFFFF;
		g_rx[y] = -0x7FFFFFFF;
		int xs = (lx + 0x7FFF) >> 16, xe = (rx + 0x7FFF) >> 16;
		if (xe <= xs)
			continue;
		const int n = xe - xs;
		const u32 r = g_recip[n < 128 ? n : 127];
		const s32 dudx = ((g_ru[y] - g_lu[y]) >> 8) * (s32)r >> 8;
		const s32 dvdx = ((g_rv[y] - g_lv[y]) >> 8) * (s32)r >> 8;
		s32 u = g_lu[y], v = g_lv[y];
		if (xs < 0)
		{
			u -= dudx * xs;
			v -= dvdx * xs;
			xs = 0;
		}
		if (xe > FB_W)
			xe = FB_W;
		u8 *dst = g_fb + y * FB_W + xs;
		for (int x = xs; x < xe; ++x)
		{
			*dst++ = tex[((v >> 13) & 0x38) | ((u >> 16) & 7)];
			u += dudx;
			v += dvdx;
		}
	}
}

IWRAM_CODE static void clearFb()
{
	u32 *p = (u32 *)g_fb;
	for (int i = 0; i < FB_W * FB_H / 4; ++i)
		p[i] = 0; // palette 0: sky
}

IWRAM_CODE static void presentFb()
{
	volatile u32 *dst = backPage();
	const u32 *src = (const u32 *)g_fb;
	for (int y = 0; y < FB_H; ++y)
	{
		for (int i = 0; i < FB_W / 4; ++i)
			dst[i] = src[i];
		dst += 240 / 4;
		src += FB_W / 4;
	}
}

static void initRasterRows()
{
	for (int y = 0; y < FB_H; ++y)
	{
		g_lx[y] = 0x7FFFFFFF;
		g_rx[y] = -0x7FFFFFFF;
	}
}

static void renderWorld()
{
	g_cam.cy = COS(g_cam.yaw >> 8);
	g_cam.sy = SIN(g_cam.yaw >> 8);
	g_cam.cp = COS(g_cam.pitch >> 8);
	g_cam.sp = SIN(g_cam.pitch >> 8);
	for (int i = 0; i < BUCKETS; ++i)
		g_bucket[i] = -1;
	g_polyCount = 0;
	for (int i = 0; i < g_faceCount; ++i)
		emitFace(g_faces[i]);
	clearFb();
	for (int b = BUCKETS - 1; b >= 0; --b)
		for (int i = g_bucket[b]; i >= 0; i = g_polys[i].next)
			rasterPoly(g_polys[i]);
}

// ---------------------------------------------------------------- sprites
enum { TILE_CROSS = 512, TILE_SELECT = 514, TILE_ICON0 = 522, TILE_DIGIT0 = 594 };
static const u8 kHotbar[9] = {TEX_GRASS_TOP, TEX_DIRT, TEX_STONE, TEX_COBBLE, TEX_PLANKS,
                              TEX_LOG_SIDE, TEX_SAND, TEX_GLASS, TEX_BRICK};

static void objTile8bpp(int tile, const u8 *pix64)
{
	volatile u32 *dst = (volatile u32 *)((volatile u8 *)0x06010000 + tile * 32);
	for (int i = 0; i < 16; ++i)
		dst[i] = pix64[i * 4] | (pix64[i * 4 + 1] << 8) | (pix64[i * 4 + 2] << 16) | ((u32)pix64[i * 4 + 3] << 24);
}

// A 16 x 16 8bpp sprite image as its four 8 x 8 tiles (1D mapping order).
static void objSprite16(int tile, const u8 *pix256)
{
	u8 t[64];
	for (int q = 0; q < 4; ++q)
	{
		const int ox = (q & 1) * 8, oy = (q >> 1) * 8;
		for (int y = 0; y < 8; ++y)
			for (int x = 0; x < 8; ++x)
				t[y * 8 + x] = pix256[(oy + y) * 16 + ox + x];
		objTile8bpp(tile + q * 2, t);
	}
}

static void setObj(int i, int x, int y, int tile, bool big)
{
	OAM[i * 4 + 0] = (u16)((y & 0xFF) | 0x2000);                 // 8bpp, square
	OAM[i * 4 + 1] = (u16)((x & 0x1FF) | (big ? 0x4000 : 0));    // 16x16 or 8x8
	OAM[i * 4 + 2] = (u16)tile;
}

static void hideObj(int i) { OAM[i * 4 + 0] = 0x0200; }

static void setupSprites()
{
	for (int i = 0; i < 256; ++i)
		PAL_OBJ[i] = g_palette[i];
	for (int i = 0; i < 128; ++i)
		hideObj(i);
	u8 cross[64] = {0};
	for (int k = 1; k < 7; ++k)
	{
		cross[3 * 8 + k] = 2;
		cross[k * 8 + 3] = 2;
	}
	objTile8bpp(TILE_CROSS, cross);
	u8 sel[256] = {0};
	for (int k = 0; k < 16; ++k)
	{
		sel[k] = sel[15 * 16 + k] = sel[k * 16] = sel[k * 16 + 15] = 2;
		sel[16 + k] = sel[14 * 16 + k] = sel[k * 16 + 1] = sel[k * 16 + 14] = 2;
	}
	objSprite16(TILE_SELECT, sel);
	for (int s = 0; s < 9; ++s)
	{
		u8 icon[256];
		const u8 *t = g_texShaded[kHotbar[s]][0];
		for (int y = 0; y < 16; ++y)
			for (int x = 0; x < 16; ++x)
			{
				const bool border = x == 0 || y == 0 || x == 15 || y == 15;
				icon[y * 16 + x] = border ? 4 : t[((y - 1) * 8 / 14) * 8 + ((x - 1) * 8 / 14)];
			}
		objSprite16(TILE_ICON0 + s * 8, icon);
	}
	for (int d = 0; d < 10; ++d)
	{
		u8 t[64] = {0};
		const u8 *g = g_font['0' + d - 32];
		for (int y = 0; y < 8; ++y)
			for (int x = 0; x < 8; ++x)
				if (g[y] & (1 << x))
					t[y * 8 + x] = 6;
		objTile8bpp(TILE_DIGIT0 + d * 2, t);
	}
}

static void updateHud(int selected, int fps)
{
	setObj(0, 116, 76, TILE_CROSS, false);
	const int x0 = (240 - 9 * 18) / 2;
	setObj(1, x0 + selected * 18, 142, TILE_SELECT, true);
	for (int s = 0; s < 9; ++s)
		setObj(2 + s, x0 + s * 18, 142, TILE_ICON0 + s * 8, true);
	if (fps > 99)
		fps = 99;
	setObj(11, 2, 2, TILE_DIGIT0 + (fps / 10) * 2, false);
	setObj(12, 9, 2, TILE_DIGIT0 + (fps % 10) * 2, false);
}

// ---------------------------------------------------------------- game
static u16 readTimer() { return TM0CNT_L; } // 16384 Hz

static void generateWorld(u32 seed)
{
	for (int z = 0; z < WORLD; ++z)
	{
		for (int x = 0; x < WORLD; ++x)
		{
			const int n = valueNoise(x, z, 6, seed) * 40 + valueNoise(x, z, 5, seed + 1) * 16 +
				valueNoise(x, z, 4, seed + 2) * 8 + valueNoise(x, z, 3, seed + 3) * 4;
			int h = 44 + (n >> 8);
			if (h > 120) h = 120;
			if (h < 2) h = 2;
			g_height[z * WORLD + x] = (u8)h;
		}
		if ((z & 15) == 15)
		{
			// Progress bar.
			const int w = (z + 1) * 160 / WORLD;
			for (int y = 100; y < 108; ++y)
				for (int x = 40; x < 200; ++x)
					g_menuBuf[y * 240 + x] = (x - 40) < w ? 10 : 4;
			presentMenu();
		}
	}
}

static int feetOf(int bx, int bz)
{
	const int h = heightAt(bx, bz);
	if (h < 0)
		return 0;
	return (h < SEA ? SEA : h) + 1;
}

static u16 waitKeyPress(u16 mask)
{
	u16 prev = 0xFFFF;
	for (;;)
	{
		waitVBlank();
		const u16 keys = (u16)(~KEYINPUT & 0x03FF);
		if ((keys & mask) && !(prev & mask))
			return keys;
		prev = keys;
	}
}

int main()
{
	WAITCNT = 0x4317; // ROM 3/1 wait states with prefetch
	buildSinTable();
	buildRecip();
	initRasterRows();
	for (int i = 0; i < 256; ++i)
		PAL_BG[i] = g_palette[i];
	DISPCNT = 0x0004 | 0x0400 | 0x1000 | 0x0040; // mode 4, BG2, OBJ, 1D OBJ tiles
	BG2PA = 0x100; BG2PB = 0; BG2PC = 0; BG2PD = 0x100;
	BG2X = 0; BG2Y = 0;
	TM0CNT_L = 0;
	TM0CNT_H = 0x0083; // enabled, F/1024
	setupSprites();

	// Title.
	menuBackground();
	drawTextCentered(g_menuBuf, 28, "OptiCraft", 6, 3);
	drawTextCentered(g_menuBuf, 62, "Prototipo experimental GBA", 2, 1);
	drawTextCentered(g_menuBuf, 92, "Pulsa START", 15, 1);
	drawTextCentered(g_menuBuf, 128, "Cruceta: andar/girar  L/R: lateral", 5, 1);
	drawTextCentered(g_menuBuf, 140, "A/B: mirar  SELECT: bloque", 5, 1);
	presentMenu();
	presentMenu();
	waitKeyPress(KEY_START | KEY_A);

	menuBackground();
	drawTextCentered(g_menuBuf, 70, "Generando mundo 256x256...", 2, 1);
	presentMenu();
	generateWorld(12345u);

	// Spawn at the centre, on land if there is any near.
	int sx = 128, sz = 128;
	for (int r = 0; r < 64 && heightAt(sx, sz) < SEA; ++r)
		sx = 128 + r;
	g_cam.x = sx * 256 + 128;
	g_cam.z = sz * 256 + 128;
	g_cam.y = feetOf(sx, sz) * 256 + 415; // eyes 1.62 blocks up
	g_cam.yaw = 32 << 8;
	g_cam.pitch = -(12 << 8);

	BG2PA = 0x80; // the 120 x 80 frame shown 2x
	BG2PD = 0x80;

	int builtX = -9999, builtZ = -9999, builtFeet = -9999;
	int selected = 0;
	u16 prevKeys = 0;
	u16 last = readTimer();
	int fps = 0;
	for (;;)
	{
		const u16 now = readTimer();
		int dt = (u16)(now - last);
		last = now;
		if (dt <= 0) dt = 273; // no timer (60 fps worth)
		if (dt > 4096) dt = 4096;
		fps = 16384 / dt;

		const u16 keys = (u16)(~KEYINPUT & 0x03FF);
		const u16 pressed = keys & ~prevKeys;
		prevKeys = keys;
		if (pressed & KEY_SELECT)
			selected = (selected + 1) % 9;
		if (keys & KEY_LEFT) g_cam.yaw -= (dt * 1361) >> 10;
		if (keys & KEY_RIGHT) g_cam.yaw += (dt * 1361) >> 10;
		if (keys & KEY_A) g_cam.pitch += (dt * 900) >> 10;
		if (keys & KEY_B) g_cam.pitch -= (dt * 900) >> 10;
		if (g_cam.pitch > (56 << 8)) g_cam.pitch = 56 << 8;
		if (g_cam.pitch < -(56 << 8)) g_cam.pitch = -(56 << 8);
		const int yawI = g_cam.yaw >> 8;
		const s32 step = (dt * 275) >> 12; // 4.3 blocks/s
		s32 mx = 0, mz = 0;
		if (keys & KEY_UP) { mx += SIN(yawI) * step >> 14; mz += COS(yawI) * step >> 14; }
		if (keys & KEY_DOWN) { mx -= SIN(yawI) * step >> 14; mz -= COS(yawI) * step >> 14; }
		if (keys & KEY_R) { mx += COS(yawI) * step >> 14; mz -= SIN(yawI) * step >> 14; }
		if (keys & KEY_L) { mx -= COS(yawI) * step >> 14; mz += SIN(yawI) * step >> 14; }
		s32 nx = g_cam.x + mx, nz = g_cam.z + mz;
		if (nx < 256) nx = 256;
		if (nz < 256) nz = 256;
		if (nx > (WORLD - 1) * 256) nx = (WORLD - 1) * 256;
		if (nz > (WORLD - 1) * 256) nz = (WORLD - 1) * 256;
		// Steps of more than one block up are walls.
		const int curFeet = feetOf(g_cam.x >> 8, g_cam.z >> 8);
		if (feetOf(nx >> 8, nz >> 8) <= curFeet + 1)
		{
			g_cam.x = nx;
			g_cam.z = nz;
		}
		const int bx = g_cam.x >> 8, bz = g_cam.z >> 8;
		const int feet = feetOf(bx, bz);
		const s32 targetY = feet * 256 + 415;
		g_cam.y += (targetY - g_cam.y) / 4;

		if (bx != builtX || bz != builtZ || feet != builtFeet)
		{
			buildFaces(bx, bz, feet);
			builtX = bx;
			builtZ = bz;
			builtFeet = feet;
		}
		renderWorld();
		presentFb();
		updateHud(selected, fps);
		flip();
	}
}
