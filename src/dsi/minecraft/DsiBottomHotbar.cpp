// See DsiBottomHotbar.h for what this is and why it uses the sub 2D engine.
#ifdef DSI_PLATFORM

#include "dsi/minecraft/DsiBottomHotbar.h"

#include <nds.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>

#if defined(DSI_NTR_BUILD)
#include <zlib.h>
#endif

#include "client/Minecraft.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/system/DsiSpareRam.h"
#include "dsi/minecraft/DsiBottomCanvas.h"
#include "dsi/minecraft/DsiBottomIcons.h"
#include "net/minecraft/src/TextureFX.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/BlockGrass.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/ExtendedBlockStorage.h"
#include "net/minecraft/src/IChunkProvider.h"
#include "net/minecraft/src/World.h"
#include "net/minecraft/src/WorldProvider.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/InventoryPlayer.h"
#include "net/minecraft/src/Item.h"
#include "platform/PlatformCompat.h"
#include "platform/Log.h"
#include "net/minecraft/src/ItemStack.h"
#include "net/minecraft/src/RenderBlocks.h"
#include "net/minecraft/src/RenderEngine.h"
#include "platform/Log.h"
#include "dsi/minecraft/DsiTouchLayoutData.h"
#include "lwjgl/Keyboard.h"

namespace
{
constexpr int kWidth = 256;
constexpr int kHeight = DSI_BOTTOM_HOTBAR_HEIGHT;
constexpr int kSlots = 9;
constexpr int kSlotSize = 28;
constexpr int kIconSize = 24;
constexpr int kStripX = (kWidth - kSlots * kSlotSize) / 2;
constexpr int kStripY = (kHeight - kSlotSize) / 2;
constexpr int kTileCols = kWidth / 8;
constexpr int kTileRows = kHeight / 8;

// Fixed palette entries; icon colours are allocated from kFirstDynamic up.
enum : std::uint8_t
{
	kTransparent = 0, // never drawn: shows the backdrop
	kPanel = 1,
	kSlotBorder = 2,
	kSlotInner = 3,
	kSelectOuter = 4,
	kSelectInner = 5,
	kText = 6,
	kTextShadow = 7,
	kBarBack = 8,
	kMapMarker = 9,
	kMapMarkerEdge = 10,
	kFirstDynamic = 16,
};

// The touch layout below the hotbar (EaglercraftDS's in-game bottom screen,
// DsiTouchLayoutData.h) keeps the top of the palette and the tiles after the
// hotbar's: its colours never move, so the hotbar redraws leave it alone.
constexpr int kLayoutPaletteBase = 256 - kDsiTouchLayoutColours;
constexpr int kLayoutFirstTile = 1 + (DSI_BOTTOM_HOTBAR_HEIGHT / 8) * (256 / 8);

// The minimap fills the layout's "Touch Zone" panel: columns 1-22 and screen
// tile rows 5-18 (176x112 pixels). The map is the top 96 rows: one block is
// 2x2 pixels, 88x48 blocks around the player, north up; the bottom two tile
// rows show the player's X / Y / Z. 16 surface classes x 3 slope shades sit in
// fixed palette entries just below the layout's, so hotbar redraws never move
// them.
//
// The map is a background of its own: BG3, affine, magnified twice, so one
// texel is one block, in a 128x128-texel ring fixed to the world (block
// (x, z) is texel (x & 127, z & 127)), seen through a hole in BG0 (the panel's
// tile entries point at the blank tile 0) and window 0. Following the player
// only moves BG3's reference point: a block's texel is written once, when its
// chunk is read, and nothing is moved, composed or uploaded again as the
// player walks (the whole 176x112 panel was recomposed and uploaded every 6
// frames while walking: ~4 ms a time, 1.2-1.5 ms a frame on a DS). The marker
// and the coordinate bar are BG0 tiles over and under it.
constexpr int kMapTileCols = 22;
constexpr int kMapTileRows = 14;
constexpr int kMapScreenTileX = 1;
constexpr int kMapScreenTileY = 5;
constexpr int kMapW = kMapTileCols * 8;
constexpr int kMapH = kMapTileRows * 8;
constexpr int kMapBlocksW = kMapW / 2;
constexpr int kCoordTileRows = 2;
constexpr int kMapVisibleH = kMapH - kCoordTileRows * 8;
constexpr int kMapVisibleBlocksH = kMapVisibleH / 2;
constexpr int kMapClasses = 16;
constexpr int kMapPaletteBase = kLayoutPaletteBase - kMapClasses * 3;
// BG0's tiles after the layout's: the coordinate bar's, then the marker's
// 2x2 around the map centre (transparent but for the marker).
constexpr int kCoordFirstTile = kLayoutFirstTile + kDsiTouchLayoutTiles;
constexpr int kMarkerFirstTile = kCoordFirstTile + kMapTileCols * kCoordTileRows;
constexpr int kMarkerTileX = (kMapScreenTileX * 8 + kMapW / 2 - 5) / 8;
constexpr int kMarkerTileY = (kMapScreenTileY * 8 + kMapVisibleH / 2 - 5) / 8;
// The sub engine's 48 KB (banks H + I): BG0's tiles from 0, BG0's map at
// 28 KB, BG3's 16x16-byte map at 30 KB, BG3's 256 tiles (the ring) at 32 KB.
constexpr int kBg0MapBase = 14, kBg3MapBase = 15, kBg3TileBase = 2;
static_assert((kMarkerFirstTile + 4) * 64 <= kBg0MapBase * 2048, "BG0's tiles must end below its map");
static_assert(kMarkerTileX * 8 <= kMapScreenTileX * 8 + kMapW / 2 - 5 &&
		(kMarkerTileX + 2) * 8 > kMapScreenTileX * 8 + kMapW / 2 + 4 &&
		(kMarkerTileY + 2) * 8 > kMapScreenTileY * 8 + kMapVisibleH / 2 + 4,
	"the marker's 2x2 tiles must cover it");

// 3x5 digits, one row per byte, bit 2 = leftmost column.
const std::uint8_t kDigits[10][5] = {
	{7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7}, {5, 5, 7, 1, 1},
	{7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 1, 1}, {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7},
};

bool g_ready = false;
bool g_visible = false;
int g_bg = -1;
int g_framesSinceHud = 0;
bool g_mapShown = false; // the minimap's tile entries are the ones on screen
std::int32_t g_mapRefX = 0, g_mapRefY = 0; // BG3's reference point (the minimap's window)

// The strip's pixels, the colour map and the icons below: shared WRAM on a DS
// (system/DsiSpareRam.h), the heap elsewhere; made by ensureReady().
std::uint8_t (*g_pixels)[kWidth] = nullptr;

std::uint16_t g_palette[256];
int g_paletteCount = kFirstDynamic;
// Open-addressed colour -> palette index map for one redraw (0 = empty slot;
// stored values are index + 1).
constexpr int kColourKeys = 512;
std::uint16_t *g_colourKey = nullptr;
std::uint8_t g_colourValue[512];

struct SlotSignature
{
	int itemID = -1;
	int damage = 0;
	int stackSize = 0;
};
SlotSignature g_drawn[kSlots];
int g_drawnSelected = -1;
bool g_drawnValid = false;
int g_iconRetryFrames = 0;

// Surface classes: RGB (0-255) of each; slope shades are x1.18 / x0.82 of it.
const std::uint8_t kMapClassRgb[kMapClasses][3] = {
	{18, 18, 22},    // 0 nothing / not loaded
	{46, 100, 254},  // 1 water
	{255, 85, 0},    // 2 lava
	{85, 160, 48},   // 3 grass
	{134, 96, 67},   // 4 dirt, farmland
	{128, 128, 128}, // 5 stone
	{216, 200, 136}, // 6 sand, sandstone
	{136, 130, 130}, // 7 gravel, clay
	{138, 108, 69},  // 8 wood, planks
	{42, 112, 24},   // 9 leaves, plants
	{240, 240, 240}, // 10 snow
	{160, 200, 240}, // 11 ice
	{112, 32, 32},   // 12 netherrack
	{84, 64, 51},    // 13 soul sand, obsidian
	{228, 216, 140}, // 14 glowstone
	{150, 150, 150}, // 15 anything else
};

void fillMapPalette()
{
	for (int c = 0; c < kMapClasses; ++c)
	{
		const int r = kMapClassRgb[c][0], g = kMapClassRgb[c][1], b = kMapClassRgb[c][2];
		auto clamp = [](int v) { return v > 255 ? 255 : v; };
		g_palette[kMapPaletteBase + c * 3 + 0] = RGB15(r >> 3, g >> 3, b >> 3);
		g_palette[kMapPaletteBase + c * 3 + 1] =
			RGB15(clamp(r * 118 / 100) >> 3, clamp(g * 118 / 100) >> 3, clamp(b * 118 / 100) >> 3);
		g_palette[kMapPaletteBase + c * 3 + 2] = RGB15((r * 82 / 100) >> 3, (g * 82 / 100) >> 3, (b * 82 / 100) >> 3);
	}
}

void resetPalette()
{
	g_palette[kTransparent] = RGB15(0, 0, 0);
	g_palette[kPanel] = RGB15(3, 3, 4);
	g_palette[kSlotBorder] = RGB15(15, 15, 16);
	g_palette[kSlotInner] = RGB15(7, 7, 8);
	g_palette[kSelectOuter] = RGB15(31, 31, 31);
	g_palette[kSelectInner] = RGB15(20, 20, 21);
	g_palette[kText] = RGB15(31, 31, 31);
	g_palette[kTextShadow] = RGB15(5, 5, 5);
	g_palette[kBarBack] = RGB15(0, 0, 0);
	for (int i = kBarBack + 1; i < kFirstDynamic; ++i)
		g_palette[i] = RGB15(0, 0, 0);
	g_palette[kMapMarker] = RGB15(31, 4, 4);
	g_palette[kMapMarkerEdge] = RGB15(31, 31, 31);
	for (int i = 0; i < kDsiTouchLayoutColours; ++i)
		g_palette[kLayoutPaletteBase + i] = kDsiTouchLayoutPalette[i];
	fillMapPalette();
	g_paletteCount = kFirstDynamic;
	std::memset(g_colourKey, 0, sizeof(*g_colourKey) * kColourKeys);
}

// Palette index for a 15-bit colour, allocating one if there is room. When
// the 240 dynamic entries run out (they do not with nine icons in practice)
// the nearest existing colour is used.
std::uint8_t colourIndex(std::uint16_t c15)
{
	unsigned int h = (c15 * 2654435761u) >> 23; // 9 bits
	for (int probe = 0; probe < 512; ++probe)
	{
		const unsigned int slot = (h + probe) & 511u;
		if (g_colourKey[slot] == 0)
		{
			if (g_paletteCount < kMapPaletteBase)
			{
				g_palette[g_paletteCount] = c15;
				g_colourKey[slot] = static_cast<std::uint16_t>(c15 + 1);
				g_colourValue[slot] = static_cast<std::uint8_t>(g_paletteCount);
				return static_cast<std::uint8_t>(g_paletteCount++);
			}
			break;
		}
		if (g_colourKey[slot] == c15 + 1)
			return g_colourValue[slot];
	}
	int best = kFirstDynamic;
	int bestDist = 0x7fffffff;
	for (int i = kFirstDynamic; i < g_paletteCount; ++i)
	{
		const int dr = (int)(g_palette[i] & 31) - (int)(c15 & 31);
		const int dg = (int)((g_palette[i] >> 5) & 31) - (int)((c15 >> 5) & 31);
		const int db = (int)((g_palette[i] >> 10) & 31) - (int)((c15 >> 10) & 31);
		const int d = dr * dr + dg * dg + db * db;
		if (d < bestDist)
		{
			bestDist = d;
			best = i;
		}
	}
	return static_cast<std::uint8_t>(best);
}

std::uint8_t rgbIndex(int r, int g, int b)
{
	return colourIndex(static_cast<std::uint16_t>(RGB15(r >> 3, g >> 3, b >> 3)));
}

void fillRect(int x, int y, int w, int h, std::uint8_t c)
{
	for (int yy = y; yy < y + h; ++yy)
	{
		if (yy < 0 || yy >= kHeight)
			continue;
		for (int xx = x; xx < x + w; ++xx)
			if (xx >= 0 && xx < kWidth)
				g_pixels[yy][xx] = c;
	}
}

void frameRect(int x, int y, int w, int h, int thickness, std::uint8_t c)
{
	fillRect(x, y, w, thickness, c);
	fillRect(x, y + h - thickness, w, thickness, c);
	fillRect(x, y, thickness, h, c);
	fillRect(x + w - thickness, y, thickness, h, c);
}

// One icon as 15-bit colour, bit 15 set = opaque. Rebuilt only when that
// slot's item changes; composing the strip from these is integer-only, so a
// selection change (the common case: every slot tap) costs a palette map and
// an 8KB copy, not nine icon redraws.
std::uint16_t (*g_icons)[kIconSize * kIconSize] = nullptr;
struct IconSignature
{
	int itemID = -2;
	int damage = 0;
	unsigned int epoch = ~0u;
};
IconSignature g_iconSig[kSlots];

void drawDigit(int digit, int x, int y, std::uint8_t c)
{
	for (int row = 0; row < 5; ++row)
		for (int col = 0; col < 3; ++col)
			if (kDigits[digit][row] & (4 >> col))
				fillRect(x + col * 2, y + row * 2, 2, 2, c);
}

void drawCount(int count, int rightX, int bottomY)
{
	char buf[4];
	int n = 0;
	for (int v = count; v > 0 && n < 3; v /= 10)
		buf[n++] = static_cast<char>(v % 10);
	int x = rightX - n * 8 + 2;
	const int y = bottomY - 10;
	for (int i = n - 1; i >= 0; --i, x += 8)
	{
		drawDigit(buf[i], x + 1, y + 1, kTextShadow);
		drawDigit(buf[i], x, y, kText);
	}
}

void drawSlot(int slot, ItemStack *stack, int x0, int y0)
{
	const std::uint16_t *icon = g_icons[slot];
	for (int y = 0; y < kIconSize; ++y)
		for (int x = 0; x < kIconSize; ++x)
		{
			const std::uint16_t c = icon[y * kIconSize + x];
			if (c & 0x8000)
				g_pixels[y0 + y][x0 + x] = colourIndex(static_cast<std::uint16_t>(c & 0x7fff));
		}
	if (stack == nullptr)
		return;
	if (stack->isItemDamaged() && stack->getMaxDamage() > 0)
	{
		const int max = stack->getMaxDamage();
		const int used = stack->getItemDamageForDisplay();
		const int length = (kIconSize - 4) - (used * (kIconSize - 4)) / max;
		const int health = 255 - (used * 255) / max;
		fillRect(x0 + 2, y0 + kIconSize - 3, kIconSize - 4, 2, kBarBack);
		fillRect(x0 + 2, y0 + kIconSize - 3, length, 1, rgbIndex(255 - health, health, 0));
	}
	if (stack->stackSize > 1)
		drawCount(stack->stackSize, x0 + kIconSize, y0 + kIconSize);
}

void upload()
{
	// g_pixels -> 8x8 tiles in map order (tile n = row n/32, column n%32), one tile
	// at a time through a 64-byte stage so VRAM only ever sees 32-bit writes (VRAM
	// ignores 8-bit stores) without a second full-size copy of the strip in RAM.
	// Tile 0 stays blank for the rest of the 32x32 map; strip tiles are 1..128.
	volatile std::uint32_t *vram = reinterpret_cast<volatile std::uint32_t *>(bgGetGfxPtr(g_bg)) + 16;
	std::uint32_t stage[16];
	for (int ty = 0; ty < kTileRows; ++ty)
		for (int tx = 0; tx < kTileCols; ++tx)
		{
			std::uint8_t *dst = reinterpret_cast<std::uint8_t *>(stage);
			for (int y = 0; y < 8; ++y)
			{
				std::memcpy(dst, &g_pixels[ty * 8 + y][tx * 8], 8);
				dst += 8;
			}
			for (int i = 0; i < 16; ++i)
				*vram++ = stage[i];
		}
	for (int i = 0; i < 256; ++i)
		BG_PALETTE_SUB[i] = g_palette[i];
}

// Only the tile columns tx0..tx1 of the strip (a slot or two), palette included.
void uploadColumns(int tx0, int tx1)
{
	volatile std::uint32_t *base = reinterpret_cast<volatile std::uint32_t *>(bgGetGfxPtr(g_bg)) + 16;
	std::uint32_t stage[16];
	for (int ty = 0; ty < kTileRows; ++ty)
		for (int tx = tx0; tx <= tx1 && tx < kTileCols; ++tx)
		{
			std::uint8_t *dst = reinterpret_cast<std::uint8_t *>(stage);
			for (int y = 0; y < 8; ++y)
			{
				std::memcpy(dst, &g_pixels[ty * 8 + y][tx * 8], 8);
				dst += 8;
			}
			volatile std::uint32_t *vram = base + (ty * kTileCols + tx) * 16;
			for (int i = 0; i < 16; ++i)
				vram[i] = stage[i];
		}
	for (int i = 0; i < 256; ++i)
		BG_PALETTE_SUB[i] = g_palette[i];
}

// The one-time setup of ensureReady() below, out of line: the hotbar's draw
// asks every frame it is shown, and the whole 912-byte function -- cold code
// on the plain DS -- kept its module in the code cache for a two-load check
// (an emulator flight: called in half the frames).
__attribute__((noinline)) bool setUpOnce()
{
	g_ready = true;
	g_pixels = dsiSpareRamRows<std::uint8_t, kWidth>(kHeight);
	g_icons = dsiSpareRamRows<std::uint16_t, kIconSize * kIconSize>(kSlots);
	g_colourKey = dsiSpareRamArray<std::uint16_t>(kColourKeys);

	// Bank H (32KB) is the only sub-engine background bank not taken: A-D
	// are the 3D engine's texture image banks and E its palette bank
	// (DsiEarlyVideo.cpp). Bank I right after it: 48KB in all (layout above).
	vramSetBankH(VRAM_H_SUB_BG);
	vramSetBankI(VRAM_I_SUB_BG_0x06208000);
	g_bg = bgInitSub(0, BgType_Text8bpp, BgSize_T_256x256, kBg0MapBase, 0);
	if (g_bg < 0)
	{
		MC_LOG_WARN("dsi", "bottom hotbar: bgInitSub failed\n");
		return false;
	}
	bgSetPriority(g_bg, 0);
	// Mode 1: BG0 text (the strip, the layout), BG3 affine (the minimap), all
	// off until shown so g_visible / g_mapShown match the hardware.
	REG_DISPCNT_SUB = (REG_DISPCNT_SUB & ~(7u | DISPLAY_BG0_ACTIVE | DISPLAY_BG1_ACTIVE | DISPLAY_BG2_ACTIVE |
		DISPLAY_BG3_ACTIVE | DISPLAY_WIN0_ON | DISPLAY_WIN1_ON | DISPLAY_SPR_WIN_ON)) | MODE_1_2D;
	REG_BG3CNT_SUB = BG_RS_16x16 | BG_MAP_BASE(kBg3MapBase) | BG_TILE_BASE(kBg3TileBase) | BG_PRIORITY(1) | BG_WRAP_ON;
	REG_BG3PA_SUB = 128; // 0.5 texel a pixel: a block is 2x2 pixels
	REG_BG3PB_SUB = 0;
	REG_BG3PC_SUB = 0;
	REG_BG3PD_SUB = 128;
	REG_BG3X_SUB = g_mapRefX;
	REG_BG3Y_SUB = g_mapRefY;
	// Window 0 is the map: BG3 nowhere else, whatever BG0 has there.
	REG_WIN0H_SUB = static_cast<std::uint16_t>((kMapScreenTileX * 8) << 8 | (kMapScreenTileX * 8 + kMapW));
	REG_WIN0V_SUB = static_cast<std::uint16_t>((kMapScreenTileY * 8) << 8 | (kMapScreenTileY * 8 + kMapVisibleH));
	REG_WININ_SUB = 0x19;  // inside: BG0, BG3, sprites
	REG_WINOUT_SUB = 0x11; // outside: BG0, sprites

	volatile std::uint16_t *map = bgGetMapPtr(g_bg);
	for (int i = 0; i < 32 * 32; ++i)
		map[i] = 0;
	for (int ty = 0; ty < kTileRows; ++ty)
		for (int tx = 0; tx < kTileCols; ++tx)
			map[ty * 32 + tx] = static_cast<std::uint16_t>(1 + ty * kTileCols + tx);
	volatile std::uint32_t *blank = reinterpret_cast<volatile std::uint32_t *>(bgGetGfxPtr(g_bg));
	for (int i = 0; i < 16; ++i)
		blank[i] = 0;
	// The touch layout: its tiles once (palette indices offset to its range),
	// and the map rows under the hotbar strip.
	{
		volatile std::uint32_t *tiles = blank + kLayoutFirstTile * 16;
#if defined(DSI_NTR_BUILD)
		// Unpacked one 64-byte tile at a time (see kDsiTouchLayoutTileZ).
		z_stream zs;
		std::memset(&zs, 0, sizeof(zs));
		zs.next_in = const_cast<Bytef *>(kDsiTouchLayoutTileZ);
		zs.avail_in = sizeof(kDsiTouchLayoutTileZ);
		const bool zok = inflateInit2(&zs, 10) == Z_OK;
		for (int t = 0; t < kDsiTouchLayoutTiles; ++t)
		{
			std::uint8_t tile[64];
			std::memset(tile, 0, sizeof(tile));
			if (zok)
			{
				zs.next_out = tile;
				zs.avail_out = sizeof(tile);
				inflate(&zs, Z_SYNC_FLUSH);
			}
			for (int w = 0; w < 16; ++w)
			{
				const std::uint8_t *px = &tile[w * 4];
				tiles[t * 16 + w] = static_cast<std::uint32_t>(kLayoutPaletteBase + px[0]) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[1]) << 8) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[2]) << 16) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[3]) << 24);
			}
		}
		if (zok)
			inflateEnd(&zs);
		else
			MC_LOG_WARN("dsi", "bottom hotbar: layout tiles could not be unpacked\n");
