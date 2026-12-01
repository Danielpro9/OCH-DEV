#pragma once

#include "java/Type.h"

class EntityAIBase;
class EntityAITasks;

// net.minecraft.src.EntityAITaskEntry
class EntityAITaskEntry
{
public:
	EntityAITaskEntry(EntityAITasks *tasks, int_t priority, EntityAIBase *action);
	~EntityAITaskEntry();

	EntityAIBase *action;
	int_t priority;
	EntityAITasks *tasks;
	bool executing;
	// action->getMutexBits() / isContinuous(), read once when the task is
	// added: both are fixed by then (the bits are set in every action's
	// constructor, and no action overrides isContinuous()). canUse() compares
	// them for every pair of tasks each tick; through the action pointer each
	// was a dependent load (and a virtual call) into another heap block.
	int_t mutexBits = 0;
	bool continuous = true;
};
