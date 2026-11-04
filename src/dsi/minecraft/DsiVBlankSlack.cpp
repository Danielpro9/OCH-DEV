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
// dsiPaceFrameBeforeFlush() below adds 30 FPS pacing on the same hook.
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
int g_dsiSlackWorkCalls = 0;
int g_dsiSlackOverruns = 0;
int g_dsiSlackFrames = 0;
int g_dsiPacedFrames = 0;
int g_dsiFrames60 = 0;
int g_dsiPaceRaises = 0;
int g_dsiPaceDrops = 0;
bool g_dsiPace60 = false;
bool g_dsiUnlock60 = false;
unsigned g_dsiPaceHistory = 0; // bit per frame, newest in bit 0: 1 = bad
int g_dsiPaceCalmFrames = 0;

// When the last swiWaitForVBlank() returned, i.e. (to within interrupt
// latency) when the vblank the previous frame was presented on started.
std::uint64_t g_dsiLastVBlankUs = 0;
// 263 lines x 63.56us: one display period at 59.83Hz.
constexpr long kDsiVBlankPeriodUs = 16716;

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

// Microseconds since the most recent vblank started (from REG_VCOUNT alone).
long dsiMicrosSinceVBlankStart()
{
	const int line = REG_VCOUNT;
	return (long)((line + 263 - 192) % 263) * 6356L / 100L;
}

// --- Frame deadline (60 FPS unlocked) -------------------------------------
// At 60 FPS a frame has one display period. Its fixed work (tick, camera,
// drawing, HUD) is what it is; the terrain work -- a generation step, chunk-
// mesh building -- can wait a frame. Each such stage learns how much of the
// frame still follows it (its reserve: from where it ended to the flush,
// minus the later terrain stages, which size themselves), and before running
// asks how much time is left before the vblank once that reserve is set
// aside. Mesh building is cut to fit; a generation step that does not fit is
// put off (a few times at most, so it can never starve). A frame whose fixed
// work alone already misses the vblank aims at the following one instead and
// runs its terrain work at the normal size: it costs nothing extra there.
constexpr int kDsiDeadlineStages = 3;
std::uint64_t g_dsiStageEndUs[kDsiDeadlineStages] = {};
long g_dsiStageUsedUs[kDsiDeadlineStages] = {};
long g_dsiStageReserveUs[kDsiDeadlineStages] = {11000, 9000, 7000};
long g_dsiGenStepEstUs = 4000;
int g_dsiGenDeferredCalls = 0;
int g_dsiDeadlineBuildCaps = 0;
int g_dsiDeadlineBuildSkips = 0;
int g_dsiDeadlineGenDefers = 0;

// Set by the game loop at each swap (dsiSetFrameDeadlineInWorld()): the frame
// being built belongs to the world loop. (g_dsiSlackArmed only covers the
// swap itself.)
bool g_dsiDeadlineInWorld = false;

bool dsiDeadlineActive()
{
	return g_dsiDeadlineInWorld && (g_dsiUnlock60 || g_dsiPace60);
}

// Time left for a stage's own work: to the next vblank start, minus what of
// the frame still follows the stage and a guard for the GX FIFO to drain. If
// that is already negative the frame misses this vblank whatever the stage
// does, so the target becomes the following one.
long dsiDeadlineLeftUs(int stage)
{
	long left = dsiMicrosUntilVBlank() - g_dsiStageReserveUs[stage] - DSI_DEADLINE_GUARD_US;
	while (left < 0)
		left += kDsiVBlankPeriodUs;
	return left;
}

