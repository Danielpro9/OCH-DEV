// Emulator test builds only (DSI_EMU_TEST): plays the game by itself so a run
// in an emulator covers start-up, world creation and walking into new terrain
// without anyone at the controls. Nothing here is in the shipped ROMs.
#if defined(DSI_EMU_TEST)

#include "dsi/system/DsiEmuAutopilot.h"

#include <string>

#include <nds.h>

#include "client/Minecraft.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/EnumOptions.h"
#include "net/minecraft/src/GameSettings.h"
#include "net/minecraft/src/GuiContainerCreative.h"
#include "net/minecraft/src/GuiInventory.h"
#include "net/minecraft/src/GuiMainMenu.h"
#include "net/minecraft/src/RenderEngine.h"
#include "net/minecraft/src/GuiSelectWorld.h"
#include "net/minecraft/src/Material.h"
#include "net/minecraft/src/PlayerControllerCreative.h"
#include "net/minecraft/src/PlayerControllerSP.h"
#include "net/minecraft/src/World.h"
#include "net/minecraft/src/WorldGenProfile.h"
#include "net/minecraft/src/WorldSettings.h"
#include "net/minecraft/src/WorldType.h"
#include "platform/Log.h"
#include "dsi/system/DsiCodeCache.h"

// Set from the debugger before the run when wanted.
extern "C" {
volatile int g_emuTerrain = -1;      // WorldGenProfile::k*, -1 = the default for new worlds
volatile int g_emuSeed = 12345;
volatile int g_emuCreative = 1;
volatile int g_emuFrame = 0;         // frames since boot (read by the debugger)
volatile int g_emuStage = 0;         // 0 boot, 1 world started, 2 playing, 3 title again, 4 world list
// > 0: after this many frames of play, leave to the title, open the world list
// and go on -- into the saved world, then a new one, and so on (what a player
// does; every file of the save is then read back).
volatile int g_emuLeaveAfter = 0;
volatile int g_emuVisits = 0;        // worlds entered
// > 0: every this many frames of play the render distance slider moves to its
// next stop (1, 1.5, 2, 1...), as from the video options.
volatile int g_emuViewEvery = 0;
// > 0: the player flies straight ahead at this many thousandths of a block a
// frame, through terrain, without stopping (a long exploration: every chunk
// ahead is new, as far as the run goes).
volatile int g_emuFly = 0;
// > 0: the flight stops after this many frames of play and the player stays
// there, looking the same way (a fixed view to compare two builds or options).
volatile int g_emuHoverAt = 0;
// 1: the faces under water and lava are drawn even from outside them (the
// view as before that cull, for a measurement against it).
volatile int g_emuNoSubmergedCull = 0;
// 1: the flight stops over the first water at least 2 blocks deep (a river, a
// lake or the sea), for the water measurements; g_emuHoverAt is set to that frame.
volatile int g_emuHoverWater = 0;
// > 0: that many frames into the hover, submerged faces stop being culled
// (g_emuNoSubmergedCull), so one run measures both at the same spot.
volatile int g_emuNoCullAfter = 0;
// Play frame of a VRAM census: every resident texture is logged in play, then
// with the inventory open, the pause menu open, and in play again.
volatile int g_emuVramAt = 0;
// Which census moment's top screen to capture into VRAM D for the debugger
// (1 play, 2 pause, 3 play again; 0 none).
volatile int g_emuShot = 0;
}

namespace
{
std::uint32_t g_held = 0;
std::uint32_t g_down = 0;
int g_menuFrames = 0;
int g_playFrames = 0;
double g_lastX = 0.0, g_lastZ = 0.0;
int g_stuckFrames = 0;

void startWorld(Minecraft *mc)
{
	const bool saved = (g_emuVisits & 1) != 0; // the one the last visit made
	const std::string name = "emutest" + std::to_string(g_emuVisits / 2);
	MC_LOG_INFO("emu", "autopilot: %s world %s seed=%d terrain=%d creative=%d", saved ? "loading" : "starting",
		name.c_str(), g_emuSeed, g_emuTerrain, g_emuCreative);
#if defined(DSI_CC_PROFILE)
	DsiCodeCache::setPhase(1);
#endif
	delete mc->playerController;
	if (g_emuCreative)
		mc->playerController = new PlayerControllerCreative(mc);
	else
		mc->playerController = new PlayerControllerSP(mc);
	WorldSettings settings(g_emuSeed + g_emuVisits / 2, g_emuCreative ? 1 : 0, true, false, WorldType::DEFAULT, false);
	settings.setTerrainGenerator(g_emuTerrain >= 0 ? g_emuTerrain : WorldGenProfile::defaultForNewWorlds());
	++g_emuVisits;
	mc->startWorld(name, name, saved ? static_cast<WorldSettings *>(nullptr) : &settings);
	mc->displayGuiScreen(nullptr);
}
}

