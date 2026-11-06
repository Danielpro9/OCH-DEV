#include "DsiLanSync.h"

#include "DsiLocalLink.h"

#include "client/Minecraft.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/EntityOtherPlayerMP.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/GuiDisconnected.h"
#include "net/minecraft/src/GuiIngame.h"
#include "net/minecraft/src/GuiMainMenu.h"
#include "net/minecraft/src/IChunkProvider.h"
#include "net/minecraft/src/ISaveFormat.h"
#include "net/minecraft/src/IWorldAccess.h"
#include "net/minecraft/src/InventoryPlayer.h"
#include "net/minecraft/src/ItemStack.h"
#include "net/minecraft/src/MathHelper.h"
#include "net/minecraft/src/PlayerControllerCreative.h"
#include "net/minecraft/src/PlayerControllerSP.h"
#include "net/minecraft/src/Session.h"
#include "net/minecraft/src/World.h"
#include "net/minecraft/src/WorldInfo.h"
#include "net/minecraft/src/WorldProvider.h"
#include "net/minecraft/src/WorldSettings.h"
#include "net/minecraft/src/WorldType.h"
#include "platform/Log.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{

constexpr std::uint8_t kVersion = 1;
constexpr const char *kGuestSave = "LAN_Guest";

enum Msg : std::uint8_t
{
    MHello = 1,   // guest -> host: version, name
    MWelcome = 2, // host -> guest: the world's parameters and where the host is
    MReady = 3,   // guest -> host: the guest's world is up
    MPlayer = 0x10,
    MBlocks = 0x11,
    MChat = 0x12,
    MTime = 0x13,
    MBye = 0x14,
    MKeep = 0x15,
};

enum class Phase
{
    Idle,
    HostAwaitHello,
    HostAwaitReady,
    GuestAwaitWelcome,
    GuestWelcomed, // the join screen builds the world
    Active,
};

// ------------------------------------------------------------ byte helpers

struct Writer
{
    std::vector<std::uint8_t> &b;
    std::size_t start;
    Writer(std::vector<std::uint8_t> &out, std::uint8_t type) : b(out), start(out.size())
    {
        b.push_back(0);
        b.push_back(0);
        b.push_back(type);
    }
    void u8(std::uint32_t v) { b.push_back(static_cast<std::uint8_t>(v)); }
    void u16(std::uint32_t v) { u8(v); u8(v >> 8); }
    void i32(std::int32_t v) { u16(static_cast<std::uint32_t>(v) & 0xFFFF); u16(static_cast<std::uint32_t>(v) >> 16); }
    void i64(std::int64_t v) { i32(static_cast<std::int32_t>(v & 0xFFFFFFFF)); i32(static_cast<std::int32_t>(v >> 32)); }
    void str(const std::string &s)
    {
        const std::size_t n = std::min<std::size_t>(s.size(), 60);
        u8(static_cast<std::uint32_t>(n));
        b.insert(b.end(), s.begin(), s.begin() + n);
    }
    void finish()
    {
        const std::size_t len = b.size() - start - 2;
        b[start] = static_cast<std::uint8_t>(len);
        b[start + 1] = static_cast<std::uint8_t>(len >> 8);
    }
};

struct Reader
{
    const std::uint8_t *p;
    std::size_t n;
    std::size_t pos = 0;
    bool ok = true;
    Reader(const std::uint8_t *data, std::size_t size) : p(data), n(size) {}
    std::uint32_t u8()
    {
        if (pos >= n) { ok = false; return 0; }
        return p[pos++];
    }
    std::uint32_t u16() { const std::uint32_t lo = u8(); return lo | (u8() << 8); }
    std::int32_t i32() { const std::uint32_t lo = u16(); return static_cast<std::int32_t>(lo | (u16() << 16)); }
    std::int64_t i64()
    {
        const std::uint32_t lo = static_cast<std::uint32_t>(i32());
        return static_cast<std::int64_t>(lo) | (static_cast<std::int64_t>(i32()) << 32);
    }
    std::string str()
    {
        const std::size_t len = u8();
        std::string s;
        for (std::size_t i = 0; i < len && ok; ++i)
            s.push_back(static_cast<char>(u8()));
        return s;
    }
};

// ----------------------------------------------------------------- state

