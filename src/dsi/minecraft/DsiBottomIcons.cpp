// See DsiBottomIcons.h.
#ifdef DSI_PLATFORM

#include "dsi/minecraft/DsiBottomIcons.h"

#include <nds.h>

#include <cstring>

#include "dsi/DsiEarlyInit.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/BlockGrass.h"
#include "net/minecraft/src/Item.h"
#include "net/minecraft/src/ItemStack.h"
#include "net/minecraft/src/RenderBlocks.h"
#include "net/minecraft/src/RenderEngine.h"

namespace
{
constexpr int kMaxIcon = 24;

// The item's shape as the inventory draws it (RenderBlocks::renderBlockAsItem()):
// boxes in 1/256 of a block, x and z across, y up.
struct IconBox
{
	int x0, y0, z0, x1, y1, z1;
};

int itemShape(Block *block, IconBox *box)
{
	const int type = block->getRenderType();
	int n = 0;
	auto add = [&](int x0, int y0, int z0, int x1, int y1, int z1) { box[n++] = IconBox{x0, y0, z0, x1, y1, z1}; };
	if (type == 10) // stairs: the full-height half at the back, the step in front
	{
		add(0, 0, 0, 256, 256, 128);
		add(0, 0, 128, 256, 128, 256);
	}
	else if (type == 11) // fence: two posts, two rails
	{
		add(96, 0, 0, 160, 256, 64);
		add(96, 0, 192, 160, 256, 256);
		add(112, 208, -32, 144, 240, 288);
		add(112, 80, -32, 144, 112, 288);
	}
	else if (type == 21) // fence gate: two posts and the gate between them
	{
		add(112, 77, 0, 144, 256, 32);
		add(112, 77, 224, 144, 256, 256);
		add(112, 128, 0, 144, 240, 256);
	}
	else if (block == Block::stairSingle) // slab: the lower half
		add(0, 0, 0, 256, 128, 256);
	else if (block == Block::trapdoor) // setBlockBoundsForItemRender(): 3/16 thick, centred
		add(0, 104, 0, 256, 152, 256);
	else if (block == Block::pressurePlateStone || block == Block::pressurePlatePlanks)
		add(0, 96, 0, 256, 160, 256);
	else if (block == Block::button)
		add(80, 96, 96, 176, 160, 160);
	else if (block == Block::enchantmentTable)
		add(0, 0, 0, 256, 192, 256);
	else
		add(0, 0, 0, 256, 256, 256);
	return n;
}

// Tile texel at (s, t) in 0-255, tinted and shaded (shade 0-256), as an
// opaque 15-bit colour, or 0 if transparent.
std::uint16_t sampleTile(const DsiIconAtlas &atlas, int index, int s, int t, int tint, int shade)
{
	const int tx = (s * atlas.tile) >> 8;
	const int ty = (t * atlas.tile) >> 8;
	const int px = (index & 15) * atlas.tile + tx;
	const int py = ((index >> 4) & 15) * atlas.tile + ty;
	const std::uint16_t p = atlas.pixels.at(static_cast<std::size_t>(py) * atlas.width + px);
	if (!(p & 0x8000u))
		return 0;
	const int r = ((((p & 31) << 3) | ((p & 31) >> 2)) * ((tint >> 16) & 0xff) / 255 * shade) >> 8;
	const int g = (((((p >> 5) & 31) << 3) | (((p >> 5) & 31) >> 2)) * ((tint >> 8) & 0xff) / 255 * shade) >> 8;
	const int b = (((((p >> 10) & 31) << 3) | (((p >> 10) & 31) >> 2)) * (tint & 0xff) / 255 * shade) >> 8;
	return static_cast<std::uint16_t>(0x8000 | RGB15(r >> 3, g >> 3, b >> 3));
}

void flatIcon(std::uint16_t *icon, int size, const DsiIconAtlas &atlas, int index, int tint)
{
	for (int y = 0; y < size; ++y)
		for (int x = 0; x < size; ++x)
		{
			const std::uint16_t c = sampleTile(atlas, index, (x * 256 + 128) / size, (y * 256 + 128) / size, tint, 256);
			if (c != 0)
				icon[y * size + x] = c;
		}
}

// The block the way the inventory shows it: its boxes seen from above, the west
// face on the left and the south face on the right, lit as the inventory lights
// them (left lighter than right). The icon is a 24-unit grid: the top face's
// corners at left (1, 6), top (12, 0.5), front (12, 11.5) and right (23, 6), the
// sides 12 units tall. Each pixel's line of sight is cast through the boxes in
// whole numbers (1/256 of a block): a = x and b = z where it meets the ground
// plane, and along the line x falls and z rises by 12/11 of the height.
void blockIcon(std::uint16_t *icon, int size, const DsiIconAtlas &atlas, Block *block, int meta)
{
	const int tint = block->getRenderColor(meta) & 0xffffff;
	const int sideTint = block->blockID == Block::grass->blockID ? 0xffffff : tint;
	const int tex[3] = {
		block->getBlockTextureFromSideAndMetadata(1, meta),
		block->getBlockTextureFromSideAndMetadata(4, meta),
		block->getBlockTextureFromSideAndMetadata(3, meta),
	};
	const int faceTint[3] = {tint, sideTint, sideTint};
	const int faceShade[3] = {256, 205, 154};
	IconBox boxes[4];
	const int count = itemShape(block, boxes);
	int topLimit[4], bottomLimit[4];
	for (int i = 0; i < count; ++i)
	{
		bottomLimit[i] = boxes[i].y0 * 12 / 11;
		topLimit[i] = boxes[i].y1 * 12 / 11;
	}
	auto clamp255 = [](int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); };
	for (int y = 0; y < size; ++y)
		for (int x = 0; x < size; ++x)
		{
			// The pixel's centre in 1/256 of a grid unit, from the left corner one
			// side height down (where the line of sight meets y = 0).
			const int wx = (2 * x + 1) * 24 * 128 / size - 256;
			const int wy = (2 * y + 1) * 24 * 128 / size - 18 * 256;
			const int a0 = (wx - 2 * wy) / 22;
			const int b0 = (wx + 2 * wy) / 22;
			// Nearest the viewer: the largest h (12/11 of the height) any box has
			// on this line where the line leaves it.
			int bestH = -0x40000000, bestFace = -1;
			for (int i = 0; i < count; ++i)
			{
				const IconBox &b = boxes[i];
				int lo = a0 - b.x1, hi = a0 - b.x0, face = 1;
				if (b.z0 - b0 > lo)
					lo = b.z0 - b0;
				if (b.z1 - b0 < hi)
				{
					hi = b.z1 - b0;
					face = 2;
				}
				if (bottomLimit[i] > lo)
					lo = bottomLimit[i];
				if (topLimit[i] <= hi)
				{
					hi = topLimit[i];
					face = 0;
				}
				if (lo < hi && hi > bestH)
				{
					bestH = hi;
					bestFace = face;
				}
			}
			if (bestFace < 0)
				continue;
			const int a = a0 - bestH, b = b0 + bestH, height = bestH * 11 / 12;
			int s, t;
			if (bestFace == 0)
			{
				s = a;
				t = b;
			}
			else
			{
				s = bestFace == 1 ? b : a;
				t = 256 - height;
			}
			const std::uint16_t c = sampleTile(atlas, tex[bestFace], clamp255(s), clamp255(t), faceTint[bestFace],
				faceShade[bestFace]);
			if (c != 0)
				icon[y * size + x] = c;
		}
}
} // namespace

