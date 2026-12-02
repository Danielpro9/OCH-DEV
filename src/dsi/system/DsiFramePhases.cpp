#include "dsi/system/DsiFramePhases.h"

#include <cstdint>
#include <malloc.h>
#include <nds.h>

#include "platform/Log.h"

unsigned g_dsiLightMarksSkipped = 0;
unsigned g_dsiLightMarks = 0;

// Other files' counters this line reports (and clears).
extern unsigned g_slabReuses, g_slabRefills;  // DsiGreedyMesh.cpp
extern unsigned g_dsiOpacityKept;             // WorldRendererDsi.cpp
extern unsigned g_dsiFluidOnlyBuilds;         // WorldRendererDsi.cpp
extern unsigned g_dsiDepthMemoHits;           // RenderGlobalDsi.cpp
extern unsigned g_dsiBuildsSkipped;          // WorldRendererDsi.cpp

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
std::uint64_t g_worstFrame = 0;
int g_frames = 0;

inline std::uint64_t now() { return systemCounterGetTicks(); }

inline void charge(std::uint64_t t)
{
	g_acc[g_current] += t - g_since;
	g_since = t;
}

const char *const kNames[kDsiPhCount] = {"other", "tick", "world", "ents", "render", "sky", "mesh", "terrain0",
	"entities", "particles", "terrain1", "weather", "clouds", "hand", "hud", "bottom", "swap", "world3d", "visibility", "screen"};

inline unsigned toUs(std::uint64_t ticks, int frames)
{
	// BUS_CLOCK / 64 ticks a second.
	return static_cast<unsigned>(ticks * 64u * 1000000u / BUS_CLOCK / static_cast<unsigned>(frames));
}
}

void dsiPhaseEnter(int phase, int &saved)
{
	charge(now());
	saved = g_current;
	g_current = phase;
}

void dsiPhaseLeave(int saved)
{
	charge(now());
	g_current = saved;
}

void dsiPhaseFrameEnd()
{
	DSI_SLOW_CPU_START();
	const std::uint64_t t = now();
	charge(t);
	if (g_frameStart != 0 && t - g_frameStart > g_worstFrame)
		g_worstFrame = t - g_frameStart;
	g_frameStart = t;
	if (++g_frames < 600)
		return;

	char line[384];
	int n = 0;
	std::uint64_t total = 0;
	for (int p = 0; p < kDsiPhCount; ++p)
	{
		total += g_acc[p];
		const unsigned us = toUs(g_acc[p], g_frames);
		if (us != 0 && n < static_cast<int>(sizeof(line)) - 24)
			n += snprintf(line + n, sizeof(line) - n, " %s=%u", kNames[p], us);
	}
	MC_LOG_INFO("dsi.perf", "phases us/frame:%s | total=%u worst=%u\n", line, toUs(total, g_frames),
		toUs(g_worstFrame, 1));

	struct mallinfo mi = mallinfo();
	MC_LOG_INFO("dsi.perf", "mesh: rebuilds skipped (inputs unchanged)=%u, slab kept=%u refilled=%u, vis kept=%u, transl-only=%u, depth memo=%u/%d frames, "
		"light marks=%u (+%u unchanged, skipped) | heap inUse=%uKB free=%uKB arena=%uKB\n",
		g_dsiBuildsSkipped, g_slabReuses, g_slabRefills, g_dsiOpacityKept, g_dsiFluidOnlyBuilds, g_dsiDepthMemoHits, g_frames,
		g_dsiLightMarks, g_dsiLightMarksSkipped, static_cast<unsigned>(mi.uordblks / 1024),
		static_cast<unsigned>(mi.fordblks / 1024), static_cast<unsigned>(mi.arena / 1024));
	g_dsiBuildsSkipped = g_slabReuses = g_slabRefills = g_dsiOpacityKept = g_dsiDepthMemoHits = 0;
	g_dsiLightMarks = g_dsiLightMarksSkipped = 0;

	for (int p = 0; p < kDsiPhCount; ++p)
		g_acc[p] = 0;
	g_worstFrame = 0;
	g_frames = 0;
}
#endif
