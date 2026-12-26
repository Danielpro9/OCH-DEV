#ifdef DSI_PLATFORM

#include "platform/Log.h"
#include "platform/storage/PosixFileSystem.h"
#include "dsi/DsiEarlyInit.h"

#include <cstdio>
#include <fat.h>
#include <nds.h>
#if defined(DSI_EMU_TEST)
#include <nds/arm9/dldi.h>
#endif
#if defined(DSI_EMU_TEST)
namespace
{
FN_MEDIUM_READSECTORS g_emuReadSectors = nullptr;
bool emuReadSectors(sec_t sector, sec_t count, void *buffer)
{
	for (sec_t i = 0; i < count; ++i)
		if (!g_emuReadSectors(sector + i, 1, static_cast<char *>(buffer) + i * 512u))
			return false;
	return true;
}
FN_MEDIUM_WRITESECTORS g_emuWriteSectors = nullptr;
bool emuWriteSectors(sec_t sector, sec_t count, const void *buffer)
{
	for (sec_t i = 0; i < count; ++i)
		if (!g_emuWriteSectors(sector + i, 1, static_cast<const char *>(buffer) + i * 512u))
			return false;
	return true;
}
}
#endif
#if 1 // NitroFS: both builds can carry assets.pak inside the ROM
#include <filesystem.h>
#include <nds/memory.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstring>
#include <string>
#endif

namespace
{
bool g_storageTried = false;
bool g_storageReady = false;
// NTR (plain DS) build: the game data lives inside the ROM itself (NitroFS,
// "nitro:/assets.pak", appended by tools/pack_ds_rom.py), because on many
// flashcarts / loaders the running ROM cannot reach the card at all. The card,
// when it does mount, is only used for saves and the log.
bool g_nitroTried = false;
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
// DSi: sd:/OptiCraftDSi first, then sd:/OptiCraft (chooseDsiSaveDir()).
const char* kSaveDir = "sd:/OptiCraftDSi";
#endif
}