// At the flush: each stage that ran this frame learns the time from its end
// to here, less the later terrain stages (they size themselves). Rises
// halfway to a larger sample at once, decays by an eighth per frame.
void dsiLearnDeadlineReserves()
{
	const std::uint64_t nowUs = PlatformCompat::getMonotonicMicros();
	long laterUsed = 0;
	for (int stage = kDsiDeadlineStages - 1; stage >= 0; --stage)
	{
		if (g_dsiStageEndUs[stage] == 0)
			continue;
		long sample = (long)(nowUs - g_dsiStageEndUs[stage]) - laterUsed;
		if (sample < 0)
			sample = 0;
		long &reserve = g_dsiStageReserveUs[stage];
		reserve += sample > reserve ? (sample - reserve) / 2 : (sample - reserve) / 8;
		laterUsed += g_dsiStageUsedUs[stage];
		g_dsiStageEndUs[stage] = 0;
		g_dsiStageUsedUs[stage] = 0;
	}
}

void dsiReportVBlankSlackIfDue()
{
	if (++g_dsiSlackFrames < 300)
		return;
	MC_LOG_INFO("dsi.perf", "vblankslack used=%ldus/frame workCalls=%d frames=%d overruns=%d paced30=%d fps60frames=%d raises=%d drops=%d deadline buildCaps=%d buildSkips=%d genDefers=%d reserve=%ld/%ld/%ldus genStep=%ldus\n",
		(long)(g_dsiSlackUsedUs / g_dsiSlackFrames), g_dsiSlackWorkCalls, g_dsiSlackFrames, g_dsiSlackOverruns,
		g_dsiPacedFrames, g_dsiFrames60, g_dsiPaceRaises, g_dsiPaceDrops,
		g_dsiDeadlineBuildCaps, g_dsiDeadlineBuildSkips, g_dsiDeadlineGenDefers,
		g_dsiStageReserveUs[0], g_dsiStageReserveUs[1], g_dsiStageReserveUs[2], g_dsiGenStepEstUs);
	g_dsiDeadlineBuildCaps = 0;
	g_dsiDeadlineBuildSkips = 0;
	g_dsiDeadlineGenDefers = 0;
	g_dsiFrames60 = 0;
	g_dsiPaceRaises = 0;
	g_dsiPaceDrops = 0;
	g_dsiSlackUsedUs = 0;
	g_dsiSlackWorkCalls = 0;
	g_dsiSlackOverruns = 0;
	g_dsiSlackFrames = 0;
	g_dsiPacedFrames = 0;
}
}

long long dsiFrameBuildBudgetUs(long long defaultUs)
{
#if DSI_FRAME_DEADLINE
	if (!dsiDeadlineActive())
		return defaultUs;
	const long left = dsiDeadlineLeftUs(DSI_DEADLINE_BUILD);
	if (left >= defaultUs)
		return defaultUs;
	if (left < DSI_DEADLINE_MIN_BUILD_US)
	{
		++g_dsiDeadlineBuildSkips;
		return 0;
	}
	++g_dsiDeadlineBuildCaps;
	return left;
#else
	return defaultUs;
#endif
}

bool dsiGenerationStepFits(int stage)
{
#if DSI_FRAME_DEADLINE
	if (!dsiDeadlineActive())
		return true;
	if (dsiDeadlineLeftUs(stage) >= g_dsiGenStepEstUs || g_dsiGenDeferredCalls >= DSI_DEADLINE_GEN_MAX_DEFERS)
	{
		g_dsiGenDeferredCalls = 0;
		return true;
	}
	++g_dsiGenDeferredCalls;
	++g_dsiDeadlineGenDefers;
	return false;
#else
	(void)stage;
	return true;
#endif
}

void dsiNoteDeadlineStage(int stage, long usedUs)
{
	if (stage < 0 || stage >= kDsiDeadlineStages)
		return;
	g_dsiStageEndUs[stage] = PlatformCompat::getMonotonicMicros();
	g_dsiStageUsedUs[stage] += usedUs > 0 ? usedUs : 0;
	// A generation step that did work teaches the step estimate.
	if (stage != DSI_DEADLINE_BUILD && usedUs > 200)
		g_dsiGenStepEstUs += (usedUs - g_dsiGenStepEstUs) / 4;
}