#else
		for (int t = 0; t < kDsiTouchLayoutTiles; ++t)
			for (int w = 0; w < 16; ++w)
			{
				const std::uint8_t *px = &kDsiTouchLayoutTileData[t][w * 4];
				tiles[t * 16 + w] = static_cast<std::uint32_t>(kLayoutPaletteBase + px[0]) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[1]) << 8) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[2]) << 16) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[3]) << 24);
			}
#endif
		for (int ty = 0; ty < kDsiTouchLayoutRows; ++ty)
			for (int tx = 0; tx < 32; ++tx)
				map[(kDsiTouchLayoutFirstRow + ty) * 32 + tx] =
					static_cast<std::uint16_t>(kLayoutFirstTile + kDsiTouchLayoutMap[ty][tx]);
		for (int i = 0; i < kDsiTouchLayoutColours; ++i)
			BG_PALETTE_SUB[kLayoutPaletteBase + i] = kDsiTouchLayoutPalette[i];
	}
	// The minimap's colours (its tiles are written when it is shown).
	fillMapPalette();
	for (int i = 0; i < kMapClasses * 3; ++i)
		BG_PALETTE_SUB[kMapPaletteBase + i] = g_palette[kMapPaletteBase + i];
	BG_PALETTE_SUB[kMapMarker] = RGB15(31, 4, 4);
	BG_PALETTE_SUB[kMapMarkerEdge] = RGB15(31, 31, 31);
	BG_PALETTE_SUB[0] = RGB15(0, 0, 0);
	MC_LOG_DEBUG("dsi", "bottom hotbar: sub BG0 on VRAM bank H ready\n");
	return true;
}

