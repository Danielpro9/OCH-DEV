#pragma once

#include "java/Type.h"
#include "ChunkPosition.h"

class BlockRail;
class World;

// net.minecraft.src.RailLogic
class RailLogic
{
public:
    RailLogic(BlockRail *blockrail, World *world, int_t i, int_t j, int_t k);

    void updateRail(bool isNewTrack, bool forceUpdate);

    static int_t getNAdjacentTracks(RailLogic *raillogic);

private:
    // Storage for a neighbour's logic, set up by init() (getMinecartTrackLogic()):
    // the neighbours live on the stack instead of the heap -- a structure's
    // rail was ~15000 instructions, a third of them malloc and free for these
    // objects and their connection lists (lab, mineshaft corridors).
    RailLogic() {}
    void init(BlockRail *blockrail, World *world, int_t i, int_t j, int_t k);

    void setConnections(int_t meta);
    void removeInvalidConnections();
    bool isMinecartTrack(int_t i, int_t j, int_t k);
    // The logic of the rail at pos, or one block above or below it, into out:
    // false when there is none (Java's null).
    bool getMinecartTrackLogic(const ChunkPosition &pos, RailLogic &out);
    bool isConnectedTo(RailLogic *other);
    bool isInTrack(int_t i, int_t j, int_t k);
    int_t getAdjacentTracks();
    bool tryConnect(RailLogic *other);
    void addConnection(RailLogic *other);
    bool canConnectFrom(int_t i, int_t j, int_t k);
    void pushConnection(int_t x, int_t y, int_t z);

    World *worldObj = nullptr;
    int_t trackX = 0;
    int_t trackY = 0;
    int_t trackZ = 0;
    bool isPoweredRail = false;
    // Java's connectedTracks list: setConnections() puts two, and
    // addConnection() one more on a logic that tryConnect() let through with
    // at most two (one already connected to the other, the third the same
    // position again) -- never more than three.
    static constexpr int_t kMaxConnections = 4;
    int_t connectionCount = 0;
    ChunkPosition connectedTracks[kMaxConnections] = {
        ChunkPosition(0, 0, 0), ChunkPosition(0, 0, 0), ChunkPosition(0, 0, 0), ChunkPosition(0, 0, 0)};
    BlockRail *rail = nullptr;
};
