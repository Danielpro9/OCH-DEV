#pragma once

#include "ClippingHelper.h"

// net.minecraft.src.ClippingHelperImpl
class ClippingHelperImpl : public ClippingHelper
{
public:
	ClippingHelperImpl();

	static ClippingHelper *getInstance();
	// The planes the most recent getInstance() computed, without recomputing
	// them (getInstance() reads both matrices back from the renderer). The
	// DSi terrain pass reuses the frame's planes this way for its per-cluster
	// frustum test (WorldRendererDsi.cpp).
	static const ClippingHelper *current() { return &instance; }
	// Bumped every time init() works the planes out again (not when it finds
	// the same matrices and keeps them): equal serials, equal planes.
	static unsigned planeSerial() { return s_planeSerial; }

private:
	void normalize(float af[16][16], int i);
	void init();

	static ClippingHelperImpl instance;
	static unsigned s_planeSerial;
	float projectionMatrixBuffer[16];
	float modelviewMatrixBuffer[16];
	float field_1691_h[16];
};