// BG0 while the bottom screen is the hotbar's, BG3 (and its window) while
// the minimap is on it too.
void applyLayers()
{
	std::uint32_t d = REG_DISPCNT_SUB & ~(DISPLAY_BG0_ACTIVE | DISPLAY_BG3_ACTIVE | DISPLAY_WIN0_ON);
	if (g_visible)
	{
		d |= DISPLAY_BG0_ACTIVE;
		if (g_mapShown)
			d |= DISPLAY_BG3_ACTIVE | DISPLAY_WIN0_ON;
	}
	REG_DISPCNT_SUB = d;
}

void setVisible(bool visible)
{
	if (visible == g_visible)
		return;
	g_visible = visible;
	applyLayers();
	if (!visible)
		g_drawnValid = false;
}

inline bool ensureReady()
{
	if (g_ready)
		return g_bg >= 0;
	return setUpOnce();
}
} // namespace


// ---------------------------------------------------------------- minimap
// What the map shows is kept per chunk, apart from the world: a chunk is read
// once when it loads (4 block rows a frame), again when its decoration lands
// and every ~8 s near the player, and what was seen stays on the map after the
// chunk unloads, until a chunk 128 blocks away takes its place in the ring.
// A chunk's 256 texels are written when its read ends, so it changes at once
// rather than row by row; a texel depends only on its block and the one north
// of it, and is written again whenever either changes.
namespace
{
constexpr int kRing = 128;              // texels each way: BG3's 16x16 tiles
constexpr int kRingChunks = kRing / 16; // 8x8 chunk slots
constexpr int kRingSlots = kRingChunks * kRingChunks;
struct MapSlot
{
	int x = 0, z = 0;          // the chunk the slot's 16x16 texels are
	bool used = false;         // they are that chunk's: read, or the unseen checker
	bool seen = false;         // read at least once: the edges below are its own
	bool populated = false;    // decorated when it was read
	int scanY = 0;             // player height the Nether read started from
	unsigned scannedAt = 0;    // g_mapFrame when the last read finished
	std::uint8_t topCls[16];   // row lz = 0's classes and heights (0 = unknown):
	std::uint8_t topH[16];     // its shading is redone from them when the chunk
	std::uint8_t bottomH[16];  // north of it changes; row lz = 15's heights
};
struct MapScan
{
	std::uint8_t cls[256], hgt[256]; // the chunk being read, index lz << 4 | lx
};
#if defined(DSI_NTR_BUILD)
// Plain DS: the map's memory (~23 KB) exists only while the minimap is on.
struct MapStore
{
	MapSlot slots[kRingSlots];
	// BG3's 256 tiles as VRAM has them: a GUI's bottom canvas takes that
	// memory, and the map is put back from here when it gives it back.
	alignas(4) std::uint8_t ring[kRing * kRing];
	alignas(4) std::uint8_t coord[kCoordTileRows * 8][kMapW];
	MapScan scan;
};
MapStore *g_mapStore = nullptr;
#define g_mapSlots (g_mapStore->slots)
#define g_mapRing (g_mapStore->ring)
#define g_mapCoord (g_mapStore->coord)
#define g_mapScan (g_mapStore->scan)
#else
MapSlot g_mapSlots[kRingSlots];
alignas(4) std::uint8_t g_mapRing[kRing * kRing];
alignas(4) std::uint8_t g_mapCoord[kCoordTileRows * 8][kMapW];
MapScan g_mapScan;
#endif
std::uint8_t g_blockClass[256];
bool g_blockClassReady = false;
bool g_mapHell = false;
World *g_mapWorld = nullptr;
unsigned g_mapFrame = 0;
int g_mapCentreX = 0x7fffffff, g_mapCentreZ = 0;
int g_mapClaimX0 = 0x7fffffff, g_mapClaimZ0 = 0; // window corner the slots were claimed for
// BG3's reference point for the window, written after the next swap
// (dsiBottomHotbarAfterSwap(), in the vblank); and whether VRAM's tiles are
// not g_mapRing (a canvas had the memory, or the store is new).
bool g_mapRefDirty = false;
bool g_mapVramStale = true;
int g_mapScanSlot = -1;   // slot being read
int g_mapScanRow = 16;    // its next row
int g_mapScanY = 0;
bool g_mapScanPopulated = false;
int g_mapPickDelay = 0;
bool g_mapPickAgain = true; // a read just finished: look for the next one now
int g_mapDrawnYaw = -1;
int g_markerYaw = 0;
int g_mapComposes = 0;
int g_coordX = 0x7fffffff, g_coordY = 0, g_coordZ = 0;
constexpr unsigned kMapRescanFrames = 480;
constexpr int kMapScanRowsPerFrame = 4;

MapSlot &mapSlot(int cx, int cz)
{
	return g_mapSlots[(cx & (kRingChunks - 1)) + kRingChunks * (cz & (kRingChunks - 1))];
}

void buildBlockClasses()
{
	std::memset(g_blockClass, 15, sizeof(g_blockClass));
	g_blockClass[0] = 0;
	const struct { int id; int cls; } table[] = {
		{8, 1}, {9, 1}, {10, 2}, {11, 2}, {2, 3}, {3, 4}, {60, 4}, {1, 5}, {4, 5}, {7, 5}, {48, 5},
		{67, 5}, {43, 5}, {44, 5}, {98, 5}, {12, 6}, {24, 6}, {13, 7}, {82, 7}, {5, 8}, {17, 8}, {53, 8},
		{47, 8}, {54, 8}, {58, 8}, {85, 8}, {18, 9}, {31, 9}, {32, 9}, {37, 9}, {38, 9}, {81, 9},
		{83, 9}, {106, 9}, {111, 9}, {78, 10}, {80, 10}, {79, 11}, {87, 12}, {112, 12}, {113, 12},
		{114, 12}, {88, 13}, {49, 13}, {89, 14},
	};
	for (const auto &e : table)
		g_blockClass[e.id] = static_cast<std::uint8_t>(e.cls);
	g_blockClassReady = true;
}

// A block id straight from its chunk section: Chunk::getBlockID() without the
// virtual call and the out-of-line bounds check.
inline int mapBlockAt(Chunk *chunk, int lx, int y, int lz)
{
	if (static_cast<unsigned>(y) >= static_cast<unsigned>(Chunk::WORLD_HEIGHT))
		return 0;
	const ExtendedBlockStorage *section = chunk->sectionAt(y >> 4);
	return section != nullptr ? section->getExtBlockID(lx, y & 15, lz) : 0;
}

// The block that shows from above in one column and its height (y + 1 of it);
// 0 when nothing does. Overworld/End: the heightmap's top plus a snow layer on
// it. Nether: the first block at or below the player's head (the heightmap
// there is the bedrock roof), at most 32 blocks down.
int columnSurface(Chunk *chunk, int lx, int lz, bool hell, int fromY, std::uint8_t &cls)
{
	if (!hell)
	{
		const int h = chunk->heightMap[lz << 4 | lx];
		if (h <= 0)
		{
			cls = 0;
			return 0;
		}
		int id = mapBlockAt(chunk, lx, h - 1, lz);
		if (h < 128 && mapBlockAt(chunk, lx, h, lz) == 78)
			id = 78;
		cls = g_blockClass[id & 255];
		return h;
	}
	int y = fromY + 1;
	if (y > 126)
		y = 126;
	for (int n = 0; n < 32 && y > 0; ++n, --y)
	{
		const int id = mapBlockAt(chunk, lx, y, lz);
		if (id != 0)
		{
			cls = g_blockClass[id & 255];
			return y + 1;
		}
	}
	cls = 0;
	return 0;
}

// Row lz of ring slot (sx, sz), 16 texels: two 8-byte rows of BG3 tiles (16
// tiles a row, 64 bytes a tile), into g_mapRing and, unless a canvas has the
// memory, VRAM.
void putSlotRow(int sx, int sz, int lz, const std::uint32_t row[4])
{
	const int v = sz * 16 + lz;
	const int word = ((sx * 2 + 16 * (v >> 3)) * 64 + (v & 7) * 8) / 4;
	std::uint32_t *copy = reinterpret_cast<std::uint32_t *>(g_mapRing) + word;
	copy[0] = row[0];
	copy[1] = row[1];
	copy[16] = row[2]; // the tile to the right
	copy[17] = row[3];
	if (g_mapVramStale)
		return;
	volatile std::uint32_t *vram = reinterpret_cast<volatile std::uint32_t *>(BG_TILE_RAM_SUB(kBg3TileBase)) + word;
	vram[0] = row[0];
	vram[1] = row[1];
	vram[16] = row[2];
	vram[17] = row[3];
}

// A chunk row's 16 texels: the class colours shaded against the row north of
// it (lighter where higher, darker where lower, flat where that is unknown);
// ground never seen is a dim checker fixed to the world.
void shadeRow(const std::uint8_t *cls, const std::uint8_t *h, const std::uint8_t *northH, int lz, std::uint32_t row[4])
{
	std::uint8_t px[16];
	for (int lx = 0; lx < 16; ++lx)
	{
		const int hh = h[lx];
		int shade;
		if (hh == 0)
			shade = 1 + ((lx + lz) & 1);
		else
		{
			const int north = northH != nullptr ? northH[lx] : 0;
			shade = (north == 0 || hh == north) ? 0 : (hh > north ? 1 : 2);
		}
		px[lx] = static_cast<std::uint8_t>(kMapPaletteBase + cls[lx] * 3 + shade);
	}
	std::memcpy(row, px, sizeof(px));
}

// Row lz = 15's heights of the chunk north of slot (sx, sz)'s, when the slot
// above holds that chunk and it was read; null (unknown) otherwise.
const std::uint8_t *northEdge(int sx, int sz)
{
	const MapSlot &m = g_mapSlots[sx + kRingChunks * sz];
	const MapSlot &n = g_mapSlots[sx + kRingChunks * ((sz + kRingChunks - 1) & (kRingChunks - 1))];
	return n.used && n.seen && n.x == m.x && n.z == m.z - 1 ? n.bottomH : nullptr;
}

// Slot (sx, sz)'s top row again (the chunk north of it changed).
void refreshTopRow(int sx, int sz)
{
	const MapSlot &m = g_mapSlots[sx + kRingChunks * sz];
	if (!m.used || !m.seen)
		return;
	std::uint32_t row[4];
	shadeRow(m.topCls, m.topH, northEdge(sx, sz), 0, row);
	putSlotRow(sx, sz, 0, row);
}

// A read ended: the chunk's 256 texels from g_mapScan, its edges kept, and the
// top row of the chunk south of it, which is shaded against this one.
void composeSlot(int si)
{
	MapSlot &m = g_mapSlots[si];
	const int sx = si & (kRingChunks - 1), sz = si / kRingChunks;
	const std::uint8_t *north = northEdge(sx, sz);
	std::uint32_t row[4];
	for (int lz = 0; lz < 16; ++lz)
	{
		shadeRow(&g_mapScan.cls[lz << 4], &g_mapScan.hgt[lz << 4], lz == 0 ? north : &g_mapScan.hgt[(lz - 1) << 4], lz, row);
		putSlotRow(sx, sz, lz, row);
	}
	std::memcpy(m.topCls, &g_mapScan.cls[0], 16);
	std::memcpy(m.topH, &g_mapScan.hgt[0], 16);
	std::memcpy(m.bottomH, &g_mapScan.hgt[240], 16);
	refreshTopRow(sx, (sz + 1) & (kRingChunks - 1));
	++g_mapComposes;
}

// The window reached chunk (cx, cz): its slot becomes that chunk's, unseen (the
// checker) unless it already was; the chunk south of the slot loses its north.
void claimSlot(int cx, int cz)
{
	MapSlot &m = mapSlot(cx, cz);
	if (m.used && m.x == cx && m.z == cz)
		return;
	const int si = static_cast<int>(&m - g_mapSlots);
	if (g_mapScanSlot == si)
		g_mapScanSlot = -1;
	m.used = true;
	m.seen = false;
	m.populated = false;
	m.x = cx;
	m.z = cz;
	m.scanY = 0;
	m.scannedAt = 0;
	std::memset(m.topCls, 0, sizeof(m.topCls));
	std::memset(m.topH, 0, sizeof(m.topH));
	std::memset(m.bottomH, 0, sizeof(m.bottomH));
	const std::uint32_t a = kMapPaletteBase + 1, b = kMapPaletteBase + 2;
	const std::uint32_t even = a | b << 8 | a << 16 | b << 24, odd = b | a << 8 | b << 16 | a << 24;
	const int sx = si & (kRingChunks - 1), sz = si / kRingChunks;
	for (int lz = 0; lz < 16; ++lz)
	{
		const std::uint32_t w = (lz & 1) ? odd : even;
		const std::uint32_t row[4] = {w, w, w, w};
		putSlotRow(sx, sz, lz, row);
	}
	refreshTopRow(sx, (sz + 1) & (kRingChunks - 1));
	++g_mapComposes;
}

// The window around the player's block: the chunks it covers are claimed, and
// BG3's reference point is set so that block (x0, z0) is at the panel's
// top-left corner (screen pixel (8, 40): texel 4, 20 in).
void placeWindow(int px, int pz)
{
	g_mapCentreX = px;
	g_mapCentreZ = pz;
	const int x0 = px - kMapBlocksW / 2, z0 = pz - kMapVisibleBlocksH / 2;
	if (x0 == g_mapClaimX0 && z0 == g_mapClaimZ0)
		return;
	g_mapClaimX0 = x0;
	g_mapClaimZ0 = z0;
	for (int cz = z0 >> 4; cz <= (z0 + kMapVisibleBlocksH - 1) >> 4; ++cz)
		for (int cx = x0 >> 4; cx <= (x0 + kMapBlocksW - 1) >> 4; ++cx)
			claimSlot(cx, cz);
	g_mapRefX = ((x0 - kMapScreenTileX * 4) & (kRing - 1)) << 8;
	g_mapRefY = ((z0 - kMapScreenTileY * 4) & (kRing - 1)) << 8;
	g_mapRefDirty = true;
}

// VRAM back from g_mapRing: BG3's map (the identity: entry k is tile k) and
// its 256 tiles; the marker and the coordinate bar are drawn again.
void restoreMapVram()
{
	volatile std::uint16_t *map = BG_MAP_RAM_SUB(kBg3MapBase);
	for (int i = 0; i < 128; ++i)
		map[i] = static_cast<std::uint16_t>((i * 2) | ((i * 2 + 1) << 8));
	volatile std::uint32_t *dst = reinterpret_cast<volatile std::uint32_t *>(BG_TILE_RAM_SUB(kBg3TileBase));
	const std::uint32_t *src = reinterpret_cast<const std::uint32_t *>(g_mapRing);
	for (int i = 0; i < kRing * kRing / 4; ++i)
		dst[i] = src[i];
	g_mapVramStale = false;
	g_mapDrawnYaw = -1;
	g_coordX = 0x7fffffff;
	g_mapRefDirty = true;
}

// The player: a red dot with a white rim at the map centre and a white tick
// toward where they face (8 directions), on BG0's 2x2 marker tiles (the rest
// of them transparent, over the map).
const signed char kMarkerDir[8][2] = {{0, 1}, {-1, 1}, {-1, 0}, {-1, -1}, {0, -1}, {1, -1}, {1, 0}, {1, 1}};
void uploadMarker()
{
	alignas(4) std::uint8_t px[16][16];
	std::memset(px, 0, sizeof(px));
	// Map pixel (x, y) is px[y - y0][x - x0].
	const int x0 = (kMarkerTileX - kMapScreenTileX) * 8, y0 = (kMarkerTileY - kMapScreenTileY) * 8;
	const int cx = kMapW / 2 - x0, cy = kMapVisibleH / 2 - y0;
	for (int dy = -2; dy <= 1; ++dy)
		for (int dx = -2; dx <= 1; ++dx)
			px[cy + dy][cx + dx] = (dx == -2 || dx == 1 || dy == -2 || dy == 1) ? kMapMarkerEdge : kMapMarker;
	// Yaw 0 faces south (+z, down on the map), 90 west, 180 north, 270 east.
	const int ux = kMarkerDir[g_markerYaw][0], uy = kMarkerDir[g_markerYaw][1];
	for (int step = 3; step <= 5; ++step)
	{
		const int tx = ux > 0 ? step - 1 : ux * step;
		const int ty = uy > 0 ? step - 1 : uy * step;
		px[cy + ty][cx + tx] = kMapMarkerEdge;
	}
	volatile std::uint32_t *tiles = reinterpret_cast<volatile std::uint32_t *>(bgGetGfxPtr(g_bg)) + kMarkerFirstTile * 16;
	for (int t = 0; t < 4; ++t)
		for (int y = 0; y < 8; ++y)
		{
			const std::uint32_t *w = reinterpret_cast<const std::uint32_t *>(&px[(t >> 1) * 8 + y][(t & 1) * 8]);
			tiles[t * 16 + y * 2] = w[0];
			tiles[t * 16 + y * 2 + 1] = w[1];
		}
}

// BG0's panel entries: the map's (the hole BG3 shows through, the marker's
// tiles, the coordinate bar's) or, minimap off, the layout's own ("Touch
// Zone").
void setMapTilesShown(bool map)
{
	if (map == g_mapShown || g_bg < 0)
		return;
	g_mapShown = map;
	volatile std::uint16_t *tileMap = bgGetMapPtr(g_bg);
	for (int ty = 0; ty < kMapTileRows; ++ty)
		for (int tx = 0; tx < kMapTileCols; ++tx)
		{
			const int row = kMapScreenTileY + ty, col = kMapScreenTileX + tx;
			int entry;
			if (!map)
				entry = kLayoutFirstTile + kDsiTouchLayoutMap[row - kDsiTouchLayoutFirstRow][col];
			else if (ty >= kMapTileRows - kCoordTileRows)
				entry = kCoordFirstTile + (ty - (kMapTileRows - kCoordTileRows)) * kMapTileCols + tx;
			else if (static_cast<unsigned>(col - kMarkerTileX) < 2u && static_cast<unsigned>(row - kMarkerTileY) < 2u)
				entry = kMarkerFirstTile + (row - kMarkerTileY) * 2 + (col - kMarkerTileX);
			else
				entry = 0;
			tileMap[row * 32 + col] = static_cast<std::uint16_t>(entry);
		}
	if (map)
	{
		// Shown in the middle of a frame: at the window already.
		REG_BG3X_SUB = g_mapRefX;
		REG_BG3Y_SUB = g_mapRefY;
		g_mapRefDirty = false;
	}
	applyLayers();
}

// The coordinate bar: "X -123 Y 64 Z 4567" in the 3x5 font at twice its
// size, light on the panel colour, over the panel's bottom two tile rows.

const std::uint8_t *coordGlyph(char c)
{
	static const std::uint8_t kMinus[5] = {0, 0, 7, 0, 0};
	static const std::uint8_t kX[5] = {5, 5, 2, 5, 5};
	static const std::uint8_t kY[5] = {5, 5, 2, 2, 2};
	static const std::uint8_t kZ[5] = {7, 1, 2, 4, 7};
	static const std::uint8_t kColon[5] = {0, 2, 0, 2, 0};
	if (c >= '0' && c <= '9')
		return kDigits[c - '0'];
	switch (c)
	{
	case '-': return kMinus;
	case 'X': return kX;
	case 'Y': return kY;
	case 'Z': return kZ;
	case ':': return kColon;
	default: return nullptr;
	}
}

void drawCoordBar(int x, int y, int z)
{
	g_coordX = x;
	g_coordY = y;
	g_coordZ = z;
	std::memset(g_mapCoord, kPanel, sizeof(g_mapCoord));
	char text[48];
	// "X: 12 Y: 64 Z: -3": the colon keeps the letter apart from the number.
	// "X:%d Y:%d Z:%d" without snprintf (newlib's formatter, on every block
	// the player crosses).
	{
		char *p = text;
		const int values[3] = {x, y, z};
		const char names[3] = {'X', 'Y', 'Z'};
		for (int i = 0; i < 3; ++i)
		{
			if (i != 0)
				*p++ = ' ';
			*p++ = names[i];
			*p++ = ':';
			long v = values[i];
			if (v < 0)
			{
				*p++ = '-';
				v = -v;
			}
			char digits[12];
			int n = 0;
			do
			{
				digits[n++] = static_cast<char>('0' + v % 10);
				v /= 10;
			} while (v != 0);
			while (n > 0)
				*p++ = digits[--n];
		}
		*p = '\0';
	}
	// Each glyph 6x10 pixels with 2 between; a space is 6, a colon 4 wide
	// plus a 2-pixel gap after it.
	const auto advance = [](char c) { return c == ' ' ? 6 : (c == ':' ? 6 : 8); };
	int width = 0;
	for (const char *c = text; *c; ++c)
		width += advance(*c);
	int penX = (kMapW - width) / 2;
	if (penX < 1)
		penX = 1;
	const int penY = 3;
	for (const char *c = text; *c && penX < kMapW - 6; ++c)
	{
		if (*c == ' ')
		{
			penX += advance(' ');
			continue;
		}
		const std::uint8_t *glyph = coordGlyph(*c);
		// The colon's dots sit in the glyph's middle column: drawn one
		// column left so the narrow advance still centres it.
		const int glyphX = *c == ':' ? penX - 2 : penX;
		if (glyph != nullptr)
			for (int row = 0; row < 5; ++row)
				for (int col = 0; col < 3; ++col)
					if (glyph[row] & (4 >> col))
						for (int sy = 0; sy < 2; ++sy)
						{
							g_mapCoord[penY + row * 2 + sy][glyphX + col * 2] = kText;
							g_mapCoord[penY + row * 2 + sy][glyphX + col * 2 + 1] = kText;
						}
		penX += advance(*c);
	}
}

// The coordinate bar's 44 BG0 tiles from g_mapCoord.
void uploadCoordBar()
{
	volatile std::uint32_t *tiles = reinterpret_cast<volatile std::uint32_t *>(bgGetGfxPtr(g_bg)) + kCoordFirstTile * 16;
	for (int ty = 0; ty < kCoordTileRows; ++ty)
		for (int tx = 0; tx < kMapTileCols; ++tx)
		{
			volatile std::uint32_t *dst = tiles + (ty * kMapTileCols + tx) * 16;
			for (int y = 0; y < 8; ++y)
			{
				const std::uint32_t *w = reinterpret_cast<const std::uint32_t *>(&g_mapCoord[ty * 8 + y][tx * 8]);
				dst[y * 2] = w[0];
				dst[y * 2 + 1] = w[1];
			}
		}
}

// Reads up to kMapScanRowsPerFrame rows of the chunk being read; at the end,
// its texels.
void scanStep(int playerY)
{
	MapSlot &m = g_mapSlots[g_mapScanSlot];
	IChunkProvider *provider = g_mapWorld->getIChunkProvider();
	Chunk *chunk = provider != nullptr ? provider->getChunkIfExists(m.x, m.z) : nullptr;
	if (chunk == nullptr || chunk->isEmpty())
	{
		g_mapScanSlot = -1;
		return;
	}
	if (g_mapScanRow == 0)
	{
		g_mapScanY = playerY;
		g_mapScanPopulated = chunk->isTerrainPopulated;
	}
	const int end = g_mapScanRow + kMapScanRowsPerFrame < 16 ? g_mapScanRow + kMapScanRowsPerFrame : 16;
	for (int lz = g_mapScanRow; lz < end; ++lz)
		for (int lx = 0; lx < 16; ++lx)
		{
			std::uint8_t cls = 0;
			g_mapScan.hgt[lz << 4 | lx] = static_cast<std::uint8_t>(columnSurface(chunk, lx, lz, g_mapHell, g_mapScanY, cls));
			g_mapScan.cls[lz << 4 | lx] = cls;
		}
	g_mapScanRow = end;
	if (end >= 16)
	{
		const int si = g_mapScanSlot;
		m.seen = true;
		m.populated = g_mapScanPopulated;
		m.scanY = g_mapScanY;
		m.scannedAt = g_mapFrame;
		g_mapScanSlot = -1;
		g_mapPickAgain = true; // the next chunk is looked for at once
		composeSlot(si);
	}
}

// The next chunk to read: never-read first, then those whose decoration has
// landed since, then (near the player only) the stalest; nearest first.
void pickScan(int playerChunkX, int playerChunkZ, int playerY)
{
	IChunkProvider *provider = g_mapWorld->getIChunkProvider();
	if (provider == nullptr)
		return;
	const int x0 = g_mapCentreX - kMapBlocksW / 2, z0 = g_mapCentreZ - kMapVisibleBlocksH / 2;
	const int cx0 = x0 >> 4, cx1 = (x0 + kMapBlocksW - 1) >> 4;
	const int cz0 = z0 >> 4, cz1 = (z0 + kMapVisibleBlocksH - 1) >> 4;
	int bestScore = 0x7fffffff;
	int bestSlot = -1;
	for (int cz = cz0; cz <= cz1; ++cz)
		for (int cx = cx0; cx <= cx1; ++cx)
		{
			MapSlot &m = mapSlot(cx, cz);
			if (!(m.used && m.x == cx && m.z == cz))
				continue; // not claimed yet (placeWindow() claims every chunk of the window)
			const int dx = cx - playerChunkX < 0 ? playerChunkX - cx : cx - playerChunkX;
			const int dz = cz - playerChunkZ < 0 ? playerChunkZ - cz : cz - playerChunkZ;
			const int dist = dx > dz ? dx : dz;
			Chunk *chunk = provider->getChunkIfExists(cx, cz);
			if (chunk == nullptr || chunk->isEmpty())
				continue;
			int tier;
			if (!m.seen)
				tier = 0;
			else if (chunk->isTerrainPopulated && !m.populated)
				tier = 1;
			else if (g_mapHell && (playerY - m.scanY > 6 || m.scanY - playerY > 6) && dist <= 1)
				tier = 2;
			else if (dist <= 1 && g_mapFrame - m.scannedAt > kMapRescanFrames)
				tier = 3;
			else
				continue;
			const int score = tier * 16 + dist;
			if (score < bestScore)
			{
				bestScore = score;
				bestSlot = static_cast<int>(&m - g_mapSlots);
			}
		}
	if (bestSlot < 0)
		return;
	g_mapScanSlot = bestSlot;
	g_mapScanRow = 0;
}

int yawOctantOf(float yaw)
{
	int deg = static_cast<int>(yaw) % 360;
	if (deg < 0)
		deg += 360;
	return ((deg + 22) / 45) & 7;
}

// Where the bottom screen's per-frame time goes (one perf line every 300
// frames): the minimap's chunk scan, compose, VRAM uploads and coordinate bar.
struct MinimapProfile
{
	std::uint64_t scanUs = 0, composeUs = 0, uploadUs = 0, coordUs = 0, totalUs = 0;
	unsigned frames = 0, composes = 0, coords = 0;
};
MinimapProfile g_mapProf;
struct MapTimer
{
	std::uint64_t &acc;
	std::uint64_t start;
	explicit MapTimer(std::uint64_t &a) : acc(a), start(PlatformCompat::getMonotonicMicros()) {}
	~MapTimer() { acc += PlatformCompat::getMonotonicMicros() - start; }
};
void minimapFrameImpl(Minecraft *mc);
void minimapFrame(Minecraft *mc)
{
	{
		MapTimer total(g_mapProf.totalUs);
		minimapFrameImpl(mc);
	}
	if (++g_mapProf.frames >= 300)
	{
		const unsigned f = g_mapProf.frames;
		MC_LOG_INFO("dsi.perf", "minimap us/frame total=%u scan=%u compose=%u (%u) upload=%u coord=%u (%u)\n",
			(unsigned)(g_mapProf.totalUs / f), (unsigned)(g_mapProf.scanUs / f), (unsigned)(g_mapProf.composeUs / f),
			g_mapProf.composes, (unsigned)(g_mapProf.uploadUs / f), (unsigned)(g_mapProf.coordUs / f), g_mapProf.coords);
		g_mapProf = MinimapProfile();
	}
}

void minimapFrameImpl(Minecraft *mc)
{
	if (!dsiGetMinimap())
	{
		// Off: no chunk reads, no memory, the panel as the layout draws it.
		if (g_mapShown)
		{
			setMapTilesShown(false);
#if !defined(DSI_NTR_BUILD)
			std::memset(static_cast<void *>(g_mapSlots), 0, sizeof(g_mapSlots));
#endif
			g_mapWorld = nullptr;
			g_mapScanSlot = -1;
			g_mapClaimX0 = 0x7fffffff;
		}
#if defined(DSI_NTR_BUILD)
		delete g_mapStore;
		g_mapStore = nullptr;
#endif
		return;
	}
#if defined(DSI_NTR_BUILD)
	if (mc->theWorld == nullptr && g_mapStore != nullptr)
	{
		// Back at the menus: the map memory goes until a world is played again.
		setMapTilesShown(false);
		delete g_mapStore;
		g_mapStore = nullptr;
		g_mapWorld = nullptr;
		g_mapScanSlot = -1;
		g_mapClaimX0 = 0x7fffffff;
	}
#endif
	if (mc->theWorld == nullptr || mc->thePlayer == nullptr || g_bg < 0)
		return;
#if defined(DSI_NTR_BUILD)
	if (g_mapStore == nullptr)
	{
		g_mapStore = new (std::nothrow) MapStore();
		if (g_mapStore == nullptr)
			return; // no room right now: the panel stays as the layout draws it
		g_mapWorld = nullptr; // start over: nothing seen yet
		g_mapScanSlot = -1;
		g_mapClaimX0 = 0x7fffffff;
		g_mapVramStale = true;
	}
#endif
	if (!g_blockClassReady)
		buildBlockClasses();
	if (g_mapVramStale)
	{
		MapTimer t(g_mapProf.uploadUs);
		restoreMapVram();
	}
	++g_mapFrame;
	EntityPlayer *player = mc->thePlayer;
	const int px = static_cast<int>(player->posX) - (player->posX < 0 ? 1 : 0);
	const int pz = static_cast<int>(player->posZ) - (player->posZ < 0 ? 1 : 0);
	const int py = static_cast<int>(player->posY);
	g_markerYaw = yawOctantOf(player->rotationYaw);

	if (mc->theWorld != g_mapWorld)
	{
		// Another world (or dimension): nothing seen yet.
		g_mapWorld = mc->theWorld;
		g_mapHell = mc->theWorld->worldProvider != nullptr && mc->theWorld->worldProvider->isHellWorld;
		std::memset(static_cast<void *>(g_mapSlots), 0, sizeof(g_mapSlots));
		g_mapScanSlot = -1;
		g_mapClaimX0 = 0x7fffffff;
	}

	// The window follows the player every frame (its new blocks were written
	// when their chunks were read); a chunk read in progress goes on, a new
	// one is picked.
	{
		const int composes = g_mapComposes;
		MapTimer t(g_mapProf.composeUs);
		placeWindow(px, pz);
		g_mapProf.composes += static_cast<unsigned>(g_mapComposes - composes);
	}
	const int playerChunkX = px >> 4, playerChunkZ = pz >> 4;
	{
		const int composes = g_mapComposes;
		MapTimer t(g_mapProf.scanUs);
		if (g_mapScanSlot >= 0)
			scanStep(py);
		else if (++g_mapPickDelay >= 3)
		{
			// Looking for a chunk to read walks up to 28 slots with a chunk
			// lookup each; it can only find something new when a chunk was
			// loaded or unloaded, the player entered another chunk, or (a
			// decoration landed, a near chunk went stale) after a while: a
			// full look every 30 frames covers those.
			static std::uint32_t s_lastTopology = 0;
			static int s_lastChunkX = 0x7fffffff, s_lastChunkZ = 0;
			static unsigned s_lastFullPick = 0;
			const std::uint32_t topology = mc->theWorld->getChunkTopologyVersion();
			if (g_mapPickAgain || topology != s_lastTopology || playerChunkX != s_lastChunkX ||
				playerChunkZ != s_lastChunkZ || g_mapFrame - s_lastFullPick >= 30u || topology == 0u)
			{
				g_mapPickAgain = false;
				s_lastTopology = topology;
				s_lastChunkX = playerChunkX;
				s_lastChunkZ = playerChunkZ;
				s_lastFullPick = g_mapFrame;
				g_mapPickDelay = 0;
				pickScan(playerChunkX, playerChunkZ, py);
			}
		}
		g_mapProf.composes += static_cast<unsigned>(g_mapComposes - composes);
	}

	if (g_markerYaw != g_mapDrawnYaw)
	{
		MapTimer t(g_mapProf.uploadUs);
		g_mapDrawnYaw = g_markerYaw;
		uploadMarker();
	}
	if (px != g_coordX || py != g_coordY || pz != g_coordZ)
	{
		++g_mapProf.coords;
		MapTimer t(g_mapProf.coordUs);
		drawCoordBar(px, py, pz);
		uploadCoordBar();
	}
	setMapTilesShown(true);
}
} // namespace

