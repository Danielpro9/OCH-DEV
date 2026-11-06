#include "DsiLocalLink.h"
#include "DsiLinkStream.h"

#include "dsi/arm7/DsiArm7WifiGate.h"
#include "platform/Log.h"

#include <cstring>

#include "java/System.h"

#include <dswifi9.h>
#include <nds.h>

// Internal to dswifi9 (not in dswifi9.h) but exported by the library.
extern "C" void Wifi_Update(void);

namespace
{

// Identifies this game's hosts among everything else that beacons nearby.
// Official DS games use 0x0040yyyy; this is just another value of that form.
constexpr std::uint32_t kGameId = 0x0040C0DEu;
constexpr const char *kSsid = "OptiCraft";
constexpr int kChannel = 6;

// Sizes handed to Wifi_MultiplayerHostMode()/ClientMode() for the CMD/REPLY
// transfers. They are unused (everything rides on plain data frames, whose
// size is unrestricted) but the calls require a value.
constexpr std::size_t kHostPacketSize = 8;
constexpr std::size_t kClientPacketSize = 8;

constexpr std::size_t kStreamTx = 48 * 1024;
constexpr std::size_t kStreamRx = 32 * 1024;

DsiLinkStream s_stream;
bool s_streamUp = false;
unsigned s_peerGeneration = 0;
int s_lastPeers = 0;
// The radio can stay "associated" for a long time after the other console has
// frozen or been switched off. No frame at all for this long means it is gone.
constexpr unsigned kSilenceMs = 90 * 1000; // a console may spend a long while building the world
unsigned s_lastRxMs = 0;
unsigned s_lastPumpMs = 0;
bool s_timedOut = false;

DsiLocalLink::State s_state = DsiLocalLink::Off;
bool s_isHost = false;
int s_frames = 0;       // frames spent in the current state
int s_scanFrames = 0;
bool s_radioUp = false; // Wifi_InitDefault() succeeded and Wifi_Deinit() has not run
const char *s_failure = "";

DsiLocalLink::HostEntry s_hosts[DsiLocalLink::kMaxHosts];
Wifi_AccessPoint s_hostAp[DsiLocalLink::kMaxHosts];
int s_hostCount = 0;

// Frames received by the packet handlers (interrupt context): copied here,
// consumed by tick().
constexpr int kRingSlots = 64; // ~16 KB; a console busy generating terrain can go half a second between pumps
struct RxSlot
{
    std::uint16_t len;
    std::uint8_t data[DsiLinkStream::kFrameMax + DsiLinkStream::kRadioSlack + 2];
};
RxSlot s_ring[kRingSlots];
volatile std::uint8_t s_ringHead = 0; // next slot to write
volatile std::uint8_t s_ringTail = 0; // next slot to read

// Diagnostic counters (the log line in pumpStream()); written from the
// interrupt handlers, read from the main thread.
volatile unsigned s_syncCalls = 0;

// The stock library is built with lwIP: there, FIFO syncs from the ARM7 only
// wake a cothread (wifi_update_thread) that Wifi_InitDefault() creates ONLY
// when the IP stack is initialised -- which WIFI_LOCAL_ONLY skips. Nothing
// would ever process received frames. So take over the FIFO channel and run
// Wifi_Update() directly, exactly as the non-lwIP build of the library does.
void wifiSyncHandler(u32 value, void *)
{
    (void)value;
    ++s_syncCalls;
    Wifi_Update();
}

volatile unsigned s_rxIrqFrames = 0, s_rxIrqRejected = 0, s_rxIrqRingFull = 0, s_rxIrqLastLen = 0;
unsigned s_txOk = 0, s_txFail = 0, s_logPhase = 0, s_logLines = 0;

void ringPushFromPacket(int base, int len)
{
    ++s_rxIrqFrames;
    s_rxIrqLastLen = static_cast<unsigned>(len);
    if (len < static_cast<int>(DsiLinkStream::kHeader) ||
        len > static_cast<int>(DsiLinkStream::kFrameMax + DsiLinkStream::kRadioSlack))
    {
        ++s_rxIrqRejected;
        return;
    }
    const std::uint8_t next = static_cast<std::uint8_t>((s_ringHead + 1) % kRingSlots);
    if (next == s_ringTail)
    {
        ++s_rxIrqRingFull; // the stream layer re-requests whatever was lost
        return;
    }
    RxSlot &slot = s_ring[s_ringHead];
    Wifi_RxRawReadPacket(static_cast<u32>(base), static_cast<u32>((len + 1) & ~1), slot.data);
    slot.len = static_cast<std::uint16_t>(len);
    s_ringHead = next;
}

void onFromHost(Wifi_MPPacketType type, int base, int len)
{
    if (type == WIFI_MPTYPE_DATA)
        ringPushFromPacket(base, len);
}

void onFromClient(Wifi_MPPacketType type, int aid, int base, int len)
{
    (void)aid;
    if (type == WIFI_MPTYPE_DATA)
        ringPushFromPacket(base, len);
}

void setState(DsiLocalLink::State state)
{
    s_state = state;
    s_frames = 0;
}

void fail(const char *why)
{
    MC_LOG_ERROR("lan", "link failed: %s\n", why);
    s_failure = why;
    setState(DsiLocalLink::Failed);
}

void resetRing()
{
    s_ringHead = 0;
    s_ringTail = 0;
}

// UTF-16LE beacon name -> plain ASCII (anything else becomes '?').
void asciiName(const u16 *src, int count, char *dst, int cap)
{
    int n = 0;
    for (int i = 0; i < count && n < cap - 1; ++i)
    {
        const u16 c = src[i];
        if (c == 0)
            break;
        dst[n++] = (c >= 32 && c < 127) ? static_cast<char>(c) : '?';
    }
    dst[n] = '\0';
}

void refreshHosts()
{
    int count = Wifi_GetNumAP();
    if (count < 0)
        count = 0;
    int kept = 0;
    for (int i = 0; i < count && kept < DsiLocalLink::kMaxHosts; ++i)
    {
        Wifi_AccessPoint ap;
        if (Wifi_GetAPData(i, &ap) != WIFI_RETURN_OK)
            continue;
        if (ap.nintendo.game_id != kGameId)
            continue;
        DsiLocalLink::HostEntry &entry = s_hosts[kept];
        asciiName(ap.nintendo.name, ap.nintendo.name_len, entry.name, sizeof(entry.name));
        if (entry.name[0] == '\0')
            std::strncpy(entry.name, "Nintendo DS", sizeof(entry.name));
        std::strncpy(entry.ssid, ap.ssid, sizeof(entry.ssid) - 1);
        entry.ssid[sizeof(entry.ssid) - 1] = '\0';
        entry.players = ap.nintendo.players_current;
        entry.maxPlayers = ap.nintendo.players_max;
        entry.open = ap.nintendo.allows_connections != 0;
        entry.rssi = ap.rssi;
        s_hostAp[kept] = ap;
        ++kept;
    }
    s_hostCount = kept;
}

// Brings the chip up in DS-compatible local multiplayer mode. Blocks for the
// few frames the ARM7 needs to answer; called from tick() only after the
// "Activating Wi-Fi" screen has been drawn at least once.
bool initRadio()
{
    // The ARM7 only services the chip once it has been told it is wanted
    // (see DsiArm7WifiGate.h).
    fifoSendValue32(DSI_ARM7_WIFI_REQUESTED_CHANNEL, 1);

    if (Wifi_CheckInit())
    {
        // An earlier session (or the internet client) left the library up.
        Wifi_DisableWifi();
        swiWaitForVBlank();
        swiWaitForVBlank();
        Wifi_Deinit();
    }

    // Local multiplayer only works in DS-compatible mode, and not needing the
    // IP stack saves over 100 KB of RAM.
    if (!Wifi_InitDefault(INIT_ONLY | WIFI_LOCAL_ONLY | WIFI_DS_MODE_ONLY))
        return false;
    fifoSetValue32Handler(FIFO_DSWIFI, wifiSyncHandler, 0);
    s_radioUp = true;
    return true;
}

// DsiLinkStream's transmit hook: one frame to the peer.
bool linkTxRaw(const std::uint8_t *frame, std::size_t length)
{
    if (s_isHost)
    {
        const std::uint16_t mask = Wifi_MultiplayerGetClientMask();
        for (int aid = 1; aid <= 15; ++aid)
        {
            if (mask & (1u << aid))
                return Wifi_MultiplayerHostToClientDataTxFrame(aid, frame, length) >= 0;
        }
        return false;
    }
    return Wifi_MultiplayerClientToHostDataTxFrame(frame, length) >= 0;
}

bool linkTx(void *, const std::uint8_t *frame, std::size_t length)
{
    const bool ok = linkTxRaw(frame, length);
    if (ok)
        ++s_txOk;
    else
        ++s_txFail;
    return ok;
}

void streamStart()
{
    s_stream.init(linkTx, nullptr, kStreamTx, kStreamRx);
    s_streamUp = false;
    s_lastPeers = 0;
}

} // namespace

