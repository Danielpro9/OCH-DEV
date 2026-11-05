#ifdef DSI_PLATFORM
#include "platform/Log.h"
#include "dsi/system/DsiBootstrap.h"

#include "lwjgl/Display.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/system/DsiCrashHandler.h"

#include <nds.h>
#include <cstdio>

// Unlike WiiBootstrap::initialize(), this does not check for a staged data/
// tree yet: there is no asset packaging story decided for DSi (NitroFS vs.
// the SD card -- see the comment in Resources_DSI.cpp), so there is nothing
// concrete to check for and no UI screen to report it on if the check failed
// -- the real game's bottom screen is meant to stay flat black (see
// DsiEarlyVideo.cpp), which rules out the kind of text screen
// WiiBootstrap.cpp's showMissingAssetsScreen() draws. Revisit once that
// packaging exists.
#if defined(DSI_NTR_BUILD)
// Plain-DS build, boot progress on the bottom screen. A black screen with
// nothing else says only "somewhere before the game's own video" -- these lines
// say where, and the next stage's text replaces a crash with a visible pc (the
// crash handler prints on the same screen).
static void bootNote(const char *text)
{
	static bool consoleUp = false;
	if (!consoleUp)
	{
		videoSetModeSub(MODE_0_2D);
		vramSetBankC(VRAM_C_SUB_BG);
		consoleDemoInit();
		consoleUp = true;
	}
	std::printf("%s\n", text);
}
#endif

namespace DsiBootstrap
{

bool initialize()
{
	MC_LOG_INFO("dsi", "main() entered\n");
#if defined(DSI_NTR_BUILD)
	dsiInstallCrashHandler();
	bootNote("OptiCraft DS - iniciando");
#endif

	// DSi-exclusive: doubles the ARM9 clock from the DS-compatible 67.03MHz
	// to 134.06MHz (setCpuClock()'s own doc comment, nds/system.h) -- pure
	// upside for everything CPU-bound in this port (world/entity logic,
	// Tessellator vertex prep, the whole game loop other than the GPU's own
	// fixed clock), and left unclaimed until now even though the *other*
	// DSi-only bonus, the extended 12MB heap, was already being used (see
	// DsiEarlyMemory.cpp). Guarded by isDSiMode() the same way that heap
	// budget is: only DSi-enhanced (TWL) mode has this clock to unlock, and
	// whether that's actually how the .nds got launched depends on the
	// loader, not just how it was compiled (see DsiEarlyMemory.cpp's own
	// comment on this). On a plain NDS-compatible launch this is a no-op at
	// the DS-native 67MHz, same as every other DSi-only feature in this port.
#if !defined(DSI_NTR_BUILD)
	// The NTR build is the "how does this run on a plain DS" build: even when a
	// DSi launches it in DSi mode it stays at 67 MHz (and in its 4 MB memory
	// map), so what is measured on a DSi is what a DS will do.
	if (isDSiMode())
		setCpuClock(true);
#else
	if (isDSiMode())
		setCpuClock(false);
#endif

	const bool storageOk = dsiEnsureStorage();
	const bool nitroOk = dsiNitroMounted();
	(void)nitroOk;
#if defined(DSI_NTR_BUILD)
	bootNote(storageOk ? "tarjeta: OK" : "tarjeta: NO");
	bootNote(nitroOk ? "datos en la ROM: OK" : "datos en la ROM: NO");
#endif
#if defined(DSI_NTR_BUILD)
	// Plain-DS build: the game data is inside the ROM; the card is optional
	// (saves and log only). Say what was found whenever either is missing, so a
	// photo of the screen is enough to see which of the two a loader provides.
	if (!storageOk || !nitroOk)
	{
		MC_LOG_ERROR("dsi", "storage: card=%d rom-data=%d\n", storageOk ? 1 : 0, nitroOk ? 1 : 0);
		videoSetMode(MODE_0_2D);
		vramSetBankA(VRAM_A_MAIN_BG);
		consoleDemoInit();
		std::printf("OptiCraft DS\n\n");
		std::printf("Datos en la ROM: %s\n", nitroOk ? "OK" : "NO");
		std::printf("Tarjeta (guardado): %s\n\n", storageOk ? "OK" : "NO");
		if (!nitroOk && !storageOk)
		{
			std::printf("No se encuentran los datos del\n");
			std::printf("juego: la ROM no lleva los assets\n");
			std::printf("y la tarjeta no monta.\n\n");
			std::printf("Toca cualquier tecla para salir.\n");
		}
		else if (!storageOk)
		{
			std::printf("Sin tarjeta: se juega sin guardar\n");
			std::printf("partidas ni log.\n\n");
			std::printf("Toca cualquier tecla.\n");
		}
		else
		{
			std::printf("La ROM no trae los datos; se usan\n");
			std::printf("los de la tarjeta (OptiCraft).\n\n");
			std::printf("Toca cualquier tecla.\n");
		}
		for (;;)
		{
			swiWaitForVBlank();
			scanKeys();
			if (keysDown() != 0)
				break;
		}
		if (!nitroOk && !storageOk)
			return false;
	}
#else
	if (!storageOk)
	{
		MC_LOG_ERROR("dsi", "*** no SD card -- cannot continue ***\n");
		return false;
	}
#endif

	MC_LOG_INFO("dsi", "save dir: %s\n", dsiGetSaveDir());

	// debug.log is open as of dsiEnsureStorage() succeeding just above, so
	// from here on a hardware exception (invalid memory access, most likely
	// cause of a session that just stops with zero warning) gets its CPU
	// state written to it instead of vanishing silently -- see
	// DsiCrashHandler.cpp for the real-hardware log that motivated this.
	dsiInstallCrashHandler();

	MC_LOG_INFO("dsi", "starting display/render...\n");
#if defined(DSI_NTR_BUILD)
	bootNote("iniciando video...");
#endif
	lwjgl::Display::create();
	return true;
}

void shutdown()
{
}

}
#endif
