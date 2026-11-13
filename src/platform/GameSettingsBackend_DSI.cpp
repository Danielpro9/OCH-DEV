#include <cstdlib>
#include "platform/GameSettingsBackend.h"

#include <algorithm>
#include <ostream>
#include <string>
#include <unordered_set>
#include "net/minecraft/src/GameSettings.h"
#include "platform/PlatformTuning.h"
#include "dsi/DsiButtonMap.h"
#include "dsi/DsiEarlyInit.h"

#ifdef DSI_PLATFORM

// Key bindings are left at their built-in defaults: DSi input/controls are
// explicitly deferred (see InputBackend_DSI.cpp), so there is no DSi key-code
// scheme yet to assign here the way PS2's does with PS2_KEY_DPAD_UP etc.
void platformGameSettingsInitialize(GameSettings&)
{
}

void platformGameSettingsResetControlBindings(GameSettings&)
{
}

int_t platformGameSettingsDefaultChunkUpdates() { return (int_t)PLATFORM_MAX_RENDERER_UPDATES_PER_FRAME; }
// Connected textures blend across an atlas seam using neighbouring block
// state, which costs extra texture lookups per face; off by default given
// the same texture-memory/GPU-time budget reasoning as the rest of this
// port's tuning.
//
// FIXED: this returned 0, not 3. Config::isConnectedTextures() (Config.cpp)
// checks ofConnectedTextures != 3 -- 1=Fast and 2=Fancy are the only "on"
// values, matching GameSettings.cpp's own cycle-through-options logic
// (ofConnectedTextures++, wrapping 3 back to 1) and its options-string
// display (GameSettings.cpp: only 1 and 2 print a name, everything else,
// 0 included, prints "OFF") -- so the menu already correctly displayed
// "Connected Textures: OFF" on a fresh DSi settings object while 0 != 3
// made Config::isConnectedTextures() itself return true, the opposite of
// what was displayed and clearly the opposite of this comment's own stated
// intent. This setting is never read from or written to options.txt
// (grep confirms ofConnectedTextures is only ever assigned here at
// construction and in GameSettings.cpp's own toggle handler), so unlike a
// persisted setting, correcting this default is a complete fix on its own
// -- no stale options.txt value can keep reproducing the bug.
//
// Real consequence beyond the extra per-face ConnectedTextures::
// getConnectedTexture() lookup RenderBlocks.cpp's resolveFaceTexture()
// pays for every block face regardless (cheap on its own when a resource
// pack has no CTM *.properties files to match, as OptiCraft's bundled ones
// do not): WorldRendererDsi.cpp's greedy-mesh phase and DsiWaterMerge.cpp's
// still-water merge both gate themselves on
// !Config::isConnectedTextures() (mirroring PS2's own identical
// allowOptiFineGreedyMesh guard, since a merged run's single FaceKey/tile
// cannot represent connected-texture's per-neighbour texture variation) --
// with isConnectedTextures() incorrectly true, both were silently
// disabled entirely on every DSi build up to and including this one.
int_t platformGameSettingsDefaultConnectedTextures() { return 3; }
int_t platformGameSettingsCycleRenderDistance(int_t, int_t) { return PLATFORM_DEFAULT_RENDER_DISTANCE; }
int_t platformGameSettingsClampRenderDistance(int_t) { return PLATFORM_DEFAULT_RENDER_DISTANCE; }

// PS2's equivalent clamps to [32, radius*16], which only works because its
// radius (2) makes both ends of that range the same value (32). DSi's radius
// (1, see DsiWorldTuning.h) would make that an inverted, nonsensical range
// (min 32 > max 16), so this returns the fixed distance outright instead of
// clamping towards it -- render distance is not fine-adjustable on DSi any
// more than it is on PS2, just for a different-looking reason in the code.
namespace
{
int g_dsiViewRadius = DSI_DEFAULT_VIEW_RADIUS;
// The world in view is the Nether (Minecraft::changeWorld()).
bool g_dsiNetherView = false;
int clampViewRadius(int radius)
{
	return radius < 1 ? 1 : (radius > DSI_MAX_VIEW_RADIUS ? DSI_MAX_VIEW_RADIUS : radius);
}
}