void dsiBottomHotbarReset()
{
	g_ready = false;
	g_visible = false;
	g_bg = -1;
	g_drawnValid = false;
	for (int i = 0; i < kSlots; ++i)
		g_iconSig[i].itemID = -2;
	// The tiles were overwritten: the minimap's are put back from its copy.
	g_mapVramStale = true;
	g_mapDrawnYaw = -1;
	g_mapShown = false;
	g_coordX = 0x7fffffff;
}

void dsiBottomHotbarFrame(Minecraft *mc)
{
	// A container screen has the sub engine; the hotbar comes back when it closes.
	if (dsiBottomCanvasOwnsDisplay())
		return;
	if (mc == nullptr || mc->thePlayer == nullptr || mc->thePlayer->inventory == nullptr || !ensureReady())
		return;
	g_framesSinceHud = 0;

	InventoryPlayer *inv = mc->thePlayer->inventory;
	const unsigned int epoch = RenderEngine::textureEpoch();
	if (g_iconRetryFrames > 0 && --g_iconRetryFrames == 0)
		for (int i = 0; i < kSlots; ++i)
			g_iconSig[i].itemID = -2;

	// Icons whose item changed (or whose atlas was reloaded) are rebuilt; the
	// strip is recomposed if anything visible changed.
	bool changed = !g_drawnValid;
	const bool selectionMoved = g_drawnValid && g_drawnSelected != inv->currentItem;
	DsiIconAtlas terrain, items;
	bool atlasesLoaded = false, haveTerrain = false, haveItems = false;
	for (int i = 0; i < kSlots; ++i)
	{
		ItemStack *stack = inv->mainInventory[i];
		const int itemID = stack != nullptr ? stack->itemID : -1;
		const int damage = stack != nullptr ? stack->getItemDamage() : 0;
		const int size = stack != nullptr ? stack->stackSize : 0;
		if (g_drawn[i].itemID != itemID || g_drawn[i].damage != damage || g_drawn[i].stackSize != size)
			changed = true;
		g_drawn[i].itemID = itemID;
		g_drawn[i].damage = damage;
		g_drawn[i].stackSize = size;

		IconSignature &sig = g_iconSig[i];
		// The clock and the compass are animated tiles (TextureFX) the atlas
		// copy does not follow: drawn from the animation's own 16x16 pixels,
		// again every 4 animation ticks (they showed the atlas placeholder,
		// pink, and only changed when the inventory redrew them -- tester).
		const TextureFX *fx = nullptr;
		if (stack != nullptr && ((Item::compass != nullptr && itemID == Item::compass->shiftedIndex) ||
				(Item::pocketSundial != nullptr && itemID == Item::pocketSundial->shiftedIndex)))
			fx = mc->renderEngine->dsiItemFx(stack->getIconIndex());
		if (fx != nullptr)
		{
			const int tick = mc->renderEngine->dsiDynamicTick() >> 2;
			if (sig.itemID == itemID && sig.damage == tick && sig.epoch == epoch)
				continue;
			std::uint16_t *icon = g_icons[i];
			for (int y = 0; y < kIconSize; ++y)
				for (int x = 0; x < kIconSize; ++x)
				{
					const byte_t *p = &fx->imageData[((y * 16 / kIconSize) * 16 + x * 16 / kIconSize) * 4];
					const unsigned r = static_cast<std::uint8_t>(p[0]), g = static_cast<std::uint8_t>(p[1]),
						b = static_cast<std::uint8_t>(p[2]), a = static_cast<std::uint8_t>(p[3]);
					icon[y * kIconSize + x] = a < 128 ? 0 : static_cast<std::uint16_t>(0x8000 | RGB15(r >> 3, g >> 3, b >> 3));
				}
			sig.itemID = itemID;
			sig.damage = tick;
			sig.epoch = epoch;
			changed = true;
			continue;
		}
		if (sig.itemID == itemID && sig.damage == damage && sig.epoch == epoch)
			continue;
		if (!atlasesLoaded)
		{
			static CachedTextureId cachedTerrain;
			static CachedTextureId cachedItems;
			haveTerrain = dsiLoadIconAtlas(mc->renderEngine, cachedTerrain, "/terrain.png", terrain);
			haveItems = dsiLoadIconAtlas(mc->renderEngine, cachedItems, "/gui/items.png", items);
			atlasesLoaded = true;
		}
		dsiBuildItemIcon(g_icons[i], kIconSize, stack, haveTerrain ? &terrain : nullptr, haveItems ? &items : nullptr);
		sig.itemID = itemID;
		sig.damage = damage;
		sig.epoch = epoch;
		changed = true;
	}
	// An atlas that is not uploaded yet: try those icons again in a second
	// rather than every frame.
	if (atlasesLoaded && (!haveTerrain || !haveItems) && g_iconRetryFrames == 0)
		g_iconRetryFrames = 30;

	auto drawSlotFrame = [&](int i)
	{
		const int x = kStripX + i * kSlotSize;
		const int y = kStripY;
		fillRect(x, y, kSlotSize, kSlotSize, kSlotInner);
		if (i == inv->currentItem)
		{
			frameRect(x, y, kSlotSize, kSlotSize, 2, kSelectOuter);
			frameRect(x + 2, y + 2, kSlotSize - 4, kSlotSize - 4, 1, kSelectInner);
		}
		else
		{
			frameRect(x, y, kSlotSize, kSlotSize, 1, kSlotBorder);
		}
		drawSlot(i, inv->mainInventory[i], x + (kSlotSize - kIconSize) / 2, y + (kSlotSize - kIconSize) / 2);
	};
	if (!changed && selectionMoved && g_drawnSelected >= 0 && g_drawnSelected < kSlots &&
		inv->currentItem >= 0 && inv->currentItem < kSlots)
	{
		// Only the selection moved (sliding along the strip moves it every
		// frame): the two slots it left and reached, and only their tiles --
		// the whole strip was recomposed and uploaded each time.
		const int was = g_drawnSelected;
		drawSlotFrame(was);
		drawSlotFrame(inv->currentItem);
		g_drawnSelected = inv->currentItem;
		const int a = std::min(was, inv->currentItem), b = std::max(was, inv->currentItem);
		if (b - a <= 2)
			uploadColumns((kStripX + a * kSlotSize) / 8, (kStripX + (b + 1) * kSlotSize - 1) / 8);
		else
		{
			uploadColumns((kStripX + a * kSlotSize) / 8, (kStripX + (a + 1) * kSlotSize - 1) / 8);
			uploadColumns((kStripX + b * kSlotSize) / 8, (kStripX + (b + 1) * kSlotSize - 1) / 8);
		}
	}
	else if (selectionMoved)
		changed = true;
	if (changed)
	{
		resetPalette();
		std::memset(g_pixels, kPanel, sizeof(*g_pixels) * kHeight);
		for (int i = 0; i < kSlots; ++i)
		{
			const int x = kStripX + i * kSlotSize;
			const int y = kStripY;
			fillRect(x, y, kSlotSize, kSlotSize, kSlotInner);
			if (i == inv->currentItem)
			{
				frameRect(x, y, kSlotSize, kSlotSize, 2, kSelectOuter);
				frameRect(x + 2, y + 2, kSlotSize - 4, kSlotSize - 4, 1, kSelectInner);
			}
			else
			{
				frameRect(x, y, kSlotSize, kSlotSize, 1, kSlotBorder);
			}
			drawSlot(i, inv->mainInventory[i], x + (kSlotSize - kIconSize) / 2, y + (kSlotSize - kIconSize) / 2);
		}
		g_drawnSelected = inv->currentItem;
		g_drawnValid = true;
		upload();
	}
	setVisible(true);
	minimapFrame(mc);
}

