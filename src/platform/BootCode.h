#pragma once

// Plain DS (4 MB): functions that run once while the game starts (the block, item, biome,
// recipe and entity registries, Minecraft::startGame) are linked into their own section,
// "dsiboot". Once startGame() has returned, that code is never executed again, and
// dsiReclaimBootCode() (DsiHeapProfile.cpp) hands its memory to a pool of 4 KB pages
// that chunk sections are allocated from. Only for functions with no caller after boot.
//
// DSi: the same section (ld/dsi_arm9.ld, with the global constructors), compiled for
// size ("cold": GCC's -Os for them, they run once); once startGame() has returned its
// memory goes to the mesh arena (dsiReclaimBootCode(), system/DsiMeshArena.cpp).
#if defined(DSI_NTR_BUILD)
#define DSI_BOOT_CODE __attribute__((noinline, section("dsiboot")))
#elif defined(DSI_PLATFORM)
#define DSI_BOOT_CODE __attribute__((cold, noinline, section("dsiboot")))
#else
#define DSI_BOOT_CODE
#endif

// DSi only: boot functions that the DS build's link-time optimisation already inlines
// into a DSI_BOOT_CODE caller (nothing to move there), but that stand alone in the DSi
// build (no LTO) and would otherwise call into the reclaimed section from outside it.
#if defined(DSI_PLATFORM) && !defined(DSI_NTR_BUILD)
#define DSI_TWL_BOOT_CODE DSI_BOOT_CODE
#else
#define DSI_TWL_BOOT_CODE
#endif

// Plain DS: code of the screens outside a world (title screen, world list, create
// world, save conversion), in section "dsimenu". While a world runs its RAM is lent to
// that world and the code is read back from the .nds file before it runs again
// (dsi/system/DsiMenuCode.h). Only for functions that nothing calls during play: no
// constructor of a screen that game code creates, nothing the HUD or the renderer
// uses. The section attribute also keeps GCC from folding them with identical game
// functions (ipa-icf compares sections).
//
// DSi: the same functions stay in RAM, compiled for size ("cold") -- the menus outside
// a world do not need the speed of the game's own code.
#if defined(DSI_NTR_BUILD)
#define DSI_MENU_CODE __attribute__((noinline, section("dsimenu")))
#elif defined(DSI_PLATFORM)
#define DSI_MENU_CODE __attribute__((cold))
#else
#define DSI_MENU_CODE
#endif
