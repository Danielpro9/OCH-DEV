// DsiCrashHandler.cpp -- real-hardware crash triage.
//
// Motivating evidence: a real-hardware debug.log ended mid-session with no
// warning of any kind -- the last lines were an ordinary world load
// finishing ("worldload end"), then nothing, not even the next ~1s
// heartbeat. MC_LOG_SYNC_WRITES commits every INFO/WARN/ERROR line
// immediately (see Log.h), so that is not a buffering artifact: nothing
// else ran that logged anything before the console stopped responding.
// That shape -- total silence, not a slow decline -- points at a hardware
// exception (an invalid memory access, most likely) rather than the
// gradual heap/VRAM growth memtrend already tracks.
//
// EXCEPTION_VECTOR (nds/exceptions.h) is 0 by default -- "no handler,
// mirror" -- so with nothing installed, a real exception falls through to
// whatever the BIOS does with that, which is exactly this: silent death,
// no trace. libnds already ships the pieces to do better (setExceptionHandler,
// exceptionRegisters[]; see nds/exceptions.h and its own
// defaultExceptionHandler()/guruMeditationDump(), which print the same
// information to a text console). This reuses that same captured state but
// writes it to debug.log instead of the screen: the bottom screen is meant
// to stay flat black in the real game (see DsiBootstrap.cpp), so a console
// dump would never reach anyone, while the log file is the one artifact
// that actually gets sent back after a crash.
#ifdef DSI_PLATFORM
#include "dsi/system/DsiCrashHandler.h"

#include "platform/Log.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/system/DsiActivity.h"
#include "dsi/system/DsiCodeCache.h"

#include <nds.h>
#include <nds/cpu_asm.h>

#include <cstddef>
#include <cstdint>

// Code the plain-DS code cache loaded runs at an arena address; reports give
// the address the linker gave it, which the build's symbols resolve.
#if defined(DSI_CODE_CACHE)
#define DSI_LINK_ADDRESS(a) DsiCodeCache::linkAddress(static_cast<std::uint32_t>(a))
#else
#define DSI_LINK_ADDRESS(a) static_cast<std::uint32_t>(a)
#endif

const char *volatile g_dsiActivity = "startup";

// Puts a short message on the bottom screen: it stays flat black during play
// (see DsiBootstrap.cpp), so a freeze or crash that only reached debug.log said
// nothing to the person holding the console. Written for the worst moment:
// no printf (its locks may be held by whatever hung), no allocation, the
// hotbar's VRAM bank released and the sub engine put back into plain text mode.
namespace dsierr
{
void putChar(char c) { consolePrintChar(c); }

void putStr(const char *s)
{
	int col = 0;
	for (; *s != '\0'; ++s)
	{
		if (*s == '\n')
		{
			putChar('\n');
			col = 0;
			continue;
		}
		if (col == 31)
		{
			putChar('\n');
			col = 0;
		}
		putChar(*s);
		++col;
	}
	putChar('\n');
}

void putHex(const char *label, unsigned long v)
{
	char line[40];
	int n = 0;
	for (const char *p = label; *p != '\0' && n < 20; ++p)
		line[n++] = *p;
	for (int shift = 28; shift >= 0; shift -= 4)
	{
		const unsigned d = static_cast<unsigned>((v >> shift) & 0xFu);
		line[n++] = static_cast<char>(d < 10 ? '0' + d : 'a' + (d - 10));
	}
	line[n] = '\0';
	putStr(line);
}

void showScreen(const char *title, const char *cause, unsigned long pc, unsigned long lr, bool withAddresses)
{
	vramSetBankH(VRAM_H_LCD); // the bottom hotbar's bank
	videoSetModeSub(MODE_0_2D);
	vramSetBankC(VRAM_C_SUB_BG);
	consoleDemoInit();
	consoleClear();
	putStr(title);
	putStr("");
	putStr("Cause:");
	putStr(cause);
	putStr("");
	putStr("Doing:");
	putStr(g_dsiActivity != nullptr ? g_dsiActivity : "?");
	putStr("");
	if (withAddresses)
	{
		putHex("pc=", pc);
		putHex("lr=", lr);
		putStr("");
	}
	putStr("What to do:");
	putStr("Turn the console off and on.");
	putStr("Send debug.log (SD card)\nand a photo of this screen\nto the developer.");
}
} // namespace dsierr

// libnds stops on its own internal checks through libndsCrash(message): it
// stores the message here and runs an undefined instruction, so the fault
// shows up as "Invalid instruction" with pc inside libndsCrash and the real
// reason ("Unknown FIFO command", ...) was never shown (friend's crash photo,
// build of 16 Nov: pc=libndsCrash+4, lr in the BIOS IRQ dispatcher).
extern "C" const char *exceptionMsg;
// Top of the main thread's stack (linker script). The log is written on it
// once the game has stopped: nothing will return to the frames it held.
extern "C" char __sp_usr[];
// DsiCrashSystemMode.s: switches to System mode (IRQs on), moves to stackTop
// and calls fn, which does not return.
extern "C" void dsiCrashRunInSystemMode(void (*fn)(), std::uint32_t stackTop);