constexpr std::size_t kOutSoftLimit = 3000;    // stop generating new traffic beyond this
constexpr std::size_t kInHardLimit = 24 * 1024;
constexpr std::size_t kMaxDirty = 8192;
constexpr std::size_t kMaxPending = 6000;
constexpr int kMaxBlocksPerMessage = 64;

// Records the blocks the local world announces as changed. Echo of changes
// that came from the peer is suppressed with s_applying.
bool s_applying = false;
bool s_recording = false;

std::uint64_t packPos(int x, int y, int z)
{
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
           (static_cast<std::uint64_t>(static_cast<std::uint32_t>(z) & 0xFFFFFF) << 8) |
           static_cast<std::uint64_t>(y & 0xFF);
}
void unpackPos(std::uint64_t k, int &x, int &y, int &z)
{
    x = static_cast<std::int32_t>(k >> 32);
    std::int32_t zz = static_cast<std::int32_t>((k >> 8) & 0xFFFFFF);
    if (zz & 0x800000)
        zz |= ~0xFFFFFF;
    z = zz;
    y = static_cast<int>(k & 0xFF);
}

class BlockWatcher : public IWorldAccess
{
public:
    std::vector<std::uint64_t> dirty;

    void markBlockAndNeighborsNeedsUpdate(int_t i, int_t j, int_t k) override
    {
        if (s_applying || !s_recording || j < 0 || j > 127)
            return;
        if (dirty.size() < kMaxDirty)
            dirty.push_back(packPos(i, j, k));
    }
    void markBlockRangeNeedsUpdate(int_t, int_t, int_t, int_t, int_t, int_t) override {}
    void playSound(const jstring &, double, double, double, float, float) override {}
    void spawnParticle(const jstring &, double, double, double, double, double, double) override {}
    void obtainEntitySkin(Entity *) override {}
    void releaseEntitySkin(Entity *) override {}
    void updateAllRenderers() override {}
    void playRecord(const jstring &, int_t, int_t, int_t) override {}
    void doNothingWithTileEntity(int_t, int_t, int_t, TileEntity *) override {}
    void playAuxSFX(EntityPlayer *, int_t, int_t, int_t, int_t, int_t) override {}
};

struct Welcome
{
    std::int64_t seed = 0;
    int gameType = 0;
    bool mapFeatures = true, hardcore = false, limited = false;
    int worldTypeIndex = 0;
    int dim = 0;
    std::int64_t time = 0;
    std::int32_t x = 0, y = 0, z = 0; // 1/32 block, feet
    int yaw = 0, pitch = 0;
    std::string hostName;
};

struct RemoteState
{
    bool valid = false;
    int dim = 0;
    std::int32_t x = 0, y = 0, z = 0;
    int yaw = 0, pitch = 0;
    int flags = 0;
    int heldId = 0, heldDamage = 0;
    bool swingPending = false;
    bool dirty = false; // newer than what the entity shows
};

Phase s_phase = Phase::Idle;
unsigned s_generation = 0;
bool s_isHost = false;
std::string s_peerName = "Player";
std::string s_myName = "Player";

std::vector<std::uint8_t> s_in, s_out;
Welcome s_welcome;
bool s_byeReceived = false;
const char *s_leaveReason = nullptr;

World *s_liveWorld = nullptr;
BlockWatcher s_watcher;
World *s_watched = nullptr;

EntityOtherPlayerMP *s_remote = nullptr;
World *s_remoteWorld = nullptr;
RemoteState s_rs;
int s_lastHeldShown = -1;

std::unordered_map<std::uint64_t, std::uint16_t> s_pending; // block changes for chunks not built yet
unsigned s_pendingSweep = 0;

std::vector<std::string> s_chatOut;

// Guest arrival: hold the player at the host's spot until its terrain exists.
bool s_arriving = false;
int s_arriveTicks = 0;

int s_tick = 0;
int s_sinceState = 0, s_sinceKeep = 0, s_sinceTime = 0;
std::int32_t s_lastX = 0, s_lastY = 0, s_lastZ = 0;
int s_lastYaw = 0, s_lastPitch = 0, s_lastFlags = -1, s_lastHeld = -1;
bool s_swingSeen = false;
bool s_swingToSend = false;
unsigned s_statBlocksOut = 0, s_statBlocksIn = 0, s_statBlocksPending = 0;

std::int32_t toFixed(double v) { return MathHelper::floor_double(v * 32.0); }
int toAngle(float degrees) { return static_cast<int>(degrees * 256.0f / 360.0f) & 0xFF; }
float fromAngle(int a) { return static_cast<float>(a) * 360.0f / 256.0f; }

