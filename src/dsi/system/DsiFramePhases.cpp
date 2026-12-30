#include "dsi/system/DsiFramePhases.h"

#include <cstdint>
#include <malloc.h>
#include <nds.h>

#include "platform/Log.h"
#include "dsi/system/DsiCodeCache.h"
#include "dsi/DsiEarlyInit.h"
#include "client/Minecraft.h"
#include "net/minecraft/src/EntityLiving.h"

unsigned g_dsiLightMarksSkipped = 0;
unsigned g_dsiLightMarks = 0;

// Other files' counters this line reports (and clears).
extern unsigned g_slabReuses, g_slabRefills;  // DsiGreedyMesh.cpp
extern unsigned g_dsiOpacityKept;             // WorldRendererDsi.cpp
extern unsigned g_dsiFluidOnlyBuilds;         // WorldRendererDsi.cpp
extern unsigned g_dsiDepthMemoHits;           // RenderGlobalDsi.cpp
extern unsigned g_dsiBuildsSkipped;          // WorldRendererDsi.cpp
#if defined(DSI_EMU_TEST)
void dsiEmuRttiReport(int frames);    // DsiEmuAutopilot.cpp
// Emulator A/B: the variant the code under test runs in this window (its
// users read the bits), stepped at each 600-frame window's end and logged
// with it, so that one flight times every variant in the same world state
// and the same code placement. Flights of two builds differ in both: the
// meshes their timing leads to, and up to ~150 us of the terrain pass from
// where the code lands in the instruction cache.
extern "C" { volatile int g_emuAb = 0; }
#endif

// -----------------------------------------------------------------------------
// Simulated slow CPU (DSI_SLOW_CPU_SIM=N, N = percent of the CPU to keep, e.g.
// 25 for a 16.78 MHz ARM9): a timer interrupt every millisecond spins for the
// rest of that millisecond, so the game keeps N% of the CPU while the 3D engine,
// DMA, memory and the ARM7 run at their real speed -- the "same console with a
// slower ARM9" case. Approximate: the interrupt costs a little cache, and the
// vblank interrupt can wait up to the spin's length.
// -----------------------------------------------------------------------------
#if defined(DSI_SLOW_CPU_SIM) && DSI_SLOW_CPU_SIM > 0 && DSI_SLOW_CPU_SIM < 100
namespace
{
constexpr int kSlowTimer = 0; // 2 is libnds' system counter, 3 the sample profiler
constexpr std::uint32_t kPeriodTicks = BUS_CLOCK / 1000; // 1 ms at divider 1
constexpr std::uint32_t kSpinTicks = kPeriodTicks * (100 - DSI_SLOW_CPU_SIM) / 100;
void dsiSlowCpuIrq()
{
	const std::uint16_t start = static_cast<std::uint16_t>(0x10000u - kPeriodTicks);
	for (;;)
	{
		const std::uint16_t now = TIMER_DATA(kSlowTimer);
		// The counter restarts from the reload value every period: elapsed since
		// this period began (a wrap past the end means the period is over).
		const std::uint32_t elapsed = static_cast<std::uint16_t>(now - start);
		if (elapsed >= kSpinTicks || now < start)
			break;
	}
}
bool g_slowStarted = false;
void dsiSlowCpuStartOnce()
{
	if (g_slowStarted)
		return;
	g_slowStarted = true;
	timerStart(kSlowTimer, ClockDivider_1, static_cast<u16>(0x10000u - kPeriodTicks), dsiSlowCpuIrq);
	MC_LOG_INFO("dsi.perf", "slow CPU simulation: %d%% of the ARM9 kept (1 ms period)\n", DSI_SLOW_CPU_SIM);
}
}
#define DSI_SLOW_CPU_START() dsiSlowCpuStartOnce()
#else
#define DSI_SLOW_CPU_START() ((void)0)
#endif

