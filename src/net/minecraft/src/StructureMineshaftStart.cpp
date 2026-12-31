#include "StructureMineshaftStart.h"

#include "ComponentMineshaftEntrance.h"
#include "ComponentMineshaftRoom.h"
#include "World.h"
#include "java/Arithmetic.h"
#include "java/Random.h"

StructureMineshaftStart::StructureMineshaftStart(
	World *world, Random &random, int_t chunkX, int_t chunkZ, MineSurface *surface)
{
	const int_t x = JavaArithmetic::intAdd(JavaArithmetic::intMul(chunkX, 16), 2);
	const int_t z = JavaArithmetic::intAdd(JavaArithmetic::intMul(chunkZ, 16), 2);
	auto *room = new ComponentMineshaftRoom(0, random, x, z);
	addComponent(room);
	room->buildComponent(room, components, random);
	updateBoundingBox();
	markAvailableHeight(world, random, 10);
	// Breeze: then a stair tunnel from the room up to the surface, where one
	// fits. It draws on the random after the layout, which stays as it was.
	if (surface != nullptr && ComponentMineshaftEntrance::add(*room, components, random, *surface))
		updateBoundingBox();
}
