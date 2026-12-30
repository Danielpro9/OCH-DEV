// Plain DS code cache: most of the game's code stays in the .nds and is copied
// into RAM the first time it runs. See scripts/ds_codecache.pl for how the
// program is split and DsiCodeCacheMiss.s for the stubs' miss path.
//
// The arena holds the modules that are in RAM. A module is loaded whole (the
// functions next to each other in one LTO partition, ~4 KB), relocated to
// where it landed, given its exception index entries, and the stub of the
// function that was called is pointed at it. When the arena has no room,
// modules are dropped clock-wise: one whose stubs were used since the hand last
// passed gets another round (its stubs are unhooked, so the next call through
// them marks it used again); one that was not used is dropped. A module with
// any word of the stack pointing into it (it is running, or will be returned
// to) is never dropped.
#include "DsiCodeCache.h"

#if defined(DSI_CODE_CACHE)

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>

#include <nds.h>
#include <fat.h>
extern "C" {
#include <nds/arm9/card.h>   // declared without C linkage
}
#include <nds/arm9/dldi.h>
#include <nds/arm9/peripherals/slot2.h>

#include "dsi/DsiEarlyInit.h"
#include "platform/Log.h"
#include "platform/PlatformCompat.h"

// The arena comes out of the heap. Same 12-minute emulator flight (up to
// frame 19746, the play-time functions packed together and 24 KB of the most
// called ones resident): 192 KB 587 loads (974 ms of card reads), 176 KB 827
// (1361 ms), 160 KB 1315 (2171 ms); the layout before, at 192 KB, 6554
// (11376 ms). Seven minutes of walking with structures generating (emulator
// SW_W15A / SW_A240): 176 KB 2892 loads (4582 ms), 240 KB 869 (1408 ms), slow
// structure pieces 185 -> 152, worst frame 75 -> 61 ms; 240 KB it is, 64 KB
// of heap for a third of the card reads.
#ifndef DSI_CC_ARENA_KB
#define DSI_CC_ARENA_KB 240
#endif
// With a RAM expansion pak in slot 2 the modules are copied from there (RAM to
// RAM, no card access): reloading one is cheap, so the arena can be smaller.
#ifndef DSI_CC_ARENA_SLOT2_KB
#define DSI_CC_ARENA_SLOT2_KB 128
#endif

extern "C" {
// The stubs every reference to a cold function points at: 8 bytes each, in
// .data from g_ccStubs to __cc_stubs_end (ld/ds_arm9_cc.ld reserves as many as
// the plan step counted cold functions, cc_stubs.ld). ds_codecache.pl writes
// every stub's first form into the program (to the miss handler, or straight
// to resident code), so they work from the first instruction on, global
// constructors included.
extern std::uint32_t g_ccStubs[];
extern char __cc_stubs_end[];
// Written by ds_codecache.pl into the ELF (build) and the .nds (append).
__attribute__((used)) volatile std::uint32_t g_ccBuildId = 0xffffffffu;
__attribute__((used)) volatile std::uint32_t g_ccStubCount = 0xffffffffu;
__attribute__((used)) volatile std::uint32_t g_ccRomOffset = 0xffffffffu;

void __cc_miss();
#if defined(DSI_CC_PROFILE)
// Which phases (bit per phase) called into each module; read by the debugger.
__attribute__((used)) std::uint8_t *volatile g_ccUse = nullptr;
__attribute__((used)) volatile std::uint32_t g_ccPhase = 0;
// Play is cut into intervals (setPhase(2) again starts the next one): in how
// many of them each module ran.
__attribute__((used)) std::uint16_t *volatile g_ccIntervals = nullptr;
__attribute__((used)) volatile std::uint32_t g_ccInterval = 0;
std::uint16_t *g_ccLastInterval = nullptr;
#endif
std::uint32_t dsiCodeCacheResolve(std::uint32_t *stub);
typedef std::uint32_t _Unwind_Ptr_cc;
_Unwind_Ptr_cc __gnu_Unwind_Find_exidx(_Unwind_Ptr_cc pc, int *nrec);
extern const char __exidx_start[];
extern const char __exidx_end[];
extern char __sp_usr[];
}