void dsiBottomHotbarAfterSwap()
{
	if (!g_visible)
		return;
	if (g_mapRefDirty && g_mapShown)
	{
		// In the vblank: the window moves between two frames, never in one.
		REG_BG3X_SUB = g_mapRefX;
		REG_BG3Y_SUB = g_mapRefY;
		g_mapRefDirty = false;
	}
	if (++g_framesSinceHud > 10)
		setVisible(false);
}

// The bottom screen's crafting table was touched (Minecraft::runTick()).
bool g_dsiOpenLegacyCrafting = false;

namespace
{
// A key held down for one frame by a touch button (released at the next
// dsiBottomTouchFrame()), and the crouch toggle's state.
int g_touchKeyToRelease = -1;
bool g_touchCrouch = false;
std::uint64_t g_touchJumpUntilUs = 0;
// The stylus is still down on the jump button: SPACE stays held (continuous
// jumping, as holding A) until it lifts -- dsiBottomTouchRelease().
bool g_touchJumpHeld = false;

void tapKey(int key)
{
	lwjgl::Keyboard::detail::pushKey(key, true);
	g_touchKeyToRelease = key;
}
}

void dsiBottomTouchFrame()
{
	if (g_touchKeyToRelease >= 0)
	{
		lwjgl::Keyboard::detail::pushKey(g_touchKeyToRelease, false);
		g_touchKeyToRelease = -1;
	}
	if (g_touchJumpUntilUs != 0 && !g_touchJumpHeld && PlatformCompat::getMonotonicMicros() >= g_touchJumpUntilUs)
	{
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_SPACE, false);
		g_touchJumpUntilUs = 0;
	}
	Minecraft *mc = Minecraft::getMinecraft();
	if (g_touchCrouch && (mc == nullptr || mc->currentScreen != nullptr || !g_visible))
	{
		// Leaving the world or opening a screen ends the toggled crouch.
		g_touchCrouch = false;
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_LSHIFT, false);
	}
}

