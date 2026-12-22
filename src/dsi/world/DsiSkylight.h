#pragma once

#include <cstddef>
#include <cstdint>

// A generated chunk's first skylight, eight columns at a time: see
// dsi/system/DsiSkyKernel.s and Chunk::fillInitialSkylight().
namespace DsiSkylight
{
struct Kernel
{
	const std::uint8_t *ids[16]; // each section's ids (y << 8 | z << 4 | x), or nullptr
	std::uint8_t *sky[16];       // its skylight nibbles, or nullptr until asked for
	std::int32_t scanTop;        // the light starts here
	const std::int16_t *heights; // z << 4 | x: one above the highest block that takes light
	const int *opacity;          // per id
	std::int32_t missing;        // out: the section needed to go on, or -1
};
static_assert(sizeof(void *) != 4 || (offsetof(Kernel, sky) == 64 && offsetof(Kernel, scanTop) == 128 &&
              offsetof(Kernel, missing) == 140), "DsiSkyKernel.s reads these offsets");
// Lights the words (eight columns, x first) from word to end; returns end, or
// the word it stopped at: missing >= 0 when it needs that section's pointers,
// -1 when a cell at scanTop is not air (or a height lies above it). A word may be started again.
extern "C" int dsiSkyWords(Kernel *kernel, int word, int end);
} // namespace DsiSkylight
