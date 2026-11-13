#pragma once

#include "java/Type.h"

// net.minecraft.src.Timer
class Timer
{
public:
	Timer(float f);

	void updateTimer();
#if defined(DSI_PLATFORM)
	// Whether updateTimer() called secondsFromNow from now would count a game
	// tick, and taking that tick now (it is then not counted again): the tick
	// runs in the vblank slack before the frame that would have run it.
	bool tickDueWithin(double secondsFromNow) const;
	void takeTickAhead();
#endif

	float ticksPerSecond;
	int_t elapsedTicks;
	float renderPartialTicks;
	float timerSpeed;
	float elapsedPartialTicks;

private:
	double lastHRTime;
	long_t lastSyncSysClock;
	long_t lastSyncHRClock;
	long_t accumulatedSysClock;
	double timeSyncAdjustment;
};
