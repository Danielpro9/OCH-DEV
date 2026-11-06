#include "DsiLanServer.h"

#include "DsiLanChunk.h"
#include "DsiLocalLink.h"
#include "DsiPacketStream.h"

#include "client/Minecraft.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/ChunkProvider.h"
#include "net/minecraft/src/EntityOtherPlayerMP.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/GuiIngame.h"
#include "net/minecraft/src/IChunkProvider.h"
#include "net/minecraft/src/IWorldAccess.h"
#include "net/minecraft/src/ItemStack.h"
#include "net/minecraft/src/MathHelper.h"
#include "net/minecraft/src/Packet.h"
#include "net/minecraft/src/EntityLiving.h"
#include "net/minecraft/src/EntityPlayer.h"
#include "net/minecraft/src/InventoryPlayer.h"
#include "net/minecraft/src/Packet107CreativeSetSlot.h"
#include "net/minecraft/src/Packet16BlockItemSwitch.h"
#include "net/minecraft/src/Packet24MobSpawn.h"
#include "net/minecraft/src/Packet30Entity.h"
#include "net/minecraft/src/Packet31RelEntityMove.h"
#include "net/minecraft/src/Packet33RelEntityMoveLook.h"
#include "net/minecraft/src/Packet38EntityStatus.h"
#include "net/minecraft/src/Packet7UseEntity.h"
#include "net/minecraft/src/Packet0KeepAlive.h"
#include "net/minecraft/src/Packet10Flying.h"
#include "net/minecraft/src/Packet13PlayerLookMove.h"
#include "net/minecraft/src/Packet14BlockDig.h"
#include "net/minecraft/src/Packet15Place.h"
#include "net/minecraft/src/Packet1Login.h"
#include "net/minecraft/src/Packet20NamedEntitySpawn.h"
#include "net/minecraft/src/Packet29DestroyEntity.h"
#include "net/minecraft/src/Packet2Handshake.h"
#include "net/minecraft/src/Packet34EntityTeleport.h"
#include "net/minecraft/src/Packet35EntityHeadRotation.h"
#include "net/minecraft/src/Packet3Chat.h"
#include "net/minecraft/src/Packet4UpdateTime.h"
#include "net/minecraft/src/Packet50PreChunk.h"
#include "net/minecraft/src/Packet53BlockChange.h"
#include "net/minecraft/src/Packet6SpawnPosition.h"
#include "net/minecraft/src/Packet8UpdateHealth.h"
#include "net/minecraft/src/Packet255KickDisconnect.h"
#include "net/minecraft/src/WorldType.h"
#include "net/minecraft/src/World.h"
#include "platform/Log.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <istream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace
{

constexpr int kViewRadius = 2;          // chunks around the guest that it gets
constexpr int kUnloadRadius = kViewRadius + 2;
// The host world keeps this many chunks around the guest resident: the view
// plus the ring a chunk needs populated before its contents are final.
constexpr int kGuestWindow = kViewRadius + 1;
constexpr int kMaxBlockChangesPerTick = 96;
constexpr std::size_t kBulkBacklogLimit = 6 * 1024; // don't queue another chunk beyond this
constexpr int kLoginTimeoutTicks = 20 * 15;
constexpr int kMobRadius = 28;           // blocks around the guest whose mobs it sees
constexpr std::size_t kMaxTrackedMobs = 20;

enum class Phase { Handshake, Login, Playing };

// Records every block the host world announces as changed.
class BlockWatcher : public IWorldAccess
{
public:
    std::set<std::uint64_t> dirty;

    static std::uint64_t pack(int x, int y, int z)
    {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32) |
               (static_cast<std::uint64_t>(static_cast<std::uint32_t>(z) & 0xFFFFFF) << 8) |
               static_cast<std::uint64_t>(y & 0xFF);
    }

    void markBlockAndNeighborsNeedsUpdate(int_t i, int_t j, int_t k) override
    {
        if (dirty.size() < 4096)
            dirty.insert(pack(i, j, k));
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

struct LanSession
{
    DsiLanChunkEncoder encoder;
    int encodingChunkX = 0, encodingChunkZ = 0;
    Phase phase = Phase::Handshake;
    unsigned generation = 0;
    std::string name = "Guest";
    World *world = nullptr;
    EntityOtherPlayerMP *entity = nullptr;
    BlockWatcher watcher;
    bool watching = false;

    std::vector<std::uint8_t> recv;
    std::deque<std::vector<std::uint8_t>> urgent; // small packets, always first
    std::deque<std::vector<std::uint8_t>> bulk;   // chunk packets
    std::size_t urgentOffset = 0, bulkOffset = 0;

    struct TrackedMob
    {
        int id = 0;
        int x = 0, y = 0, z = 0;       // last sent position, 1/32 block
        int yaw = 0, pitch = 0, head = 0;
        int hurtSeen = 0;
        bool deathSent = false;
        int sinceFull = 0;
    };
    std::vector<TrackedMob> mobs;
    int mobTick = 0;

    std::set<std::uint32_t> sentChunks;
    bool positionSent = false;
    int ticks = 0;
    int loginTicks = 0;
    int sinceKeepAlive = 0;
    int sinceTime = 0;
    int sinceHostPos = 0;
    int lastX = 0x7fffffff, lastY = 0, lastZ = 0, lastYaw = 0, lastPitch = 0;
};

LanSession *g = nullptr;
DsiRecvStreamBuf s_recvBuf;

std::uint32_t chunkKey(int cx, int cz)
{
    return (static_cast<std::uint32_t>(cx & 0xFFFF) << 16) | static_cast<std::uint32_t>(cz & 0xFFFF);
}

void queuePacket(Packet &packet, bool isBulk = false)
{
    if (g == nullptr)
        return;
    std::ostringstream os(std::ios::binary);
    Packet::writePacket(&packet, os);
    const std::string bytes = os.str();
    std::vector<std::uint8_t> copy(bytes.begin(), bytes.end());
    (isBulk ? g->bulk : g->urgent).push_back(std::move(copy));
}

// Moves queued packets onto the link while it has room: all small packets
// first, then chunk data, one packet at a time so a partial write resumes.
void flushOutput()
{
    auto drain = [](std::deque<std::vector<std::uint8_t>> &queue, std::size_t &offset)
    {
        while (!queue.empty())
        {
            const std::vector<std::uint8_t> &front = queue.front();
            const std::size_t accepted = DsiLocalLink::streamWrite(front.data() + offset, front.size() - offset);
            offset += accepted;
            if (offset < front.size())
                return false; // the link is full
            queue.pop_front();
            offset = 0;
        }
        return true;
    };
    if (drain(g->urgent, g->urgentOffset))
        drain(g->bulk, g->bulkOffset);
}

void sendChat(const std::string &text)
{
    Packet3Chat chat(text);
    queuePacket(chat);
}

World *s_liveWorld = nullptr; // the host's current world (set every tick)

ChunkProvider *outerProvider(World *world)
{
    return world != nullptr ? dynamic_cast<ChunkProvider *>(world->getIChunkProvider()) : nullptr;
}

// The guest's body lives in the host world like any other entity, and the
// world drops entities together with an unloaded chunk. Never touch the
// pointer once it is gone from the world.
bool guestEntityAlive()
{
    if (g == nullptr || g->entity == nullptr || g->world == nullptr || g->world != s_liveWorld)
        return false;
    if (g->entity->isDead)
        return false;
    for (Entity *e : g->world->loadedEntityList)
        if (e == g->entity)
            return true;
    return false;
}

void teardown(const char *why)
{
    if (g == nullptr)
        return;
    MC_LOG_WARN("lan", "server: guest session ends (%s)\n", why);
    const bool worldLive = g->world != nullptr && g->world == s_liveWorld;
    if (worldLive)
    {
        if (ChunkProvider *cp = outerProvider(g->world))
            cp->clearSecondaryFocus();
    }
    if (g->entity != nullptr && guestEntityAlive())
        g->entity->setEntityDead();
    if (g->watching && worldLive)
        g->world->removeWorldAccess(&g->watcher);
    delete g;
    g = nullptr;
    s_recvBuf = DsiRecvStreamBuf();
}

bool chunkReady(World *world, IChunkProvider *provider, int cx, int cz)
{
    // A chunk's final contents are only settled once it and the three
    // neighbours whose decoration spills into it are populated.
    static const int offs[4][2] = {{0, 0}, {-1, 0}, {0, -1}, {-1, -1}};
    for (const auto &o : offs)
    {
        if (!provider->chunkExists(cx + o[0], cz + o[1]))
            return false;
        Chunk *c = world->getChunkFromChunkCoords(cx + o[0], cz + o[1]);
        if (c == nullptr || c->isEmptyChunk() || !c->isTerrainPopulated)
            return false;
    }
    return true;
}

void sendHostEntity(EntityPlayerSP *host, bool spawn)
{
    if (spawn)
    {
        Packet20NamedEntitySpawn spawnPacket(host);
        // The guest's remote-player entities treat Y as the feet position.
        spawnPacket.yPosition = MathHelper::floor_double(host->boundingBox->minY * 32.0);
        queuePacket(spawnPacket);
    }
    Packet34EntityTeleport tp(host);
    tp.yPosition = MathHelper::floor_double(host->boundingBox->minY * 32.0);
    queuePacket(tp);
    Packet35EntityHeadRotation head;
    head.entityId = host->entityId;
    head.headRotationYaw = static_cast<byte_t>(static_cast<int>(host->rotationYaw * 256.0f / 360.0f));
    queuePacket(head);
}

void sendPosition(EntityPlayerSP *host)
{
    // Eye height first, feet second ("stance"), as the stock server does.
    const double x = g->entity->posX, z = g->entity->posZ;
    const double feet = g->entity->boundingBox->minY;
    Packet13PlayerLookMove pos(x, feet + 1.62, feet, z, g->entity->rotationYaw, g->entity->rotationPitch, false);
    queuePacket(pos);
    (void)host;
}

void beginLogin(Minecraft *mc, const Packet1Login &login)
{
    EntityPlayerSP *host = mc->thePlayer;
    World *world = mc->theWorld;
    g->name = login.username.empty() ? "Guest" : login.username;
    if (g->name == host->username)
        g->name += "2";

    g->world = world;
    g->entity = new EntityOtherPlayerMP(world, g->name);
    g->entity->setPositionAndRotation(host->posX + 1.5, host->boundingBox->minY + 0.1, host->posZ,
        host->rotationYaw, host->rotationPitch);
    world->spawnEntityInWorld(g->entity);
    world->addWorldAccess(&g->watcher);
    g->watching = true;

    Packet1Login reply;
    reply.protocolVersion = g->entity->entityId;
    reply.serverMode = 1; // creative guest for now
    reply.dimension = host->dimension;
    reply.difficultySetting = static_cast<byte_t>(world->difficultySetting);
    reply.worldHeight = 128;
    reply.maxPlayers = 2;
    queuePacket(reply);

    Packet6SpawnPosition spawn;
    spawn.xPosition = MathHelper::floor_double(g->entity->posX);
    spawn.yPosition = MathHelper::floor_double(g->entity->posY);
    spawn.zPosition = MathHelper::floor_double(g->entity->posZ);
    queuePacket(spawn);

    Packet4UpdateTime time;
    time.time = world->getWorldTime();
    queuePacket(time);

    Packet8UpdateHealth health;
    health.healthMP = 20;
    health.food = 20;
    health.foodSaturation = 5.0f;
    queuePacket(health);

    g->phase = Phase::Playing;
    g->loginTicks = 0;
    MC_LOG_INFO("lan", "server: '%s' logged in (entity %d)\n", g->name.c_str(), (int)g->entity->entityId);
    sendChat("Joined " + std::string(host->username) + "'s world");
}

bool canActivate(int blockId)
{
    // Blocks a guest may operate remotely (nothing that opens a screen on the host).
    switch (blockId)
    {
    case 25: case 64: case 69: case 71: case 77: case 92: case 93: case 94: case 96: case 107: case 143:
        return true;
    default:
        return false;
    }
}

void breakBlock(World *world, int x, int y, int z)
{
    const int id = world->getBlockId(x, y, z);
    if (id <= 0 || id == 7 /* bedrock */)
        return;
    Block *block = Block::blocksList[id];
    if (block == nullptr)
        return;
    const int meta = world->getBlockMetadata(x, y, z);
    World::PlayerEditMarkScope scope(world);
    world->playAuxSFX(2001, x, y, z, id + (meta << 12));
    if (world->setBlockWithNotify(x, y, z, 0))
        block->onBlockDestroyedByPlayer(world, x, y, z, meta);
}

bool withinReach(int x, int y, int z)
{
    const double dx = g->entity->posX - (x + 0.5), dy = g->entity->posY - (y + 0.5), dz = g->entity->posZ - (z + 0.5);
    return dx * dx + dy * dy + dz * dz < 12.0 * 12.0;
}

void handlePacket(Minecraft *mc, Packet &packet)
{
    switch (packet.getPacketId())
    {
    case 2: // handshake: offline server
    {
        if (g->phase != Phase::Handshake)
            return;
        MC_LOG_INFO("lan", "server: handshake received\n");
        Packet2Handshake reply(jstring("-"));
        queuePacket(reply);
        g->phase = Phase::Login;
        return;
    }
    case 1:
        MC_LOG_INFO("lan", "server: login packet received\n");
        if (g->phase == Phase::Login)
            beginLogin(mc, static_cast<Packet1Login &>(packet));
        return;
    default:
        break;
    }
    if (g->phase != Phase::Playing || g->entity == nullptr)
        return;

    switch (packet.getPacketId())
    {
    case 10: case 11: case 12: case 13:
    {
        Packet10Flying &fly = static_cast<Packet10Flying &>(packet);
        if (!g->positionSent)
            return; // still waiting for the first position / chunks
        double x = g->entity->posX, y = g->entity->posY, z = g->entity->posZ;
        float yaw = g->entity->rotationYaw, pitch = g->entity->rotationPitch;
        if (fly.moving)
        {
            x = fly.xPosition;
            y = fly.yPosition; // feet
            z = fly.zPosition;
        }
        if (fly.rotating)
        {
            yaw = fly.yaw;
            pitch = fly.pitch;
        }
        g->entity->setPositionAndRotation2(x, y, z, yaw, pitch, 3);
        return;
    }
    case 14:
    {
        Packet14BlockDig &dig = static_cast<Packet14BlockDig &>(packet);
        if ((dig.status == 0 || dig.status == 2) && withinReach(dig.xPosition, dig.yPosition, dig.zPosition))
            breakBlock(g->world, dig.xPosition, dig.yPosition, dig.zPosition);
        return;
    }
    case 15:
    {
        Packet15Place &place = static_cast<Packet15Place &>(packet);
        if (place.direction == 255 || place.itemStack == nullptr ||
            !withinReach(place.xPosition, place.yPosition, place.zPosition))
            return;
        World::PlayerEditMarkScope scope(g->world);
        const int clicked = g->world->getBlockId(place.xPosition, place.yPosition, place.zPosition);
        if (clicked > 0 && canActivate(clicked) && Block::blocksList[clicked] != nullptr &&
            Block::blocksList[clicked]->blockActivated(g->world, place.xPosition, place.yPosition, place.zPosition, g->entity))
            return;
        ItemStack copy(*place.itemStack);
        copy.useItem(g->entity, g->world, place.xPosition, place.yPosition, place.zPosition, place.direction);
        return;
    }
    case 18:
        g->entity->swingItem();
        return;
    case 7:
    {
        // The guest hit something: apply it with the guest's (mirrored) held item.
        Packet7UseEntity &use = static_cast<Packet7UseEntity &>(packet);
        if (use.isLeftClick == 0)
            return;
        Entity *target = g->world->getEntityByID(use.targetEntity);
        if (target == nullptr || target->isDead || !target->isLiving() || dynamic_cast<EntityPlayer *>(target) != nullptr)
            return;
        const double dx = target->posX - g->entity->posX, dy = target->posY - g->entity->posY, dz = target->posZ - g->entity->posZ;
        if (dx * dx + dy * dy + dz * dz > 8.0 * 8.0)
            return;
        g->entity->attackTargetEntityWithCurrentItem(target);
        return;
    }
    case 16:
    {
        const int slot = static_cast<Packet16BlockItemSwitch &>(packet).id;
        if (slot >= 0 && slot < 9)
            g->entity->inventory->currentItem = slot;
        return;
    }
    case 107:
    {
        // Creative inventory: window slots 36..44 are the hotbar.
        Packet107CreativeSetSlot &set = static_cast<Packet107CreativeSetSlot &>(packet);
        if (set.slot >= 36 && set.slot <= 44)
            g->entity->inventory->setInventorySlotContents(set.slot - 36, set.itemStack != nullptr ? set.itemStack->copy() : nullptr);
        return;
    }
    case 3:
    {
        const std::string text = static_cast<Packet3Chat &>(packet).message;
        if (!text.empty())
        {
            const std::string line = "<" + g->name + "> " + text;
            mc->ingameGUI->addChatMessage(line);
        }
        return;
    }
    case 255:
        teardown("guest left");
        return;
    default:
        return; // inventory, abilities, keep-alive, ...: nothing to do yet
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
        g->recv.insert(g->recv.end(), tmp, tmp + n);
    }
    if (g->recv.size() > 64 * 1024)
    {
        teardown("receive overflow");
        return;
    }

    for (int parsed = 0; parsed < 16 && g != nullptr && !g->recv.empty(); ++parsed)
    {
        s_recvBuf.rebind(reinterpret_cast<const byte_t *>(g->recv.data()), g->recv.size());
        std::istream is(&s_recvBuf);
        is.exceptions(std::ios::badbit); // lets DsiPacketIncomplete out of get()/read()
        std::unique_ptr<Packet> packet;
        try
        {
            packet = Packet::readPacket(is, true);
        }
        catch (const DsiPacketIncomplete &)
        {
            break; // the rest arrives next tick
        }
        catch (const std::exception &e)
        {
            MC_LOG_WARN("lan", "server: bad packet from guest: %s\n", e.what());
            teardown("protocol error");
            return;
        }
        if (packet == nullptr)
            break;
        const std::streamoff consumed = is.tellg();
        if (consumed <= 0 || static_cast<std::size_t>(consumed) > g->recv.size())
        {
            teardown("parse error");
            return;
        }
        g->recv.erase(g->recv.begin(), g->recv.begin() + consumed);
        handlePacket(mc, *packet);
    }
}

// The host and the guest walk independently: keep the host world's chunks
// around the guest resident (generated, never unloaded) next to the ones around
// the host. Missing ones are asked for one at a time, nearest first; far from
// the host they are generated incrementally, like any chunk at the edge.
void keepGuestWorldLoaded()
{
    World *world = g->world;
    ChunkProvider *cp = outerProvider(world);
    if (cp == nullptr)
        return;
    const int gcx = MathHelper::floor_double(g->entity->posX) >> 4;
    const int gcz = MathHelper::floor_double(g->entity->posZ) >> 4;
    cp->setSecondaryFocus(gcx, gcz, kGuestWindow);

    int bestX = 0, bestZ = 0, bestDist = 1 << 30;
    for (int dx = -kGuestWindow; dx <= kGuestWindow; ++dx)
        for (int dz = -kGuestWindow; dz <= kGuestWindow; ++dz)
        {
            const int dist = dx * dx + dz * dz;
            if (dist >= bestDist || cp->chunkExists(gcx + dx, gcz + dz))
                continue;
            bestDist = dist;
            bestX = gcx + dx;
            bestZ = gcz + dz;
        }
    if (bestDist != (1 << 30))
        (void)world->getChunkFromChunkCoords(bestX, bestZ);
}

void streamChunks(Minecraft *mc)
{
    World *world = g->world;
    IChunkProvider *provider = world->getIChunkProvider();
    const int gcx = MathHelper::floor_double(g->entity->posX) >> 4;
    const int gcz = MathHelper::floor_double(g->entity->posZ) >> 4;

    // Drop chunks the guest has walked away from.
    for (auto it = g->sentChunks.begin(); it != g->sentChunks.end();)
    {
        const int cx = static_cast<std::int16_t>(*it >> 16), cz = static_cast<std::int16_t>(*it & 0xFFFF);
        if (std::abs(cx - gcx) > kUnloadRadius || std::abs(cz - gcz) > kUnloadRadius)
        {
            Packet50PreChunk unload;
            unload.xPosition = cx;
            unload.yPosition = cz;
            unload.mode = false;
            queuePacket(unload);
            it = g->sentChunks.erase(it);
        }
        else
            ++it;
    }

    // A chunk that is being compressed: a few KB per step, so no tick carries
    // a whole chunk's deflate. While the guest is still waiting to enter the
    // world it gets more steps per tick.
    if (g->encoder.active())
    {
        const int steps = g->positionSent ? 2 : 4;
        bool done = false;
        for (int i = 0; i < steps && !done && g->encoder.active(); ++i)
            done = g->encoder.step(12 * 1024);
        if (done)
        {
            std::vector<std::uint8_t> data;
            if (g->encoder.take(data))
            {
                Packet50PreChunk pre;
                pre.xPosition = g->encodingChunkX;
                pre.yPosition = g->encodingChunkZ;
                pre.mode = true;
                queuePacket(pre, true);
                g->bulk.push_back(std::move(data));
                g->sentChunks.insert(chunkKey(g->encodingChunkX, g->encodingChunkZ));
            }
        }
        return;
    }

    if (g->bulk.size() > 2 || DsiLocalLink::streamBacklog() > kBulkBacklogLimit)
        return; // let the link drain first

    // Nearest missing chunk first.
    int bestX = 0, bestZ = 0, bestDist = 1 << 30;
    for (int dx = -kViewRadius; dx <= kViewRadius; ++dx)
        for (int dz = -kViewRadius; dz <= kViewRadius; ++dz)
        {
            const int cx = gcx + dx, cz = gcz + dz;
            const int dist = dx * dx + dz * dz;
            if (dist >= bestDist || g->sentChunks.count(chunkKey(cx, cz)) != 0)
                continue;
            if (!chunkReady(world, provider, cx, cz))
                continue;
            bestDist = dist;
            bestX = cx;
            bestZ = cz;
        }
    if (bestDist == (1 << 30))
        return;

    Chunk *chunk = world->getChunkFromChunkCoords(bestX, bestZ);
    if (!g->encoder.begin(chunk))
    {
        g->sentChunks.insert(chunkKey(bestX, bestZ)); // nothing to send (empty column)
        return;
    }
    g->encodingChunkX = bestX;
    g->encodingChunkZ = bestZ;
    (void)mc;
}

int toFixed(double v) { return MathHelper::floor_double(v * 32.0); }
int toAngle(float degrees) { return static_cast<int>(degrees * 256.0f / 360.0f) & 0xFF; }

void sendMobMove(LanSession::TrackedMob &t, EntityLiving *e, bool forceFull)
{
    const int x = toFixed(e->posX), y = toFixed(e->posY), z = toFixed(e->posZ);
    const int yaw = toAngle(e->rotationYaw), pitch = toAngle(e->rotationPitch);
    const int dx = x - t.x, dy = y - t.y, dz = z - t.z;
    const bool moved = dx != 0 || dy != 0 || dz != 0;
    const bool turned = yaw != t.yaw || pitch != t.pitch;
    const bool fits = dx >= -127 && dx <= 127 && dy >= -127 && dy <= 127 && dz >= -127 && dz <= 127;
    if (forceFull || (moved && !fits))
    {
        Packet34EntityTeleport tp(e);
        tp.yPosition = y;
        queuePacket(tp);
        t.sinceFull = 0;
    }
    else if (moved || turned)
    {
        if (turned)
        {
            Packet33RelEntityMoveLook p;
            p.entityId = e->entityId;
            p.xPosition = static_cast<byte_t>(dx);
            p.yPosition = static_cast<byte_t>(dy);
            p.zPosition = static_cast<byte_t>(dz);
            p.yaw = static_cast<byte_t>(yaw);
            p.pitch = static_cast<byte_t>(pitch);
            queuePacket(p);
        }
        else
        {
            Packet31RelEntityMove p;
            p.entityId = e->entityId;
            p.xPosition = static_cast<byte_t>(dx);
            p.yPosition = static_cast<byte_t>(dy);
            p.zPosition = static_cast<byte_t>(dz);
            queuePacket(p);
        }
    }
    t.x = x; t.y = y; t.z = z; t.yaw = yaw; t.pitch = pitch;

    const int head = toAngle(e->rotationYawHead);
    if (head != t.head)
    {
        Packet35EntityHeadRotation hp;
        hp.entityId = e->entityId;
        hp.headRotationYaw = static_cast<byte_t>(head);
        queuePacket(hp);
        t.head = head;
    }
}

// Mirrors the host world's mobs near the guest: spawn when they come within
// range, move/turn/head packets as they walk, hurt and death animations,
// destroy when they leave range or die. The host's world is authoritative;
// the guest only draws them (and asks to hit them, see handlePacket case 7).
void syncMobs()
{
    const double gx = g->entity->posX, gz = g->entity->posZ;
    std::vector<EntityLiving *> near;
    for (Entity *e : g->world->loadedEntityList)
    {
        if (e == nullptr || e == g->entity || e->isDead || !e->isLiving() || dynamic_cast<EntityPlayer *>(e) != nullptr)
            continue;
        const double dx = e->posX - gx, dz = e->posZ - gz;
        if (dx * dx + dz * dz > static_cast<double>(kMobRadius) * kMobRadius)
            continue;
        if (g->sentChunks.count(chunkKey(MathHelper::floor_double(e->posX) >> 4, MathHelper::floor_double(e->posZ) >> 4)) == 0)
            continue;
        near.push_back(static_cast<EntityLiving *>(e));
        if (near.size() >= kMaxTrackedMobs)
            break;
    }

    // Destroy what is no longer near (or no longer alive).
    for (std::size_t i = 0; i < g->mobs.size();)
    {
        bool still = false;
        for (EntityLiving *e : near)
            if (e->entityId == g->mobs[i].id) { still = true; break; }
        if (!still)
        {
            Packet29DestroyEntity destroy;
            destroy.entityId = g->mobs[i].id;
            queuePacket(destroy);
            g->mobs.erase(g->mobs.begin() + static_cast<std::ptrdiff_t>(i));
        }
        else
            ++i;
    }

    for (EntityLiving *e : near)
    {
        LanSession::TrackedMob *track = nullptr;
        for (LanSession::TrackedMob &t : g->mobs)
            if (t.id == e->entityId) { track = &t; break; }
        if (track == nullptr)
        {
            Packet24MobSpawn spawn(e);
            queuePacket(spawn);
            LanSession::TrackedMob t;
            t.id = e->entityId;
            t.x = toFixed(e->posX); t.y = toFixed(e->posY); t.z = toFixed(e->posZ);
            t.yaw = toAngle(e->rotationYaw); t.pitch = toAngle(e->rotationPitch);
            t.head = toAngle(e->rotationYawHead);
            g->mobs.push_back(t);
            continue;
        }
        if (++track->sinceFull >= 40)
            sendMobMove(*track, e, true);
        else
            sendMobMove(*track, e, false);

        if (e->hurtTime > 0 && track->hurtSeen == 0)
        {
            Packet38EntityStatus status;
            status.entityId = e->entityId;
            status.entityStatus = 2;
            queuePacket(status);
        }
        track->hurtSeen = e->hurtTime;
        if (e->health <= 0 && !track->deathSent)
        {
            Packet38EntityStatus status;
            status.entityId = e->entityId;
            status.entityStatus = 3;
            queuePacket(status);
            track->deathSent = true;
        }
    }
}

void flushBlockChanges()
{
    int sent = 0;
    for (auto it = g->watcher.dirty.begin(); it != g->watcher.dirty.end() && sent < kMaxBlockChangesPerTick;)
    {
        const std::uint64_t key = *it;
        const int x = static_cast<std::int32_t>(key >> 32);
        int z = static_cast<int>((key >> 8) & 0xFFFFFF);
        if (z & 0x800000)
            z -= 0x1000000;
        const int y = static_cast<int>(key & 0xFF);
        it = g->watcher.dirty.erase(it);
        if (g->sentChunks.count(chunkKey(x >> 4, z >> 4)) == 0)
            continue; // the guest does not have that chunk (yet): it gets the final data with it
        Packet53BlockChange change;
        change.xPosition = x;
        change.yPosition = y;
        change.zPosition = z;
        change.type = g->world->getBlockId(x, y, z);
        change.metadata = g->world->getBlockMetadata(x, y, z);
        queuePacket(change);
        ++sent;
    }
}

} // namespace

bool DsiLanServer::guestConnected()
{
    return g != nullptr && g->phase == Phase::Playing;
}

const char *DsiLanServer::guestName()
{
    return g != nullptr ? g->name.c_str() : "";
}

void DsiLanServer::shutdown(bool kickGuest)
{
    if (g == nullptr)
        return;
    if (kickGuest && g->phase == Phase::Playing)
    {
        Packet255KickDisconnect kick(jstring("The host left the world"));
        queuePacket(kick);
        flushOutput();
    }
    teardown("host stopped");
}

void DsiLanServer::hostSaid(const std::string &message)
{
    if (guestConnected())
        sendChat(message);
}

void DsiLanServer::tick(Minecraft *mc)
{
    s_liveWorld = (mc != nullptr) ? mc->theWorld : nullptr;
    const bool linkUp = DsiLocalLink::active() && DsiLocalLink::isHost() &&
                        DsiLocalLink::state() == DsiLocalLink::Hosting && DsiLocalLink::streamReady();
    if (!linkUp)
    {
        if (g != nullptr)
            teardown("link down");
        return;
    }
    if (mc == nullptr || mc->theWorld == nullptr || mc->thePlayer == nullptr || mc->isMultiplayerWorld())
    {
        if (g != nullptr)
            teardown("no host world");
        return;
    }
    if (g != nullptr && g->generation != DsiLocalLink::peerGeneration())
        teardown("new peer");
    if (g == nullptr)
    {
        g = new LanSession();
        g->generation = DsiLocalLink::peerGeneration();
        MC_LOG_INFO("lan", "server: guest attached, waiting for handshake\n");
    }

    if (g->phase == Phase::Playing && g->world != mc->theWorld)
    {
        // The host changed world (portal, new save): the guest's world is gone.
        Packet255KickDisconnect kick(jstring("The host changed world"));
        queuePacket(kick);
        flushOutput();
        teardown("world changed");
        return;
    }

    ++g->ticks;
    receive(mc);
    if (g == nullptr)
        return;

    if (g->phase == Phase::Playing && g->entity != nullptr && !guestEntityAlive())
    {
        // The host's world let go of the guest's body (its chunk went away).
        Packet255KickDisconnect kick(jstring("Lost connection to the host world"));
        queuePacket(kick);
        flushOutput();
        teardown("guest entity lost");
        return;
    }

    if (g->phase == Phase::Playing && g->entity != nullptr)
    {
        EntityPlayerSP *host = mc->thePlayer;

        keepGuestWorldLoaded();
        streamChunks(mc);
        flushBlockChanges();

        if (!g->positionSent)
        {
            // Put the guest in the world only once its first chunks are on the
            // way, so it does not fall through a void.
            ++g->loginTicks;
            // The guest's own column must be on its way before it is let loose.
            const int ownCx = MathHelper::floor_double(g->entity->posX) >> 4;
            const int ownCz = MathHelper::floor_double(g->entity->posZ) >> 4;
            const bool haveChunks = g->sentChunks.count(chunkKey(ownCx, ownCz)) != 0 && g->bulk.empty() &&
                                    DsiLocalLink::streamBacklog() < kBulkBacklogLimit;
            if (haveChunks || g->loginTicks > kLoginTimeoutTicks)
            {
                sendPosition(host);
                sendHostEntity(host, true);
                g->positionSent = true;
            }
        }
        else
        {
            if (++g->sinceHostPos >= 2)
            {
                g->sinceHostPos = 0;
                const int x = MathHelper::floor_double(host->posX * 32.0);
                const int y = MathHelper::floor_double(host->boundingBox->minY * 32.0);
                const int z = MathHelper::floor_double(host->posZ * 32.0);
                const int yaw = static_cast<int>(host->rotationYaw * 256.0f / 360.0f);
                const int pitch = static_cast<int>(host->rotationPitch * 256.0f / 360.0f);
                if (x != g->lastX || y != g->lastY || z != g->lastZ || yaw != g->lastYaw || pitch != g->lastPitch)
                {
                    g->lastX = x; g->lastY = y; g->lastZ = z; g->lastYaw = yaw; g->lastPitch = pitch;
                    sendHostEntity(host, false);
                }
            }
        }

        if (g->positionSent && (g->mobTick++ & 1) == 0)
            syncMobs();

        if (++g->sinceTime >= 40)
        {
            g->sinceTime = 0;
            Packet4UpdateTime time;
            time.time = g->world->getWorldTime();
            queuePacket(time);
        }
        if (++g->sinceKeepAlive >= 60)
        {
            g->sinceKeepAlive = 0;
            Packet0KeepAlive ping;
            queuePacket(ping);
        }
    }

    flushOutput();
}