#if DSI_FRAME_PHASES
namespace
{
int g_current = kDsiPhOther;
std::uint64_t g_since = 0;      // system counter when the current phase was entered
std::uint64_t g_frameStart = 0;
std::uint64_t g_acc[kDsiPhCount];
// The frame being measured, then added to the still or the turning totals:
// a frame whose camera turned (yaw or pitch moved since the last frame) is
// "turning" -- testers see the frame rate drop while the camera moves.
std::uint64_t g_frame[kDsiPhCount];
std::uint64_t g_accTurn[kDsiPhCount];
std::uint64_t g_worstFrame = 0;
int g_frames = 0, g_turnFrames = 0;
#if defined(DSI_EMU_TEST)
// Emulator test builds: the frames whose flush came after the vblank they
// were due on (they went up a display period late: the stutter) apart from
// the rest, each its own average -- what the late frames spend their time
// on -- and the worst of them one by one. Counted from one flush to the
// next (dsiPhaseFlushPoint()), not from one frame end to the next: the loop
// ticks, then flushes and presents what the iteration before it rendered,
// then renders, so a flush's work is the previous iteration's render and
// this iteration's ticks.
std::uint64_t g_flushWin[kDsiPhCount];
std::uint64_t g_accSlow[kDsiPhCount];
std::uint64_t g_accFast[kDsiPhCount];
int g_slowFrames = 0, g_slowTickFrames = 0, g_fastFrames = 0, g_fastTickFrames = 0;
std::uint64_t g_slowLateUs = 0, g_fastLateUs = 0;
struct WorstFrame
{
	long workUs;
	long lateUs;
	std::uint32_t ccLoads, ccUs; // code cache modules read in the frame, and how long that took
	std::uint16_t us[kDsiPhCount];
};
// Code cache reads (DSI_CODE_CACHE) by late and on-time frames, and the
// totals at the last flush.
std::uint32_t g_ccLoadsAt = 0, g_ccUsAt = 0;
std::uint64_t g_slowCcLoads = 0, g_slowCcUs = 0, g_fastCcLoads = 0, g_fastCcUs = 0;
constexpr int kWorstFrames = 6;
WorstFrame g_worst[kWorstFrames];
int g_worstCount = 0;
#endif
float g_lastYaw = 0.0f, g_lastPitch = 0.0f;

inline std::uint64_t now() { return systemCounterGetTicks(); }

inline void charge(std::uint64_t t)
{
	g_frame[g_current] += t - g_since;
#if defined(DSI_EMU_TEST)
	g_flushWin[g_current] += t - g_since;
#endif
	g_since = t;
}

const char *const kNames[kDsiPhCount] = {"other", "tick", "world", "ents", "render", "sky", "mesh", "terrain0",
	"entities", "particles", "terrain1", "weather", "clouds", "hand", "hud", "bottom", "swap", "world3d", "visibility", "screen", "pick", "framegen", "frustum", "window", "camera", "select", "rpre", "rpost", "struct"};

inline unsigned toUs(std::uint64_t ticks, int frames)
{
	// BUS_CLOCK / 64 ticks a second. One 64-bit division: floor(floor(a / b)
	// / c) is floor(a / (b * c)) for positive integers.
	return static_cast<unsigned>(ticks * 64u * 1000000u /
		(static_cast<std::uint64_t>(BUS_CLOCK) * static_cast<unsigned>(frames)));
}

// " name=value" at line + n, what snprintf(line + n, ..., " %s=%u") wrote,
// without vfprintf: 58 of them every 600 frames, in the frame that also
// formats and writes the report (the callers leave 24 bytes for each: names
// are at most 10 characters, values 10 digits).
inline int appendNameValue(char *line, int n, const char *name, unsigned value)
{
	char digits[10];
	int d = 0;
	do
	{
		digits[d++] = static_cast<char>('0' + value % 10u);
		value /= 10u;
	} while (value != 0u);
	line[n++] = ' ';
	while (*name != 0)
		line[n++] = *name++;
	line[n++] = '=';
	while (d > 0)
		line[n++] = digits[--d];
	line[n] = 0;
	return n;
}
}

#if defined(DSI_SAMPLE_BY_PHASE)
// The phase the sampling profiler tags its samples with (DsiSampleProfiler.cpp).
extern "C" volatile int g_dsiSamplePhase;
volatile int g_dsiSamplePhase = kDsiPhOther;
#endif

void dsiPhaseEnter(int phase, int &saved)
{
	charge(now());
	saved = g_current;
	g_current = phase;
#if defined(DSI_SAMPLE_BY_PHASE)
	g_dsiSamplePhase = phase;
#endif
}

void dsiPhaseLeave(int saved)
{
	charge(now());
	g_current = saved;
#if defined(DSI_SAMPLE_BY_PHASE)
	g_dsiSamplePhase = saved;
#endif
}