void dsiBottomTouchRelease()
{
	// The minimum 150 ms still applies after a quick tap (dsiBottomTouchFrame()).
	g_touchJumpHeld = false;
}

// Zones measured on ingamesubscreen.png (EaglercraftDS's GameplayHotbar.cpp).
int dsiBottomTouchButton(int px, int py)
{
	if (!g_visible)
		return 0;
	// The right column: a 2x2 grid of 30x30 buttons (layout y + 32 on screen).
	if (py >= 32 + 24 && py <= 32 + 53)
	{
		if (px >= 192 && px <= 221)
			return 1; // pause
		if (px >= 224 && px <= 253)
			return 2; // third person
	}
	if (py >= 32 + 72 && py <= 32 + 101)
	{
		if (px >= 192 && px <= 221)
			return 3; // debug screen
		if (px >= 224 && px <= 253)
			return 8; // jump
	}
	if (py >= 162 && py <= 191)
		return 4 + px / 64; // 4 crafting, 5 inventory, 6 crouch, 7 throw
	return 0;
}

bool dsiBottomTouchPress(int px, int py)
{
	const int button = dsiBottomTouchButton(px, py);
	switch (button)
	{
	case 1: tapKey(lwjgl::Keyboard::KEY_ESCAPE); return true;
	case 2: tapKey(lwjgl::Keyboard::KEY_F5); return true;
	case 3: tapKey(lwjgl::Keyboard::KEY_F3); return true;
	case 4:
		// The crafting table: the console crafting screen (user request);
		// opened by Minecraft::runTick() on its next tick.
		g_dsiOpenLegacyCrafting = true;
		return true;
	case 5: tapKey(lwjgl::Keyboard::KEY_E); return true; // the chest: the Java inventory
	case 6:
		g_touchCrouch = !g_touchCrouch;
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_LSHIFT, g_touchCrouch);
		return true;
	case 7: tapKey(lwjgl::Keyboard::KEY_Q); return true;
	case 8:
		// Jump, as the A button: held for ~150 ms so a game tick (every 50 ms)
		// sees it whatever the frame rate.
		// Kept down while the stylus stays on the screen (g_touchJumpHeld).
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_SPACE, true);
		g_touchJumpUntilUs = PlatformCompat::getMonotonicMicros() + 150000ULL;
		g_touchJumpHeld = true;
		return true;
	default: return false;
	}
}

bool dsiBottomHotbarTouch(int px, int py)
{
	if (!g_visible || py < 0 || py >= kHeight || px < kStripX || px >= kStripX + kSlots * kSlotSize)
		return false;
	Minecraft *mc = Minecraft::getMinecraft();
	if (mc == nullptr || mc->thePlayer == nullptr || mc->thePlayer->inventory == nullptr)
		return false;
	mc->thePlayer->inventory->currentItem = (px - kStripX) / kSlotSize;
	return true;
}

#endif // DSI_PLATFORM