int dimensionOf(World *world)
{
    return world != nullptr && world->worldProvider != nullptr ? static_cast<int>(world->worldProvider->worldType) : 0;
}

bool chunkPopulated(World *world, int cx, int cz)
{
    IChunkProvider *provider = world->getIChunkProvider();
    if (provider == nullptr || !provider->chunkExists(cx, cz))
        return false;
    Chunk *c = world->getChunkFromChunkCoords(cx, cz);
    return c != nullptr && !c->isEmptyChunk() && c->isTerrainPopulated;
}

bool canQueue() { return s_out.size() < kOutSoftLimit; }

void flush()
{
    if (s_out.empty())
        return;
    const std::size_t n = DsiLocalLink::streamWrite(s_out.data(), s_out.size());
    if (n > 0)
        s_out.erase(s_out.begin(), s_out.begin() + static_cast<std::ptrdiff_t>(n));
}

bool remoteAlive()
{
    if (s_remote == nullptr || s_remoteWorld == nullptr || s_remoteWorld != s_liveWorld || s_remote->isDead)
        return false;
    for (Entity *e : s_remoteWorld->loadedEntityList)
        if (e == s_remote)
            return true;
    return false;
}

void removeRemote()
{
    if (s_remote != nullptr && remoteAlive())
        s_remote->setEntityDead();
    s_remote = nullptr;
    s_remoteWorld = nullptr;
}

void detachWatcher()
{
    if (s_watched != nullptr && s_watched == s_liveWorld)
        s_watched->removeWorldAccess(&s_watcher);
    s_watched = nullptr;
    s_watcher.dirty.clear();
    s_recording = false;
}

void say(Minecraft *mc, const std::string &text)
{
    if (mc != nullptr && mc->ingameGUI != nullptr && mc->theWorld != nullptr)
        mc->ingameGUI->addChatMessage(text);
}

void resetSession(const char *why)
{
    if (s_phase != Phase::Idle)
        MC_LOG_WARN("lan", "sync: session ends (%s) in=%u out=%u pending=%u\n", why, s_statBlocksIn, s_statBlocksOut,
            static_cast<unsigned>(s_pending.size()));
    removeRemote();
    detachWatcher();
    s_pending.clear();
    s_chatOut.clear();
    s_in.clear();
    s_out.clear();
    s_rs = RemoteState();
    s_arriving = false;
    s_phase = Phase::Idle;
    s_byeReceived = false;
}

// ---------------------------------------------------------------- sending

void sendHello(Minecraft *mc)
{
    s_myName = (mc != nullptr && mc->session != nullptr && !mc->session->username.empty()) ? mc->session->username : "Player";
    Writer w(s_out, MHello);
    w.u8(kVersion);
    w.str(s_myName);
    w.finish();
}

void sendWelcome(Minecraft *mc)
{
    World *world = mc->theWorld;
    WorldInfo *info = world->getWorldInfo();
    int typeIndex = 0;
    for (int i = 0; i < WorldType::WORLD_TYPE_COUNT; ++i)
        if (WorldType::worldTypes[i] != nullptr && WorldType::worldTypes[i] == info->getTerrainType())
            typeIndex = i;
    EntityPlayerSP *p = mc->thePlayer;
    s_myName = p->username.empty() ? "Host" : p->username;
    Writer w(s_out, MWelcome);
    w.u8(kVersion);
    w.i64(info->getSeed());
    w.u8(static_cast<std::uint32_t>(info->getGameType()));
    w.u8((info->isMapFeaturesEnabled() ? 1 : 0) | (info->isHardcoreModeEnabled() ? 2 : 0) | (info->isLimitedWorld() ? 4 : 0));
    w.u8(static_cast<std::uint32_t>(typeIndex));
    w.u8(static_cast<std::uint32_t>(dimensionOf(world) + 128));
    w.i64(world->getWorldTime());
    w.i32(toFixed(p->posX));
    w.i32(toFixed(p->boundingBox->minY));
    w.i32(toFixed(p->posZ));
    w.u8(static_cast<std::uint32_t>(toAngle(p->rotationYaw)));
    w.u8(static_cast<std::uint32_t>(toAngle(p->rotationPitch)));
    w.str(s_myName);
    w.finish();
}