#if defined(DSI_EMU_TEST)
void dsiPhaseFlushPoint(bool missed, long workUs, long lateUs)
{
	charge(now());
	const bool ticked = g_flushWin[kDsiPhTick] + g_flushWin[kDsiPhTickWorld] + g_flushWin[kDsiPhTickEntities] != 0;
	std::uint32_t ccLoads = 0, ccUs = 0;
#if defined(DSI_CODE_CACHE)
	{
		std::uint32_t loads = 0, us = 0;
		DsiCodeCache::emuLoadTotals(loads, us);
		ccLoads = loads - g_ccLoadsAt;
		ccUs = us - g_ccUsAt;
		g_ccLoadsAt = loads;
		g_ccUsAt = us;
	}
#endif
	(missed ? g_slowCcLoads : g_fastCcLoads) += ccLoads;
	(missed ? g_slowCcUs : g_fastCcUs) += ccUs;
	std::uint64_t *split = missed ? g_accSlow : g_accFast;
	for (int p = 0; p < kDsiPhCount; ++p)
		split[p] += g_flushWin[p];
	if (missed)
	{
		++g_slowFrames;
		g_slowTickFrames += ticked ? 1 : 0;
		g_slowLateUs += static_cast<std::uint64_t>(lateUs);
		// One of the worst late frames of the window: kept phase by phase.
		int at = g_worstCount < kWorstFrames ? g_worstCount++ : -1;
		if (at < 0)
		{
			int least = 0;
			for (int i = 1; i < kWorstFrames; ++i)
				if (g_worst[i].workUs + g_worst[i].lateUs < g_worst[least].workUs + g_worst[least].lateUs)
					least = i;
			if (g_worst[least].workUs + g_worst[least].lateUs < workUs + lateUs)
				at = least;
		}
		if (at >= 0)
		{
			g_worst[at].workUs = workUs;
			g_worst[at].lateUs = lateUs;
			g_worst[at].ccLoads = ccLoads;
			g_worst[at].ccUs = ccUs;
			for (int p = 0; p < kDsiPhCount; ++p)
			{
				const unsigned us = toUs(g_flushWin[p], 1);
				g_worst[at].us[p] = static_cast<std::uint16_t>(us > 65535u ? 65535u : us);
			}
		}
	}
	else
	{
		++g_fastFrames;
		g_fastTickFrames += ticked ? 1 : 0;
		g_fastLateUs += static_cast<std::uint64_t>(lateUs);
	}
	for (int p = 0; p < kDsiPhCount; ++p)
		g_flushWin[p] = 0;
}
#endif

void dsiGxDmaReportFrame(); // RenderAPI_DSI.cpp

