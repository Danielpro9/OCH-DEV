// Emulator test builds only (DSI_EMU_TEST): a menu tour for checking screens in
// an emulator. The debugger writes a script into g_emuTour before the run; each
// frame the tour opens screens, presses buttons or taps the touch screen, and
// stops at dsiEmuShotReady() where the debugger dumps the screens. Nothing here
// is in the shipped ROMs.
#if defined(DSI_EMU_TEST)

#include "dsi/system/DsiUiTour.h"

#include <algorithm>
#include <cstdint>
#include <typeinfo>

#include <nds.h>

#include "client/Minecraft.h"
#include "dsi/system/DsiEmuAutopilot.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/GameSettings.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/InventoryPlayer.h"
#include "net/minecraft/src/ItemStack.h"
#include "net/minecraft/src/BlockFire.h"
#include "net/minecraft/src/BlockPortal.h"
#include "net/minecraft/src/MathHelper.h"
#include "net/minecraft/src/RenderEngine.h"
#include "net/minecraft/src/World.h"
#include "net/minecraft/src/TexturePackList.h"
#include "net/minecraft/src/TexturePackBase.h"
#include "net/minecraft/src/RenderGlobal.h"
#include <cmath>
#include "net/minecraft/src/GuiContainerCreative.h"
#include "net/minecraft/src/GuiControls.h"
#include "net/minecraft/src/GuiCreateWorld.h"
#include "net/minecraft/src/GuiIngameMenu.h"
#include "net/minecraft/src/GuiInventory.h"
#include "net/minecraft/src/GuiLanguage.h"
#include "net/minecraft/src/GuiMainMenu.h"
#include "net/minecraft/src/GuiOptiCraftOptions.h"
#include "net/minecraft/src/GuiOptions.h"
#include "net/minecraft/src/GuiSelectWorld.h"
#include "net/minecraft/src/GuiVideoSettings.h"
#include "net/minecraft/src/legacy/LegacyCreateWorldScreen.h"
#include "net/minecraft/src/legacy/LegacyHelpOptions.h"
#include "net/minecraft/src/legacy/LegacyLanguageOptions.h"
#include "net/minecraft/src/legacy/LegacyPlayGameScreen.h"
#include "platform/Log.h"
#if !defined(NO_NETWORK)
#include "dsi/net/GuiDsiLan.h"
#include "net/minecraft/src/GuiMultiplayer.h"
#endif
#include "net/minecraft/src/GuiTexturePacks.h"
#include "net/minecraft/src/legacy/LegacyTexturePackOptions.h"

extern "C" {
// The autopilot's (DsiEmuAutopilot.cpp): the tour parks it (stage 9: no world
// started by itself) and lets it start a world for G, hovering in place.
extern volatile int g_emuStage;
extern volatile int g_emuFrame;
extern volatile int g_emuFly;
extern volatile int g_emuHoverAt;
extern volatile int g_emuCreative;

// The tour, written by the debugger before the run. Tokens, separated by spaces:
//   W<n>      wait n frames             L<0|1>   Legacy UI off / on
//   S<n>      open screen n (see tourScreen())
//   K<c>      press a button for 2 frames: u d l r a b x y s(START) e(SELECT) L R
//   T<x>,<y>  touch the bottom screen at x,y for 4 frames
//   C<n>      shot n of the bottom screen: dsiEmuShotReady(n) runs now (the
//             debugger's breakpoint there dumps the sub screen)
//   D<n>      shot n of both screens: dsiEmuShotPrep(n) runs (the debugger
//             saves texture bank D and dumps the sub screen), the top screen
//             is captured into bank D, and 3 frames later dsiEmuShotReady(n)
//             (the debugger dumps the capture and puts bank D back)
//   G  start a world and wait until playing    P  pause menu
//   I  inventory    X  close the screen        Q  end: dsiEmuShotReady(-1)
//   H  hide / show the HUD (F1)
//   F  fire on netherrack and a lit nether portal 4 blocks ahead of the player
//   V  list the textures holding texture VRAM in the log
//   B  hotbar: stairs, slab, fence, fence gate, trapdoor, pressure plate,
//      button, enchantment table, furnace (shaped item icons)
volatile char g_emuTour[512] = {0};
// Set by the debugger: World::generateSpawnPoint() runs the OptiCraft terrain's
// land search whatever the candidate chunk holds (1), or finding no land at all
// (2: the longest search).
volatile int g_emuSpawnSearch = 0;
}