void sendPlayerState(Minecraft *mc, bool force)
{
    EntityPlayerSP *p = mc->thePlayer;
    if (p == nullptr || !canQueue())
        return;
    if (p->swingProgressInt > 0 && !s_swingSeen)
        s_swingToSend = true;
    s_swingSeen = p->swingProgressInt > 0;

    const std::int32_t x = toFixed(p->posX), y = toFixed(p->boundingBox->minY), z = toFixed(p->posZ);
    const int yaw = toAngle(p->rotationYaw), pitch = toAngle(p->rotationPitch);
    ItemStack *held = p->inventory != nullptr ? p->inventory->getCurrentItem() : nullptr;
    const int heldId = held != nullptr ? held->itemID : 0;
    const int heldDamage = held != nullptr ? held->getItemDamage() : 0;
    int flags = p->isSneaking() ? 1 : 0;
    if (s_swingToSend)
        flags |= 2;
    const int heldKey = heldId * 4096 + (heldDamage & 0xFFF);

    const bool changed = x != s_lastX || y != s_lastY || z != s_lastZ || yaw != s_lastYaw || pitch != s_lastPitch ||
                         (flags & 1) != (s_lastFlags & 1) || heldKey != s_lastHeld || (flags & 2) != 0;
    if (!changed && !force)
        return;
    s_lastX = x; s_lastY = y; s_lastZ = z; s_lastYaw = yaw; s_lastPitch = pitch; s_lastFlags = flags; s_lastHeld = heldKey;
    s_swingToSend = false;

    Writer w(s_out, MPlayer);
    w.u8(static_cast<std::uint32_t>(dimensionOf(mc->theWorld) + 128));
    w.i32(x);
    w.i32(y);
    w.i32(z);
    w.u8(static_cast<std::uint32_t>(yaw));
    w.u8(static_cast<std::uint32_t>(pitch));
    w.u8(static_cast<std::uint32_t>(flags));
    w.u16(static_cast<std::uint32_t>(heldId));
    w.u16(static_cast<std::uint32_t>(heldDamage));
    w.finish();
    s_sinceState = 0;
}

void sendDirtyBlocks(Minecraft *mc)
{
    World *world = mc->theWorld;
    std::vector<std::uint64_t> &dirty = s_watcher.dirty;
    if (dirty.empty() || !canQueue())
        return;
    std::sort(dirty.begin(), dirty.end());
    dirty.erase(std::unique(dirty.begin(), dirty.end()), dirty.end());

    const int dim = dimensionOf(world);
    std::size_t taken = 0;
    while (taken < dirty.size() && canQueue())
    {
        // Entries for this message
        std::vector<std::uint64_t> batch;
        while (taken < dirty.size() && static_cast<int>(batch.size()) < kMaxBlocksPerMessage)
        {
            const std::uint64_t key = dirty[taken++];
            int x, y, z;
            unpackPos(key, x, y, z);
            if (!chunkPopulated(world, x >> 4, z >> 4))
                continue; // still being generated: part of the terrain, not an edit
            batch.push_back(key);
        }
        if (batch.empty())
            continue;
        Writer w(s_out, MBlocks);
        w.u8(static_cast<std::uint32_t>(dim + 128));
        w.u8(static_cast<std::uint32_t>(batch.size()));
        for (std::uint64_t key : batch)
        {
            int x, y, z;
            unpackPos(key, x, y, z);
            w.i32(x);
            w.i32(z);
            w.u8(static_cast<std::uint32_t>(y));
            w.u8(static_cast<std::uint32_t>(world->getBlockId(x, y, z)));
            w.u8(static_cast<std::uint32_t>(world->getBlockMetadata(x, y, z)));
            ++s_statBlocksOut;
        }
        w.finish();
    }
    dirty.erase(dirty.begin(), dirty.begin() + static_cast<std::ptrdiff_t>(taken));
}

// --------------------------------------------------------------- receiving

void applyBlock(World *world, int x, int y, int z, int id, int meta)
{
    if (y < 0 || y > 127)
        return;
    s_applying = true;
    world->setBlockAndMetadataWithNotify(x, y, z, id, meta);
    s_applying = false;
    ++s_statBlocksIn;
}

void sweepPending(World *world)
{
    if (s_pending.empty())
        return;
    // A few entries per tick, not the whole table.
    int budget = 48;
    for (auto it = s_pending.begin(); it != s_pending.end() && budget > 0;)
    {
        int x, y, z;
        unpackPos(it->first, x, y, z);
        --budget;
        if (chunkPopulated(world, x >> 4, z >> 4))
        {
            applyBlock(world, x, y, z, it->second >> 8, it->second & 0xFF);
            it = s_pending.erase(it);
        }
        else
            ++it;
    }
}