// The render distance in chunks (DsiWorldTuning.h): every PLATFORM_*_RADIUS
// the renderer grid, the chunk window and the fog read goes through this.
extern "C" int dsiViewRadius(void)
{
#if defined(DSI_NTR_BUILD)
	return 1; // plain DS: 4 MB
#else
	// The Nether at 3 is the Nether at 2 (user request): it is drawn 1.5
	// chunks out at both (RenderGlobal.cpp, dsiNetherViewDistance()), and its
	// fog hides the rest -- at 3 the 7x7 chunks around the player were all
	// generated and populated for a view that never reached them.
	if (g_dsiNetherView && g_dsiViewRadius > 2)
		return 2;
	return g_dsiViewRadius;
#endif
}

extern "C" void dsiSetViewInNether(int nether)
{
	g_dsiNetherView = nether != 0;
}

// Fine distance in blocks, one chunk a step: 16 (radius 1) .. 64 (radius 4).
int_t platformGameSettingsClampFineRenderDistance(int_t value)
{
	const int radius = clampViewRadius((int)((value + 8) / 16));
	return radius * 16;
}

void platformGameSettingsUpdateRenderDistanceFromFine(int_t fine, int_t&)
{
	g_dsiViewRadius = clampViewRadius((int)(fine / 16));
}

// Anaglyph (red/cyan) 3D needs a double render pass with per-channel colour
// masking that RenderAPI_DSI.cpp does not implement; force it off rather than
// accept a request nothing will act on.
bool platformGameSettingsAnaglyphValue(bool, bool) { return false; }

// "dsiUnlock60": the F3 menu's Unlock 60 FPS switch (LegacyDebugOptions), kept
// in options.txt like the Wii's 30 FPS lock; off (the steady 30) when absent.
bool platformGameSettingsLoadOption(GameSettings&, const std::string& key, const std::string& value)
{
	if (key == "dsiUnlock60")
	{
		dsiSetFrameUnlock60(value == "true");
		return true;
	}
	if (key == "dsiViewRadius")
	{
		g_dsiViewRadius = clampViewRadius(std::atoi(value.c_str()));
		return true;
	}
	if (key == "dsiLighting")
	{
		dsiSetLighting(value != "false");
		return true;
	}
	if (key == "dsiShadows")
	{
		dsiSetShadows(value == "true");
		return true;
	}
	if (key == "dsiButtons")
	{
		// One digit or letter per button (A, X, Y, L, R, Select), the action's
		// number in DsiButtonMap.h; anything else keeps that button's default.
		for (int button = 0; button < kDsiMapButtonCount && button < (int)value.size(); ++button)
		{
			const int action = value[button] - '0';
			if (action >= 0 && action < kDsiActionCount)
				dsiSetButtonAction(button, action);
		}
		return true;
	}
	return false;
}

void platformGameSettingsFinalizeLoad(GameSettings& settings)
{
	// options.txt's own ofRenderDistanceFine is clamped to 32+ by the shared
	// loader; dsiViewRadius is the value that counts here.
	settings.ofRenderDistanceFine = g_dsiViewRadius * 16;
	settings.ofChunkUpdates = std::max(settings.ofChunkUpdates, (int_t)PLATFORM_MAX_RENDERER_UPDATES_PER_FRAME);
}

void platformGameSettingsSyncControllerBindings(const GameSettings&) {}
void platformGameSettingsAddKnownKeys(std::unordered_set<std::string>& keys)
{
	keys.insert("dsiUnlock60");
	keys.insert("dsiLighting");
	keys.insert("dsiViewRadius");
	keys.insert("dsiShadows");
	keys.insert("dsiButtons");
}
void platformGameSettingsWriteOptions(const GameSettings&, std::ostream& out)
{
	out << "dsiUnlock60:" << (dsiGetFrameUnlock60() ? "true" : "false") << "\n";
	out << "dsiViewRadius:" << g_dsiViewRadius << "\n"; // the setting, not the Nether's cap
	out << "dsiLighting:" << (dsiGetLighting() ? "true" : "false") << "\n";
	out << "dsiShadows:" << (dsiGetShadows() ? "true" : "false") << "\n";
	out << "dsiButtons:";
	for (int button = 0; button < kDsiMapButtonCount; ++button)
		out << static_cast<char>('0' + dsiButtonAction(button));
	out << "\n";
}

#endif // DSI_PLATFORM
