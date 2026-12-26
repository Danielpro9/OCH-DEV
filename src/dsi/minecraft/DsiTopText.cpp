#include "dsi/DsiEmuScope.h"
#ifdef DSI_PLATFORM

#include "dsi/minecraft/DsiTopText.h"

#include <nds.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

#include "client/Minecraft.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/system/DsiSpareRam.h"
#include "java/BufferedImage.h"
#include "net/minecraft/src/RenderEngine.h"
#include "platform/PlatformCompat.h"

namespace
{
constexpr int kW = 256, kH = 192;
constexpr int kCols = kW / 8, kRows = kH / 8;
// Each page is one 16 KB bank (F at 0x06000000, G at 0x06004000): tiles from
// its start (tile 0 stays blank), its 32x32 map in the last 2 KB.
constexpr int kPageTiles = (16 * 1024 - 2048) / 32; // 448
constexpr int kPalette = 15;                        // BG palette bank (entries 240-255)

bool g_init = false;
bool g_shown = false;   // BG1 enabled
bool g_kept = false;    // dsiTopTextKeep() this frame
bool g_writing = false;
int g_front = 0;        // page on screen
int g_scale = 1;
int g_tileCount = 0;
// Some of the text being written found no tile left (dsiTopTextFull()).
bool g_full = false;
// g_cellTile and g_mask: shared WRAM on a DS (system/DsiSpareRam.h), the
// heap elsewhere; made by initOnce().
std::uint16_t (*g_cellTile)[kCols] = nullptr;
std::uint16_t g_colours[16]; // RGB15 of palette entries 1-15
int g_colourCount = 0;
// Rows of cells written since they were last cleared: g_cellTile's (the page
// being written) and each page's map, so a new text clears those and not the
// whole screen (all of g_cellTile, until its first clear).
int g_cellRowsLo = 0, g_cellRowsHi = kRows - 1;
int g_mapRowsLo[2] = {kRows, kRows}, g_mapRowsHi[2] = {-1, -1};
// Tiles the last text took: g_stage starts at that size (it grew by doubling
// from 64, a copy each time, for every text).
int g_lastTileCount = 0;

// 8x8 masks of the font's glyphs (one byte a row, bit 7 = left), worked out
// from the font texture the first time each glyph is drawn.
std::uint8_t (*g_mask)[8] = nullptr;
std::uint8_t g_maskReady[256 / 8];
int g_maskTex = -1;
unsigned g_maskEpoch = 0;
std::unique_ptr<BufferedImage> g_decoded; // only while a text is written, when the texture has no CPU pixels

volatile std::uint16_t *pageTiles(int page) { return reinterpret_cast<volatile std::uint16_t *>(0x06000000 + page * 0x4000); }
volatile std::uint16_t *pageMap(int page) { return reinterpret_cast<volatile std::uint16_t *>(0x06000000 + page * 0x4000 + 0x3800); }

void initOnce()
{
	if (g_init)
		return;
	g_init = true;
	g_cellTile = dsiSpareRamRows<std::uint16_t, kCols>(kRows);
	g_mask = dsiSpareRamRows<std::uint8_t, 8>(256);
	vramSetBankF(VRAM_F_MAIN_BG_0x06000000);
	vramSetBankG(VRAM_G_MAIN_BG_0x06004000);
	for (int p = 0; p < 2; ++p)
	{
		volatile std::uint16_t *t = pageTiles(p);
		for (int i = 0; i < 16; ++i)
			t[i] = 0; // tile 0: blank
		volatile std::uint16_t *m = pageMap(p);
		for (int i = 0; i < 32 * 32; ++i)
			m[i] = 0;
	}
}

int colourIndex(unsigned int argb)
{
	const std::uint16_t c = static_cast<std::uint16_t>(RGB15(((argb >> 16) & 0xff) >> 3, ((argb >> 8) & 0xff) >> 3, (argb & 0xff) >> 3));
	for (int i = 0; i < g_colourCount; ++i)
		if (g_colours[i] == c)
			return i + 1;
	if (g_colourCount < 15)
	{
		g_colours[g_colourCount++] = c;
		return g_colourCount;
	}
	// Out of entries: the nearest one.
	int best = 1, bestD = 1 << 30;
	for (int i = 0; i < g_colourCount; ++i)
	{
		const int dr = (g_colours[i] & 31) - (c & 31), dg = ((g_colours[i] >> 5) & 31) - ((c >> 5) & 31),
			db = ((g_colours[i] >> 10) & 31) - ((c >> 10) & 31);
		const int d = dr * dr + dg * dg + db * db;
		if (d < bestD)
		{
			bestD = d;
			best = i + 1;
		}
	}
	return best;
}

volatile std::uint32_t *backTiles()
{
	return reinterpret_cast<volatile std::uint32_t *>(pageTiles(g_front ^ 1));
}

// While a page is written its tiles are made here, in main RAM (cached),
// tile t's eight row words at g_stage[(t - 1) * 8], and copied to the back
// page once, by dsiTopTextEnd(): every pixel row was a read-modify-write of
// uncached VRAM, ~31 us a glyph with the emulator's timing (the RAM
// counter's line 2.2 ms, the debug screen's ~1000 glyphs ~30 ms ten times a
// second). Grown as tiles are taken and freed at the end; with no memory for
// it the tiles are written in VRAM as before (g_stage null).
std::uint32_t *g_stage = nullptr;
int g_stageCap = 0;       // tiles g_stage holds
bool g_stageOff = false;  // this page: could not grow, VRAM directly

void stageToVram()
{
	// Whole tiles from word-aligned memory: memcpy's eight-register copies
	// (the loop was a load and a store a word), words only, as VRAM needs.
	if (g_tileCount > 0)
		std::memcpy(const_cast<std::uint32_t *>(backTiles() + 8), g_stage, static_cast<std::size_t>(g_tileCount) * 32u); // tile 1 on
}

void stageRelease()
{
	std::free(g_stage);
	g_stage = nullptr;
	g_stageCap = 0;
}

// Room in g_stage for tile `tile`; false (and the tiles so far moved to VRAM)
// when it cannot grow.
bool stageReserve(int tile)
{
	if (g_stageOff)
		return false;
	if (tile <= g_stageCap)
		return true;
	int cap = g_stageCap * 2;
	if (g_stageCap == 0)
	{
		cap = (g_lastTileCount + 31) & ~31;
		if (cap < 64)
			cap = 64;
	}
	while (cap < tile)
		cap *= 2;
	if (cap > kPageTiles)
		cap = kPageTiles;
	void *grown = std::realloc(g_stage, static_cast<std::size_t>(cap) * 32u);
	if (grown == nullptr)
	{
		if (g_stage != nullptr)
		{
			// Tiles 1 .. tile - 1 are made: to VRAM, and on from there.
			const int made = g_tileCount;
			g_tileCount = tile - 1;
			stageToVram();
			g_tileCount = made;
			stageRelease();
		}
		g_stageOff = true;
		return false;
	}
	g_stage = static_cast<std::uint32_t *>(grown);
	g_stageCap = cap;
	return true;
}

// The back page's tile for cell (cy, cx): taken and cleared the first time
// a pixel lands in it, 0 once the page is full (the rest of the text is left
// out). cellTile() below looks it up inline; this takes a new one.
__attribute__((noinline)) unsigned cellTileTake(int cy, int cx)
{
	std::uint16_t &tile = g_cellTile[cy][cx];
	if (tile == 0)
	{
		if (g_tileCount + 1 >= kPageTiles)
		{
			g_full = true;
			return 0;
		}
		tile = static_cast<std::uint16_t>(++g_tileCount);
		const int back = g_front ^ 1;
		if (cy < g_cellRowsLo)
			g_cellRowsLo = cy;
		if (cy > g_cellRowsHi)
			g_cellRowsHi = cy;
		if (cy < g_mapRowsLo[back])
			g_mapRowsLo[back] = cy;
		if (cy > g_mapRowsHi[back])
			g_mapRowsHi[back] = cy;
		if (stageReserve(tile))
		{
			std::uint32_t *t = g_stage + (tile - 1) * 8;
			for (int i = 0; i < 8; ++i)
				t[i] = 0;
		}
		else
		{
			volatile std::uint32_t *t = reinterpret_cast<volatile std::uint32_t *>(pageTiles(back) + tile * 16);
			for (int i = 0; i < 8; ++i)
				t[i] = 0;
		}
		pageMap(back)[cy * 32 + cx] = static_cast<std::uint16_t>(tile | kPalette << 12);
	}
	return tile;
}

inline __attribute__((always_inline)) unsigned cellTile(int cy, int cx)
{
	const unsigned tile = g_cellTile[cy][cx];
	return tile != 0 ? tile : cellTileTake(cy, cx);
}

// Row r of tile `tile` (one 4bpp tile row is one word, pixel 0 in the low
// nibble): the pixels of nibble mask m set to the colour (its index in every
// nibble).
inline __attribute__((always_inline)) void rowSet(unsigned tile, int r, std::uint32_t m, std::uint32_t colour)
{
	if (g_stage != nullptr)
	{
		std::uint32_t &w = g_stage[(tile - 1) * 8 + r];
		w = (w & ~m) | (colour & m);
	}
	else
	{
		volatile std::uint32_t &w = backTiles()[tile * 8 + r];
		w = (w & ~m) | (colour & m);
	}
}

// Row py of cell cx. Pixels past the right edge are left out, as plot()
// leaves them.
inline void putRow(int py, int cx, std::uint32_t m, std::uint32_t colour)
{
	if (m == 0 || cx >= kCols)
		return;
	const unsigned tile = cellTile(py >> 3, cx);
	if (tile == 0)
		return;
	rowSet(tile, py & 7, m, colour);
}

void plot(int x, int y, int index)
{
	if (static_cast<unsigned>(x) >= static_cast<unsigned>(kW) || static_cast<unsigned>(y) >= static_cast<unsigned>(kH))
		return;
	putRow(y, x >> 3, 0xFu << ((x & 7) * 4), static_cast<std::uint32_t>(index) * 0x11111111u);
}

// Nibble masks of four glyph-mask bits, the leftmost (bit 3) in the low nibble.
constexpr std::uint16_t kRowNibbles[16] = {0x0000, 0xF000, 0x0F00, 0xFF00, 0x00F0, 0xF0F0, 0x0FF0, 0xFFF0,
	0x000F, 0xF00F, 0x0F0F, 0xFF0F, 0x00FF, 0xF0FF, 0x0FFF, 0xFFFF};

struct MaskRowsState
{
	int cell = 0;
	bool ok = false;
};

bool maskRow(void *user, int y, const unsigned char *rgba, int width, int height)
{
	MaskRowsState &st = *static_cast<MaskRowsState *>(user);
	if (st.cell == 0)
	{
		if (width < 16 || height < 16)
			return false;
		st.cell = width / 16;
		std::memset(g_mask, 0, sizeof(*g_mask) * 256);
	}
	const int cell = st.cell;
	const int gy = y / cell;
	if (gy >= 16)
		return true;
	const int r = y - gy * cell;
	for (int yy = 0; yy < 8; ++yy)
	{
		if (((2 * yy + 1) * cell) / 16 != r)
			continue;
		for (int gx = 0; gx < 16; ++gx)
		{
			std::uint8_t row = 0;
			for (int x = 0; x < 8; ++x)
			{
				const int sx = gx * cell + ((2 * x + 1) * cell) / 16;
				if (rgba[sx * 4 + 3] >= 128)
					row |= static_cast<std::uint8_t>(0x80u >> x);
			}
			g_mask[gy * 16 + gx][yy] = row;
		}
	}
	if (y == height - 1)
		st.ok = true;
	return true;
}

bool decodeAllMasksByRows(int textureId)
{
	DSI_EMU_SCOPE("toptext:decodeRows");
	Minecraft *mc = Minecraft::getMinecraft();
	if (mc == nullptr || mc->renderEngine == nullptr)
		return false;
	MaskRowsState st;
	bool done = false;
	try
	{
		done = mc->renderEngine->dsiDecodeTextureRowsById(textureId, maskRow, &st) && st.ok;
	}
	catch (const std::bad_alloc &)
	{
		done = false;
	}
	if (!done)
	{
		// A pass that started cleared every mask: none of them is ready now.
		if (st.cell != 0)
			std::memset(g_maskReady, 0, sizeof(g_maskReady));
		return false;
	}
	std::memset(g_maskReady, 0xFF, sizeof(g_maskReady));
	return true;
}

// The masks are of texture `textureId` as it is now: they are dropped when
// another texture's masks were made or this one was deleted since.
void masksCheck(int textureId)
{
	// Only this texture's own deletion drops the masks: any texture deleted
	// anywhere (the global epoch) re-decoded the whole font sheet, ~66 ms,
	// every ten seconds or so with the RAM counter on (emulator flight U14r).
	const unsigned epoch = RenderEngine::textureDeletionStamp(textureId);
	if (textureId != g_maskTex || epoch != g_maskEpoch)
	{
		DSI_EMU_SCOPE("toptext:masksDropped");
		g_maskTex = textureId;
		g_maskEpoch = epoch;
		std::memset(g_maskReady, 0, sizeof(g_maskReady));
		g_decoded.reset();
	}
}

inline bool maskReady(int glyph)
{
	return (g_maskReady[glyph >> 3] & (1u << (glyph & 7))) != 0;
}

// Makes glyph's mask (0-255; masksCheck() first).
__attribute__((noinline)) const std::uint8_t *maskLoad(int textureId, int glyph)
{
	std::uint8_t *mask = g_mask[glyph];
	std::memset(mask, 0, 8);
	DsiTexturePixels px;
	const bool cpu = dsiGetTexturePixels(textureId, &px) && px.width >= 16;
	if (!cpu && g_decoded == nullptr)
	{
		// All 256 masks from one scanline pass (the same samples as below):
		// never holds the decoded sheet, which was 64 KB of RGBA for the
		// default font -- on the plain DS, with the heap full, the first chat
		// line (a bed's "can only sleep at night") could not get it.
		if (decodeAllMasksByRows(textureId))
			return mask;
		Minecraft *mc = Minecraft::getMinecraft();
		if (mc != nullptr && mc->renderEngine != nullptr)
		{
			try { g_decoded = mc->renderEngine->dsiDecodeTextureById(textureId); }
			catch (const std::bad_alloc &) { g_decoded.reset(); }
		}
	}
	const int w = cpu ? px.width : (g_decoded != nullptr ? g_decoded->getWidth() : 0);
	if (w >= 16)
	{
		// The cell's pixel at the middle of each of 8x8 parts (as the bottom
		// canvas samples glyphs).
		const int cell = w / 16;
		const int u0 = (glyph & 15) * cell, v0 = (glyph >> 4) * cell;
		const unsigned char *raw = cpu ? nullptr : g_decoded->getRawPixels();
		for (int y = 0; y < 8; ++y)
		{
			const int sy = v0 + ((2 * y + 1) * cell) / 16;
			std::uint8_t row = 0;
			for (int x = 0; x < 8; ++x)
			{
				const int sx = u0 + ((2 * x + 1) * cell) / 16;
				const std::size_t i = static_cast<std::size_t>(sy) * w + sx;
				const bool on = cpu ? (px.at(i) & 0x8000u) != 0 : raw[i * 4 + 3] >= 128;
				if (on)
					row |= static_cast<std::uint8_t>(0x80u >> x);
			}
			mask[y] = row;
		}
	}
	g_maskReady[glyph >> 3] |= static_cast<std::uint8_t>(1u << (glyph & 7));
	return mask;
}

const std::uint8_t *glyphMask(int textureId, int glyph)
{
	masksCheck(textureId);
	glyph &= 255;
	return maskReady(glyph) ? g_mask[glyph] : maskLoad(textureId, glyph);
}

// A glyph at scale s, pixel by pixel (any scale, any position).
void plotMask(const std::uint8_t *mask, int x, int y, int index, int s)
{
	for (int row = 0; row < 8; ++row)
	{
		const std::uint8_t bits = mask[row];
		if (bits == 0)
			continue;
		for (int col = 0; col < 8; ++col)
			if (bits & (0x80u >> col))
				for (int dy = 0; dy < s; ++dy)
					for (int dx = 0; dx < s; ++dx)
						plot((x + col) * s + dx, (y + row) * s + dy, index);
	}
}

// A glyph at scale 1 with x >= 0: each mask row is one or two tile-row
// words, a read-modify-write of each instead of one of a VRAM halfword per
// pixel, which made the RAM counter's line cost ~4.5 ms each time it changed
// (emulator flight U15r). Same pixels, same tiles in the same order (host
// check against plot(): 608706 random glyphs and fills, edges and a full
// page included).
inline __attribute__((always_inline)) void glyphRows(const std::uint8_t *mask, int x, int y, std::uint32_t colour)
{
	const int cx = x >> 3, sh = (x & 7) * 4;
	if (cx >= kCols)
		return; // past the right edge, as plot() leaves it
	const bool hasRight = sh != 0 && cx + 1 < kCols;
	// The mask's eight bytes as two words (it is in uncached shared WRAM on
	// a DS), and each cell's tile looked up once per row of cells -- the
	// first time a pixel lands in it, as putRow() takes it, so the tiles are
	// taken in the same order.
	const std::uint32_t *const maskWords = reinterpret_cast<const std::uint32_t *>(mask);
	std::uint32_t rows = maskWords[0];
	const std::uint32_t rowsHi = maskWords[1];
	int tilesCy = -1;
	int tileL = -1, tileR = -1; // -1: not looked up in this row of cells; 0: none
	for (int row = 0; row < 8; ++row)
	{
		if (row == 4)
			rows = rowsHi;
		const unsigned bits = rows & 0xFFu;
		rows >>= 8;
		const int py = y + row;
		if (bits == 0 || static_cast<unsigned>(py) >= static_cast<unsigned>(kH))
			continue;
		if ((py >> 3) != tilesCy)
		{
			tilesCy = py >> 3;
			tileL = tileR = -1;
		}
		const std::uint32_t n = kRowNibbles[bits >> 4] | (static_cast<std::uint32_t>(kRowNibbles[bits & 15]) << 16);
		const std::uint32_t left = n << sh;
		if (left != 0)
		{
			if (tileL < 0)
				tileL = static_cast<int>(cellTile(tilesCy, cx));
			if (tileL > 0)
				rowSet(static_cast<unsigned>(tileL), py & 7, left, colour);
		}
		if (hasRight)
		{
			const std::uint32_t right = n >> (32 - sh);
			if (right != 0)
			{
				if (tileR < 0)
					tileR = static_cast<int>(cellTile(tilesCy, cx + 1));
				if (tileR > 0)
					rowSet(static_cast<unsigned>(tileR), py & 7, right, colour);
			}
		}
	}
}

struct TopSink final : DsiGlyphSink
{
	void glyph(int textureId, int glyph, int x, int y, unsigned int argb) override
	{
		const std::uint8_t *mask = glyphMask(textureId, glyph);
		const int index = colourIndex(argb);
		if (g_scale == 1 && x >= 0)
			glyphRows(mask, x, y, static_cast<std::uint32_t>(index) * 0x11111111u);
		else
			plotMask(mask, x, y, index, g_scale);
	}
	void glyphRun(int textureId, int y, unsigned int argb, const DsiGlyphRunItem *items, int count) override;
	void fill(int x0, int y0, int x1, int y1, unsigned int argb) override
	{
		const int index = colourIndex(argb);
		int ya = y0 * g_scale, yb = y1 * g_scale, xa = x0 * g_scale, xb = x1 * g_scale;
		if (ya < 0)
			ya = 0;
		if (yb > kH)
			yb = kH;
		if (xa < 0)
			xa = 0;
		if (xb > kW)
			xb = kW;
		if (xa >= xb)
			return;
		const std::uint32_t colour = static_cast<std::uint32_t>(index) * 0x11111111u;
		for (int y = ya; y < yb; ++y)
			for (int cx = xa >> 3; cx <= (xb - 1) >> 3; ++cx)
			{
				const int lo = xa > cx * 8 ? xa - cx * 8 : 0, hi = xb < cx * 8 + 8 ? xb - cx * 8 : 8;
				const std::uint32_t m = (hi == 8 ? 0xFFFFFFFFu : (1u << (4 * hi)) - 1u) & ~((1u << (4 * lo)) - 1u);
				putRow(y, cx, m, colour);
			}
	}
};
// glyph() for each item: the texture's masks checked for the first glyph and
// again only after a mask had to be made (that runs other code), and the
// colour's palette entry looked up once (later lookups of the same colour
// give the same entry and change nothing) -- instead of a virtual call, a
// texture check and a palette search a glyph, and the row writes calls
// through the code cache's stubs on a DS.
PLATFORM_DSI_ARM_CODE void TopSink::glyphRun(int textureId, int y, unsigned int argb, const DsiGlyphRunItem *items, int count)
{
	DSI_EMU_SCOPE("toptext:run");
	bool checked = false;
	int index = -1;
	std::uint32_t colour = 0;
	for (int i = 0; i < count; ++i)
	{
		if (!checked)
		{
			masksCheck(textureId);
			checked = true;
		}
		const int g = items[i].glyph & 255;
		const std::uint8_t *mask;
		if (maskReady(g))
			mask = g_mask[g];
		else
		{
			mask = maskLoad(textureId, g);
			checked = false;
		}
		if (index < 0)
		{
			index = colourIndex(argb);
			colour = static_cast<std::uint32_t>(index) * 0x11111111u;
		}
		const int x = items[i].x;
		if (g_scale == 1 && x >= 0)
			glyphRows(mask, x, y, colour);
		else
			plotMask(mask, x, y, index, g_scale);
	}
}

TopSink g_sink;
}