void handleBlocks(Reader &r, World *world)
{
    const int dim = static_cast<int>(r.u8()) - 128;
    const int count = static_cast<int>(r.u8());
    for (int i = 0; i < count && r.ok; ++i)
    {
        const int x = r.i32();
        const int z = r.i32();
        const int y = static_cast<int>(r.u8());
        const int id = static_cast<int>(r.u8());
        const int meta = static_cast<int>(r.u8());
        if (!r.ok || world == nullptr || dim != dimensionOf(world))
            continue;
        if (chunkPopulated(world, x >> 4, z >> 4))
        {
            s_pending.erase(packPos(x, y, z));
            applyBlock(world, x, y, z, id, meta);
        }
        else if (s_pending.size() < kMaxPending)
        {
            s_pending[packPos(x, y, z)] = static_cast<std::uint16_t>((id << 8) | (meta & 0xFF));
            ++s_statBlocksPending;
        }
    }
}

void handleMessage(Minecraft *mc, std::uint8_t type, Reader &r)
{
    switch (type)
    {
    case MHello:
        if (s_phase == Phase::HostAwaitHello && mc->theWorld != nullptr && mc->thePlayer != nullptr)
        {
            const int version = static_cast<int>(r.u8());
            s_peerName = r.str();
            if (version != kVersion)
            {
                MC_LOG_WARN("lan", "sync: guest speaks protocol %d, expected %d\n", version, kVersion);
                s_byeReceived = true;
                s_leaveReason = "Different game versions";
                return;
            }
            sendWelcome(mc);
            s_phase = Phase::HostAwaitReady;
            MC_LOG_WARN("lan", "sync: '%s' said hello, world described\n", s_peerName.c_str());
        }
        return;
    case MWelcome:
        if (s_phase == Phase::GuestAwaitWelcome)
        {
            const int version = static_cast<int>(r.u8());
            s_welcome.seed = r.i64();
            s_welcome.gameType = static_cast<int>(r.u8());
            const int bits = static_cast<int>(r.u8());
            s_welcome.mapFeatures = (bits & 1) != 0;
            s_welcome.hardcore = (bits & 2) != 0;
            s_welcome.limited = (bits & 4) != 0;
            s_welcome.worldTypeIndex = static_cast<int>(r.u8());
            s_welcome.dim = static_cast<int>(r.u8()) - 128;
            s_welcome.time = r.i64();
            s_welcome.x = r.i32();
            s_welcome.y = r.i32();
            s_welcome.z = r.i32();
            s_welcome.yaw = static_cast<int>(r.u8());
            s_welcome.pitch = static_cast<int>(r.u8());
            s_welcome.hostName = r.str();
            if (!r.ok || version != kVersion)
            {
                s_byeReceived = true;
                s_leaveReason = "Different game versions";
                return;
            }
            s_peerName = s_welcome.hostName;
            s_phase = Phase::GuestWelcomed;
            MC_LOG_WARN("lan", "sync: welcome from '%s' (seed %d, type %d, limited %d)\n", s_peerName.c_str(),
                static_cast<int>(s_welcome.seed), s_welcome.worldTypeIndex, s_welcome.limited ? 1 : 0);
        }
        return;
    case MReady:
        if (s_phase == Phase::HostAwaitReady)
        {
            s_phase = Phase::Active;
            s_lastFlags = -1;
            s_sinceTime = 100000; // send the time at once
            MC_LOG_WARN("lan", "sync: guest is in\n");
        }
        return;
    default:
        break;
    }

    if (s_phase != Phase::Active)
        return;

    switch (type)
    {
    case MPlayer:
    {
        RemoteState n;
        n.dim = static_cast<int>(r.u8()) - 128;
        n.x = r.i32();
        n.y = r.i32();
        n.z = r.i32();
        n.yaw = static_cast<int>(r.u8());
        n.pitch = static_cast<int>(r.u8());
        n.flags = static_cast<int>(r.u8());
        n.heldId = static_cast<int>(r.u16());
        n.heldDamage = static_cast<int>(r.u16());
        if (!r.ok)
            return;
        n.valid = true;
        n.dirty = true;
        n.swingPending = s_rs.swingPending || (n.flags & 2) != 0;
        s_rs = n;
        return;
    }
    case MBlocks:
        handleBlocks(r, mc->theWorld);
        return;
    case MChat:
    {
        const std::string text = r.str();
        if (r.ok)
            say(mc, text);
        return;
    }
    case MTime:
    {
        const std::int64_t t = r.i64();
        if (r.ok && !s_isHost && mc->theWorld != nullptr)
        {
            const std::int64_t d = t - mc->theWorld->getWorldTime();
            if (d > 100 || d < -100)
                mc->theWorld->setWorldTime(t);
        }
        return;
    }
    case MBye:
        s_byeReceived = true;
        s_leaveReason = s_isHost ? "Guest left" : "The host closed the room";
        return;
    default:
        return; // MKeep and anything newer
    }
}