void DsiLocalLink::startHost()
{
    if (s_state != Off)
        return;
    s_isHost = true;
    s_failure = "";
    resetRing();
    streamStart();
    MC_LOG_INFO("lan", "host: activating Wi-Fi\n");
    setState(RadioStarting);
}

void DsiLocalLink::startGuest()
{
    if (s_state != Off)
        return;
    s_isHost = false;
    s_failure = "";
    s_hostCount = 0;
    resetRing();
    streamStart();
    MC_LOG_INFO("lan", "guest: activating Wi-Fi\n");
    setState(RadioStarting);
}

void DsiLocalLink::stop()
{
    if (s_state == Off)
        return;
    MC_LOG_INFO("lan", "link stopping\n");
    if (s_radioUp)
    {
        Wifi_IdleMode();
        Wifi_DisableWifi();
        swiWaitForVBlank();
        swiWaitForVBlank();
        Wifi_Deinit();
        s_radioUp = false;
    }
    s_hostCount = 0;
    resetRing();
    s_streamUp = false;
    s_stream.release();
    setState(Off);
}

namespace
{
// Moves received frames into the stream, and runs its sender/retransmit
// logic, while a peer is attached.
unsigned nowMs()
{
    return static_cast<unsigned>(System::nanoTime() / 1000000LL);
}

void pumpStream()
{
    const unsigned now = nowMs();
    s_lastPumpMs = now;
    const int peers = DsiLocalLink::peerCount();
    if (peers > 0 && !s_streamUp && !s_timedOut)
    {
        s_stream.reset();
        s_lastRxMs = now;
        s_streamUp = true;
        ++s_peerGeneration;
        s_logPhase = 0;
        s_logLines = 0;
        s_txOk = s_txFail = 0;
        s_rxIrqFrames = s_rxIrqRejected = s_rxIrqRingFull = 0;
        MC_LOG_INFO("lan", "stream up (peer #%u)\n", s_peerGeneration);
    }
    else if (peers == 0 && s_streamUp)
    {
        s_streamUp = false;
        MC_LOG_WARN("lan", "stream down (peer left)\n");
    }
    if (peers == 0)
        s_timedOut = false;
    s_lastPeers = peers;

    if (s_streamUp)
    {
        if (s_ringTail != s_ringHead)
            s_lastRxMs = now;
        else if (now - s_lastRxMs > kSilenceMs)
        {
            s_streamUp = false;
            s_timedOut = true;
            MC_LOG_WARN("lan", "stream down (peer silent for %u ms)\n", now - s_lastRxMs);
        }
    }

    while (s_ringTail != s_ringHead)
    {
        const RxSlot &slot = s_ring[s_ringTail];
        if (s_streamUp)
            s_stream.onFrame(slot.data, slot.len);
        s_ringTail = static_cast<std::uint8_t>((s_ringTail + 1) % kRingSlots);
    }
    if (s_streamUp)
        s_stream.tick(now);

    // One diagnostic line every ~2 s while a peer is attached: which
    // direction carries frames, and what the stream layer makes of them.
    // Info level (a Warning commits the log to the SD card at once, a
    // hitch of up to a second), except every 10th line so that a console
    // that freezes still leaves a recent trace behind.
    if (s_streamUp && s_logLines < 600 && ++s_logPhase >= 120)
    {
        s_logPhase = 0;
        const bool urgent = (++s_logLines % 10) == 0;
        const DsiLinkStream::Stats &st = s_stream.stats();
        McLog::write(urgent ? McLog::Level::Warning : McLog::Level::Info, "lan", "stats %s: sync=%u radioTx ok=%u fail=%u | radioRx irq=%u rej=%u ringFull=%u lastLen=%u | "
                           "stream in=%u/%uB out=%u/%uB bad=%u dup=%u ooo=%u refused=%u rexmit=%u inflight=%d backlog=%u exp=%u base=%u\n",
            s_isHost ? "host" : "guest", s_syncCalls, s_txOk, s_txFail, s_rxIrqFrames, s_rxIrqRejected, s_rxIrqRingFull, s_rxIrqLastLen,
            st.framesIn, st.dataBytesIn, st.framesOut, st.dataBytesOut, st.badFrames, st.duplicates, st.outOfOrder,
            st.txRefused, s_stream.retransmits(), s_stream.framesInFlight(), (unsigned)s_stream.txBacklog(),
            (unsigned)s_stream.expectedSeq(), (unsigned)s_stream.baseSeq());
    }
}
} // namespace

