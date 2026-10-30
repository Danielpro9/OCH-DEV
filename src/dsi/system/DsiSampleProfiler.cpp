#ifdef DSI_PLATFORM

#include "dsi/system/DsiSampleProfiler.h"

#if DSI_SAMPLE_PROFILER

#include <nds.h>

#include <cstdint>
#include <cstring>

#include "platform/Log.h"

// Top of the IRQ-mode stack (BlocksDS linker script). The BIOS IRQ stub pushes
// {r0-r3, r12, lr} there before jumping to libnds' dispatcher, and libnds does
// not nest interrupts (it clears IME around a handler), so the interrupted
// instruction's lr + 4 is always the word right below this address.
extern "C" char __sp_irq[];

namespace
{
constexpr int kTimer = 3; // 2 is libnds' system counter; 0, 1 and 3 are unused
constexpr unsigned kBuckets = 2048; // power of two
constexpr unsigned kProbe = 8;
constexpr int kReportLines = 40;

std::uint32_t g_key[kBuckets];   // bucket address (pc >> 5) + 1, 0 = empty
std::uint16_t g_count[kBuckets];
volatile std::uint32_t g_samples = 0;
volatile std::uint32_t g_dropped = 0;
bool g_started = false;

void sampleIrq()
{
	const std::uint32_t lr = *reinterpret_cast<volatile std::uint32_t *>(__sp_irq - 4);
	const std::uint32_t key = ((lr - 4u) >> 5) + 1u;
	std::uint32_t slot = (key * 2654435761u) >> 21; // top 11 bits
	for (unsigned i = 0; i < kProbe; ++i, slot = (slot + 1u) & (kBuckets - 1u))
	{
		const std::uint32_t k = g_key[slot];
		if (k == key)
		{
			if (g_count[slot] != 0xffffu)
				++g_count[slot];
			++g_samples;
			return;
		}
		if (k == 0u)
		{
			g_key[slot] = key;
			g_count[slot] = 1;
			++g_samples;
			return;
		}
	}
	++g_dropped;
}
} // namespace

void dsiSampleProfilerTick()
{
	if (!g_started)
	{
		std::memset(g_key, 0, sizeof(g_key));
		std::memset(g_count, 0, sizeof(g_count));
		g_samples = 0;
		g_dropped = 0;
		timerStart(kTimer, ClockDivider_64, TIMER_FREQ_64(1000), sampleIrq);
		g_started = true;
		MC_LOG_INFO("dsi", "sample profiler on: 1000 Hz, 32-byte buckets\n");
		return;
	}

	// Snapshot and reset with the timer IRQ masked, so no sample lands halfway.
	irqDisable(IRQ_TIMER(kTimer));
	static std::uint32_t keys[kBuckets];
	static std::uint16_t counts[kBuckets];
	std::memcpy(keys, g_key, sizeof(keys));
	std::memcpy(counts, g_count, sizeof(counts));
	const std::uint32_t samples = g_samples;
	const std::uint32_t dropped = g_dropped;
	std::memset(g_key, 0, sizeof(g_key));
	std::memset(g_count, 0, sizeof(g_count));
	g_samples = 0;
	g_dropped = 0;
	irqEnable(IRQ_TIMER(kTimer));

	MC_LOG_INFO("dsi", "sampleprof samples=%lu dropped=%lu\n", (unsigned long)samples, (unsigned long)dropped);
	// The hottest buckets, one selection pass each (40 x 2048: a few ms, once
	// every 30 s).
	for (int line = 0; line < kReportLines; ++line)
	{
		unsigned best = kBuckets;
		for (unsigned i = 0; i < kBuckets; ++i)
			if (keys[i] != 0u && (best == kBuckets || counts[i] > counts[best]))
				best = i;
		if (best == kBuckets || counts[best] == 0)
			break;
		MC_LOG_INFO("dsi", "sampleprof %08lx %u\n", (unsigned long)((keys[best] - 1u) << 5), (unsigned)counts[best]);
		keys[best] = 0;
	}
}

#endif // DSI_SAMPLE_PROFILER
#endif // DSI_PLATFORM
