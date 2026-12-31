// Emulator test builds only (DSI_EMU_TEST): plays the game by itself so a run
// in an emulator covers start-up, world creation and walking into new terrain
// without anyone at the controls. Nothing here is in the shipped ROMs.
#if defined(DSI_EMU_TEST)

#include "dsi/system/DsiEmuAutopilot.h"
#include "dsi/system/DsiEmuScenarios.h"

#include <cstdio>
#include <string>

#include <nds.h>

#include "client/Minecraft.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/EnumOptions.h"
#include "net/minecraft/src/GameSettings.h"
#include "net/minecraft/src/GuiContainerCreative.h"
#include "net/minecraft/src/GuiIngame.h"
#include "net/minecraft/src/GuiInventory.h"
#include "net/minecraft/src/GuiMainMenu.h"
#include "net/minecraft/src/RenderEngine.h"
#include "net/minecraft/src/GuiSelectWorld.h"
#include "net/minecraft/src/InventoryPlayer.h"
#include "net/minecraft/src/ItemStack.h"
#include "net/minecraft/src/Material.h"
#include "net/minecraft/src/PlayerControllerCreative.h"
#include "net/minecraft/src/PlayerControllerSP.h"
#include "net/minecraft/src/World.h"
#include "net/minecraft/src/legacy/LegacyDebugOptions.h"
#include "dsi/system/DsiUiTour.h"
#include "net/minecraft/src/WorldGenProfile.h"
#include "net/minecraft/src/WorldSettings.h"
#include "net/minecraft/src/WorldType.h"
#include "platform/Log.h"
#include "dsi/system/DsiCodeCache.h"
#include "dsi/DsiEarlyInit.h"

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
// != 0: while flying, the view turns this many 1/16 degrees a frame (what is
// culled keeps changing: a light carried while looking around).
volatile int g_emuSpin = 0;
// 1: the dynamic light's recolour takes every cluster as in view (as it was
// before it left those outside the view, RenderAPI_DSI.cpp), to measure
// against.
volatile int g_emuRelightEager = 0;
// > 0: while hovering at the set spot (g_emuHoverX/Z below), the player
// moves back and forth over four blocks along X, one block every this many
// frames (a light carried around a built place, crossing a block that often).
volatile int g_emuWobble = 0;
// With g_emuHoverAt: the spot of the hover, in whole blocks (all 0: wherever
// the flight is at that frame; Y 0: just above the ground there), so two
// builds are compared on the very same view -- where the flight stops
// otherwise depends on the column it reaches (a tree top, the ground).
volatile int g_emuHoverX = 0;
volatile int g_emuHoverY = 0;
volatile int g_emuHoverZ = 0;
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
// > 0: emulated-time PC sampling (scratch tool rspprof2.py): once a world is
// started, timer 3 calls dsiEmuSampleTick() this many times an emulated
// second; the debugger breaks there and reads the interrupted PC off the IRQ
// stack. Samples spaced by the DS's own clock, not the host's.
volatile int g_emuSampleHz = 0;
// 1: the player holds a stack of torches from the first frame of play (the
// dynamic lights then follow them).
volatile int g_emuHoldTorch = 0;
// 1: the 60 FPS mode is switched on when play starts (every boot starts at
// 30 FPS, the F3/Video switch turns it on in the world).
volatile int g_emuUnlock60 = 0;
// > 0: from this play frame on, the code cache records which modules each frame
// enters (DsiCodeCache::emuFrame(), g_ccTrace) until its buffer is full.
volatile int g_emuCcTrace = 0;
// 1: a screen (inventory, pause menu) is open in play (DsiCodeCache.cpp counts
// its stub misses apart).
volatile int g_emuGuiOpen = 0;
// 1: the RAM counter (Legacy debug options, not saved) is shown from the first
// frame of play.
volatile int g_emuShowRam = 0;
// 1: the debug screen (F3) is shown from the first frame of play.
volatile int g_emuShowDebug = 0;
// 1: the F3 menu's Advanced FPS counter is on from the first frame of play.
volatile int g_emuAdvancedFps = 0;
// >= 0: the world's time of day is held at this value through the flight (a
// fixed sun and light table, for the Shaders shots); -1: it runs as usual.
volatile int g_emuWorldTime = -1;
// The flight's view, in degrees (yaw -76: towards +x, a little +z; pitch 15:
// a little down).
volatile int g_emuYaw = -76;
volatile int g_emuPitch = 15;
// > 0: g_emuShotCount top-screen shots in play, the first at play frame
// g_emuShotFirst and then every this many frames: each is captured into
// VRAM D and dsiEmuShotReady(200 + n) runs 3 frames later, for the debugger
// to dump it.
volatile int g_emuShotEvery = 0;
volatile int g_emuShotFirst = 0;
volatile int g_emuShotCount = 0;
// > 0: the F3 menu (LegacyDebugOptions) opens at this play frame, its top
// screen is captured 90 frames later (g_emuShot 4) and it closes at 120.
volatile int g_emuF3MenuAt = 0;
static int g_f3MenuWait = -1;
// > 0: a chat line is added every this many play frames, so the chat keeps
// showing lines (its text-layer session, the RAM counter's line riding on it).
volatile int g_emuChatEvery = 0;
// > 0: the crash handler is entered at this play frame, in Abort mode as after
// a fault (tests its screen and the lines it writes to debug.log).
volatile int g_emuCrashAt = 0;
void dsiEmuFakeException(); // DsiCrashSystemMode.s

