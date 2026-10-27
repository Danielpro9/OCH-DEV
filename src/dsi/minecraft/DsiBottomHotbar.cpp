// See DsiBottomHotbar.h for what this is and why it uses the sub 2D engine.
#ifdef DSI_PLATFORM

#include "dsi/minecraft/DsiBottomHotbar.h"

#include <nds.h>

#include <cstdint>
#include <cstring>

#include "client/Minecraft.h"
#include "dsi/DsiEarlyInit.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/BlockGrass.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/InventoryPlayer.h"
#include "net/minecraft/src/Item.h"
#include "net/minecraft/src/ItemStack.h"
#include "net/minecraft/src/RenderBlocks.h"
#include "net/minecraft/src/RenderEngine.h"
#include "platform/Log.h"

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
			if (g_paletteCount < 256)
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

struct Atlas
{
	const std::uint8_t *rgba = nullptr;
	int width = 0;
	int height = 0;
	int tile = 0; // texels per tile (width / 16)
};

bool loadAtlas(RenderEngine *engine, CachedTextureId &cached, const char *path, Atlas &out)
{
	const int id = static_cast<int>(cached.get(engine, path));
	if (id <= 0 || !dsiGetTextureRgba(id, &out.rgba, &out.width, &out.height))
		return false;
	out.tile = out.width / 16;
	return out.tile > 0 && out.height / 16 == out.tile;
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

// Isometric cube layout, computed once: which face covers each icon pixel and
// where in that face (0-255 across each axis). Corners in icon space: top T,
// left L, right R, centre C; the side faces hang kCubeSide pixels below.
struct CubeTexel
{
	std::int8_t face = -1; // 0 top, 1 left, 2 right
	std::uint8_t s = 0;
	std::uint8_t t = 0;
};
CubeTexel g_cube[kIconSize][kIconSize];
bool g_cubeReady = false;

void buildCubeMap()
{
	const float Tx = 12.0f, Ty = 0.5f;
	const float Lx = 1.0f, Ly = 6.0f;
	const float Rx = 23.0f, Ry = 6.0f;
	const float Cx = 12.0f, Cy = 11.5f;
	const float kCubeSide = 12.0f;
	for (int y = 0; y < kIconSize; ++y)
	{
		for (int x = 0; x < kIconSize; ++x)
		{
			const float px = x + 0.5f, py = y + 0.5f;
			CubeTexel &out = g_cube[y][x];
			// Top: p = L + s*(T-L) + t*(C-L).
			const float ax = Tx - Lx, ay = Ty - Ly, bx = Cx - Lx, by = Cy - Ly;
			const float det = ax * by - ay * bx;
			const float dx = px - Lx, dy = py - Ly;
			float s = (dx * by - dy * bx) / det;
			float t = (ax * dy - ay * dx) / det;
			if (s >= 0.0f && s < 1.0f && t >= 0.0f && t < 1.0f)
			{
				out.face = 0;
				out.s = static_cast<std::uint8_t>(s * 256.0f);
				out.t = static_cast<std::uint8_t>((1.0f - t) * 255.0f);
				continue;
			}
			// Left: p = L + s*(C-L) + t*(0, side). Right: p = C + s*(R-C) + t*(0, side).
			const bool left = px < Cx;
			const float ox = left ? Lx : Cx, oy = left ? Ly : Cy;
			const float ex = left ? Cx : Rx, ey = left ? Cy : Ry;
			s = (px - ox) / (ex - ox);
			t = (py - (oy + s * (ey - oy))) / kCubeSide;
			if (s >= 0.0f && s < 1.0f && t >= 0.0f && t < 1.0f)
			{
				out.face = left ? 1 : 2;
				out.s = static_cast<std::uint8_t>(s * 256.0f);
				out.t = static_cast<std::uint8_t>(t * 256.0f);
			}
		}
	}
	g_cubeReady = true;
}

// Tile texel at (s, t) in 0-255, tinted and shaded (shade 0-256), as an
// opaque 15-bit colour, or 0 if transparent.
std::uint16_t sampleTile(const Atlas &atlas, int index, int s, int t, int tint, int shade)
{
	const int tx = (s * atlas.tile) >> 8;
	const int ty = (t * atlas.tile) >> 8;
	const int px = (index & 15) * atlas.tile + tx;
	const int py = ((index >> 4) & 15) * atlas.tile + ty;
	const std::uint8_t *p = atlas.rgba + (static_cast<std::size_t>(py) * atlas.width + px) * 4;
	if (p[3] < 128)
		return 0;
	const int r = (p[0] * ((tint >> 16) & 0xff) / 255 * shade) >> 8;
	const int g = (p[1] * ((tint >> 8) & 0xff) / 255 * shade) >> 8;
	const int b = (p[2] * (tint & 0xff) / 255 * shade) >> 8;
	return static_cast<std::uint16_t>(0x8000 | RGB15(r >> 3, g >> 3, b >> 3));
}

void flatIcon(std::uint16_t *icon, const Atlas &atlas, int index, int tint)
{
	for (int y = 0; y < kIconSize; ++y)
		for (int x = 0; x < kIconSize; ++x)
		{
			const std::uint16_t c = sampleTile(atlas, index, (x * 256 + 128) / kIconSize, (y * 256 + 128) / kIconSize, tint, 256);
			if (c != 0)
				icon[y * kIconSize + x] = c;
		}
}

// Full cube the way the inventory shows blocks: top, then the two sides with
// the inventory's lighting (left lighter than right).
void cubeIcon(std::uint16_t *icon, const Atlas &atlas, Block *block, int meta)
{
	if (!g_cubeReady)
		buildCubeMap();
	const int tint = block->getRenderColor(meta) & 0xffffff;
	const int sideTint = block->blockID == Block::grass->blockID ? 0xffffff : tint;
	const int tex[3] = {
		block->getBlockTextureFromSideAndMetadata(1, meta),
		block->getBlockTextureFromSideAndMetadata(2, meta),
		block->getBlockTextureFromSideAndMetadata(5, meta),
	};
	const int faceTint[3] = {tint, sideTint, sideTint};
	const int faceShade[3] = {256, 205, 154};
	for (int y = 0; y < kIconSize; ++y)
		for (int x = 0; x < kIconSize; ++x)
		{
			const CubeTexel &c = g_cube[y][x];
			if (c.face < 0)
				continue;
			icon[y * kIconSize + x] = sampleTile(atlas, tex[c.face], c.s, c.t, faceTint[c.face], faceShade[c.face]);
		}
}

void buildIcon(std::uint16_t *icon, ItemStack *stack, const Atlas *terrain, const Atlas *items)
{
	std::memset(icon, 0, sizeof(std::uint16_t) * kIconSize * kIconSize);
	if (stack == nullptr || !ItemStack::isValidItemID(stack->itemID))
		return;
	const int id = stack->itemID;
	const int damage = stack->getItemDamage();
	Item *item = Item::itemsList[id];
	if (item == nullptr)
		return;

	if (id < 256 && Block::blocksList[id] != nullptr && RenderBlocks::renderItemIn3d(Block::blocksList[id]->getRenderType()))
	{
		if (terrain != nullptr)
			cubeIcon(icon, *terrain, Block::blocksList[id], damage);
	}
	else if (item->func_46058_c())
	{
		if (items != nullptr)
			for (int pass = 0; pass <= 1; ++pass)
				flatIcon(icon, *items, item->func_46057_a(damage, pass), item->getColorFromDamage(damage, pass));
	}
	else
	{
		const Atlas *atlas = id < 256 ? terrain : items;
		if (atlas != nullptr)
			flatIcon(icon, *atlas, stack->getIconIndex(), item->getColorFromDamage(damage, 0));
	}
}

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

void dsiBottomHotbarFrame(Minecraft *mc)
{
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
	Atlas terrain, items;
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
			haveTerrain = loadAtlas(mc->renderEngine, cachedTerrain, "/terrain.png", terrain);
			haveItems = loadAtlas(mc->renderEngine, cachedItems, "/gui/items.png", items);
			atlasesLoaded = true;
		}
		buildIcon(g_icons[i], stack, haveTerrain ? &terrain : nullptr, haveItems ? &items : nullptr);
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