bool dsiLoadIconAtlas(RenderEngine *engine, CachedTextureId &cached, const char *path, DsiIconAtlas &out)
{
	const int id = static_cast<int>(cached.get(engine, path));
	if (id <= 0 || !dsiGetTexturePixels(id, &out.pixels))
		return false;
	out.width = out.pixels.width;
	out.height = out.pixels.height;
	out.tile = out.width / 16;
	return out.tile > 0 && out.height / 16 == out.tile;
}

void dsiBuildItemIcon(std::uint16_t *icon, int size, ItemStack *stack, const DsiIconAtlas *terrain,
	const DsiIconAtlas *items)
{
	if (size <= 0 || size > kMaxIcon)
		return;
	std::memset(icon, 0, sizeof(std::uint16_t) * size * size);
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
			blockIcon(icon, size, *terrain, Block::blocksList[id], damage);
	}
	else if (item->func_46058_c())
	{
		if (items != nullptr)
			for (int pass = 0; pass <= 1; ++pass)
				flatIcon(icon, size, *items, item->func_46057_a(damage, pass), item->getColorFromDamage(damage, pass));
	}
	else
	{
		const DsiIconAtlas *atlas = id < 256 ? terrain : items;
		if (atlas != nullptr)
			flatIcon(icon, size, *atlas, stack->getIconIndex(), item->getColorFromDamage(damage, 0));
	}
}

#endif // DSI_PLATFORM