// The sampling interrupt's handler: does nothing; the debugger's breakpoint
// is the point (an IRQ root in ld/ds_codecache_resident.txt: never cold).
__attribute__((noinline, used)) void dsiEmuSampleTick()
{
	asm volatile("" ::: "memory");
}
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
	{
		Minecraft *now = Minecraft::getMinecraft();
		g_emuGuiOpen = now != nullptr && now->theWorld != nullptr && now->currentScreen != nullptr ? 1 : 0;
#if defined(DSI_CODE_CACHE)
		DsiCodeCache::emuFrame(g_emuCcTrace > 0 && g_emuStage == 2 && g_playFrames >= g_emuCcTrace, g_emuGuiOpen != 0);
#endif
	}
	{
		static bool s_sampling = false;
		if (!s_sampling && g_emuSampleHz > 0 && g_emuStage >= 1)
		{
			s_sampling = true;
			timerStart(3, ClockDivider_64, TIMER_FREQ_64(g_emuSampleHz), dsiEmuSampleTick);
			MC_LOG_INFO("emu", "autopilot: PC sampling at %d Hz (timer 3)", g_emuSampleHz);
		}
	}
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
	else if (mc != nullptr && mc->theWorld != nullptr && mc->currentScreen != nullptr && g_f3MenuWait >= 0)
	{
		if (++g_f3MenuWait == 90)
			captureTopScreen(mc, 4, "F3 menu shot");
		// The menu itself is on the bottom screen (the Legacy options split):
		// the debugger dumps the sub screen here, the capture having landed.
		if (g_f3MenuWait == 94)
			dsiEmuShotReady(77);
		if (g_f3MenuWait >= 120)
		{
			MC_LOG_INFO("emu", "autopilot: F3 menu closed");
			mc->displayGuiScreen(nullptr);
			g_f3MenuWait = -1;
			g_emuF3MenuAt = 0;
		}
	}
	else if (mc != nullptr && mc->theWorld != nullptr && mc->thePlayer != nullptr && mc->currentScreen == nullptr)
	{
		if (g_emuF3MenuAt > 0 && g_playFrames == g_emuF3MenuAt)
		{
			MC_LOG_INFO("emu", "autopilot: F3 menu opened");
			mc->displayGuiScreen(new LegacyDebugOptions(nullptr, mc->gameSettings));
			g_f3MenuWait = 0;
			++g_playFrames;
			return;
		}
		if (g_emuStage == 1)
		{
			g_emuStage = 2;
			MC_LOG_INFO("emu", "autopilot: playing");
			if (g_emuUnlock60)
			{
				dsiSetFrameUnlock60(true);
				MC_LOG_INFO("emu", "autopilot: 60 FPS mode on");
			}
			if (g_emuShowRam && mc->gameSettings != nullptr)
			{
				mc->gameSettings->showRam = true;
				MC_LOG_INFO("emu", "autopilot: RAM counter on");
			}
			if (g_emuShowDebug && mc->gameSettings != nullptr)
			{
				mc->gameSettings->showDebugInfo = true;
				MC_LOG_INFO("emu", "autopilot: debug screen on");
			}
			if (g_emuAdvancedFps && mc->gameSettings != nullptr)
			{
				mc->gameSettings->showAdvancedFps = true;
				MC_LOG_INFO("emu", "autopilot: Advanced FPS on");
			}
			if (g_emuHoldTorch && mc->thePlayer->inventory != nullptr && Block::torchWood != nullptr)
			{
				InventoryPlayer *inv = mc->thePlayer->inventory;
				inv->setInventorySlotContents(inv->currentItem, new ItemStack(Block::torchWood, 64));
				MC_LOG_INFO("emu", "autopilot: holding torches");
			}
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
		if (g_emuShotEvery > 0 && g_emuShotCount > 0 && g_playFrames >= g_emuShotFirst)
		{
			const int k = g_playFrames - g_emuShotFirst;
			if (k % g_emuShotEvery == 0)
			{
				vramSetBankD(VRAM_D_LCD);
				REG_DISPCAPCNT = DCAP_ENABLE | DCAP_MODE(DCAP_MODE_A) | DCAP_SRC_A(DCAP_SRC_A_COMPOSITED) |
					DCAP_SIZE(3) | DCAP_BANK(3);
			}
			else if (k % g_emuShotEvery == 3)
			{
				MC_LOG_INFO("emu", "autopilot: shot %d at play frame %d", 200 + k / g_emuShotEvery, g_playFrames);
				dsiEmuShotReady(200 + k / g_emuShotEvery);
				--g_emuShotCount;
			}
		}
		if (g_emuCrashAt > 0 && g_playFrames == g_emuCrashAt)
		{
			MC_LOG_INFO("emu", "deliberate crash at play frame %d", g_playFrames);
			dsiEmuFakeException();
		}
		if (g_emuChatEvery > 0 && g_playFrames % g_emuChatEvery == 0 && mc->ingameGUI != nullptr)
		{
			char line[48];
			std::snprintf(line, sizeof(line), "emu chat line %d", g_playFrames / g_emuChatEvery);
			mc->ingameGUI->addChatMessage(line);
		}
		EntityPlayerSP *p = mc->thePlayer;
		if (g_emuFly > 0)
		{
			const bool hovering = g_emuHoverAt > 0 && g_playFrames >= g_emuHoverAt;
			const double step = hovering ? 0.0 : g_emuFly / 1000.0;
			// Just above the ground, looking ahead and a little down, the way
			// a walking player sees the terrain (from y=100 the camera saw
			// almost none of it, so next to no meshes were built).
			double nx = p->posX + step, nz = p->posZ + step * 0.25;
			if (hovering && (g_emuHoverX != 0 || g_emuHoverZ != 0))
			{
				nx = g_emuHoverX + 0.5;
				nz = g_emuHoverZ + 0.5;
				if (g_emuWobble > 0)
				{
					// 0, 1, 2, 3, 4, 3, 2, 1 blocks, a step every g_emuWobble frames.
					const int step = ((g_playFrames - g_emuHoverAt) / g_emuWobble) % 8;
					nx += step <= 4 ? step : 8 - step;
				}
			}
			double ny = p->posY;
			World *w = mc->theWorld;
			if (g_emuWorldTime >= 0 && w != nullptr)
				w->setWorldTime(g_emuWorldTime);
			if (hovering && g_emuHoverY != 0)
				ny = g_emuHoverY;
			else if (w != nullptr && w->blockExists((int)nx, 64, (int)nz))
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
			if (!dsiEmuScenarioOwnsCamera(mc))
			{
				p->setPosition(nx, ny, nz);
				p->rotationYaw = p->prevRotationYaw = static_cast<float>(g_emuYaw) +
					(g_emuSpin != 0 ? static_cast<float>((g_playFrames * g_emuSpin) % 5760) / 16.0f : 0.0f);
				p->rotationPitch = p->prevRotationPitch = static_cast<float>(g_emuPitch);
				p->motionX = p->motionY = p->motionZ = 0.0;
				p->fallDistance = 0.0f;
			}
			// A staged scene (fire, TNT, the End) at its frame; it may move the
			// camera (the End).
			dsiEmuScenarioFrame(mc, g_playFrames, g_emuHoverAt);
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

// -----------------------------------------------------------------------------
// dynamic_cast call sites (-Wl,--wrap=__dynamic_cast in emulator test builds,
// Makefile.game): every call counted by its return address -- as the linker
// placed it, for code the cache loaded -- and the busiest sites logged with
// the frame phases (dsiEmuRttiReport()). A cast that fails walks the whole
// class hierarchy, comparing type names as strings on ARM.
// -----------------------------------------------------------------------------
#include <cstddef>
#include <cstdio>

extern "C" void *__real___dynamic_cast(const void *src, const void *srcType, const void *dstType, std::ptrdiff_t hint);

namespace
{
struct RttiSite
{
	std::uint32_t site;
	std::uint32_t calls;
	std::uint32_t failed;
};
constexpr unsigned kRttiSlots = 256;
RttiSite g_rttiSites[kRttiSlots];
std::uint32_t g_rttiCalls = 0, g_rttiDropped = 0;
}

extern "C" __attribute__((used)) void *__wrap___dynamic_cast(const void *src, const void *srcType, const void *dstType, std::ptrdiff_t hint)
{
	void *const result = __real___dynamic_cast(src, srcType, dstType, hint);
	std::uint32_t site = reinterpret_cast<std::uint32_t>(__builtin_return_address(0));
#if defined(DSI_CODE_CACHE)
	site = DsiCodeCache::linkAddress(site);
#endif
	++g_rttiCalls;
	unsigned slot = (site >> 1) * 2654435761u >> 24;
	for (unsigned probe = 0; probe < 16; ++probe, slot = (slot + 1) & (kRttiSlots - 1))
	{
		RttiSite &s = g_rttiSites[slot];
		if (s.site == site || s.site == 0)
		{
			s.site = site;
			++s.calls;
			s.failed += result == nullptr ? 1u : 0u;
			return result;
		}
	}
	++g_rttiDropped;
	return result;
}

namespace
{
// dsiEmuCountCall() (DsiEmuScope.h): per kind, call sites like the casts'.
constexpr unsigned kCallKinds = 8;
constexpr unsigned kCallSlots = 64;
const char *const kCallKindNames[kCallKinds] = {"canChunkExist", "getChunkIfExists", "provideChunk", "chunkExists",
	"frontLookup", "reclaimPendingSave", "kind6", "kind7"};
RttiSite g_callSites[kCallKinds][kCallSlots];
std::uint32_t g_callTotals[kCallKinds], g_callFlagged[kCallKinds], g_callDropped[kCallKinds];
}

extern "C" void dsiEmuCountCall(unsigned kind, unsigned long site32, unsigned flag)
{
	if (kind >= kCallKinds)
		return;
	std::uint32_t site = static_cast<std::uint32_t>(site32);
#if defined(DSI_CODE_CACHE)
	site = DsiCodeCache::linkAddress(site);
#endif
	++g_callTotals[kind];
	g_callFlagged[kind] += flag;
	unsigned slot = (site >> 1) * 2654435761u >> 26;
	for (unsigned probe = 0; probe < 16; ++probe, slot = (slot + 1) & (kCallSlots - 1))
	{
		RttiSite &s = g_callSites[kind][slot];
		if (s.site == site || s.site == 0)
		{
			s.site = site;
			++s.calls;
			s.failed += flag;
			return;
		}
	}
	++g_callDropped[kind];
}

static void dsiEmuCallReport(int frames)
{
	for (unsigned kind = 0; kind < kCallKinds; ++kind)
	{
		if (g_callTotals[kind] == 0)
			continue;
		char line[400];
		int n = 0;
		bool used[kCallSlots] = {};
		for (int k = 0; k < 12; ++k)
		{
			int best = -1;
			for (unsigned i = 0; i < kCallSlots; ++i)
				if (!used[i] && g_callSites[kind][i].site != 0 &&
					(best < 0 || g_callSites[kind][i].calls > g_callSites[kind][best].calls))
					best = static_cast<int>(i);
			if (best < 0 || n > static_cast<int>(sizeof(line)) - 40)
				break;
			used[best] = true;
			n += snprintf(line + n, sizeof(line) - n, " %08lx=%lu/%lu",
				static_cast<unsigned long>(g_callSites[kind][best].site),
				static_cast<unsigned long>(g_callSites[kind][best].calls),
				static_cast<unsigned long>(g_callSites[kind][best].failed));
		}
		line[n] = 0;
		MC_LOG_INFO("dsi.perf", "calls %s per %d frames: %lu (slow %lu, dropped %lu), site=calls/slow:%s\n",
			kCallKindNames[kind], frames, static_cast<unsigned long>(g_callTotals[kind]),
			static_cast<unsigned long>(g_callFlagged[kind]), static_cast<unsigned long>(g_callDropped[kind]), line);
		for (RttiSite &s : g_callSites[kind])
			s = RttiSite{0, 0, 0};
		g_callTotals[kind] = g_callFlagged[kind] = g_callDropped[kind] = 0;
	}
}

void dsiEmuRttiReport(int frames)
{
	dsiEmuCallReport(frames);
	if (frames <= 0 || g_rttiCalls == 0)
		return;
	char line[400];
	int n = 0;
	bool used[kRttiSlots] = {};
	for (int k = 0; k < 14; ++k)
	{
		int best = -1;
		for (unsigned i = 0; i < kRttiSlots; ++i)
			if (!used[i] && g_rttiSites[i].site != 0 && (best < 0 || g_rttiSites[i].calls > g_rttiSites[best].calls))
				best = static_cast<int>(i);
		if (best < 0 || n > static_cast<int>(sizeof(line)) - 40)
			break;
		used[best] = true;
		n += snprintf(line + n, sizeof(line) - n, " %08lx=%lu/%lu", static_cast<unsigned long>(g_rttiSites[best].site),
			static_cast<unsigned long>(g_rttiSites[best].calls), static_cast<unsigned long>(g_rttiSites[best].failed));
	}
	line[n] = 0;
	MC_LOG_INFO("dsi.perf", "rtti casts per %d frames: %lu (dropped %lu), site=calls/failed:%s\n", frames,
		static_cast<unsigned long>(g_rttiCalls), static_cast<unsigned long>(g_rttiDropped), line);
	for (RttiSite &s : g_rttiSites)
		s = RttiSite{0, 0, 0};
	g_rttiCalls = g_rttiDropped = 0;
}

#endif
