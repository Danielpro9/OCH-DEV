#pragma once

// The 3D density noise of the Nether and End terrain generators, in integers.
//
// Both build their terrain from three octave noises sampled on a coarse
// lattice (5x17x5 a Nether chunk, 3x33x3 an End chunk): a selector (8 octaves)
// and two 16-octave fields the selector blends between -- below a blend of 0
// only the "low" field is read, above 1 only the "high" one. The float path
// (NoiseGeneratorOctaves::generateNoiseOctavesFloat) computed all 40 octaves at
// every point: ~105 ms of a Nether chunk and ~55 ms of an End chunk on a DSi
// (logs 086e9592, 83c24977), more than half of each.
//
// Here:
//  - the selector is computed first, and each 16-octave field only where the
//    selector reads it (a point reads one of the two almost everywhere);
//  - samples the shaping pass overwrites whatever the noise says (the Nether's
//    top layer, the End's second one) are left out;
//  - the DSI_DENSITY_SKIP_FINE_OCTAVES finest octaves of the two 16-octave
//    fields are left out, as the Wii build does for the overworld
//    (WII_TERRAIN_DENSITY_SKIP_FINE_OCTAVES): together they weigh at most
//    63/512 = 0.12 of a density unit, and they are the costliest ones (every
//    sample falls in a new lattice cell);
//  - so are the DSI_DENSITY_SELECTOR_SKIP_FINE_OCTAVES finest of the selector
//    (3/255 of its range with 2, the Wii's WII_TERRAIN_SELECT_SKIP_FINE_OCTAVES value: the
//    blend moves by at most 0.075, and only where the two fields are mixed);
//  - the octave sums are kept in integers (NoiseGeneratorPerlin::
//    dsiAddDensityOctave) and converted to float once.
// The terrain keeps its shape; single blocks at a surface can differ from the
// float path's (the dropped octaves, and integer instead of float rounding).

#ifdef DSI_PLATFORM

#include <cstdint>
#include <vector>

#include "java/Type.h"
#include "net/minecraft/src/NoiseBuffer.h"
#include "net/minecraft/src/NoiseGeneratorOctaves.h"
#include "dsi/tuning/DsiWorldTuning.h"

struct DsiDensityScales
{
	// Octave-0 lattice scales times 65536: selector x/z, selector y, fields x/z, fields y.
	std::uint32_t selectorXZ, selectorY, fieldXZ, fieldY;
};

class DsiDensityField
{
public:
	// skipY: bit y set for the lattice layers whose noise is never read.
	void begin(int_t sizeX_, int_t sizeY_, int_t sizeZ_, std::uint64_t skipY)
	{
		sizeX = sizeX_;
		sizeY = sizeY_;
		sizeZ = sizeZ_;
		columns = sizeX * sizeZ;
		points = columns * sizeY;
		acc.assign(static_cast<std::size_t>(points) * 3u, 0);
		const std::uint64_t all = (sizeY >= 64 ? ~static_cast<std::uint64_t>(0)
		                                       : ((static_cast<std::uint64_t>(1) << sizeY) - 1u)) & ~skipY;
		mask.assign(static_cast<std::size_t>(columns) * 3u, all);
	}

	// Steps: the selector two octaves at a time, then each field two octaves at
	// a time. Returns true once the three sums are complete.
	int_t stepCount() const { return kSelectorSteps + 2 * fieldSteps(); }

	bool step(const NoiseGeneratorOctaves &selector, const NoiseGeneratorOctaves &low,
	          const NoiseGeneratorOctaves &high, int_t x0, int_t z0, const DsiDensityScales &scales, int_t &cursor)
	{
		std::int32_t *selAcc = acc.data();
		if (cursor < kSelectorSteps)
		{
			const int_t first = DSI_DENSITY_SELECTOR_SKIP_FINE_OCTAVES + cursor * 2;
			selector.dsiAddDensityOctaves(selAcc, x0, z0, sizeX, sizeY, sizeZ, scales.selectorXZ, scales.selectorY,
			                              scales.selectorXZ, first, first + 2 > 8 ? 8 : first + 2, mask.data());
			if (cursor == kSelectorSteps - 1)
				buildFieldMasks();
		}
		else
		{
			const int_t index = cursor - kSelectorSteps;
			const bool isHigh = index >= fieldSteps();
			const int_t first = DSI_DENSITY_SKIP_FINE_OCTAVES + (isHigh ? index - fieldSteps() : index) * 2;
			const NoiseGeneratorOctaves &generator = isHigh ? high : low;
			generator.dsiAddDensityOctaves(selAcc + points * (isHigh ? 2 : 1), x0, z0, sizeX, sizeY, sizeZ,
			                               scales.fieldXZ, scales.fieldY, scales.fieldXZ, first,
			                               first + 2 > 16 ? 16 : first + 2,
			                               mask.data() + columns * (isHigh ? 2 : 1));
		}
		return ++cursor >= stepCount();
	}

	// The three sums as the float fields the shaping pass reads (layout
	// (x * sizeZ + z) * sizeY + y, as generateNoiseOctavesFloat() fills them).
	void finish(TerrainNoiseBuffer &selectorOut, TerrainNoiseBuffer &lowOut, TerrainNoiseBuffer &highOut) const
	{
		TerrainNoiseBuffer *outs[3] = {&selectorOut, &lowOut, &highOut};
		for (int f = 0; f < 3; ++f)
		{
			TerrainNoiseBuffer &out = *outs[f];
			if (out.size() != static_cast<std::size_t>(points))
				out.resize(static_cast<std::size_t>(points));
			const std::int32_t *src = acc.data() + points * f;
			for (int_t n = 0; n < points; ++n)
				out[n] = static_cast<terrain_noise_real_t>(static_cast<float>(src[n]) * (1.0f / 256.0f));
		}
	}

private:
	enum { kSelectorSteps = (8 - DSI_DENSITY_SELECTOR_SKIP_FINE_OCTAVES + 1) / 2 }; // the selector's 8 octaves, two a step
	static int_t fieldSteps() { return (16 - DSI_DENSITY_SKIP_FINE_OCTAVES + 1) / 2; }

	// blend = (selector / 10 + 1) / 2: below 0 (selector < -10) the shaping pass
	// takes the low field alone, above 1 (selector > 10) the high one. One count
	// (1/256) of margin either way covers the float conversion.
	void buildFieldMasks()
	{
		const std::int32_t *selAcc = acc.data();
		for (int_t c = 0; c < columns; ++c)
		{
			const std::uint64_t valid = mask[c];
			std::uint64_t lowBits = 0, highBits = 0;
			for (int_t y = 0; y < sizeY; ++y)
			{
				const std::int32_t s = selAcc[c * sizeY + y];
				if (s <= 10 * 256 + 1)
					lowBits |= static_cast<std::uint64_t>(1) << y;
				if (s >= -10 * 256 - 1)
					highBits |= static_cast<std::uint64_t>(1) << y;
			}
			mask[columns + c] = lowBits & valid;
			mask[columns * 2 + c] = highBits & valid;
		}
	}

	int_t sizeX = 0, sizeY = 0, sizeZ = 0, columns = 0, points = 0;
	std::vector<std::int32_t> acc;    // selector, low, high
	std::vector<std::uint64_t> mask;  // per column: selector, low, high
};

#endif // DSI_PLATFORM
