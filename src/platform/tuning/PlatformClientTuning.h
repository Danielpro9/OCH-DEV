#pragma once

// -----------------------------------------------------------------------------
// Client lifecycle policies
// -----------------------------------------------------------------------------
// These describe behavior, not hardware APIs. Minecraft.cpp should consume these
// neutral names rather than branching on Wii/PS2 directly.
#if PLATFORM_PS2 || PLATFORM_DSI
#  define PLATFORM_LOAD_TERRAIN_MIN_MS             PS2_LOAD_TERRAIN_MIN_MS
// DSi gets its own value inline, NOT via a dsi/tuning/*.h #undef+#define
// override: this file is included (platform/PlatformTuning.h) AFTER
// platform/tuning/PlatformDsiTuning.h, which is where those overrides run --
// so a plain #define here, unconditionally reached for both PS2 and DSI,
// silently wins over whatever an earlier DSi override already set, with no
// warning. Real-hardware confirmation of exactly that: a dsi/tuning/
// DsiWorldTuning.h override of this same macro to 8000 (chasing a 6.97s
// world-entry stall this value's own too-short 2500 default was a root
// cause of) had zero effect -- the next debug.log still reported "warmup
// capped: built 0/18 sections in 2500ms" verbatim, proving the earlier
// override never survived to here. PLATFORM_DSI is always defined 0 or 1
// (PlatformConfig.h), so branching on it directly in the value expression,
// same pattern PLATFORM_MAX_RENDERER_UPDATES_PER_FRAME's own PC_LEGACY
// ternary already uses below in this file's family, is the fix that
// actually survives -- not a file this one is included after.
#  define PLATFORM_LOAD_TERRAIN_WARMUP_MS          (PLATFORM_DSI ? 8000 : PS2_LOAD_TERRAIN_WARMUP_MS)
#  define PLATFORM_PRELOAD_LIGHTING_STEPS          4
#  define PLATFORM_UNLOAD_AFTER_PRELOAD             0
#  define PLATFORM_DEFER_PORTAL_TRANSITION          0
#elif PLATFORM_WII
#  define PLATFORM_LOAD_TERRAIN_MIN_MS             PLATFORM_WII_LOAD_MIN_MS
#  define PLATFORM_LOAD_TERRAIN_WARMUP_MS          PLATFORM_WII_LOAD_WARMUP_MS
#  define PLATFORM_PRELOAD_LIGHTING_STEPS          0
#  define PLATFORM_UNLOAD_AFTER_PRELOAD             0
#  define PLATFORM_DEFER_PORTAL_TRANSITION          1
#else
#  define PLATFORM_LOAD_TERRAIN_MIN_MS             0
#  define PLATFORM_LOAD_TERRAIN_WARMUP_MS          0
#  define PLATFORM_PRELOAD_LIGHTING_STEPS          0
#  define PLATFORM_UNLOAD_AFTER_PRELOAD             1
#  define PLATFORM_DEFER_PORTAL_TRANSITION          0
#endif

#if PLATFORM_PS2 || PLATFORM_DSI
// DSi takes the PS2 branch here too: no real thread backend exists for it
// (see platform/Thread.cpp -- DSi has no LWP-style thread API the way Wii
// does), and this "keep a background thread alive doing nothing" hack is a
// Windows timer-resolution workaround that is meaningless on a console
// regardless. PLATFORM_CLIENT_PAID_CHECK/SYNC_STATS_ON_GUI_CHANGE are
// account/network features neither PS2 nor an offline DSi cartridge needs.
#  define PLATFORM_CLIENT_TIMER_HACK_THREAD          0
#  define PLATFORM_CLIENT_PAID_CHECK                 0
#  define PLATFORM_SYNC_STATS_ON_GUI_CHANGE          0
#  define PLATFORM_EXIT_PROCESS_ON_SHUTDOWN          0
#  define PLATFORM_RETURN_TO_MENU_ON_OOM             0
#  define PLATFORM_RELEASE_OLD_WORLD_BEFORE_PORTAL   0
#elif PLATFORM_WII
#  define PLATFORM_CLIENT_TIMER_HACK_THREAD          0
#  define PLATFORM_CLIENT_PAID_CHECK                 0
#  define PLATFORM_SYNC_STATS_ON_GUI_CHANGE          0
#  define PLATFORM_EXIT_PROCESS_ON_SHUTDOWN          1
#  if WII_OOM_ERROR_SCREEN
#    define PLATFORM_RETURN_TO_MENU_ON_OOM           0
#  else
#    define PLATFORM_RETURN_TO_MENU_ON_OOM           1
#  endif
#  define PLATFORM_RELEASE_OLD_WORLD_BEFORE_PORTAL   1
#else
#  define PLATFORM_CLIENT_TIMER_HACK_THREAD          1
#  ifdef NO_NETWORK
#    define PLATFORM_CLIENT_PAID_CHECK               0
#  else
#    define PLATFORM_CLIENT_PAID_CHECK               1
#  endif
#  define PLATFORM_SYNC_STATS_ON_GUI_CHANGE          1
#  define PLATFORM_EXIT_PROCESS_ON_SHUTDOWN          1
#  define PLATFORM_RETURN_TO_MENU_ON_OOM             0
#  define PLATFORM_RELEASE_OLD_WORLD_BEFORE_PORTAL   0
#endif
