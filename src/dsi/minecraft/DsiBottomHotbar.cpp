// See DsiBottomHotbar.h for what this is and why it uses the sub 2D engine.
#ifdef DSI_PLATFORM

#include "dsi/minecraft/DsiBottomHotbar.h"

#include <nds.h>

#include <cstdint>
#include <cstring>

#include "client/Minecraft.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/minecraft/DsiBottomCanvas.h"
#include "dsi/minecraft/DsiBottomIcons.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/BlockGrass.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/InventoryPlayer.h"
#include "net/minecraft/src/Item.h"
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
	kFirstDynamic = 16,
};

// The touch layout below the hotbar (EaglercraftDS's in-game bottom screen,
// DsiTouchLayoutData.h) keeps the top of the palette and the tiles after the
// hotbar's: its colours never move, so the hotbar redraws leave it alone.
constexpr int kLayoutPaletteBase = 256 - kDsiTouchLayoutColours;
constexpr int kLayoutFirstTile = 1 + (DSI_BOTTOM_HOTBAR_HEIGHT / 8) * (256 / 8);

// 3x5 digits, one row per byte, bit 2 = leftmost column.
const std::uint8_t kDigits[10][5] = {
	{7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7}, {5, 5, 7, 1, 1},
	{7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 1, 1}, {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7},
};

bool g_ready = false;
bool g_visible = false;
int g_bg = -1;
int g_framesSinceHud = 0;

std::uint8_t g_pixels[kHeight][kWidth];
// Tile-ordered copy of g_pixels, staged in RAM so VRAM only ever sees 32-bit
// writes (VRAM ignores 8-bit stores).
std::uint32_t g_tiles[kTileCols * kTileRows * 16];

std::uint16_t g_palette[256];
int g_paletteCount = kFirstDynamic;
// Open-addressed colour -> palette index map for one redraw (0 = empty slot;
// stored values are index + 1).
std::uint16_t g_colourKey[512];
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
	for (int i = 0; i < kDsiTouchLayoutColours; ++i)
		g_palette[kLayoutPaletteBase + i] = kDsiTouchLayoutPalette[i];
	g_paletteCount = kFirstDynamic;
	std::memset(g_colourKey, 0, sizeof(g_colourKey));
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
			if (g_paletteCount < kLayoutPaletteBase)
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
std::uint16_t g_icons[kSlots][kIconSize * kIconSize];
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
	// g_pixels -> 8x8 tiles in map order (tile n = row n/32, column n%32).
	std::uint8_t *dst = reinterpret_cast<std::uint8_t *>(g_tiles);
	for (int ty = 0; ty < kTileRows; ++ty)
		for (int tx = 0; tx < kTileCols; ++tx)
			for (int y = 0; y < 8; ++y)
			{
				std::memcpy(dst, &g_pixels[ty * 8 + y][tx * 8], 8);
				dst += 8;
			}

	// Tile 0 stays blank for the rest of the 32x32 map; strip tiles are 1..128.
	volatile std::uint32_t *vram = reinterpret_cast<volatile std::uint32_t *>(bgGetGfxPtr(g_bg)) + 16;
	for (std::size_t i = 0; i < sizeof(g_tiles) / 4; ++i)
		vram[i] = g_tiles[i];
	for (int i = 0; i < 256; ++i)
		BG_PALETTE_SUB[i] = g_palette[i];
}

