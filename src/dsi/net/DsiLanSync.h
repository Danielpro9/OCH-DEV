#pragma once

// "Open to LAN", replicated-world mode.
//
// Both consoles run their OWN world: the guest generates its terrain from the
// host's seed (same generator, same result), so no terrain ever crosses the
// radio. What does cross it, over DsiLocalLink's reliable byte stream, is
// small: where each player is and what they hold, the blocks that change,
// chat, and the time of day. Each console can walk anywhere on its own.
//
// Same module on both sides; the first exchange (Hello / Welcome) is the only
// asymmetric part: the host tells the guest the world's parameters and where
// it is, the guest builds that world locally and then says it is ready.

#include <string>

class Minecraft;
class World;

class DsiLanSync
{
public:
    // Every game tick (20 Hz). A cheap no-op while the link is off.
    static void tick(Minecraft *mc);

    // End of a game tick: sends what this tick changed right away instead of
    // waiting for the next one.
    static void afterTick(Minecraft *mc);

    // Once per rendered frame: pushes queued output onto the link.
    static void frame();

    // The world is about to be replaced (portal, Save & Quit). Detaches from
    // it while it is still alive. `leaving`: not coming back to a world, so
    // the session ends too.
    static void onLeavingWorld(World *oldWorld, bool leaving);

    // Ends the session (the link itself is stopped by the caller).
    static void shutdown();

    // ---- guest: join flow, driven by GuiDsiLanJoin
    // True once the host has described its world.
    static bool welcomeReady();
    // Builds the host's world locally (blocking, shows the loading screen).
    static void startGuestWorld(Minecraft *mc);

    // ---- both
    static bool peerConnected();      // the other console is in the session
    static const char *peerName();
    static void localSaid(const std::string &message); // chat line to send
};