void DsiLocalLink::tick()
{
    tickState();
    pumpStream();
}

// Transport only (no world access): called from inside long jobs so that
// acknowledgements and retransmissions keep flowing, and the receive ring does
// not overflow, while the game thread is busy generating terrain.
void DsiLocalLink::service()
{
    if (s_state == Off || s_state == Failed || !s_streamUp)
        return;
    if (nowMs() - s_lastPumpMs < 4)
        return;
    pumpStream();
}

void DsiLocalLink::tickState()
{
    if (s_state == Off || s_state == Failed)
        return;
    ++s_frames;

    switch (s_state)
    {
    case RadioStarting:
        // Give the screen a few frames to show "Activating Wi-Fi chip module"
        // before the (blocking) hardware bring-up.
        if (s_frames < 4)
            return;
        if (!initRadio())
        {
            fail("Could not start the Wi-Fi chip");
            return;
        }
        if (s_isHost)
        {
            if (Wifi_MultiplayerHostMode(kMaxClients, kHostPacketSize, kClientPacketSize) != 0)
            {
                fail("Host mode refused");
                return;
            }
            Wifi_MultiplayerFromClientSetPacketHandler(onFromClient);
            setState(HostStarting);
        }
        else
        {
            if (Wifi_MultiplayerClientMode(kClientPacketSize) != 0)
            {
                fail("Client mode refused");
                return;
            }
            Wifi_MultiplayerFromHostSetPacketHandler(onFromHost);
            setState(GuestStarting);
        }
        return;

    case HostStarting:
        if (!Wifi_LibraryModeReady())
        {
            if (s_frames > 60 * 8)
                fail("Wi-Fi chip did not enter host mode");
            return;
        }
        Wifi_SetChannel(kChannel);
        Wifi_MultiplayerAllowNewClients(true);
        if (Wifi_BeaconStart(kSsid, kGameId) < 0)
        {
            fail("Could not start the beacon");
            return;
        }
        MC_LOG_INFO("lan", "host: beacon started (channel %d)\n", kChannel);
        setState(Hosting);
        return;

    case Hosting:
        return;

    case GuestStarting:
        if (!Wifi_LibraryModeReady())
        {
            if (s_frames > 60 * 8)
                fail("Wi-Fi chip did not enter client mode");
            return;
        }
        Wifi_ScanMode();
        s_scanFrames = 0;
        MC_LOG_INFO("lan", "guest: scanning\n");
        setState(Scanning);
        return;

    case Scanning:
        if (++s_scanFrames >= 20)
        {
            s_scanFrames = 0;
            refreshHosts();
        }
        return;

    case Joining:
    {
        const int status = Wifi_AssocStatus();
        if (status == ASSOCSTATUS_ASSOCIATED)
        {
            MC_LOG_INFO("lan", "guest: joined host\n");
            setState(Connected);
            return;
        }
        if (status == ASSOCSTATUS_CANNOTCONNECT || s_frames > 60 * 20)
        {
            MC_LOG_WARN("lan", "guest: join failed (status %d)\n", status);
            s_failure = "Could not join that host";
            // Back to the list: client mode must be re-entered to scan again.
            Wifi_MultiplayerClientMode(kClientPacketSize);
            setState(GuestStarting);
        }
        return;
    }

    case Connected:
        if (Wifi_AssocStatus() != ASSOCSTATUS_ASSOCIATED)
        {
            if (s_frames > 60)
            {
                MC_LOG_WARN("lan", "guest: connection to host lost\n");
                s_failure = "Connection to the host was lost";
                Wifi_MultiplayerClientMode(kClientPacketSize);
                setState(GuestStarting);
            }
        }
        else
            s_frames = 0;
        return;

    default:
        return;
    }
}