namespace
{
// True when the file at `path` is a ROM whose NitroFS holds our "assets.pak":
// "NitroFS!" right after its FAT and the name in its FNT. The header the loader
// left in RAM is NOT compared: some card menus leave their own there.
bool looksLikeOurRom(const std::string &path)
{
	const int fd = ::open(path.c_str(), O_RDONLY);
	if (fd < 0)
		return false;
	unsigned char head[0x200];
	bool ok = ::read(fd, head, sizeof(head)) == (ssize_t)sizeof(head);
	if (ok)
	{
		auto u32 = [&](int o) {
			return (unsigned)head[o] | ((unsigned)head[o + 1] << 8) | ((unsigned)head[o + 2] << 16) |
				((unsigned)head[o + 3] << 24);
		};
		const unsigned fntOff = u32(0x40), fntSize = u32(0x44), fatOff = u32(0x48), fatSize = u32(0x4c);
		unsigned char magic[8];
		ok = fatOff >= 0x8000 && fatSize > 0 && fntOff >= 0x8000 && fntSize > 0 && fntSize <= 256 &&
			::lseek(fd, fatOff + fatSize, SEEK_SET) >= 0 && ::read(fd, magic, 8) == 8 &&
			std::memcmp(magic, "NitroFS!", 8) == 0;
		if (ok)
		{
			unsigned char fnt[256];
			ok = ::lseek(fd, fntOff, SEEK_SET) >= 0 && ::read(fd, fnt, fntSize) == (ssize_t)fntSize;
			if (ok)
			{
				ok = false;
				for (unsigned i = 0; i + 10 <= fntSize && !ok; ++i)
					ok = std::memcmp(fnt + i, "assets.pak", 10) == 0;
			}
		}
	}
	::close(fd);
	return ok;
}

bool endsWithNds(const char *name)
{
	const std::size_t n = std::strlen(name);
	if (n < 5)
		return false;
	const char *e = name + n - 4;
	return e[0] == '.' && (e[1] | 32) == 'n' && (e[2] | 32) == 'd' && (e[3] | 32) == 's';
}

// Many flashcart kernels start a ROM without telling it where it came from
// (no argv[0]). Look for our own file on the card: root and up to three levels
// of folders, a few hundred directory entries at most.
bool scanForOwnRom(const std::string &dir, int depth, int &budget, std::string &found,
	bool (*accept)(const std::string &) = looksLikeOurRom)
{
	DIR *d = ::opendir(dir.c_str());
	if (!d)
		return false;
	std::string subdirs[24];
	int subCount = 0;
	while (budget > 0)
	{
		const struct dirent *e = ::readdir(d);
		if (!e)
			break;
		--budget;
		if (e->d_name[0] == '.')
			continue;
		if (e->d_type == DT_DIR)
		{
			if (depth > 0 && subCount < 24)
				subdirs[subCount++] = dir + (dir.back() == '/' ? "" : "/") + e->d_name;
		}
		else if (endsWithNds(e->d_name))
		{
			const std::string full = dir + (dir.back() == '/' ? "" : "/") + e->d_name;
			if (accept(full))
			{
				found = full;
				::closedir(d);
				return true;
			}
		}
	}
	::closedir(d);
	for (int i = 0; i < subCount && budget > 0; ++i)
		if (scanForOwnRom(subdirs[i], depth - 1, budget, found, accept))
			return true;
	return false;
}

// NitroFS from the ROM file at `path` on the card, with the file's cluster
// map: without one every NitroFS seek walks the file's FAT chain -- from its
// first cluster whenever it goes back, as each file open does to read the name
// table -- reading FAT sectors off the card on the way (each sound effect
// load: get_fat()/f_lseek() in the entity tick, emulator U60 flight). The map
// holds the file's extents, a few words for an unfragmented ROM (the 4 KB is
// what it may grow to, cut back to the extents). A ROM in more pieces than
// that leaves a partial map that seeks must not use: NitroFS is mounted again
// without one.
bool mountNitroWithMap(const char *path)
{
	if (!nitroFSInit(path))
		return false;
	const int r = nitroFSInitLookupCache(4096);
	if (r > 0)
	{
		nitroFSExit();
		if (!nitroFSInit(path))
			return false;
	}
	MC_LOG_INFO("dsi", "nitro cluster map: %d\n", r);
	return true;
}

// Mounts the ROM's NitroFS from the card (needs FAT up). Never issues raw
// cartridge commands: on a flashcart those can wait forever for a card that is
// not there, which is a black screen.
bool mountRomData()
{
	// The data on the card (<save dir>/assets.pak, user request: the DS ROM
	// ships without it) is read first: the ROM's own NitroFS is not mounted
	// and the card is not searched for the ROM.
	{
		const std::string cardPak = std::string(kSaveDir) + "/assets.pak";
		if (std::FILE *f = std::fopen(cardPak.c_str(), "rb"))
		{
			std::fclose(f);
			MC_LOG_INFO("dsi", "game data: %s (card)\n", cardPak.c_str());
			return false;
		}
	}
	if (__system_argv->argvMagic == ARGV_MAGIC && __system_argv->argc >= 1 && __system_argv->argv[0])
	{
		const std::string path = __system_argv->argv[0];
		if (looksLikeOurRom(path) && mountNitroWithMap(path.c_str()))
			return true;
	}
#if defined(DSI_NTR_BUILD)
	std::string found;
	int budget = 400;
	if (scanForOwnRom("fat:/", 3, budget, found) || scanForOwnRom("sd:/", 3, budget, found))
		return mountNitroWithMap(found.c_str());
#endif
	// DSi: launchers there pass argv[0]; without data in this ROM the game
	// reads sd:/OptiCraft/assets.pak instead of searching the card.
	return false;
}
}

#if !defined(DSI_NTR_BUILD)
namespace
{
// The DSi build's folder (user request): the DS build reads <card>/OptiCraft
// (or <card>/OptiCraftDSi when there is one, see dsiEnsureStorage()),
// and on a 3DS or a DSi that runs both, one shared folder mixed the two
// builds' assets.pak and saves. Another port keeps its files in a folder
// called OptiCraft as well, so whenever the card has an OptiCraftDSi folder
// (FAT names: any case matches) that one is used, data or not; an OptiCraft
// folder is read only when there is no OptiCraftDSi and it holds this game's
// data. With neither, OptiCraftDSi is where the game says to put the data.
void chooseDsiSaveDir()
{
	struct stat st;
	if (stat("sd:/OptiCraftDSi", &st) == 0 && S_ISDIR(st.st_mode))
	{
		kSaveDir = "sd:/OptiCraftDSi";
		return;
	}
	const std::string base("sd:/OptiCraft");
	if (stat((base + "/assets.pak").c_str(), &st) == 0 ||
		stat((base + "/data/assets/terrain.png").c_str(), &st) == 0 ||
		stat((base + "/data/assets/assets/terrain.png").c_str(), &st) == 0)
	{
		kSaveDir = "sd:/OptiCraft";
		return;
	}
	kSaveDir = "sd:/OptiCraftDSi";
}
}
#endif

