#pragma once

// DSi/DS direct wireless link ("Open to LAN"): two consoles talk to each other
// with no router, exactly like the official DS multiplayer games -- one
// console is the host (an access point announcing itself with a Nintendo
// beacon), the other scans for hosts and joins. Built on DSWiFi's local
// multiplayer mode (dswifi9.h, "Local multiplayer utilities").
//
// The chip stays completely off until startHost()/startGuest() is called, and
// goes back off (Wifi_Deinit) in stop(): a single-player session never pays
// for it.
//
// Everything here is polled from the main thread (tick(), once per frame; the
// radio itself is driven by the ARM7). The packet handlers DSWiFi calls run
// inside an interrupt, so they only copy bytes into a small ring buffer --
// no allocation, no printing, no locking.
//
// On top of the raw frames sits DsiLinkStream, a reliable ordered byte stream;
// the game talks the normal multiplayer protocol over it.

#include <cstddef>
#include <cstdint>

class DsiLocalLink
{
public:
    enum State
    {
        Off,
        RadioStarting,   // "Activating Wi-Fi chip module"
        HostStarting,    // switching the chip to host mode / starting the beacon
        Hosting,         // beacon on, accepting players
        GuestStarting,   // switching the chip to client mode
        Scanning,        // looking for hosts
        Joining,         // associating with the chosen host
        Connected,       // guest: associated with the host
        Failed           // see failureText()
    };

    static constexpr int kMaxHosts = 6;
    static constexpr int kMaxClients = 1;      // 2 players total for now
    static constexpr int kMaxMessage = 80;     // (unused now; kept for the lobby screens)

    struct HostEntry
    {
        char name[24];
        char ssid[33];
        std::uint8_t players;
        std::uint8_t maxPlayers;
        bool open; // accepts new players right now
        std::int16_t rssi;
    };

    static void startHost();
    static void startGuest();
    static void stop();
    static void tick();
    // Cheap, rate-limited transport pump for long-running loops (see .cpp).
    static void service();

    static State state();
    static bool active() { return state() != Off; }
    static bool isHost();
    static const char *failureText();

    // Host: number of connected guests. Guest: 1 while connected.
    static int peerCount();

    // Guest only: hosts currently in range (refreshed by tick()).
    static int hostCount();
    static bool hostEntryAt(int index, HostEntry &out);
    static bool joinHost(int index);

    // The reliable byte stream between the two consoles (valid while the link
    // is up). The multiplayer session (guest: NetworkManager, host:
    // DsiLanServer) reads and writes this like a socket.
    static bool streamReady();                      // a peer is attached
    static std::size_t streamWrite(const void *data, std::size_t length);
    static std::size_t streamRead(void *out, std::size_t length);
    static std::size_t streamFree();                // bytes the send queue can still take
    static std::size_t streamBacklog();             // bytes queued and not yet acknowledged
    // Counts up every time a (new) peer attaches: lets the host tell a fresh
    // guest from the one it was already serving.
    static unsigned peerGeneration();

private:
    static void tickState();
};
