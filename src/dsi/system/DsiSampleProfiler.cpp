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

// DsiSampleProfilerIrq.s: the registered handler; calls dsiSampleIrq() with a
// pointer to the interrupted code's own lr.
extern "C" void dsiSampleIrqEntry();
extern "C" void dsiSampleIrq(const std::uint32_t *interruptedLr);

// Ends of the two blocks of leaf helpers the compiler calls into: libgcc's
// integer division and soft-float routines, and the memcpy/memset family. A
// sample inside one is charged to the caller as well (lr), so "2% __mulsf3"
// says who multiplies.
extern "C" void __aeabi_uidiv();
extern "C" void __aeabi_fmul();
extern "C" void __aeabi_fdiv();
extern "C" void __aeabi_f2iz();
extern "C" void __aeabi_cfcmple();
extern "C" void __aeabi_memset();

namespace
{
constexpr int kTimer = 3; // 2 is libnds' system counter; 0, 1 and 3 are unused
constexpr unsigned kBucketShift = 7;  // 128-byte buckets: most functions land in a handful
constexpr unsigned kPcBuckets = 4096; // power of two
constexpr unsigned kCallerBuckets = 1024;
constexpr unsigned kProbe = 8;
constexpr int kPcLines = 100;
constexpr int kCallerLines = 40;

struct Table
{
	std::uint32_t key[kPcBuckets]; // address >> shift, + 1; 0 = empty
	std::uint16_t count[kPcBuckets];
};

Table g_pc;
std::uint32_t g_callerKey[kCallerBuckets]; // caller address >> 5, + 1
std::uint16_t g_callerCount[kCallerBuckets];
volatile std::uint32_t g_samples = 0;
volatile std::uint32_t g_dropped = 0;
volatile std::uint32_t g_helperSamples = 0;
std::uint32_t g_helperLo = 0, g_helperHi = 0;
std::uint32_t g_memLo = 0, g_memHi = 0;
bool g_started = false;

inline bool insert(std::uint32_t *keys, std::uint16_t *counts, unsigned size, std::uint32_t key)
{
	std::uint32_t slot = (key * 2654435761u) >> 20;
	for (unsigned i = 0; i < kProbe; ++i)
	{
		slot &= size - 1u;
		const std::uint32_t k = keys[slot];
		if (k == key)
		{
			if (counts[slot] != 0xffffu)
				++counts[slot];
			return true;
		}
		if (k == 0u)
		{
			keys[slot] = key;
			counts[slot] = 1;
			return true;
		}
		++slot;
	}
	return false;
}

void report(const std::uint32_t *srcKeys, const std::uint16_t *srcCounts, unsigned size, int lines,
	unsigned shift, const char *tag)
{
	static std::uint32_t keys[kPcBuckets];
	static std::uint16_t counts[kPcBuckets];
	std::memcpy(keys, srcKeys, size * sizeof(std::uint32_t));
	std::memcpy(counts, srcCounts, size * sizeof(std::uint16_t));
	for (int line = 0; line < lines; ++line)
	{
		unsigned best = size;
		for (unsigned i = 0; i < size; ++i)
			if (keys[i] != 0u && (best == size || counts[i] > counts[best]))
				best = i;
		if (best == size || counts[best] < 2)
			break;
		MC_LOG_INFO("dsi", "%s %08lx %u\n", tag, (unsigned long)((keys[best] - 1u) << shift), (unsigned)counts[best]);
		keys[best] = 0;
	}
}
} // namespace

extern "C" void dsiSampleIrq(const std::uint32_t *interruptedLr)
{
	const std::uint32_t pc = *reinterpret_cast<volatile std::uint32_t *>(__sp_irq - 4) - 4u;
	++g_samples;
	if (!insert(g_pc.key, g_pc.count, kPcBuckets, (pc >> kBucketShift) + 1u))
		++g_dropped;
	if ((pc >= g_helperLo && pc < g_helperHi) || (pc >= g_memLo && pc < g_memHi))
	{
		++g_helperSamples;
		const std::uint32_t caller = *interruptedLr & ~1u;
		insert(g_callerKey, g_callerCount, kCallerBuckets, (caller >> 5) + 1u);
	}
}

void dsiSampleProfilerTick()
{
	if (!g_started)
	{
		const std::uint32_t helpers[] = {
			reinterpret_cast<std::uint32_t>(&__aeabi_uidiv), reinterpret_cast<std::uint32_t>(&__aeabi_fmul),
			reinterpret_cast<std::uint32_t>(&__aeabi_fdiv), reinterpret_cast<std::uint32_t>(&__aeabi_f2iz),
			reinterpret_cast<std::uint32_t>(&__aeabi_cfcmple)};
		g_helperLo = 0xffffffffu;
		for (std::uint32_t a : helpers)
		{
			a &= ~1u;
			if (a < g_helperLo) g_helperLo = a;
			if (a + 0x200u > g_helperHi) g_helperHi = a + 0x200u;
		}
		const std::uint32_t memA = reinterpret_cast<std::uint32_t>(&__aeabi_memset) & ~1u;
		const std::uint32_t memB = reinterpret_cast<std::uint32_t>(&std::memcpy) & ~1u;
		g_memLo = memA < memB ? memA : memB;
		g_memHi = (memA < memB ? memB : memA) + 0x100u;
		std::memset(&g_pc, 0, sizeof(g_pc));
		std::memset(g_callerKey, 0, sizeof(g_callerKey));
		std::memset(g_callerCount, 0, sizeof(g_callerCount));
		timerStart(kTimer, ClockDivider_64, TIMER_FREQ_64(1000), dsiSampleIrqEntry);
		g_started = true;
		MC_LOG_INFO("dsi", "sample profiler on: 1000 Hz, %u-byte buckets, helpers %08lx-%08lx mem %08lx-%08lx\n",
			1u << kBucketShift, (unsigned long)g_helperLo, (unsigned long)g_helperHi,
			(unsigned long)g_memLo, (unsigned long)g_memHi);
		return;
	}

	// Snapshot and reset with the timer IRQ masked, so no sample lands halfway.
	static Table pcCopy;
	static std::uint32_t callerKey[kCallerBuckets];
	static std::uint16_t callerCount[kCallerBuckets];
	irqDisable(IRQ_TIMER(kTimer));
	std::memcpy(&pcCopy, &g_pc, sizeof(pcCopy));
	std::memcpy(callerKey, g_callerKey, sizeof(callerKey));
	std::memcpy(callerCount, g_callerCount, sizeof(callerCount));
	const std::uint32_t samples = g_samples, dropped = g_dropped, helperSamples = g_helperSamples;
	std::memset(&g_pc, 0, sizeof(g_pc));
	std::memset(g_callerKey, 0, sizeof(g_callerKey));
	std::memset(g_callerCount, 0, sizeof(g_callerCount));
	g_samples = 0;
	g_dropped = 0;
	g_helperSamples = 0;
	irqEnable(IRQ_TIMER(kTimer));

	MC_LOG_INFO("dsi", "sampleprof2 samples=%lu dropped=%lu helpers=%lu\n", (unsigned long)samples,
		(unsigned long)dropped, (unsigned long)helperSamples);
	report(pcCopy.key, pcCopy.count, kPcBuckets, kPcLines, kBucketShift, "sp");
	report(callerKey, callerCount, kCallerBuckets, kCallerLines, 5, "sc");
}

#endif // DSI_SAMPLE_PROFILER
#endif // DSI_PLATFORM
