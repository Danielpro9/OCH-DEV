// Emulator test builds only (DSI_EMU_TEST): scenes the hover flight can stage
// at a given frame, to measure what a player reports as slow:
//   1  fire: fires set on the trees and tall grass around the hover spot (a
//      forest/grass fire spreading next to the camera);
//   2  TNT: a cube of TNT ahead of the camera, one block lit (the chain);
//   3  the End: the player is sent to the End and hovers near the island.
// g_emuScenarioAt: the play frame to stage it at (0: 600 frames after the
// hover starts, so the window before it is the baseline);
// g_emuScenarioSize: fires to set (1) or the TNT cube's edge (2).
#if defined(DSI_EMU_TEST)
#include "dsi/system/DsiEmuScenarios.h"

#include "client/Minecraft.h"
#include "net/minecraft/src/Block.h"
#include "net/minecraft/src/BlockFire.h"
#include "net/minecraft/src/BlockLeaves.h"
#include "net/minecraft/src/BlockTallGrass.h"
#include "net/minecraft/src/Chunk.h"
#include "net/minecraft/src/ChunkProvider.h"
#include "net/minecraft/src/EntityDragon.h"
#include "net/minecraft/src/EntityPlayerSP.h"
#include "net/minecraft/src/EntityTNTPrimed.h"
#include "net/minecraft/src/World.h"
#include "platform/Log.h"

extern "C" {
volatile int g_emuScenario = 0;
volatile int g_emuScenarioAt = 0;
volatile int g_emuScenarioSize = 0;
}

namespace
{
bool g_staged = false;
int g_endHoverY = 0;

bool burnable(int id)
{
	return id == Block::leaves->blockID || id == Block::tallGrass->blockID || id == Block::wood->blockID;
}

void stageFire(World *w, int hx, int hz)
{
	const int want = g_emuScenarioSize > 0 ? g_emuScenarioSize : 12;
	int placed = 0;
	// Columns on a 3-block grid, nearest rings first, in front of the camera
	// (it looks along +x): a fire there spreads where the camera sees it.
	for (int ring = 1; ring <= 10 && placed < want; ++ring)
		for (int dx = -ring; dx <= ring && placed < want; ++dx)
			for (int dz = -ring; dz <= ring && placed < want; ++dz)
			{
				if (dx != -ring && dx != ring && dz != -ring && dz != ring)
					continue;
				const int x = hx + 6 + dx * 3, z = hz + dz * 3;
				int y = w->getHeightValue(x, z);
				if (y <= 1 || y >= 127)
					continue;
				// The height is above the top block that stops light: tall
				// grass (no light stop) stands at y, leaves and logs at y - 1.
				const int at = w->getBlockId(x, y, z);
				if (at == Block::tallGrass->blockID)
				{
					if (w->setBlockWithNotify(x, y, z, Block::fire->blockID))
						++placed;
					continue;
				}
				if (at != 0 || !burnable(w->getBlockId(x, y - 1, z)))
					continue;
				if (w->setBlockWithNotify(x, y, z, Block::fire->blockID))
					++placed;
			}
	MC_LOG_INFO("emu", "scenario fire: %d fires set around %d %d", placed, hx, hz);
}

void stageTnt(World *w, int hx, int hz)
{
	const int edge = g_emuScenarioSize > 0 ? g_emuScenarioSize : 6;
	const int x0 = hx + 14, z0 = hz + 3 - edge / 2;
	const int y0 = w->getHeightValue(x0 + edge / 2, z0 + edge / 2);
	int placed = 0;
	for (int y = 0; y < edge; ++y)
		for (int x = 0; x < edge; ++x)
			for (int z = 0; z < edge; ++z)
				if (w->setBlockWithNotify(x0 + x, y0 + y, z0 + z, Block::tnt->blockID))
					++placed;
	// Light the corner nearest the camera: the TNT block becomes a primed
	// TNT entity, as a flint and steel would leave it.
	w->setBlockWithNotify(x0, y0, z0, 0);
	EntityTNTPrimed *primed = new EntityTNTPrimed(w, x0 + 0.5, y0 + 0.5, z0 + 0.5);
	w->spawnEntityInWorld(primed);
	MC_LOG_INFO("emu", "scenario tnt: %d TNT in a cube of %d at %d %d %d, one lit", placed, edge, x0, y0, z0);
}
}