namespace
{
int g_vramStep = 0;
int g_vramWait = 0;

// The top screen as the main engine composes it (3D and the text layer),
// captured into VRAM D for the debugger to read at the end of a flight. D is
// the last of the four texture banks to fill; a texture in it is not drawn
// while the bank is the capture's.
void captureTopScreen(Minecraft *mc, int which, const char *when)
{
	if (g_emuShot != which)
		return;
	g_emuShot = 0;
	mc->renderEngine->dsiLogResidentTextures(when);
	vramSetBankD(VRAM_D_LCD);
	REG_DISPCAPCNT = DCAP_ENABLE | DCAP_MODE(DCAP_MODE_A) | DCAP_SRC_A(DCAP_SRC_A_COMPOSITED) | DCAP_SIZE(3) | DCAP_BANK(3);
	MC_LOG_INFO("emu", "autopilot: top screen capture (%s) into VRAM D", when);
}
}

void dsiEmuAutopilotFrame()
{
	++g_emuFrame;
	const std::uint32_t real = keysHeld();
	std::uint32_t scripted = 0;
	Minecraft *mc = Minecraft::getMinecraft();
	if (mc != nullptr && (g_emuStage == 0 || g_emuStage == 3 || g_emuStage == 4))
	{
		if (mc->theWorld == nullptr && mc->currentScreen != nullptr && ++g_menuFrames == 120)
		{
			g_menuFrames = 0;
			if (g_emuStage == 3)
			{
				g_emuStage = 4;
				MC_LOG_INFO("emu", "autopilot: world list");
				mc->displayGuiScreen(new GuiSelectWorld(new GuiMainMenu()));
			}
			else
			{
				g_emuStage = 1;
				startWorld(mc);
			}
		}
	}
	else if (mc != nullptr && mc->theWorld != nullptr && mc->currentScreen != nullptr && (g_vramStep == 1 || g_vramStep == 3))
	{
		if (g_vramStep == 3 && g_vramWait == 120)
			captureTopScreen(mc, 2, "pause shot");
		if (++g_vramWait == 150)
		{
			mc->renderEngine->dsiLogResidentTextures(g_vramStep == 1 ? "inventory" : "pause");
			mc->displayGuiScreen(nullptr);
			++g_vramStep;
			g_vramWait = 0;
		}
	}
	else if (mc != nullptr && mc->theWorld != nullptr && mc->thePlayer != nullptr && mc->currentScreen == nullptr)
	{
		if (g_emuStage == 1)
		{
			g_emuStage = 2;
			MC_LOG_INFO("emu", "autopilot: playing");
		}
		++g_playFrames;
		if (g_emuLeaveAfter > 0 && g_playFrames >= g_emuLeaveAfter)
		{
			// GuiIngameMenu's "save and quit to title".
			MC_LOG_INFO("emu", "autopilot: back to the title");
			g_playFrames = 0;
			g_menuFrames = 0;
			g_emuStage = 3;
			mc->changeWorld1(nullptr);
			mc->displayGuiScreen(new GuiMainMenu());
			return;
		}
#if defined(DSI_CC_PROFILE)
		// Play proper: what runs from here on is what a world needs.
		if (g_playFrames >= 120 && (g_playFrames - 120) % 300 == 0)
			DsiCodeCache::setPhase(2);
#endif
		if (g_emuViewEvery > 0 && (g_playFrames % g_emuViewEvery) == 0)
		{
			const int last = DSI_VIEW_STOP_COUNT > 1 ? DSI_VIEW_STOP_COUNT - 1 : 1;
			const int stop = (g_playFrames / g_emuViewEvery) % DSI_VIEW_STOP_COUNT;
			mc->gameSettings->setOptionFloatValue(EnumOptions::RENDER_DISTANCE_FINE, (float)stop / (float)last);
			MC_LOG_INFO("emu", "autopilot: render distance stop %d -> %d blocks", stop,
				(int)mc->gameSettings->ofRenderDistanceFine);
		}
		if (g_emuVramAt > 0 && g_vramStep == 0 && g_playFrames == g_emuVramAt - 30)
			captureTopScreen(mc, 1, "play shot");
		if (g_emuVramAt > 0 && g_vramStep == 0 && g_playFrames >= g_emuVramAt)
		{
			mc->renderEngine->dsiLogResidentTextures("play");
			g_vramStep = 1;
			g_vramWait = 0;
			if (g_emuCreative)
				mc->displayGuiScreen(new GuiContainerCreative(mc->thePlayer));
			else
				mc->displayGuiScreen(new GuiInventory(mc->thePlayer));
			return;
		}
		if (g_vramStep == 2 && ++g_vramWait >= 60)
		{
			g_vramStep = 3;
			g_vramWait = 0;
			mc->displayInGameMenu();
			return;
		}
		if (g_vramStep == 4 && g_vramWait == 270)
			captureTopScreen(mc, 3, "play again shot");
		if (g_vramStep == 4 && ++g_vramWait >= 300)
		{
			mc->renderEngine->dsiLogResidentTextures("play again");
			g_vramStep = 5;
		}
		EntityPlayerSP *p = mc->thePlayer;
		if (g_emuFly > 0)
		{
			const double step = g_emuHoverAt > 0 && g_playFrames >= g_emuHoverAt ? 0.0 : g_emuFly / 1000.0;
			// Just above the ground, looking ahead and a little down, the way
			// a walking player sees the terrain (from y=100 the camera saw
			// almost none of it, so next to no meshes were built).
			const double nx = p->posX + step, nz = p->posZ + step * 0.25;
			double ny = p->posY;
			World *w = mc->theWorld;
			if (w != nullptr && w->blockExists((int)nx, 64, (int)nz))
				ny = (double)w->getHeightValue((int)nx, (int)nz) + 1.0;
			if (g_emuHoverWater && g_emuHoverAt == 0 && w != nullptr && w->blockExists((int)nx, 64, (int)nz))
			{
				const int top = w->getHeightValue((int)nx, (int)nz) - 1;
				int deep = 0;
				while (deep < 2 && top - deep > 0 && w->getBlockMaterial((int)nx, top - deep, (int)nz) == Material::water)
					++deep;
				if (deep >= 2)
				{
					g_emuHoverAt = g_playFrames;
					MC_LOG_INFO("emu", "autopilot: over water at %d %d %d, hovering", (int)nx, top, (int)nz);
				}
			}
			if (g_emuNoCullAfter > 0 && g_emuHoverAt > 0 && !g_emuNoSubmergedCull &&
				g_playFrames >= g_emuHoverAt + g_emuNoCullAfter)
			{
				g_emuNoSubmergedCull = 1;
				MC_LOG_INFO("emu", "autopilot: submerged faces no longer culled");
			}
			p->setPosition(nx, ny, nz);
			p->rotationYaw = p->prevRotationYaw = -76.0f;
			p->rotationPitch = p->prevRotationPitch = 15.0f;
			p->motionX = p->motionY = p->motionZ = 0.0;
			p->fallDistance = 0.0f;
			if ((g_playFrames % 600) == 0)
				MC_LOG_INFO("emu", "autopilot: frame %d pos %d %d %d", g_emuFrame, (int)p->posX, (int)p->posY, (int)p->posZ);
			g_down = 0;
			g_held = real;
			return;
		}
		scripted |= KEY_UP;
		if ((g_playFrames % 30) < 2)
			scripted |= KEY_A;
		if ((g_playFrames % 47) < 2)
			scripted |= KEY_B;
		const double dx = p->posX - g_lastX, dz = p->posZ - g_lastZ;
		if (dx * dx + dz * dz < 0.0025)
			++g_stuckFrames;
		else
			g_stuckFrames = 0;
		g_lastX = p->posX;
		g_lastZ = p->posZ;
		if (g_stuckFrames > 90)
		{
			p->rotationYaw += 90.0f;
			g_stuckFrames = 0;
		}
		else if ((g_playFrames % 1200) == 0)
			p->rotationYaw += 35.0f;
		if ((g_playFrames % 600) == 0)
			MC_LOG_INFO("emu", "autopilot: frame %d pos %d %d %d", g_emuFrame, (int)p->posX, (int)p->posY, (int)p->posZ);
	}
	const std::uint32_t held = real | scripted;
	g_down = held & ~g_held;
	g_held = held;
}

std::uint32_t dsiEmuKeysHeld() { return g_held; }
std::uint32_t dsiEmuKeysDown() { return g_down; }

#endif