bool ensureReady()
{
	if (g_ready)
		return g_bg >= 0;
	g_ready = true;

	// Bank H (32KB) is the only sub-engine background bank not taken: A-D
	// are the 3D engine's texture image banks and E its palette bank
	// (DsiEarlyVideo.cpp). Map at offset 0 (2KB), tiles at 16KB.
	vramSetBankH(VRAM_H_SUB_BG);
	// Bank I right after H: room for the touch layout's tiles.
	vramSetBankI(VRAM_I_SUB_BG_0x06208000);
	g_bg = bgInitSub(0, BgType_Text8bpp, BgSize_T_256x256, 0, 1);
	if (g_bg < 0)
	{
		MC_LOG_WARN("dsi", "bottom hotbar: bgInitSub failed\n");
		return false;
	}
	bgSetPriority(g_bg, 0);
	// bgInitSub() may already have switched the layer on; keep it off until
	// the first strip is uploaded, so g_visible matches the hardware.
	REG_DISPCNT_SUB &= ~DISPLAY_BG0_ACTIVE;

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
		for (int t = 0; t < kDsiTouchLayoutTiles; ++t)
			for (int w = 0; w < 16; ++w)
			{
				const std::uint8_t *px = &kDsiTouchLayoutTileData[t][w * 4];
				tiles[t * 16 + w] = static_cast<std::uint32_t>(kLayoutPaletteBase + px[0]) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[1]) << 8) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[2]) << 16) |
					(static_cast<std::uint32_t>(kLayoutPaletteBase + px[3]) << 24);
			}
		for (int ty = 0; ty < kDsiTouchLayoutRows; ++ty)
			for (int tx = 0; tx < 32; ++tx)
				map[(kDsiTouchLayoutFirstRow + ty) * 32 + tx] =
					static_cast<std::uint16_t>(kLayoutFirstTile + kDsiTouchLayoutMap[ty][tx]);
		for (int i = 0; i < kDsiTouchLayoutColours; ++i)
			BG_PALETTE_SUB[kLayoutPaletteBase + i] = kDsiTouchLayoutPalette[i];
	}
	BG_PALETTE_SUB[0] = RGB15(0, 0, 0);
	MC_LOG_INFO("dsi", "bottom hotbar: sub BG0 on VRAM bank H ready\n");
	return true;
}

void setVisible(bool visible)
{
	if (visible == g_visible)
		return;
	g_visible = visible;
	if (visible)
		REG_DISPCNT_SUB |= DISPLAY_BG0_ACTIVE;
	else
	{
		REG_DISPCNT_SUB &= ~DISPLAY_BG0_ACTIVE;
		g_drawnValid = false;
	}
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
	bool changed = !g_drawnValid || g_drawnSelected != inv->currentItem;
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

	if (changed)
	{
		resetPalette();
		std::memset(g_pixels, kPanel, sizeof(g_pixels));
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
}

void dsiBottomHotbarAfterSwap()
{
	if (!g_visible)
		return;
	if (++g_framesSinceHud > 10)
		setVisible(false);
}

namespace
{
// A key held down for one frame by a touch button (released at the next
// dsiBottomTouchFrame()), and the crouch toggle's state.
int g_touchKeyToRelease = -1;
bool g_touchCrouch = false;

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
	Minecraft *mc = Minecraft::getMinecraft();
	if (g_touchCrouch && (mc == nullptr || mc->currentScreen != nullptr || !g_visible))
	{
		// Leaving the world or opening a screen ends the toggled crouch.
		g_touchCrouch = false;
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_LSHIFT, false);
	}
}

// Zones measured on ingamesubscreen.png (EaglercraftDS's GameplayHotbar.cpp).
int dsiBottomTouchButton(int px, int py)
{
	if (!g_visible)
		return 0;
	if (px >= 210 && px <= 233 && py >= 46 && py <= 67)
		return 1; // pause
	if (px >= 210 && px <= 233 && py >= 84 && py <= 105)
		return 2; // third person
	if (px >= 210 && px <= 233 && py >= 122 && py <= 143)
		return 3; // debug screen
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
	case 5: tapKey(lwjgl::Keyboard::KEY_E); return true;
	case 6:
		g_touchCrouch = !g_touchCrouch;
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_LSHIFT, g_touchCrouch);
		return true;
	case 7: tapKey(lwjgl::Keyboard::KEY_Q); return true;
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