namespace
{
constexpr std::uint32_t kMagic = 0x3143434fu;
constexpr std::uint32_t kVersion = 1;
constexpr std::uint32_t kStubResident = 0x80000000u;
constexpr std::uint32_t kInsMovIpPc = 0xe1a0c00fu;
constexpr std::uint32_t kInsLdrPcPc = 0xe51ff004u;
enum : std::uint32_t { kThumbBl = 0, kArmBranch = 1, kAbsIn = 2 };

struct Header
{
	std::uint32_t magic, version, buildId, modules, stubs, coldBase;
	std::uint32_t moduleTable, stubTable, dataOffset, totalSize, biggest;
	std::uint32_t offsetBits;   // a stub map word: module << offsetBits | offset | thumb
	std::uint32_t reserved[4];
};

struct Module
{
	std::uint32_t link;      // image start, from the cold code's base
	std::uint32_t blobOffset;
	std::uint32_t code;      // image bytes (a multiple of 4)
	std::uint16_t fixups, eh, stubFirst, stubCount;
};
static_assert(sizeof(Module) == 20, "matches ds_codecache.pl MODULE_RECORD");

struct Loaded
{
	std::uint32_t addr;      // 0: not in RAM
	std::uint32_t bytes;     // code + exception index
	bool used;
	std::uint8_t windowLoads; // reads since the last logStats() (saturates), in the padding
};

bool g_ready = false;
bool g_failed = false;
volatile bool g_busy = false;
int g_fd = -1;
char g_path[192];
Header g_head;
Module *g_mods = nullptr;
Loaded *g_state = nullptr;
std::uint32_t *g_stubMap = nullptr;
std::uint32_t g_blobBase = 0;
std::uint8_t *g_arena = nullptr;
std::uint32_t g_arenaBytes = 0;
// The modules in RAM, by address.
std::uint16_t *g_order = nullptr;
std::uint32_t g_orderCount = 0;
std::uint32_t g_hand = 0;
std::uintptr_t g_stackTop = 0;
// Statistics.
std::uint32_t g_loads = 0, g_loadBytes = 0, g_loadMicros = 0, g_drops = 0, g_softMisses = 0, g_peakBytes = 0;
std::uint32_t g_inUse = 0;

__attribute__((noinline, target("arm"))) void invalidateInstructionCache()
{
	asm volatile("mcr p15, 0, %0, c7, c5, 0" : : "r"(0) : "memory");
}

__attribute__((noinline, target("arm"))) void invalidateInstructionLine(const void *p)
{
	asm volatile("mcr p15, 0, %0, c7, c5, 1" : : "r"(p) : "memory");
}

void writeStub(std::uint32_t index, std::uint32_t first, std::uint32_t second)
{
	std::uint32_t *s = g_ccStubs + 2 * index;
	s[0] = first;
	s[1] = second;
	DC_FlushRange(s, 8);
	invalidateInstructionLine(s);
}

void hookStub(std::uint32_t index, std::uint32_t target)
{
	writeStub(index, kInsLdrPcPc, target);
}

void unhookStub(std::uint32_t index)
{
	// b __cc_miss, from the stub's second word.
	const std::uint32_t at = reinterpret_cast<std::uint32_t>(g_ccStubs + 2 * index + 1);
	const std::uint32_t miss = reinterpret_cast<std::uint32_t>(&__cc_miss);
	const std::uint32_t b = 0xea000000u | (((miss - (at + 8)) >> 2) & 0x00ffffffu);
	writeStub(index, kInsMovIpPc, b);
}

[[noreturn]] void fail(const char *what, bool reading = true)
{
	g_failed = true;
	MC_LOG_ERROR("dsi", "code cache: %s\n", what);
	consoleDemoInit();
	if (reading)
		printf("\n OptiCraft could not read its\n code from the ROM file:\n\n %s\n\n %s\n", g_path, what);
	else
		printf("\n OptiCraft stopped: an error in\n the game, not in the card.\n\n %s\n", what);
	for (;;)
		swiWaitForVBlank();
}

// No SD card (an emulator without a DLDI image): the ROM is read through the
// cartridge itself, as NitroFS does then (DsiEarlyStorage.cpp). Never with a
// card up: on a flashcart a cartridge command reads the cart's own firmware.
bool g_cart = false;

bool cartRead(std::uint32_t offset, void *dst, std::uint32_t bytes)
{
	if (dldiGetMode() == DLDI_MODE_ARM7)
		return cardReadArm7(dst, offset, bytes, __NDSHeader->cardControl13);
	sysSetCardOwner(BUS_OWNER_ARM9);
	cardRead(dst, offset, bytes, __NDSHeader->cardControl13);
	return true;
}

// The blob in a slot-2 RAM pak (DS and DS Lite), once it has been copied there.
const std::uint8_t *g_slot2 = nullptr;
std::uint32_t g_slot2Bytes = 0;

bool readAt(std::uint32_t offset, void *dst, std::uint32_t bytes)
{
	if (g_slot2 != nullptr)
	{
		if (offset > g_head.totalSize || bytes > g_head.totalSize - offset)
			return false;
		std::memcpy(dst, g_slot2 + offset, bytes);
		return true;
	}
	if (g_cart)
		return cartRead(g_blobBase + offset, dst, bytes);
	if (lseek(g_fd, static_cast<off_t>(g_blobBase + offset), SEEK_SET) < 0)
		return false;
	std::uint8_t *p = static_cast<std::uint8_t *>(dst);
	while (bytes != 0)
	{
		const int n = read(g_fd, p, bytes);
		if (n <= 0)
			return false;
		p += n;
		bytes -= static_cast<std::uint32_t>(n);
	}
	return true;
}

// Our own .nds: the blob at g_ccRomOffset is the one this program was built with.
bool isOwnRom(const std::string &path)
{
	const int fd = open(path.c_str(), O_RDONLY);
	if (fd < 0)
		return false;
	Header h;
	const bool ok = lseek(fd, static_cast<off_t>(g_ccRomOffset), SEEK_SET) >= 0 &&
		read(fd, &h, sizeof(h)) == static_cast<int>(sizeof(h)) &&
		h.magic == kMagic && h.version == kVersion && h.buildId == g_ccBuildId;
	close(fd);
	return ok;
}

// A RAM expansion pak in slot 2 (the DS browser's, or a flashcart's RAM): the
// whole blob is copied there once, and modules are read from it from then on.
// Slot-2 RAM takes 16-bit writes only, so the copy goes through a bounce
// buffer in halfwords; it is checked before it is used.
void useSlot2Ram()
{
	if (isDSiMode() || !peripheralSlot2Init(SLOT2_PERIPHERAL_EXTRAM) ||
		!peripheralSlot2Open(SLOT2_PERIPHERAL_EXTRAM))
		return;
	volatile std::uint16_t *ram = peripheralSlot2RamStart();
	const std::uint32_t total = (g_head.totalSize + 1u) & ~1u;
	// Banked RAM: only bank 0 is used (counted as an equal share of the size).
	const std::uint32_t banks = peripheralSlot2RamBanks();
	const std::uint32_t window = peripheralSlot2RamSize() / (banks > 1 ? banks : 1u);
	if (ram == nullptr || window < total)
	{
		MC_LOG_INFO("dsi", "slot-2 RAM: %s, %u KB: too small for the code (%u KB)\n", peripheralSlot2GetName(),
			(unsigned)(window / 1024u), (unsigned)(total / 1024u));
		return;
	}
	if (banks > 1)
		peripheralSlot2RamSetBank(0);
	constexpr std::uint32_t kChunk = 16384;
	std::uint16_t *buf = static_cast<std::uint16_t *>(std::malloc(kChunk));
	if (buf == nullptr)
		return;
	bool ok = true;
	for (std::uint32_t off = 0; ok && off < total; off += kChunk)
	{
		const std::uint32_t n = total - off < kChunk ? total - off : kChunk;
		buf[n / 2u - 1u] = 0;
		ok = readAt(off, buf, off + n > g_head.totalSize ? g_head.totalSize - off : n);
		for (std::uint32_t i = 0; ok && i < n / 2u; ++i)
			ram[off / 2u + i] = buf[i];
		for (std::uint32_t i = 0; ok && i < n / 2u; ++i)
			ok = ram[off / 2u + i] == buf[i];
	}
	std::free(buf);
	if (!ok)
	{
		MC_LOG_WARN("dsi", "slot-2 RAM: %s: the copy did not read back, not used\n", peripheralSlot2GetName());
		return;
	}
	g_slot2 = reinterpret_cast<const std::uint8_t *>(const_cast<std::uint16_t *>(ram));
	g_slot2Bytes = total;
}

void init()
{
	if (g_failed)
		for (;;)
			swiWaitForVBlank();
	// The stack the scan covers: the main thread's, which starts at __sp_usr.
	g_stackTop = reinterpret_cast<std::uintptr_t>(__sp_usr);
	std::string path;
	if (g_ccRomOffset == 0xffffffffu)
		fail("the ROM carries no code blob");
	g_blobBase = g_ccRomOffset;
	if (dsiFindOwnRomFile(isOwnRom, path))
	{
		std::strncpy(g_path, path.c_str(), sizeof(g_path) - 1);
		g_fd = open(g_path, O_RDONLY);
		// FatFs keeps the file's cluster runs, so a seek does not walk the FAT.
		// More runs than 4 KB holds leaves a partial map that seeks must not
		// read: the file is opened again without one.
		if (g_fd >= 0 && fatInitLookupCache(g_fd, 4096) > 0)
		{
			close(g_fd);
			g_fd = open(g_path, O_RDONLY);
		}
		if (g_fd < 0)
			fail("could not open the .nds file");
	}
	else if (!dsiEnsureStorage())
	{
		std::strncpy(g_path, "cartridge", sizeof(g_path) - 1);
		g_cart = true;
	}
	else
		fail("the .nds file this program came from was not found");
	if (!readAt(0, &g_head, sizeof(g_head)) || g_head.magic != kMagic || g_head.version != kVersion ||
		g_head.buildId != g_ccBuildId)
		fail("bad code blob");
	if (g_head.stubs != g_ccStubCount ||
		g_head.stubs > static_cast<std::uint32_t>(__cc_stubs_end - reinterpret_cast<char *>(g_ccStubs)) / 8u)
		fail("stub count mismatch");
	useSlot2Ram();
	const std::uint32_t n = g_head.modules;
	g_mods = static_cast<Module *>(std::malloc(n * sizeof(Module)));
	g_state = static_cast<Loaded *>(std::calloc(n, sizeof(Loaded)));
	g_order = static_cast<std::uint16_t *>(std::malloc(n * sizeof(std::uint16_t)));
	g_stubMap = static_cast<std::uint32_t *>(std::malloc(g_head.stubs * 4));
	g_arenaBytes = (g_slot2 != nullptr ? DSI_CC_ARENA_SLOT2_KB : DSI_CC_ARENA_KB) * 1024u;
	g_arena = static_cast<std::uint8_t *>(std::malloc(g_arenaBytes));
#if defined(DSI_CC_PROFILE)
	g_ccUse = static_cast<std::uint8_t *>(std::calloc(n, 1));
	g_ccIntervals = static_cast<std::uint16_t *>(std::calloc(n, 2));
	g_ccLastInterval = static_cast<std::uint16_t *>(std::calloc(n, 2));
#endif
	if (g_mods == nullptr || g_state == nullptr || g_order == nullptr || g_stubMap == nullptr || g_arena == nullptr)
		fail("out of memory");
	// Thumb BL reaches 4 MB: code in the arena calls into ITCM (0x01ff0000).
	if (reinterpret_cast<std::uint32_t>(g_arena) + g_arenaBytes > 0x01ff0000u + 0x003f0000u)
		fail("the code arena is out of branch range");
	if (!readAt(g_head.moduleTable, g_mods, n * sizeof(Module)) ||
		!readAt(g_head.stubTable, g_stubMap, g_head.stubs * 4))
		fail("could not read the module table");
	g_ready = true;
	MC_LOG_INFO("dsi", "code cache: %u modules, %u stubs, arena %u KB at %p, read from %s%s\n",
		(unsigned)n, (unsigned)g_head.stubs, (unsigned)(g_arenaBytes / 1024u), g_arena, g_path,
		g_slot2 != nullptr ? " (copied to the slot-2 RAM pak)" : "");
	if (g_slot2 != nullptr)
		MC_LOG_INFO("dsi", "slot-2 RAM: %s, %u KB (%u KB used by the code cache)\n", peripheralSlot2GetName(),
			(unsigned)(peripheralSlot2RamSize() / 1024u), (unsigned)(g_slot2Bytes / 1024u));
}

// Index into g_order of the first module at or after addr.
std::uint32_t lowerBound(std::uint32_t addr)
{
	std::uint32_t lo = 0, hi = g_orderCount;
	while (lo < hi)
	{
		const std::uint32_t mid = (lo + hi) / 2;
		if (g_state[g_order[mid]].addr < addr)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo;
}

// The module in RAM that holds addr, or -1.
int moduleAt(std::uint32_t addr)
{
	const std::uint32_t i = lowerBound(addr + 1);
	if (i == 0)
		return -1;
	const std::uint16_t m = g_order[i - 1];
	return addr < g_state[m].addr + g_state[m].bytes ? m : -1;
}

// First fit: where `bytes` would go, or 0.
std::uint32_t findRoom(std::uint32_t bytes)
{
	std::uint32_t at = reinterpret_cast<std::uint32_t>(g_arena);
	const std::uint32_t end = at + g_arenaBytes;
	for (std::uint32_t i = 0; i <= g_orderCount; ++i)
	{
		const std::uint32_t next = i < g_orderCount ? g_state[g_order[i]].addr : end;
		if (next >= at && next - at >= bytes)
			return at;
		if (i < g_orderCount)
			at = (g_state[g_order[i]].addr + g_state[g_order[i]].bytes + 31u) & ~31u;
	}
	return 0;
}

void insertOrder(std::uint16_t m)
{
	const std::uint32_t i = lowerBound(g_state[m].addr);
	std::memmove(g_order + i + 1, g_order + i, (g_orderCount - i) * sizeof(std::uint16_t));
	g_order[i] = m;
	++g_orderCount;
}

void unhookModule(std::uint32_t m)
{
	const Module &md = g_mods[m];
	for (std::uint32_t s = md.stubFirst; s < static_cast<std::uint32_t>(md.stubFirst) + md.stubCount; ++s)
		unhookStub(s);
}

void drop(std::uint32_t orderIndex)
{
	const std::uint16_t m = g_order[orderIndex];
	unhookModule(m);
	g_inUse -= g_state[m].bytes;
	g_state[m].addr = 0;
	g_state[m].used = false;
	std::memmove(g_order + orderIndex, g_order + orderIndex + 1, (g_orderCount - orderIndex - 1) * sizeof(std::uint16_t));
	--g_orderCount;
	++g_drops;
}

// Marks (in `pinned`, one byte per module) every module a word of the stack
// points into: running code and the code calls will return to.
void markStack(std::uint8_t *pinned)
{
	std::uint32_t here;
	const std::uint32_t *sp = &here;
	const std::uint32_t lo = reinterpret_cast<std::uint32_t>(g_arena), hi = lo + g_arenaBytes;
	for (const std::uint32_t *w = sp; reinterpret_cast<std::uintptr_t>(w) < g_stackTop; ++w)
	{
		if (*w < lo || *w >= hi)
			continue;
		const int m = moduleAt(*w & ~1u);
		if (m >= 0)
			pinned[m] = 1;
	}
}

std::uint32_t makeRoom(std::uint32_t bytes)
{
	std::uint32_t at = findRoom(bytes);
	if (at != 0)
		return at;
	std::uint8_t *pinned = static_cast<std::uint8_t *>(std::calloc(g_head.modules, 1));
	if (pinned == nullptr)
		fail("out of memory (pin map)");
	markStack(pinned);
	// Two turns of the clock: the first gives used modules their second chance.
	for (std::uint32_t steps = 0; steps < 2 * g_orderCount + 2 && g_orderCount != 0; ++steps)
	{
		if (g_hand >= g_orderCount)
			g_hand = 0;
		const std::uint16_t m = g_order[g_hand];
		if (pinned[m])
		{
			++g_hand;
			continue;
		}
		if (g_state[m].used)
		{
			g_state[m].used = false;
			unhookModule(m);
			++g_hand;
			continue;
		}
		drop(g_hand);
		at = findRoom(bytes);
		if (at != 0)
			break;
	}
	if (at == 0)
	{
		// Everything not pinned, whatever its use.
		for (std::uint32_t i = 0; i < g_orderCount;)
		{
			if (pinned[g_order[i]])
				++i;
			else
				drop(i);
		}
		at = findRoom(bytes);
	}
	std::free(pinned);
	if (at == 0)
		fail("the code arena is too small for the running code");
	return at;
}

std::int32_t signExtend(std::uint32_t v, int bits)
{
	const std::uint32_t m = 1u << (bits - 1);
	return static_cast<std::int32_t>((v ^ m) - m);
}

void relocate(std::uint8_t *base, std::int32_t delta, const std::uint32_t *fix, std::uint32_t count)
{
	for (std::uint32_t i = 0; i < count; ++i)
	{
		const std::uint32_t off = fix[i] >> 2;
		switch (fix[i] & 3u)
		{
		case kThumbBl:
		{
			std::uint16_t *h = reinterpret_cast<std::uint16_t *>(base + off);
			const std::uint32_t hi = h[0], lo = h[1];
			std::int32_t o = signExtend(((hi & 0x7ffu) << 12) | ((lo & 0x7ffu) << 1), 23) - delta;
			h[0] = static_cast<std::uint16_t>(0xf000u | ((static_cast<std::uint32_t>(o) >> 12) & 0x7ffu));
			h[1] = static_cast<std::uint16_t>((lo & 0xf800u) | ((static_cast<std::uint32_t>(o) >> 1) & 0x7ffu));
			break;
		}
		case kArmBranch:
		{
			std::uint32_t *w = reinterpret_cast<std::uint32_t *>(base + off);
			const std::int32_t o = signExtend(*w & 0x00ffffffu, 24) - delta / 4;
			*w = (*w & 0xff000000u) | (static_cast<std::uint32_t>(o) & 0x00ffffffu);
			break;
		}
		case kAbsIn:
			*reinterpret_cast<std::uint32_t *>(base + off) += static_cast<std::uint32_t>(delta);
			break;
		}
	}
}

#if defined(DSI_EMU_TEST)
} // namespace
extern "C" volatile int g_emuStage; // DsiEmuAutopilot.cpp
extern "C" std::uint16_t g_ccLoads[8][512];
std::uint16_t g_ccLoads[8][512]; // loads of each module in each stage, read by the debugger
// During play (stage 2): how often each stub went through the miss path -- the
// cold functions called from outside their module after it was (re)loaded,
// which are what play needs of the cold code.
extern "C" std::uint16_t g_ccStubMisses[4096];
std::uint16_t g_ccStubMisses[4096];
// The same while a screen is open in play (inventory, pause menu).
extern "C" volatile int g_emuGuiOpen; // DsiEmuAutopilot.cpp
extern "C" std::uint16_t g_ccStubMissesGui[4096];
std::uint16_t g_ccStubMissesGui[4096];
// Per-frame trace (DsiCodeCache::emuFrame()): every stub of the modules in RAM
// is unhooked at each frame's start, so the first call into each module in a
// frame comes through here -- the modules a frame enters, in order: a module
// index (| 0x8000 when it had to be read), 0xfffe at the start of a frame with
// no screen open, 0xffff with one. Read by the debugger only: volatile, or
// link-time optimisation drops the stores to an array nothing reads.
extern "C" volatile std::uint16_t g_ccTrace[32768];
volatile std::uint16_t g_ccTrace[32768];
extern "C" std::uint32_t g_ccTraceLen;
std::uint32_t g_ccTraceLen = 0;
namespace
{
bool g_tracing = false;
void traceNote(std::uint32_t v)
{
	if (g_tracing && g_ccTraceLen < 32768u)
		g_ccTrace[g_ccTraceLen++] = static_cast<std::uint16_t>(v);
}
#endif

void load(std::uint32_t m)
{
	const Module &md = g_mods[m];
	const std::uint32_t raw = md.code + 4u * md.fixups + 8u * md.eh;
	const std::uint32_t keep = md.code + 8u * md.eh;
	// Whole 512-byte sectors from a sector start (ds_codecache.pl pads the
	// modules so): FatFs then reads them straight into the arena in one SD
	// call; from an unaligned offset it took three (the partial first sector
	// at the seek, the whole ones, the partial last one), each paying the
	// card's command time. The bytes past raw are padding, room only while
	// the read lands (the module keeps `keep`).
	const std::uint32_t readBytes = (md.blobOffset & 511u) == 0 ? (raw + 511u) & ~511u : raw;
	const std::uint64_t t0 = PlatformCompat::getMonotonicMicros();
	const std::uint32_t at = makeRoom(readBytes);
	std::uint8_t *base = reinterpret_cast<std::uint8_t *>(at);
	// Lines a module dropped from here left dirty must not be written back over
	// the new code (the card driver may fill the buffer by DMA, behind the cache).
	DC_FlushRange(base, readBytes);
	// The card may need interrupts (a DSi's SD card answers through the ARM7):
	// a call made with them masked gets them back for the read.
	const std::uint32_t ime = REG_IME;
	REG_IME = 1;
	const bool readOk = readAt(md.blobOffset, base, readBytes) || readAt(md.blobOffset, base, readBytes);
	REG_IME = ime;
	if (!readOk)
		fail("could not read a code module");
	DC_FlushRange(base, raw);
	const std::int32_t delta = static_cast<std::int32_t>(at - (g_head.coldBase + md.link));
	relocate(base, delta, reinterpret_cast<const std::uint32_t *>(base + md.code), md.fixups);
	// The exception index entries, over the relocations (never ahead of them).
	const std::uint32_t *src = reinterpret_cast<const std::uint32_t *>(base + md.code + 4u * md.fixups);
	std::uint32_t *eit = reinterpret_cast<std::uint32_t *>(base + md.code);
	for (std::uint32_t i = 0; i < md.eh; ++i)
	{
		const std::uint32_t fn = at + src[2 * i];
		const std::uint32_t word = src[2 * i + 1];
		std::uint32_t *e = eit + 2 * i;
		e[0] = (fn - reinterpret_cast<std::uint32_t>(e)) & 0x7fffffffu;
		e[1] = (word == 1u || (word & 0x80000000u)) ? word : ((word - reinterpret_cast<std::uint32_t>(e + 1)) & 0x7fffffffu);
	}
	DC_FlushRange(base, keep);
	invalidateInstructionCache();
	g_state[m].addr = at;
	g_state[m].bytes = keep;
	g_state[m].used = true;
	insertOrder(static_cast<std::uint16_t>(m));
	g_inUse += keep;
	if (g_inUse > g_peakBytes)
		g_peakBytes = g_inUse;
	++g_loads;
	if (g_state[m].windowLoads != 0xffu)
		++g_state[m].windowLoads;
#if defined(DSI_EMU_TEST)
	if (m < 512) // the profiling build has a module per function
		++g_ccLoads[g_emuStage & 7][m];
#endif
	g_loadBytes += readBytes;
	g_loadMicros += static_cast<std::uint32_t>(PlatformCompat::getMonotonicMicros() - t0);
}
} // namespace

extern "C" std::uint32_t dsiCodeCacheResolve(std::uint32_t *stub)
{
	// Only the main thread may come here (the stack scan covers its stack
	// alone), and never from inside a load: anything else is a function that
	// should have stayed resident (ld/ds_codecache_resident.txt). The other
	// stacks are above the main one in DTCM (interrupts, libnds's threads) or
	// in the heap, 0x02400000 down; the main one starts in DTCM and goes on
	// into the main RAM mirror right below it. A deep frame is not another
	// thread: 16 KB was the limit here, and reading any file through a 16 KB
	// local buffer stopped the game (log 1c543a0b).
	std::uint32_t here;
	const std::uintptr_t sp = reinterpret_cast<std::uintptr_t>(&here);
	const std::uintptr_t top = reinterpret_cast<std::uintptr_t>(__sp_usr);
	if (sp >= top || sp < top - 0x10000u || g_busy)
	{
		static char what[96];
		std::snprintf(what, sizeof(what), "%s (stack %08lx, stub %lu)",
			g_busy ? "code loaded while loading code" : "code loaded outside the main thread",
			static_cast<unsigned long>(sp), static_cast<unsigned long>((stub - g_ccStubs) / 2));
		fail(what, false);
	}
	g_busy = true;
	if (!g_ready)
		init();
	const std::uint32_t index = static_cast<std::uint32_t>(stub - g_ccStubs) / 2;
	const std::uint32_t word = g_stubMap[index];
#if defined(DSI_EMU_TEST)
	if (g_emuStage == 2 && index < 4096)
	{
		std::uint16_t &misses = (g_emuGuiOpen ? g_ccStubMissesGui : g_ccStubMisses)[index];
		if (misses != 0xffffu)
			++misses;
	}
#endif
	std::uint32_t target;
	if (word & kStubResident)
		target = word & ~kStubResident;
	else
	{
		const std::uint32_t m = word >> g_head.offsetBits;
#if defined(DSI_EMU_TEST)
		traceNote(m | (g_state[m].addr == 0 ? 0x8000u : 0u));
#endif
		if (g_state[m].addr == 0)
			load(m);
		else
			++g_softMisses;
		g_state[m].used = true;
#if defined(DSI_CC_PROFILE)
		g_ccUse[m] |= static_cast<std::uint8_t>(1u << g_ccPhase);
		if (g_ccPhase == 2 && g_ccLastInterval[m] != g_ccInterval)
		{
			g_ccLastInterval[m] = static_cast<std::uint16_t>(g_ccInterval);
			++g_ccIntervals[m];
		}
#endif
		target = g_state[m].addr + (word & ((1u << g_head.offsetBits) - 2u)) + (word & 1u);
	}
	hookStub(index, target);
	g_busy = false;
	return target;
}

// The exception unwinder's table lookup (libgcc calls it when it is defined):
// code copied into the arena has its own index entries, after its code.
extern "C" _Unwind_Ptr_cc __gnu_Unwind_Find_exidx(_Unwind_Ptr_cc pc, int *nrec)
{
	const std::uint32_t lo = reinterpret_cast<std::uint32_t>(g_arena);
	if (g_ready && pc >= lo && pc < lo + g_arenaBytes)
	{
		const int m = moduleAt(pc);
		if (m >= 0 && g_mods[m].eh != 0)
		{
			*nrec = g_mods[m].eh;
			return g_state[m].addr + g_mods[m].code;
		}
	}
	*nrec = static_cast<int>((__exidx_end - __exidx_start) / 8);
	return reinterpret_cast<_Unwind_Ptr_cc>(__exidx_start);
}

namespace DsiCodeCache
{
#if defined(DSI_CC_PROFILE)
void setPhase(unsigned phase)
{
	if (!g_ready)
		return;
	g_ccPhase = phase;
	if (phase == 2)
		++g_ccInterval;
	// Every module call goes through the miss path once more, so the phase
	// records what it uses.
	for (std::uint32_t s = 0; s < g_head.stubs; ++s)
		if (!(g_stubMap[s] & kStubResident))
			unhookStub(s);
	MC_LOG_INFO("dsi", "code cache: profile phase %u (interval %u)\n", phase, (unsigned)g_ccInterval);
}
#endif

#if defined(DSI_EMU_TEST)
void emuFrame(bool trace, bool screenOpen)
{
	g_tracing = trace && g_ready;
	if (!g_tracing)
		return;
	traceNote(screenOpen ? 0xffffu : 0xfffeu);
	for (std::uint32_t i = 0; i < g_orderCount; ++i)
		unhookModule(g_order[i]);
}
#endif

#if defined(DSI_EMU_TEST)
void emuLoadTotals(std::uint32_t &loads, std::uint32_t &micros)
{
	loads = g_loads;
	micros = g_loadMicros;
}
#endif

void logStats()
{
	if (!g_ready)
		return;
	MC_LOG_INFO("dsi", "code cache: %u KB in RAM (peak %u of %u KB), %u modules; %u loads (%u KB, %u ms), %u dropped, %u re-hooks\n",
		(unsigned)(g_inUse / 1024u), (unsigned)(g_peakBytes / 1024u), (unsigned)(g_arenaBytes / 1024u),
		(unsigned)g_orderCount, (unsigned)g_loads, (unsigned)(g_loadBytes / 1024u),
		(unsigned)(g_loadMicros / 1000u), (unsigned)g_drops, (unsigned)g_softMisses);
	// The modules read most often since the last line, as module:reads (the
	// build's code cache report names each module's functions): on real
	// hardware a read costs ~2.5 ms, and which code keeps coming back is
	// what decides what to keep resident.
	char line[128];
	int len = 0;
	for (int pick = 0; pick < 8; ++pick)
	{
		std::uint32_t best = 0, bestLoads = 1;
		for (std::uint32_t m = 0; m < g_head.modules; ++m)
			if (g_state[m].windowLoads > bestLoads)
			{
				best = m;
				bestLoads = g_state[m].windowLoads;
			}
		if (bestLoads <= 1)
			break;
		len += std::snprintf(line + len, sizeof(line) - static_cast<std::size_t>(len), " %u:%u",
			(unsigned)best, (unsigned)bestLoads);
		g_state[best].windowLoads = 0;
		if (len >= static_cast<int>(sizeof(line)) - 12)
			break;
	}
	for (std::uint32_t m = 0; m < g_head.modules; ++m)
		g_state[m].windowLoads = 0;
	if (len > 0)
		MC_LOG_INFO("dsi", "code cache reread:%s\n", line);
}

std::uint32_t linkAddress(std::uint32_t addr)
{
	if (!g_ready)
		return addr;
	const int m = moduleAt(addr & ~1u);
	if (m < 0)
		return addr;
	return g_head.coldBase + g_mods[m].link + (addr - g_state[m].addr);
}
} // namespace DsiCodeCache

#endif
