// Vblank-slack mesh building for DSi.
//
// Every frame ends in Display_dsi.cpp's swapBuffers() with glFlush(0) +
// swiWaitForVBlank(): the 3D engine only swaps on a vblank, so whatever is
// left of the current ~16.7ms display period once the CPU has finished its
// frame is spent idling in that wait. At this port's frame times that is,
// on average, half a display period (~8ms) of every frame -- comparable to
// or larger than the whole per-frame mesh budget the renderer gets inside
// the frame (PLATFORM_CHUNK_BUILD_BUDGET_MS, 3ms).
//
// This spends that idle time on the one job that only needs the CPU and is
// always behind: RenderGlobal's chunk-mesh scheduler (section builds,
// repacks, the urgent lane for blocks the player just broke or placed). It
// runs after glFlush(), when the frame's geometry is already queued, and
// touches neither the GX FIFO nor DMA -- it only builds meshes in RAM -- so
// it cannot delay the swap. The only way it can cost a frame is by still
// running when the vblank arrives (swiWaitForVBlank() then waits for the
// NEXT one), which is what DSI_VBLANK_SLACK_MIN_US/GUARD_US bound:
// RenderGlobal::dsiUpdateRenderersWithin() caps the whole call (urgent lane
// included) at the slack minus the guard, and a single scheduler step is
// itself bounded by PLATFORM_CHUNK_BUILD_STEP_US. The 60-frame
// "vblankslack" dsi.perf line counts any overrun, so a real-hardware log
// says directly whether the guard is wide enough.
//
// Only armed for the main game loop's own swap (Minecraft.cpp), never for
// loading screens/startup presentation, which also call Display::update()
// but run while RenderGlobal may be mid world change.
#ifdef DSI_PLATFORM

#include <nds.h>

#include "client/Minecraft.h"
#include "net/minecraft/src/EntityLiving.h"
#include "net/minecraft/src/RenderGlobal.h"
#include "net/minecraft/src/World.h"
#include "platform/Log.h"
#include "platform/PlatformCompat.h"
#include "platform/PlatformTuning.h"
#include "dsi/DsiEarlyInit.h"

namespace
{
bool g_dsiSlackArmed = false;

long long g_dsiSlackUsedUs = 0;
int g_dsiSlackWorkFrames = 0;
int g_dsiSlackOverruns = 0;
int g_dsiSlackFrames = 0;

// Microseconds until the next vblank starts (scanline 192). The DS scans 263
// lines per frame, 192 visible; one line is 355 dots x 6 cycles at
// 33.513982MHz = 63.56us. Already inside vblank (line >= 192) means the swap
// glFlush() just requested lands on the NEXT vblank, a whole period away.
long dsiMicrosUntilVBlank()
{
	const int line = REG_VCOUNT;
	const int linesLeft = line < 192 ? 192 - line : 263 - line + 192;
	return (long)linesLeft * 6356L / 100L;
}

void dsiReportVBlankSlackIfDue()
{
	if (++g_dsiSlackFrames < 60)
		return;
	MC_LOG_INFO("dsi.perf", "vblankslack used=%ldus/frame workFrames=%d/%d overruns=%d\n",
		(long)(g_dsiSlackUsedUs / g_dsiSlackFrames), g_dsiSlackWorkFrames, g_dsiSlackFrames, g_dsiSlackOverruns);
	g_dsiSlackUsedUs = 0;
	g_dsiSlackWorkFrames = 0;
	g_dsiSlackOverruns = 0;
	g_dsiSlackFrames = 0;
}
}

void dsiArmVBlankSlackWork(bool armed)
{
	g_dsiSlackArmed = armed;
}

void dsiRunVBlankSlackWork()
{
#if DSI_VBLANK_SLACK_MESH_BUILD
	if (!g_dsiSlackArmed)
		return;
	dsiReportVBlankSlackIfDue();

	Minecraft *mc = Minecraft::getMinecraft();
	if (mc == nullptr || mc->theWorld == nullptr || mc->renderGlobal == nullptr || mc->renderViewEntity == nullptr)
		return;

	const long slackAtStart = dsiMicrosUntilVBlank();
	if (slackAtStart < DSI_VBLANK_SLACK_MIN_US)
		return;

	const uint64_t startUs = PlatformCompat::getMonotonicMicros();
	for (int call = 0; call < DSI_VBLANK_SLACK_MAX_CALLS; ++call)
	{
		const long slackUs = dsiMicrosUntilVBlank();
		if (slackUs < DSI_VBLANK_SLACK_MIN_US)
			break;
		if (mc->renderGlobal->dsiUpdateRenderersWithin(mc->renderViewEntity, slackUs - DSI_VBLANK_SLACK_GUARD_US))
			break; // nothing left queued
	}
	const uint64_t usedUs = PlatformCompat::getMonotonicMicros() - startUs;
	g_dsiSlackUsedUs += (long long)usedUs;
	++g_dsiSlackWorkFrames;
	if ((long long)usedUs >= (long long)slackAtStart)
		++g_dsiSlackOverruns;
#endif
}

#endif // DSI_PLATFORM