void receive(Minecraft *mc)
{
    std::uint8_t tmp[1024];
    for (int i = 0; i < 6; ++i)
    {
        const std::size_t n = DsiLocalLink::streamRead(tmp, sizeof(tmp));
        if (n == 0)
            break;
        s_in.insert(s_in.end(), tmp, tmp + n);
    }
    if (s_in.size() > kInHardLimit)
    {
        s_in.clear();
        s_byeReceived = true;
        s_leaveReason = "Link overflow";
        return;
    }
    std::size_t off = 0;
    int handled = 0;
    while (s_in.size() - off >= 3 && handled < 64)
    {
        const std::size_t len = s_in[off] | (static_cast<std::size_t>(s_in[off + 1]) << 8);
        if (len < 1 || len > 4000)
        {
            s_in.clear();
            s_byeReceived = true;
            s_leaveReason = "Protocol error";
            return;
        }
        if (s_in.size() - off < 2 + len)
            break;
        Reader r(s_in.data() + off + 3, len - 1);
        handleMessage(mc, s_in[off + 2], r);
        off += 2 + len;
        ++handled;
        if (s_phase == Phase::Idle)
            return; // handler ended the session
    }
    if (off > 0)
        s_in.erase(s_in.begin(), s_in.begin() + static_cast<std::ptrdiff_t>(off));
}

// ----------------------------------------------------------- remote player

void updateRemote(Minecraft *mc)
{
    World *world = mc->theWorld;
    if (!s_rs.valid || s_rs.dim != dimensionOf(world))
    {
        removeRemote();
        return;
    }
    const double x = s_rs.x / 32.0, y = s_rs.y / 32.0, z = s_rs.z / 32.0;
    const int cx = MathHelper::floor_double(x) >> 4, cz = MathHelper::floor_double(z) >> 4;

    if (!remoteAlive())
    {
        s_remote = nullptr;
        s_remoteWorld = nullptr;
        if (!chunkPopulated(world, cx, cz))
            return; // out of this console's loaded area: nothing to draw yet
        s_remote = new EntityOtherPlayerMP(world, s_peerName);
        s_remote->setPositionAndRotation(x, y + 0.1, z, fromAngle(s_rs.yaw), fromAngle(s_rs.pitch));
        s_remoteWorld = world;
        world->spawnEntityInWorld(s_remote);
        s_rs.dirty = true;
        s_lastHeldShown = -1;
    }
    else if (!chunkPopulated(world, cx, cz))
    {
        // It walked out of what is loaded here: take it out before its chunk goes.
        removeRemote();
        return;
    }

    if (s_rs.dirty)
    {
        s_rs.dirty = false;
        s_remote->setPositionAndRotation2(x, y, z, fromAngle(s_rs.yaw), fromAngle(s_rs.pitch), 3);
        s_remote->setSneaking((s_rs.flags & 1) != 0);
        const int heldKey = s_rs.heldId * 4096 + (s_rs.heldDamage & 0xFFF);
        if (heldKey != s_lastHeldShown)
        {
            s_lastHeldShown = heldKey;
            s_remote->inventory->currentItem = 0;
            s_remote->inventory->setInventorySlotContents(
                0, s_rs.heldId > 0 ? new ItemStack(s_rs.heldId, 1, s_rs.heldDamage) : nullptr);
        }
        if (s_rs.swingPending)
        {
            s_rs.swingPending = false;
            s_remote->swingItem();
        }
    }
}

// ------------------------------------------------------------------ guest