void dsiEmuScenarioFrame(Minecraft *mc, int playFrame, int hoverAt)
{
	if (g_emuScenario == 0 || hoverAt <= 0 || mc == nullptr || mc->theWorld == nullptr || mc->thePlayer == nullptr)
		return;
	EntityPlayerSP *p = mc->thePlayer;
	World *w = mc->theWorld;
	const int at = g_emuScenarioAt > 0 ? g_emuScenarioAt : hoverAt + 600;
	if (!g_staged && playFrame >= at)
	{
		g_staged = true;
		const int hx = (int)p->posX, hz = (int)p->posZ;
		if (g_emuScenario == 1)
			stageFire(w, hx, hz);
		else if (g_emuScenario == 2)
			stageTnt(w, hx, hz);
		else if (g_emuScenario == 3)
		{
			MC_LOG_INFO("emu", "scenario end: to the End");
			mc->usePortal(1);
		}
	}
	if (g_staged && g_emuScenario == 3 && p->dimension == 1)
	{
		// Hover over the island's middle chunk, looking west: that chunk's
		// decoration spawns the dragon, and it is decorated only once its
		// +x/+z neighbours are loaded (20 and 60 blocks east it never was on
		// the DS view), with the pillars, the crystals and the dragon's
		// circle in view. At y 75 until the column is loaded, then 4 blocks
		// over the ground. The dragon cannot kill the camera.
		const int x = 8, z = 8;
		p->capabilities.disableDamage = true;
		if (g_endHoverY == 0 && w->blockExists(x, 64, z))
		{
			const int ground = w->getHeightValue(x, z);
			g_endHoverY = ground > 20 ? ground + 4 : 75;
			MC_LOG_INFO("emu", "scenario end: hovering at %d %d %d", x, g_endHoverY, z);
		}
		p->setPosition(x + 0.5, (double)(g_endHoverY != 0 ? g_endHoverY : 75), z + 0.5);
		// Every 10 s: is the middle chunk decorated, and where is the dragon?
		if (playFrame % 600 == 0)
		{
			Chunk *middle = w->getChunkIfExists(0, 0);
			int dragons = 0, dx = 0, dy = 0, dz = 0;
			for (Entity *e : w->loadedEntityList)
				if (e != nullptr && !e->isDead && dynamic_cast<EntityDragon *>(e) != nullptr)
				{
					++dragons;
					dx = (int)e->posX; dy = (int)e->posY; dz = (int)e->posZ;
				}
			MC_LOG_INFO("emu", "scenario end: middle chunk %s, dragons=%d at %d %d %d",
				middle == nullptr ? "not loaded" : (middle->isTerrainPopulated ? "decorated" : "not decorated"),
				dragons, dx, dy, dz);
			// Why not: is it queued, are its +x/+z neighbours there, how
			// many loaded chunks around are decorated.
			ChunkProvider *cp = dynamic_cast<ChunkProvider *>(w->emuChunkProvider());
			int loaded = 0, decorated = 0;
			for (int cz = -2; cz <= 2; ++cz)
				for (int cx = -2; cx <= 2; ++cx)
				{
					Chunk *c = w->getChunkIfExists(cx, cz);
					if (c == nullptr || c->isEmptyChunk())
						continue;
					++loaded;
					decorated += c->isTerrainPopulated ? 1 : 0;
				}
			MC_LOG_INFO("emu", "scenario end: middle queued %d, queue %d, neighbours +x %d +z %d +xz %d, decorated %d of %d loaded",
				cp != nullptr && cp->isChunkPopulationPending(0, 0) ? 1 : 0,
#if PLATFORM_DEFERRED_POPULATE
				cp != nullptr ? (int)cp->emuPopulateQueueSize() : -1,
#else
				-1,
#endif
				w->getChunkIfExists(1, 0) != nullptr ? 1 : 0, w->getChunkIfExists(0, 1) != nullptr ? 1 : 0,
				w->getChunkIfExists(1, 1) != nullptr ? 1 : 0, decorated, loaded);
			// The 5x5 around 0,0, north row first: D decorated, q queued,
			// . loaded and waiting for nothing, _ not loaded.
			char rows[5 * 6 + 1];
			int at = 0;
			for (int cz = -2; cz <= 2; ++cz)
			{
				for (int cx = -2; cx <= 2; ++cx)
				{
					Chunk *c = w->getChunkIfExists(cx, cz);
					rows[at++] = c == nullptr || c->isEmptyChunk() ? '_' : c->isTerrainPopulated ? 'D'
						: cp != nullptr && cp->isChunkPopulationPending(cx, cz) ? 'q' : '.';
				}
				rows[at++] = cz < 2 ? '/' : '\0';
			}
			rows[at] = '\0';
			MC_LOG_INFO("emu", "scenario end: map %s, player chunk %d,%d", rows,
				(int)p->posX >> 4, (int)p->posZ >> 4);
		}
		p->rotationYaw = p->prevRotationYaw = 90.0f;
		p->rotationPitch = p->prevRotationPitch = 5.0f;
	}
}
#endif