// The tour's shots: the debugger's breakpoint is the point (roots in
// ld/ds_codecache_resident.txt, like dsiEmuSampleTick: never cold).
__attribute__((noinline, used)) void dsiEmuShotReady(int id)
{
	asm volatile("" : : "r"(id) : "memory");
}
__attribute__((noinline, used)) void dsiEmuShotPrep(int id)
{
	asm volatile("" : : "r"(id) : "memory");
}

namespace
{
struct Tour
{
	int pos = 0;            // next token in g_emuTour
	int wait = 0;           // frames left before the next token
	int shotId = 0;         // a shot waiting for its capture to land
	int shotFrames = 0;
	std::uint32_t savedVramD = 0;
	std::uint32_t keys = 0; // scripted buttons held this frame
	int keyFrames = 0;
	int touchX = 0, touchY = 0, touchFrames = 0;
	bool started = false;
	bool waitPlaying = false;
	bool done = false;
};
Tour g_tour;
std::uint32_t g_held = 0, g_down = 0, g_up = 0;
bool g_tourTouch = false; // the tour holds the touch screen this frame
int g_frameSeen = -1;

GuiScreen *tourScreen(Minecraft *mc, int n)
{
	GameSettings *gs = mc->gameSettings;
	switch (n)
	{
	case 0: return new GuiMainMenu();
	case 1: return new GuiOptions(new GuiMainMenu(), gs);
	case 2: return new GuiVideoSettings(new GuiMainMenu(), gs);
	case 3: return new GuiControls(new GuiMainMenu(), gs);
	case 4: return new GuiOptiCraftOptions(new GuiMainMenu(), gs);
	case 5: return new GuiLanguage(new GuiMainMenu(), gs);
	case 6: return new GuiSelectWorld(new GuiMainMenu());
	case 7: return new GuiCreateWorld(new GuiMainMenu());
	case 12: return new LegacyHelpOptions(new GuiMainMenu(), gs);
	case 13: return new LegacyLanguageOptions(new GuiMainMenu(), gs);
	case 14: return new LegacyPlayGameScreen(new GuiMainMenu());
	case 15: return new LegacyCreateWorldScreen(new GuiMainMenu());
	case 8: return new GuiTexturePacks(new GuiMainMenu());
	case 16: return new LegacyTexturePackOptions(new GuiMainMenu(), gs);
#if !defined(NO_NETWORK)
	case 9: return new GuiDsiMultiplayerChoice(new GuiMainMenu());
	case 10: return new GuiMultiplayer(new GuiMainMenu());
	case 11: return new GuiDsiLanJoin(new GuiMainMenu());
#endif
	default: return nullptr;
	}
}

std::uint32_t tourKey(char c)
{
	switch (c)
	{
	case 'u': return KEY_UP;
	case 'd': return KEY_DOWN;
	case 'l': return KEY_LEFT;
	case 'r': return KEY_RIGHT;
	case 'a': return KEY_A;
	case 'b': return KEY_B;
	case 'x': return KEY_X;
	case 'y': return KEY_Y;
	case 's': return KEY_START;
	case 'e': return KEY_SELECT;
	case 'L': return KEY_L;
	case 'R': return KEY_R;
	default: return 0;
	}
}

int tourNumber(int &pos)
{
	int v = 0;
	bool neg = false;
	if (g_emuTour[pos] == '-')
	{
		neg = true;
		++pos;
	}
	while (g_emuTour[pos] >= '0' && g_emuTour[pos] <= '9')
		v = v * 10 + (g_emuTour[pos++] - '0');
	return neg ? -v : v;
}

// One frame of the tour; returns the buttons it holds this frame.
std::uint32_t tourFrame(Minecraft *mc)
{
	Tour &t = g_tour;
	if (!t.started)
	{
		t.started = true;
		g_emuStage = 9;
		MC_LOG_INFO("emu", "tour: start");
	}
	std::uint32_t keys = 0;
	if (t.keyFrames > 0)
	{
		--t.keyFrames;
		keys |= t.keys;
	}
	if (t.touchFrames > 0)
	{
		--t.touchFrames;
		keys |= KEY_TOUCH;
	}
	if (t.shotFrames > 0 && --t.shotFrames == 0)
	{
		dsiEmuShotReady(t.shotId);
		VRAM_D_CR = static_cast<std::uint8_t>(t.savedVramD);
	}
	if (t.done)
		return keys;
	if (t.waitPlaying)
	{
		if (g_emuStage != 2 || mc->theWorld == nullptr || mc->thePlayer == nullptr || mc->currentScreen != nullptr)
			return keys;
		t.waitPlaying = false;
		MC_LOG_INFO("emu", "tour: playing");
	}
	if (t.wait > 0)
	{
		--t.wait;
		return keys;
	}
	while (g_emuTour[t.pos] == ' ')
		++t.pos;
	const char op = g_emuTour[t.pos];
	if (op == 0)
	{
		t.done = true;
		dsiEmuShotReady(-1);
		return keys;
	}
	++t.pos;
	switch (op)
	{
	case 'W':
		t.wait = tourNumber(t.pos);
		break;
	case 'L':
		if (mc->gameSettings != nullptr)
			mc->gameSettings->legacyUI = tourNumber(t.pos) != 0;
		MC_LOG_INFO("emu", "tour: legacy UI %d", mc->gameSettings != nullptr && mc->gameSettings->legacyUI ? 1 : 0);
		break;
	case 'S':
	{
		const int n = tourNumber(t.pos);
		GuiScreen *screen = tourScreen(mc, n);
		MC_LOG_INFO("emu", "tour: screen %d %s", n, screen != nullptr ? typeid(*screen).name() : "(none in this build)");
		if (screen != nullptr)
			mc->displayGuiScreen(screen);
		break;
	}
	case 'K':
		t.keys = tourKey(g_emuTour[t.pos]);
		if (g_emuTour[t.pos] != 0)
			++t.pos;
		t.keyFrames = 2;
		keys |= t.keys;
		break;
	case 'T':
		t.touchX = tourNumber(t.pos);
		if (g_emuTour[t.pos] == ',')
			++t.pos;
		t.touchY = tourNumber(t.pos);
		t.touchFrames = 4;
		keys |= KEY_TOUCH;
		break;
	case 'C':
		t.shotId = tourNumber(t.pos);
		MC_LOG_INFO("emu", "tour: shot %d", t.shotId);
		dsiEmuShotReady(t.shotId);
		break;
	case 'D':
		t.shotId = tourNumber(t.pos);
		dsiEmuShotPrep(t.shotId);
		t.savedVramD = VRAM_D_CR;
		vramSetBankD(VRAM_D_LCD);
		REG_DISPCAPCNT = DCAP_ENABLE | DCAP_MODE(DCAP_MODE_A) | DCAP_SRC_A(DCAP_SRC_A_COMPOSITED) | DCAP_SIZE(3) |
			DCAP_BANK(3);
		t.shotFrames = 3;
		MC_LOG_INFO("emu", "tour: shot %d", t.shotId);
		break;
	case 'G':
		// The autopilot starts a world after 120 frames on a menu (stage 0) and
		// hovers where it lands (no buttons of its own).
		g_emuFly = 1;
		g_emuHoverAt = 1;
		g_emuStage = 0;
		if (mc->currentScreen == nullptr)
			mc->displayGuiScreen(new GuiMainMenu());
		t.waitPlaying = true;
		break;
	case 'P':
		if (mc->theWorld != nullptr)
			mc->displayInGameMenu();
		break;
	case 'I':
		if (mc->theWorld != nullptr && mc->thePlayer != nullptr)
		{
			if (g_emuCreative)
				mc->displayGuiScreen(new GuiContainerCreative(mc->thePlayer));
			else
				mc->displayGuiScreen(new GuiInventory(mc->thePlayer));
		}
		break;
	case 'X':
		mc->displayGuiScreen(nullptr);
		break;
	case 'F':
		if (mc->theWorld != nullptr && mc->thePlayer != nullptr)
		{
			// Placed without block updates, so the frame-less parts stay put.
			World *w = mc->theWorld;
			const double yaw = mc->thePlayer->rotationYaw * 3.14159265358979 / 180.0;
			const int fx = MathHelper::floor_double(mc->thePlayer->posX - std::sin(yaw) * 4.0);
			const int fz = MathHelper::floor_double(mc->thePlayer->posZ + std::cos(yaw) * 4.0);
			const int fy = MathHelper::floor_double(mc->thePlayer->posY) - 2;
			w->setBlock(fx, fy, fz, Block::netherrack->blockID);
			w->setBlock(fx, fy + 1, fz, Block::fire->blockID);
			// A lit 4x5 obsidian frame 7 blocks ahead, across the view.
			const double ax = -std::sin(yaw), az = std::cos(yaw);
			const bool alongX = std::fabs(az) >= std::fabs(ax); // looking along z: the frame runs along x
			const int cx = MathHelper::floor_double(mc->thePlayer->posX + ax * 7.0);
			const int cz = MathHelper::floor_double(mc->thePlayer->posZ + az * 7.0);
			const int px0 = alongX ? cx - 1 : cx, pz0 = alongX ? cz : cz - 1;
			const int dx = alongX ? 1 : 0, dz = alongX ? 0 : 1;
			for (int i = 0; i < 4; ++i)
			{
				w->setBlock(px0 + i * dx, fy, pz0 + i * dz, Block::obsidian->blockID);
				w->setBlock(px0 + i * dx, fy + 4, pz0 + i * dz, Block::obsidian->blockID);
			}
			for (int j = 1; j <= 3; ++j)
			{
				w->setBlock(px0, fy + j, pz0, Block::obsidian->blockID);
				w->setBlock(px0 + 3 * dx, fy + j, pz0 + 3 * dz, Block::obsidian->blockID);
				w->setBlock(px0 + dx, fy + j, pz0 + dz, Block::portal->blockID);
				w->setBlock(px0 + 2 * dx, fy + j, pz0 + 2 * dz, Block::portal->blockID);
			}
			w->markBlocksDirty(std::min(fx, px0) - 1, fy - 1, std::min(fz, pz0) - 1, std::max(fx, px0 + 3) + 1, fy + 5,
				std::max(fz, pz0 + 3) + 1);
			MC_LOG_INFO("tour", "fire at %d,%d,%d, portal from %d,%d\n", fx, fy + 1, fz, px0, pz0);
		}
		break;
	case 'B':
		if (mc->thePlayer != nullptr && mc->thePlayer->inventory != nullptr)
		{
			Block *const blocks[9] = {Block::stairCompactPlanks, Block::stairSingle, Block::fence, Block::fenceGate,
				Block::trapdoor, Block::pressurePlateStone, Block::button, Block::enchantmentTable,
				Block::stoneOvenIdle};
			for (int i = 0; i < 9; ++i)
				mc->thePlayer->inventory->setInventorySlotContents(i, new ItemStack(blocks[i], 1));
		}
		break;
	case 'V':
		// "play" also dumps the 8-bit textures' VRAM to fat:/OptiCraft/texdump.bin.
		if (mc->renderEngine != nullptr)
		{
			mc->renderEngine->dsiEmuLogTextureFx("tour");
			mc->renderEngine->dsiLogResidentTextures("play");
		}
		break;
	case 'Y':
	{
		// Pick texture pack n of the list, as LegacyTexturePackOptions does.
		const int n = tourNumber(t.pos);
		if (mc->texturePackList != nullptr)
		{
			const auto &packs = mc->texturePackList->getAvailableTexturePacks();
			if (n >= 0 && static_cast<std::size_t>(n) < packs.size() && mc->texturePackList->setTexturePack(packs[n]))
			{
				MC_LOG_INFO("emu", "tour: texture pack %d '%s'\n", n, std::string(packs[n]->texturePackFileName).c_str());
				if (mc->renderEngine != nullptr)
					mc->renderEngine->releaseTexturesWithPrefix(std::string(), std::string());
				mc->refreshResources();
				if (mc->theWorld != nullptr && mc->renderGlobal != nullptr)
					mc->renderGlobal->loadRenderers();
			}
		}
		break;
	}
	case 'H':
		if (mc->gameSettings != nullptr)
			mc->gameSettings->hideGUI = !mc->gameSettings->hideGUI;
		break;
	case 'Q':
		t.done = true;
		dsiEmuShotReady(-1);
		break;
	default:
		break;
	}
	return keys;
}

// Once a frame (the autopilot counts the frames before the input code reads
// any button): the tour's step, and the buttons with their edges.
void update()
{
	if (g_emuFrame == g_frameSeen)
		return;
	g_frameSeen = g_emuFrame;
	std::uint32_t scripted = 0;
	if (g_emuTour[0] != 0)
	{
		Minecraft *mc = Minecraft::getMinecraft();
		if (mc != nullptr && (mc->currentScreen != nullptr || mc->theWorld != nullptr))
			scripted = tourFrame(mc);
	}
	g_tourTouch = (scripted & KEY_TOUCH) != 0;
	const std::uint32_t held = dsiEmuKeysHeld() | scripted;
	g_down = held & ~g_held;
	g_up = g_held & ~held;
	g_held = held;
}
}

std::uint32_t dsiUiTourKeysHeld()
{
	update();
	return g_held;
}

std::uint32_t dsiUiTourKeysDown()
{
	update();
	return g_down;
}

std::uint32_t dsiUiTourKeysUp()
{
	update();
	return g_up;
}

void dsiUiTourTouchRead(touchPosition *touch)
{
	update();
	if (g_tourTouch)
	{
		touch->px = static_cast<u16>(g_tour.touchX);
		touch->py = static_cast<u16>(g_tour.touchY);
		touch->rawx = static_cast<u16>(g_tour.touchX * 16);
		touch->rawy = static_cast<u16>(g_tour.touchY * 21);
		touch->z1 = touch->z2 = 0;
		return;
	}
	touchRead(touch);
}

#endif