void arrivalTick(Minecraft *mc)
{
    World *world = mc->theWorld;
    EntityPlayerSP *p = mc->thePlayer;
    if (p == nullptr)
        return;
    const double x = s_welcome.x / 32.0, y = s_welcome.y / 32.0, z = s_welcome.z / 32.0;
    const int cx = MathHelper::floor_double(x) >> 4, cz = MathHelper::floor_double(z) >> 4;
    ++s_arriveTicks;
    p->setPositionAndRotation(x, y + 0.2, z, fromAngle(s_welcome.yaw), fromAngle(s_welcome.pitch));
    p->motionX = p->motionY = p->motionZ = 0.0;
    if (chunkPopulated(world, cx, cz) || s_arriveTicks > 1200)
    {
        s_arriving = false;
        MC_LOG_WARN("lan", "sync: arrived at the host after %d ticks\n", s_arriveTicks);
    }
}

void activeTick(Minecraft *mc)
{
    World *world = mc->theWorld;
    if (world == nullptr || mc->thePlayer == nullptr)
        return;
    ++s_tick;

    if (world != s_watched)
    {
        detachWatcher();
        world->addWorldAccess(&s_watcher);
        s_watched = world;
        s_recording = true;
        s_pending.clear();
        removeRemote();
    }

    if (s_arriving)
        arrivalTick(mc);

    if (++s_sinceState >= 1)
        sendPlayerState(mc, s_sinceState >= 40);
    sendDirtyBlocks(mc);
    sweepPending(world);

    for (const std::string &line : s_chatOut)
    {
        if (!canQueue())
            break;
        Writer w(s_out, MChat);
        w.str(line);
        w.finish();
    }
    s_chatOut.clear();

    if (s_isHost && ++s_sinceTime >= 200 && canQueue())
    {
        s_sinceTime = 0;
        Writer w(s_out, MTime);
        w.i64(world->getWorldTime());
        w.finish();
    }
    if (++s_sinceKeep >= 60 && canQueue())
    {
        s_sinceKeep = 0;
        Writer w(s_out, MKeep);
        w.finish();
    }

    updateRemote(mc);

    if ((s_tick % 600) == 0)
        MC_LOG_INFO("lan", "sync: blocks out=%u in=%u queued-for-later=%u pending=%u remote=%d\n", s_statBlocksOut,
            s_statBlocksIn, s_statBlocksPending, static_cast<unsigned>(s_pending.size()), s_remote != nullptr ? 1 : 0);
}

void leaveToMenu(Minecraft *mc, const char *reason)
{
    MC_LOG_WARN("lan", "sync: leaving to the menu (%s)\n", reason);
    std::string text = reason != nullptr ? reason : "Connection lost";
    if (mc->theWorld != nullptr)
        mc->changeWorld1(nullptr); // the world hook ends the session and the link
    else
    {
        resetSession("no world");
        DsiLocalLink::stop();
    }
    mc->displayGuiScreen(new GuiDisconnected(text, "Back to the menu"));
}

} // namespace

// ----------------------------------------------------------------- public

void DsiLanSync::tick(Minecraft *mc)
{
    s_liveWorld = mc != nullptr ? mc->theWorld : nullptr;
    s_isHost = DsiLocalLink::isHost();

    const bool linkUp = DsiLocalLink::active() && DsiLocalLink::streamReady() &&
                        (s_isHost ? DsiLocalLink::state() == DsiLocalLink::Hosting
                                  : DsiLocalLink::state() == DsiLocalLink::Connected);
    if (!linkUp)
    {
        if (s_phase != Phase::Idle)
        {
            const bool wasGuestInWorld = !s_isHost && s_phase == Phase::Active && mc != nullptr && mc->theWorld != nullptr;
            resetSession("link down");
            if (wasGuestInWorld)
                leaveToMenu(mc, "Connection to the host lost");
        }
        return;
    }
    if (mc == nullptr)
        return;
    if (s_phase != Phase::Idle && s_generation != DsiLocalLink::peerGeneration())
        resetSession("new peer");

    if (s_phase == Phase::Idle)
    {
        if (s_isHost)
        {
            if (mc->theWorld == nullptr || mc->thePlayer == nullptr)
                return;
            s_phase = Phase::HostAwaitHello;
        }
        else
        {
            sendHello(mc);
            s_phase = Phase::GuestAwaitWelcome;
        }
        s_generation = DsiLocalLink::peerGeneration();
        s_in.clear();
        s_byeReceived = false;
        s_tick = 0;
        s_sinceState = s_sinceKeep = 0;
        s_statBlocksOut = s_statBlocksIn = s_statBlocksPending = 0;
        MC_LOG_WARN("lan", "sync: %s session starts\n", s_isHost ? "host" : "guest");
    }

    receive(mc);
    if (s_phase == Phase::Idle)
        return;

    if (s_byeReceived)
    {
        const char *why = s_leaveReason != nullptr ? s_leaveReason : "Connection ended";
        if (s_isHost)
        {
            say(mc, s_peerName + " left the game");
            resetSession(why);
        }
        else
        {
            resetSession(why);
            if (mc->theWorld != nullptr)
                leaveToMenu(mc, why);
            else
                DsiLocalLink::stop();
        }
        return;
    }

    if (s_phase == Phase::Active)
        activeTick(mc);
    flush();
}