bool dsiTopTextAvailable()
{
	return true;
}

static unsigned g_writes = 0;

bool dsiTopTextInUse()
{
	return g_kept;
}

unsigned dsiTopTextWrites()
{
	return g_writes;
}

void dsiTopTextBegin(int scale)
{
	initOnce();
	++g_writes;
	g_scale = scale < 1 ? 1 : scale;
	g_writing = true;
	g_colourCount = 0;
	// Clear the hidden page: the rows of its map its last text wrote, a word
	// (two entries) at a time (its tiles are cleared as they are taken), and
	// the rows of g_cellTile written since its last clear.
	const int back = g_front ^ 1;
	if (g_mapRowsLo[back] <= g_mapRowsHi[back])
	{
		volatile std::uint32_t *m = reinterpret_cast<volatile std::uint32_t *>(pageMap(back)) + g_mapRowsLo[back] * 16;
		for (int i = 0, n = (g_mapRowsHi[back] - g_mapRowsLo[back] + 1) * 16; i < n; ++i)
			m[i] = 0;
	}
	g_mapRowsLo[back] = kRows;
	g_mapRowsHi[back] = -1;
	if (g_cellRowsLo <= g_cellRowsHi)
		std::memset(g_cellTile[g_cellRowsLo], 0, sizeof(*g_cellTile) * static_cast<std::size_t>(g_cellRowsHi - g_cellRowsLo + 1));
	g_cellRowsLo = kRows;
	g_cellRowsHi = -1;
	g_tileCount = 0;
	g_full = false;
	g_stageOff = false;
}