namespace
{

// What the log pass below reports, filled in while still in the exception's
// own mode.
struct CrashReport
{
	const char *description;
	std::uint32_t linkPc;
	std::uint32_t linkLr;
	std::uint32_t faultPc;
	int thumb;
	std::uint32_t regs[16];
	char backtrace[64];
	int found;
};
CrashReport g_report;

// Text without the C library's stdio: in this toolchain its streams, malloc
// and errno are thread-local, and libnds stops the console with "Using TLS
// outside of a thread" when they are used in any mode but System -- which the
// exception handler is not running in (libnds aeabi_read_tp.s).
std::size_t appendText(char *dst, std::size_t at, std::size_t cap, const char *text, std::size_t maxChars = ~std::size_t(0))
{
	for (std::size_t n = 0; text[n] != '\0' && n < maxChars && at + 1 < cap; ++n)
		dst[at++] = text[n];
	dst[at] = '\0';
	return at;
}

std::size_t appendHex8(char *dst, std::size_t at, std::size_t cap, std::uint32_t v)
{
	for (int shift = 28; shift >= 0 && at + 1 < cap; shift -= 4)
	{
		const unsigned d = (v >> shift) & 0xFu;
		dst[at++] = static_cast<char>(d < 10 ? '0' + d : 'a' + (d - 10));
	}
	dst[at] = '\0';
	return at;
}

// Writes the report to debug.log, then stops. Runs in System mode (see
// dsiCrashRunInSystemMode()), with interrupts on: the DSi reaches its SD card
// through the ARM7, whose replies arrive as FIFO interrupts. The screen is
// already up, so a log that cannot be written changes nothing on it.
[[noreturn]] void crashLogInSystemMode()
{
	REG_IME = 1;
	const CrashReport &r = g_report;
	MC_LOG_ERROR("dsi", "*** CRASH: %s at pc=0x%08lx (thumb=%d) ***\n",
		r.description, (unsigned long)r.linkPc, r.thumb);
	if (r.linkPc != r.faultPc || r.linkLr != r.regs[14])
		MC_LOG_ERROR("dsi", "  (code cache: pc and lr given as linked; lr linked=%08lx)\n", (unsigned long)r.linkLr);
	MC_LOG_ERROR("dsi", "  doing: %s\n", g_dsiActivity != nullptr ? g_dsiActivity : "?");
	MC_LOG_ERROR("dsi", "  r0=%08lx r1=%08lx r2=%08lx r3=%08lx\n",
		(unsigned long)r.regs[0], (unsigned long)r.regs[1], (unsigned long)r.regs[2], (unsigned long)r.regs[3]);
	MC_LOG_ERROR("dsi", "  r4=%08lx r5=%08lx r6=%08lx r7=%08lx\n",
		(unsigned long)r.regs[4], (unsigned long)r.regs[5], (unsigned long)r.regs[6], (unsigned long)r.regs[7]);
	MC_LOG_ERROR("dsi", "  r8=%08lx r9=%08lx r10=%08lx r11=%08lx\n",
		(unsigned long)r.regs[8], (unsigned long)r.regs[9], (unsigned long)r.regs[10], (unsigned long)r.regs[11]);
	MC_LOG_ERROR("dsi", "  r12=%08lx sp=%08lx lr=%08lx pc(raw)=%08lx\n",
		(unsigned long)r.regs[12], (unsigned long)r.regs[13], (unsigned long)r.regs[14], (unsigned long)r.regs[15]);
	if (r.found > 0)
		MC_LOG_ERROR("dsi", "  call sites on the stack: %s\n", r.backtrace);
	MC_LOG_ERROR("dsi", "  at-crash heap=%u/%uKB vram=%u/512KB\n",
		(unsigned)(dsiGetHeapCommitted() / 1024u), (unsigned)(dsiGetHeapCeiling() / 1024u),
		(unsigned)(dsiTotalTextureVramBytes() / 1024u));
	McLog::flush();
	// Same reasoning as libnds's own guruMeditationDump(): nothing after an
	// exception can be assumed safe to run (a corrupted return address, a
	// blown stack, ...), so stop here instead of trying to continue or exit
	// cleanly.
	while (true)
	{
	}
}

// Runs in the context enterException (exceptionHandler.s) sets up: its own
// stack (exceptionStack, top at a fixed address in main RAM), in the mode of
// the exception, exceptionRegisters[0..15] holding r0-r15 as they were at the
// moment of the fault. Same register layout guruMeditationDump() (libnds's
// own handler) decodes -- pc needs the same mode-dependent offset subtracted
// to point at the faulting instruction rather than one or two instructions
// past it.
void logCrashAndHalt()
{
	// A fault while the first one is being reported (the log write, most
	// often) comes back here. Its screen would hide the first one, which names
	// the real cause, so it is kept (a friend's crash photo of 30 Dec showed
	// only "Using TLS outside of a thread": the log write of the old handler,
	// in exception mode, faulting again and redrawing the screen).
	static volatile int s_entries = 0;
	const int entry = s_entries;
	s_entries = entry + 1;
	if (entry != 0)
	{
		if (entry == 1)
			dsierr::putStr("(stopped again while saving the log)");
		while (true)
		{
		}
	}

	const std::uint32_t currentMode = getCPSR() & CPSR_MODE_MASK;
	const std::uint32_t thumbState = *(EXCEPTION_STACK_TOP - 3) & CPSR_FLAG_T;
	const int offset = thumbState ? 2 : 4;
	const std::uint32_t faultPc = static_cast<std::uint32_t>(exceptionRegisters[15]) - offset;
	const std::uint32_t linkPc = DSI_LINK_ADDRESS(faultPc);
	const std::uint32_t linkLr = DSI_LINK_ADDRESS(exceptionRegisters[14]);

	const char* description = "Unknown error";
	const char* shown = "Unknown error";
	if (currentMode == CPSR_MODE_ABORT)
	{
		description = "Data abort";
		shown = "Invalid memory access";
	}
	else if (currentMode == CPSR_MODE_UNDEFINED)
	{
		description = "Undefined instruction";
		shown = "Invalid instruction";
	}
	{
		const std::uint32_t crashFn = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&libndsCrash)) & ~1u;
		if (faultPc >= crashFn && faultPc < crashFn + 16u && exceptionMsg != nullptr)
		{
			static char libMsg[96];
			std::size_t n = appendText(libMsg, 0, sizeof(libMsg), "System check: ");
			appendText(libMsg, n, sizeof(libMsg), exceptionMsg, 70);
			description = libMsg;
			shown = libMsg;
		}
	}
	// Return addresses found on the stack of the faulting mode: the pc of a libnds
	// check is libndsCrash itself and lr is the BIOS IRQ dispatcher, so the real caller
	// is only on the stack. A word counts when it is inside the program image and the
	// instruction before it is a call (Thumb BL pair or ARM BL).
	char *backtrace = g_report.backtrace;
	backtrace[0] = '\0';
	int found = 0;
	{
		const std::uint32_t spValue = static_cast<std::uint32_t>(exceptionRegisters[13]);
		// Stay inside the region the stack lives in: main RAM below the DTCM window, or the
		// 16 KB DTCM itself (a read past either end would fault inside this handler).
		const std::uint32_t regionEnd = spValue >= 0x02FF0000u ? 0x02FF8000u : 0x02FF0000u;
		if (spValue >= 0x02000000u && spValue < regionEnd && (spValue & 3u) == 0u)
		{
			const volatile std::uint32_t *stack = reinterpret_cast<const volatile std::uint32_t *>(spValue);
			std::size_t len = 0;
			const int words = static_cast<int>((regionEnd - spValue) / 4u);
			for (int i = 0; i < 160 && i < words && found < 4; ++i)
			{
				const std::uint32_t w = stack[i];
				if (w < 0x02000100u || w >= 0x02800000u)
					continue;
				const std::uint32_t a = w & ~1u;
				bool call = false;
				if (w & 1u)
				{
					const std::uint16_t h1 = *reinterpret_cast<const volatile std::uint16_t *>(a - 4u);
					const std::uint16_t h2 = *reinterpret_cast<const volatile std::uint16_t *>(a - 2u);
					call = (h1 & 0xF800u) == 0xF000u && (h2 & 0xE800u) == 0xE800u;
				}
				else
				{
					const std::uint32_t insn = *reinterpret_cast<const volatile std::uint32_t *>(a - 4u);
					call = (insn & 0x0F000000u) == 0x0B000000u;
				}
				if (!call)
					continue;
				if (found != 0)
					len = appendText(backtrace, len, sizeof(g_report.backtrace), " ");
				len = appendHex8(backtrace, len, sizeof(g_report.backtrace), DSI_LINK_ADDRESS(w));
				++found;
			}
		}
	}
	if (found > 0)
	{
		static char withTrace[192];
		std::size_t n = appendText(withTrace, 0, sizeof(withTrace), shown);
		n = appendText(withTrace, n, sizeof(withTrace), "\nbt: ");
		appendText(withTrace, n, sizeof(withTrace), backtrace);
		shown = withTrace;
	}
	// First the screen (nothing here can hang, nothing here uses the C
	// library's streams), then the log.
	dsierr::showScreen("THE GAME STOPPED", shown, linkPc, linkLr, true);

	g_report.description = description;
	g_report.linkPc = linkPc;
	g_report.linkLr = linkLr;
	g_report.faultPc = faultPc;
	g_report.thumb = thumbState ? 1 : 0;
	for (int i = 0; i < 16; ++i)
		g_report.regs[i] = static_cast<std::uint32_t>(exceptionRegisters[i]);
	g_report.found = found;
	dsiCrashRunInSystemMode(crashLogInSystemMode,
		static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(__sp_usr)) & ~7u);
	while (true)
	{
	}
}

} // namespace

void dsiInstallCrashHandler()
{
	setExceptionHandler(logCrashAndHalt);
}

#endif // DSI_PLATFORM
