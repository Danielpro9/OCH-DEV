// Emulator test builds only (DSI_EMU_TEST): plays the game by itself so a run
// in an emulator covers start-up, world creation and walking into new terrain
// without anyone at the controls. Nothing here is in the shipped ROMs.
#if defined(DSI_EMU_TEST)

#include "dsi/system/DsiEmuAutopilot.h"

#include <nds.h>

#include "client/Minecraft.h"
#include "net/minecraft/src/EntityPlayerSP.h"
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
volatile int g_emuStage = 0;         // 0 boot, 1 world started, 2 playing
}

namespace
{
std::uint32_t g_held = 0;
std::uint32_t g_down = 0;
int g_menuFrames = 0;
int g_playFrames = 0;
double g_lastX = 0.0, g_lastZ = 0.0;
int g_stuckFrames = 0;
}

void dsiEmuAutopilotFrame()
{
	++g_emuFrame;
	const std::uint32_t real = keysHeld();
	std::uint32_t scripted = 0;
	Minecraft *mc = Minecraft::getMinecraft();
	if (mc != nullptr && g_emuStage == 0)
	{
		if (mc->theWorld == nullptr && mc->currentScreen != nullptr && ++g_menuFrames == 120)
		{
			g_emuStage = 1;
			MC_LOG_INFO("emu", "autopilot: starting world seed=%d terrain=%d creative=%d", g_emuSeed, g_emuTerrain, g_emuCreative);
#if defined(DSI_CC_PROFILE)
			DsiCodeCache::setPhase(1);
#endif
			delete mc->playerController;
			if (g_emuCreative)
				mc->playerController = new PlayerControllerCreative(mc);
			else
				mc->playerController = new PlayerControllerSP(mc);
			WorldSettings settings(g_emuSeed, g_emuCreative ? 1 : 0, true, false, WorldType::DEFAULT, false);
			settings.setTerrainGenerator(g_emuTerrain >= 0 ? g_emuTerrain : WorldGenProfile::defaultForNewWorlds());
			mc->startWorld("emutest", "emutest", &settings);
			mc->displayGuiScreen(nullptr);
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
#if defined(DSI_CC_PROFILE)
		// Play proper: what runs from here on is what a world needs.
		if (g_playFrames >= 120 && (g_playFrames - 120) % 300 == 0)
			DsiCodeCache::setPhase(2);
#endif
		EntityPlayerSP *p = mc->thePlayer;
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