void dsiSetFrameDeadlineInWorld(bool inWorld)
{
	if (inWorld && !g_dsiDeadlineInWorld)
	{
		// Stage stamps from outside the game loop (loading, menus) would
		// teach the reserves a bogus whole-screen duration.
		for (int stage = 0; stage < kDsiDeadlineStages; ++stage)
		{
			g_dsiStageEndUs[stage] = 0;
			g_dsiStageUsedUs[stage] = 0;
		}
	}
	g_dsiDeadlineInWorld = inWorld;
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
	++g_dsiSlackWorkCalls;
	if ((long long)usedUs >= (long long)slackAtStart)
		++g_dsiSlackOverruns;
#endif
}

// 30 FPS frame pacing. The swap only ever happens on a vblank, so a frame
// that is ready early -- before the vblank after the one its predecessor went
// up on -- would be presented after a single display period: a 60 FPS step
// followed by the slower ones, the uneven 60/30/20 alternation that reads as
// stutter even at a decent average. Holding such a frame until that next
// vblank has passed makes every frame stay up at least two periods: a steady
// 30 when the game keeps up, and never slower than it would have been. The
// wait itself is spent on the chunk-mesh scheduler like the post-flush one.
//
// "Has a vblank started since the last one we returned from?" is answered by
// subtracting the time since the most recent vblank start (REG_VCOUNT, exact)
// from the time since that return and rounding to whole periods, so the
// interrupt latency behind the timestamp can never be mistaken for a period.
bool dsiGetFrameUnlock60()
{
	return g_dsiUnlock60;
}

void dsiSetFrameUnlock60(bool unlocked)
{
	g_dsiUnlock60 = unlocked;
}

void dsiPaceFrameBeforeFlush()
{
#if DSI_FRAME_PACING_30FPS
	if (!g_dsiSlackArmed || g_dsiLastVBlankUs == 0)
		return;
	dsiLearnDeadlineReserves();
	if (g_dsiUnlock60)
	{
		++g_dsiFrames60;
		return; // unlocked from the F3 menu: no hold, the swap lands on the next vblank
	}
	const long long sinceReturnUs = (long long)(PlatformCompat::getMonotonicMicros() - g_dsiLastVBlankUs);
	const long long periods = (sinceReturnUs - dsiMicrosSinceVBlankStart() + kDsiVBlankPeriodUs / 2) / kDsiVBlankPeriodUs;
#if DSI_FRAME_PACING_ADAPTIVE
	{
		const bool bad = periods > 0 || sinceReturnUs > DSI_PACE_BUDGET_US;
		g_dsiPaceHistory = (g_dsiPaceHistory << 1) | (bad ? 1u : 0u);
		if (g_dsiPace60)
		{
			if (__builtin_popcount(g_dsiPaceHistory & 0xFFFFu) >= DSI_PACE_DROP_BAD_FRAMES)
			{
				g_dsiPace60 = false;
				g_dsiPaceCalmFrames = 0;
				++g_dsiPaceDrops;
			}
		}
		else
		{
			g_dsiPaceCalmFrames = bad ? 0 : g_dsiPaceCalmFrames + 1;
			if (g_dsiPaceCalmFrames >= DSI_PACE_RAISE_CALM_FRAMES)
			{
				g_dsiPace60 = true;
				g_dsiPaceHistory = 0;
				++g_dsiPaceRaises;
			}
		}
		if (g_dsiPace60)
		{
			++g_dsiFrames60;
			return; // no hold: the swap lands on the very next vblank
		}
	}
#endif
	if (periods > 0)
		return;
	dsiRunVBlankSlackWork();
	swiWaitForVBlank();
	++g_dsiPacedFrames;
#endif
}

void dsiNoteVBlank()
{
	g_dsiLastVBlankUs = PlatformCompat::getMonotonicMicros();
	if (g_dsiSlackArmed)
		dsiReportVBlankSlackIfDue();
}

#endif // DSI_PLATFORM