bool dsiTopTextFull()
{
	return g_full;
}

void dsiTopTextEnd()
{
	if (!g_writing)
		return;
	g_writing = false;
	g_decoded.reset();
	g_lastTileCount = g_tileCount;
	if (g_stage != nullptr)
	{
		stageToVram();
		stageRelease();
	}
	for (int i = 0; i < 15; ++i)
		BG_PALETTE[kPalette * 16 + 1 + i] = i < g_colourCount ? g_colours[i] : 0;
	g_front ^= 1;
	REG_BG1CNT = static_cast<u16>(BG_32x32 | BG_COLOR_16 | BG_PRIORITY(0) | BG_TILE_BASE(g_front) |
		BG_MAP_BASE(g_front * 8 + 7));
	dsiTopTextKeep();
}

void dsiTopTextKeep()
{
	if (!g_init)
		return;
	g_kept = true;
	if (!g_shown)
	{
		g_shown = true;
		// Above the 3D layer (BG0).
		REG_BG0CNT = static_cast<u16>((REG_BG0CNT & ~3u) | 1u);
		REG_DISPCNT |= DISPLAY_BG1_ACTIVE;
	}
}

void dsiTopTextAfterFrame()
{
	if (g_shown && !g_kept)
	{
		g_shown = false;
		REG_DISPCNT &= ~DISPLAY_BG1_ACTIVE;
		REG_BG0CNT = static_cast<u16>(REG_BG0CNT & ~3u);
	}
	g_kept = false;
}

const unsigned char *dsiFontGlyphMask(int textureId, int glyph)
{
	return glyphMask(textureId, glyph);
}

void dsiFontGlyphMasksDone()
{
	if (!g_writing)
		g_decoded.reset();
}

DsiGlyphSink *dsiTopTextSink()
{
	return g_writing ? &g_sink : nullptr;
}

#endif
