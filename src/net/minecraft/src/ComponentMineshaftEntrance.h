#pragma once

#include <cstdint>
#include <vector>

#include "StructureComponent.h"

class MineSurface;
class Random;
class StructureBoundingBox;

// Breeze worlds: a stair tunnel from a mineshaft's room up to the surface,
// so that a mine shows as a hole in the ground that leads down into it (user
// request). Three blocks wide, one block up for each block out: a floor of
// wooden stairs with three blocks of air above them, a corridor's frame
// (fence posts and a plank beam) every 4 steps and now and then a torch on
// a wall. It is laid out from the seed alone -- the surface comes from the
// terrain's plan (MineSurface), not from chunks -- so a start made again
// gives the same tunnel, on the DS and on the DSi.
class ComponentMineshaftEntrance : public StructureComponent
{
public:
	// A tunnel out of one of the room's 4 walls, the first of them (from a
	// random one) where it reaches the surface within 64 steps, cuts into no
	// sea water and crosses none of the mine's other pieces. Adds it to
	// components and returns true; false, with nothing added, if none fits.
	static bool add(const StructureComponent &room, std::vector<StructureComponent *> &components,
	                Random &random, MineSurface &surface);

	bool addComponentParts(World *world, Random &random,
	                       const StructureBoundingBox &chunkBounds) override;

private:
	ComponentMineshaftEntrance(int_t direction, const StructureBoundingBox &bounds, int_t steps,
	                           std::uint64_t frames, std::uint64_t torches);

	std::uint64_t frames;  // bit i: a frame at step i
	std::uint64_t torches; // bit i: a torch on a wall at step i
	std::uint8_t steps;    // 1..64; step i's stair is i blocks out and i up
};