DsiLocalLink::State DsiLocalLink::state()
{
    return s_state;
}

bool DsiLocalLink::isHost()
{
    return s_isHost;
}

const char *DsiLocalLink::failureText()
{
    return s_failure;
}

int DsiLocalLink::peerCount()
{
    if (s_isHost)
        return s_state == Hosting ? Wifi_MultiplayerGetNumClients() : 0;
    return s_state == Connected ? 1 : 0;
}

int DsiLocalLink::hostCount()
{
    return s_state == Scanning ? s_hostCount : 0;
}

bool DsiLocalLink::hostEntryAt(int index, HostEntry &out)
{
    if (s_state != Scanning || index < 0 || index >= s_hostCount)
        return false;
    out = s_hosts[index];
    return true;
}

bool DsiLocalLink::joinHost(int index)
{
    if (s_state != Scanning || index < 0 || index >= s_hostCount || !s_hosts[index].open)
        return false;
    s_failure = "";
    MC_LOG_INFO("lan", "guest: joining '%s'\n", s_hosts[index].ssid);
    Wifi_ConnectOpenAP(&s_hostAp[index]);
    setState(Joining);
    return true;
}

bool DsiLocalLink::streamReady()
{
    return s_streamUp;
}

std::size_t DsiLocalLink::streamWrite(const void *data, std::size_t length)
{
    return s_streamUp ? s_stream.write(data, length) : 0;
}

std::size_t DsiLocalLink::streamRead(void *out, std::size_t length)
{
    return s_streamUp ? s_stream.read(out, length) : 0;
}

std::size_t DsiLocalLink::streamFree()
{
    return s_streamUp ? s_stream.txFree() : 0;
}

std::size_t DsiLocalLink::streamBacklog()
{
    return s_streamUp ? s_stream.txBacklog() : 0;
}

unsigned DsiLocalLink::peerGeneration()
{
    return s_peerGeneration;
}