void DsiLanSync::afterTick(Minecraft *mc)
{
    if (s_phase != Phase::Active || mc == nullptr || mc->theWorld == nullptr || mc->theWorld != s_watched ||
        mc->thePlayer == nullptr)
        return;
    sendPlayerState(mc, false);
    sendDirtyBlocks(mc);
    flush();
}

void DsiLanSync::frame()
{
    if (s_phase != Phase::Idle)
        flush();
}

void DsiLanSync::onLeavingWorld(World *oldWorld, bool leaving)
{
    if (oldWorld == nullptr)
        return;
    s_liveWorld = oldWorld; // still alive until this call returns
    removeRemote();
    if (s_watched == oldWorld)
    {
        oldWorld->removeWorldAccess(&s_watcher);
        s_watched = nullptr;
        s_watcher.dirty.clear();
        s_recording = false;
    }
    s_pending.clear();
    s_rs = RemoteState();
    if (leaving && s_phase != Phase::Idle)
    {
        if (s_phase == Phase::Active)
        {
            Writer w(s_out, MBye);
            w.finish();
            flush();
        }
        resetSession("left the world");
    }
}

void DsiLanSync::shutdown()
{
    if (s_phase == Phase::Active)
    {
        Writer w(s_out, MBye);
        w.finish();
        flush();
    }
    resetSession("shutdown");
}

bool DsiLanSync::welcomeReady()
{
    return s_phase == Phase::GuestWelcomed;
}

void DsiLanSync::startGuestWorld(Minecraft *mc)
{
    if (s_phase != Phase::GuestWelcomed || mc == nullptr)
        return;
    ISaveFormat *fmt = mc->getSaveLoader();
    if (fmt != nullptr)
        fmt->deleteWorldDirectory(kGuestSave); // always from scratch: the host's seed decides

    WorldType *type = WorldType::DEFAULT;
    if (s_welcome.worldTypeIndex >= 0 && s_welcome.worldTypeIndex < WorldType::WORLD_TYPE_COUNT &&
        WorldType::worldTypes[s_welcome.worldTypeIndex] != nullptr)
        type = WorldType::worldTypes[s_welcome.worldTypeIndex];

    delete mc->playerController;
    if (s_welcome.gameType == 1)
        mc->playerController = new PlayerControllerCreative(mc);
    else
        mc->playerController = new PlayerControllerSP(mc);

    WorldSettings settings(s_welcome.seed, s_welcome.gameType, s_welcome.mapFeatures, s_welcome.hardcore, type,
        s_welcome.limited);
    MC_LOG_WARN("lan", "sync: building the host's world locally\n");
    mc->startWorld(kGuestSave, "LAN game", &settings);
    mc->displayGuiScreen(nullptr);

    if (mc->theWorld == nullptr || mc->thePlayer == nullptr)
    {
        resetSession("world did not start");
        DsiLocalLink::stop();
        return;
    }

    mc->theWorld->setWorldTime(s_welcome.time);
    s_liveWorld = mc->theWorld;
    s_arriving = true;
    s_arriveTicks = 0;
    s_phase = Phase::Active;
    s_lastFlags = -1;
    s_sinceState = 100;
    Writer w(s_out, MReady);
    w.finish();
    flush();
}

bool DsiLanSync::peerConnected()
{
    return s_phase == Phase::Active;
}

const char *DsiLanSync::peerName()
{
    return s_peerName.c_str();
}

void DsiLanSync::localSaid(const std::string &message)
{
    if (s_phase == Phase::Active && s_chatOut.size() < 8)
        s_chatOut.push_back(message);
}