void dsiPhaseFrameEnd()
{
	dsiGxDmaReportFrame();
	DSI_SLOW_CPU_START();
	const std::uint64_t t = now();
	charge(t);
	const std::uint64_t frameTicks = g_frameStart != 0 ? t - g_frameStart : 0;
	if (frameTicks > g_worstFrame)
		g_worstFrame = frameTicks;
	g_frameStart = t;
	bool turning = false;
	if (Minecraft *mc = Minecraft::getMinecraft())
		if (EntityLiving *v = mc->renderViewEntity)
		{
			turning = v->rotationYaw != g_lastYaw || v->rotationPitch != g_lastPitch;
			g_lastYaw = v->rotationYaw;
			g_lastPitch = v->rotationPitch;
		}
	std::uint64_t *into = turning ? g_accTurn : g_acc;
	for (int p = 0; p < kDsiPhCount; ++p)
	{
		into[p] += g_frame[p];
		g_frame[p] = 0;
	}
	if (turning)
		++g_turnFrames;
	if (++g_frames < 600)
		return;

	// Still frames and turning frames, each its own average.
	for (int pass = 0; pass < 2; ++pass)
	{
		const std::uint64_t *acc = pass == 0 ? g_acc : g_accTurn;
		const int frames = pass == 0 ? g_frames - g_turnFrames : g_turnFrames;
		if (frames <= 0)
			continue;
		char line[448];
		line[0] = 0;
		int n = 0;
		std::uint64_t total = 0;
		for (int p = 0; p < kDsiPhCount; ++p)
		{
			total += acc[p];
			const unsigned us = toUs(acc[p], frames);
			if (us != 0 && n < static_cast<int>(sizeof(line)) - 24)
				n = appendNameValue(line, n, kNames[p], us);
		}
		if (pass == 0)
			MC_LOG_INFO("dsi.perf", "phases us/frame (still, %d frames):%s | total=%u worst=%u\n", frames, line,
				toUs(total, frames), toUs(g_worstFrame, 1));
		else
			MC_LOG_INFO("dsi.perf", "phases us/frame (camera turning, %d frames):%s | total=%u\n", frames, line,
				toUs(total, frames));
	}
#if defined(DSI_EMU_TEST)
	MC_LOG_INFO("dsi.perf", "emu ab=%d (the window above)\n", g_emuAb);
	g_emuAb = (g_emuAb + 1) & 3;
#endif

#if defined(DSI_EMU_TEST)
	for (int pass = 0; pass < 2; ++pass)
	{
		const std::uint64_t *acc = pass == 0 ? g_accSlow : g_accFast;
		const int frames = pass == 0 ? g_slowFrames : g_fastFrames;
		if (frames <= 0)
			continue;
		char line[448];
		line[0] = 0;
		int n = 0;
		std::uint64_t total = 0;
		for (int p = 0; p < kDsiPhCount; ++p)
		{
			total += acc[p];
			const unsigned us = toUs(acc[p], frames);
			if (us != 0 && n < static_cast<int>(sizeof(line)) - 24)
				n = appendNameValue(line, n, kNames[p], us);
		}
		MC_LOG_INFO("dsi.perf", "phases %s (%d frames, %d with a tick, started late %uus, code reads %u taking %uus):%s | total=%u\n", pass == 0 ? "late" : "ontime",
			frames, pass == 0 ? g_slowTickFrames : g_fastTickFrames,
			static_cast<unsigned>((pass == 0 ? g_slowLateUs : g_fastLateUs) / static_cast<unsigned>(frames)),
			static_cast<unsigned>(pass == 0 ? g_slowCcLoads : g_fastCcLoads), static_cast<unsigned>(pass == 0 ? g_slowCcUs : g_fastCcUs),
			line, toUs(total, frames));
	}
	// The worst late frames, their six largest phases each (the slack and
	// vblank wait after the flush left out: they come after the deadline).
	for (int i = 0; i < g_worstCount; ++i)
	{
		const WorstFrame &w = g_worst[i];
		char line[200];
		int n = 0;
		bool used[kDsiPhCount] = {};
		used[kDsiPhSwap] = true;
		for (int k = 0; k < 6; ++k)
		{
			int best = -1;
			for (int p = 0; p < kDsiPhCount; ++p)
				if (!used[p] && (best < 0 || w.us[p] > w.us[best]))
					best = p;
			if (best < 0 || w.us[best] == 0)
				break;
			used[best] = true;
			n += snprintf(line + n, sizeof(line) - n, " %s=%u", kNames[best], static_cast<unsigned>(w.us[best]));
		}
		line[n] = 0;
		MC_LOG_INFO("dsi.perf", "late frame work=%ldus started late %ldus code reads %lu (%luus):%s\n", w.workUs, w.lateUs,
			static_cast<unsigned long>(w.ccLoads), static_cast<unsigned long>(w.ccUs), line);
	}
	g_worstCount = 0;
	dsiEmuRttiReport(g_frames);
	for (int p = 0; p < kDsiPhCount; ++p)
		g_accSlow[p] = g_accFast[p] = 0;
	g_slowFrames = g_slowTickFrames = g_fastFrames = g_fastTickFrames = 0;
	g_slowLateUs = g_fastLateUs = 0;
	g_slowCcLoads = g_slowCcUs = g_fastCcLoads = g_fastCcUs = 0;
#endif
#if defined(DSI_NTR_BUILD)
	// The allocator's own counts without mallinfo()'s walk of every chunk
	// (~3 ms on the plain DS, in this one frame every 600): bytes in use as
	// the allocator wrappers keep them, the heap's extent, the rest free.
	const unsigned heapInUse = static_cast<unsigned>(dsiGetHeapInUseFast());
	const unsigned heapArena = static_cast<unsigned>(dsiGetHeapCommitted());
	const unsigned heapFree = heapArena > heapInUse ? heapArena - heapInUse : 0u;
#else
	struct mallinfo mi = mallinfo();
	const unsigned heapInUse = static_cast<unsigned>(mi.uordblks);
	const unsigned heapArena = static_cast<unsigned>(mi.arena);
	const unsigned heapFree = static_cast<unsigned>(mi.fordblks);
#endif
	MC_LOG_INFO("dsi.perf", "mesh: rebuilds skipped (inputs unchanged)=%u, slab kept=%u refilled=%u, vis kept=%u, transl-only=%u, depth memo=%u/%d frames, "
		"light marks=%u (+%u unchanged, skipped) | heap inUse=%uKB free=%uKB arena=%uKB\n",
		g_dsiBuildsSkipped, g_slabReuses, g_slabRefills, g_dsiOpacityKept, g_dsiFluidOnlyBuilds, g_dsiDepthMemoHits, g_frames,
		g_dsiLightMarks, g_dsiLightMarksSkipped, heapInUse / 1024u, heapFree / 1024u, heapArena / 1024u);
	g_dsiBuildsSkipped = g_slabReuses = g_slabRefills = g_dsiOpacityKept = g_dsiDepthMemoHits = 0;
	g_dsiLightMarks = g_dsiLightMarksSkipped = 0;
#if defined(DSI_CODE_CACHE)
	DsiCodeCache::logStats();
#endif

	for (int p = 0; p < kDsiPhCount; ++p)
		g_acc[p] = g_accTurn[p] = 0;
	g_worstFrame = 0;
	g_frames = g_turnFrames = 0;
}
#endif
