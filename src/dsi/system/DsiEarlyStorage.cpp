#ifdef DSI_PLATFORM

#include "platform/Log.h"
#include "platform/storage/PosixFileSystem.h"
#include "dsi/DsiEarlyInit.h"

#include <cstdio>
#include <fat.h>
#include <nds.h>
#if defined(DSI_NTR_BUILD)
#include <filesystem.h>
#endif

namespace
{
bool g_storageTried = false;
bool g_storageReady = false;
// NTR (plain DS) build: the game data lives inside the ROM itself (NitroFS,
// "nitro:/assets.pak", appended by tools/pack_ds_rom.py), because on many
// flashcarts / loaders the running ROM cannot reach the card at all. The card,
// when it does mount, is only used for saves and the log.
#if defined(DSI_NTR_BUILD)
bool g_nitroTried = false;
#endif
bool g_nitroReady = false;
// "sd:/" is the DSi's own SD slot (docs/guides/filesystem.md section 4 in the
// BlocksDS repo), which is what the project brief means by "tarjeta MicroSD" --
// not "fat:/", which is a Slot-1/Slot-2 flashcart's DLDI-patched card. If this
// ever needs to run from a flashcart too, this is the constant to make a
// runtime choice instead of a fixed prefix.
#if defined(DSI_NTR_BUILD)
// A plain DS reaches its card through the flashcart's DLDI driver: "fat:". The
// same ROM launched in DSi mode (TWiLight's default, header unitcode 2) finds
// the DSi's own SD card as "sd:" and its "fat:" is empty, so the prefix is
// chosen at run time -- this is how a DSi tests the DS build with its 4 MB
// memory map and 67 MHz clock, data and saves included.
const char* kSaveDir = "fat:/OptiCraft";
#else
const char* const kSaveDir = "sd:/OptiCraft";
#endif
}

bool dsiEnsureStorage()
{
	if (g_storageTried)
		return g_storageReady;
	g_storageTried = true;

#if defined(DSI_NTR_BUILD)
	if (isDSiMode())
		kSaveDir = "sd:/OptiCraft";
	// ROM-embedded data first: it answers through the cartridge/loader's own
	// card-read path and needs no FAT. Failing is fine (a build without the
	// packed data, or a loader that cannot serve it): the SD pack still works.
	if (!g_nitroTried)
	{
		g_nitroTried = true;
		g_nitroReady = nitroFSInit(nullptr);
	}
#endif
	MC_LOG_INFO("dsi", "mounting sd card...\n");
	g_storageReady = fatInitDefault();
	if (!g_storageReady)
	{
		MC_LOG_WARN("dsi", "*** fatInitDefault() FAILED -- no SD card ***\n");
		return g_storageReady;
	}

	if (!PlatformStorage::makeDirectories(kSaveDir))
	{
		MC_LOG_WARN("dsi", "could not create %s\n", kSaveDir);
		g_storageReady = false;
		return g_storageReady;
	}

	if (!McLog::openSessionFile(kSaveDir))
		MC_LOG_WARN("dsi", "could not create debug.log in %s\n", kSaveDir);
	MC_LOG_INFO("dsi", "sd card mounted, save dir %s\n", kSaveDir);
	return g_storageReady;
}

bool dsiNitroMounted()
{
	dsiEnsureStorage();
	return g_nitroReady;
}

const char* dsiGetSaveDir()
{
	dsiEnsureStorage();
	return kSaveDir;
}

#endif // DSI_PLATFORM