bool dsiEnsureStorage()
{
	if (g_storageTried)
		return g_storageReady;
	g_storageTried = true;

#if defined(DSI_NTR_BUILD)
	if (isDSiMode())
		kSaveDir = "sd:/OptiCraft";
#endif
	MC_LOG_INFO("dsi", "mounting sd card...\n");
#if defined(DSI_EMU_TEST)
	// Emulator test builds only (DeSmuME): the driver on the ARM9, one sector per
	// call (its R4 card handles only the first sector of a multi-sector one).
	dldiSetMode(DLDI_MODE_ARM9);
	{
		DISC_INTERFACE &io = const_cast<DLDI_INTERFACE *>(io_dldi_data)->ioInterface;
		g_emuReadSectors = io.readSectors;
		io.readSectors = emuReadSectors;
		g_emuWriteSectors = io.writeSectors;
		io.writeSectors = emuWriteSectors;
	}
#endif
	g_storageReady = fatInitDefault();
#if !defined(DSI_NTR_BUILD)
	if (g_storageReady)
		chooseDsiSaveDir();
#else
	// Same rule as the DSi build (user request): another port keeps its files in
	// a folder called OptiCraft too, so a card with an OptiCraftDSi folder (any
	// case) always uses that one, even with an OptiCraft folder next to it.
	if (g_storageReady)
	{
		struct stat st;
		const char *preferred = isDSiMode() ? "sd:/OptiCraftDSi" : "fat:/OptiCraftDSi";
		if (stat(preferred, &st) == 0 && S_ISDIR(st.st_mode))
			kSaveDir = preferred;
	}
#endif
	// The game data inside the ROM is read through the card (the ROM file
	// itself); no card, no ROM data -- see mountRomData() for why cartridge
	// commands are not tried. The DSi build carries it too when the build
	// .bat embedded it; otherwise it reads <save dir>/assets.pak.
	if (g_storageReady && !g_nitroTried)
	{
		g_nitroTried = true;
		g_nitroReady = mountRomData();
	}
	if (!g_storageReady && !g_nitroTried)
	{
		// No card at all -- an emulator with no SD/DLDI image is the usual
		// case (a flashcart always has its own FAT): the data a ROM carries
		// (pack_ds_rom) is read through the cartridge itself, which is the
		// ROM file there. (mountRomData() never does this with a card up: on
		// a flashcart a cartridge command can wait forever.)
		g_nitroTried = true;
		g_nitroReady = false;
		if (nitroFSInit(nullptr))
		{
			if (std::FILE *f = std::fopen("nitro:/assets.pak", "rb"))
			{
				std::fclose(f);
				g_nitroReady = true;
			}
		}
		MC_LOG_INFO("dsi", "no card: game data in the ROM (cartridge): %s\n", g_nitroReady ? "yes" : "no");
	}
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

#if defined(DSI_NTR_BUILD)
bool dsiFindOwnRomFile(bool (*accept)(const std::string &), std::string &found)
{
	if (!dsiEnsureStorage())
		return false;
	if (__system_argv->argvMagic == ARGV_MAGIC && __system_argv->argc >= 1 && __system_argv->argv[0])
	{
		const std::string path = __system_argv->argv[0];
		if (accept(path))
		{
			found = path;
			return true;
		}
	}
	int budget = 400;
	return scanForOwnRom("fat:/", 3, budget, found, accept) || scanForOwnRom("sd:/", 3, budget, found, accept);
}
#endif

const char* dsiGetSaveDir()
{
	dsiEnsureStorage();
	return kSaveDir;
}

#endif // DSI_PLATFORM
