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
// Stage 1 carries chat-sized messages (enough to prove the link on hardware);
// world data rides on the same send/recv pair in the next stage.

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
    static constexpr int kMaxMessage = 80;     // bytes of text per message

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

    // Chat-sized messages. send() goes to the host (guest) or to every guest
    // (host). popMessage() returns false when nothing is waiting.
    static bool sendMessage(const char *text);
    static bool popMessage(char *out, std::size_t cap);
};
