#pragma once

// Host side of "Open to LAN": a tiny in-process server that speaks the stock
// 1.2.5 multiplayer protocol to the guest's existing client
// (NetClientHandler / WorldClient) over DsiLocalLink's byte stream.
//
// The host keeps playing its own single-player world. The guest sees that
// world as a "server": chunks are streamed to it, block changes are mirrored
// as they happen, the host player appears as another player and the guest is
// an EntityOtherPlayerMP in the host's world. Creative-style guest for now;
// mobs and survival inventories come later.

#include <string>

class Minecraft;

class DsiLanServer
{
public:
    // Called every game tick (20 Hz) while hosting. A cheap no-op when the
    // link is off or nobody has joined.
    static void tick(Minecraft *mc);

    // Drops the guest (if any), removes its entity and stops watching the world.
    // kickGuest: tell the guest why before dropping it (the host is leaving
    // the world); otherwise it is dropped silently (the room was closed).
    static void shutdown(bool kickGuest = false);

    static bool guestConnected();
    static const char *guestName();

    // The host typed something in the chat: show it to the guest too.
    static void hostSaid(const std::string &message);
};
