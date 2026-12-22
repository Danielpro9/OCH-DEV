#pragma once

#include <cstddef>

// Plain DS (4 MB): the code of the screens outside a world -- title screen, world
// list, create world, save conversion (DSI_MENU_CODE, platform/BootCode.h) -- is not
// needed while a world runs. Its RAM is lent to that world (the generation task's
// 32 KB block buffer) and the code is read back from the game's own .nds file before
// any of it runs again.
//
// - boot(): once, after start-up. Finds the .nds file and checks that the bytes it
//   holds for that code are the ones in RAM; if not, nothing is ever lent (the code
//   simply stays, as before).
// - reclaim(): from the main loop, where no screen code is on the stack, while a
//   world runs and no menu screen object exists.
// - restore(): before menu code may run (leaving a world, or showing a menu screen):
//   the holder of the lent RAM gives it back (revoke callback), then the code is read
//   from the card. Blocking, ~40 KB.
namespace DsiMenuCode
{
#if defined(DSI_NTR_BUILD)
// A member of every screen class whose code is in "dsimenu": while one exists the
// code is not lent, and making one reads the code back first.
struct LiveScreen
{
	LiveScreen();
	LiveScreen(const LiveScreen &) : LiveScreen() {}
	LiveScreen &operator=(const LiveScreen &) { return *this; }
	~LiveScreen();
};
void boot();
void reclaim();
void restore();
bool resident();
// The lent RAM: one holder at a time. revoke(holder) must giveArena() it back
// (restore() calls it). Null when nothing is lent or it is taken.
void *takeArena(std::size_t bytes, void (*revoke)(void *), void *holder);
void giveArena(void *p);
#else
inline void boot() {}
inline void reclaim() {}
inline void restore() {}
inline bool resident() { return true; }
inline void *takeArena(std::size_t, void (*)(void *), void *) { return nullptr; }
inline void giveArena(void *) {}
#endif
}
