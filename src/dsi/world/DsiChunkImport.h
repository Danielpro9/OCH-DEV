#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Generated-chunk import into the 16x16x16 sections, for the DSi's
// Chunk(World*, const byte_t*, ...) constructor ("BuildChunk"): the transpose
// is dsi/system/DsiImportKernel.s, two sections at a time.
//
// Free of game types so a host or lab test can include it unchanged.
namespace DsiChunkImport
{
struct Kernel
{
	const std::uint8_t *source;  // the generator's buffer (x << 11 | z << 7 | y, 4-aligned) at the lower section's y
	std::uint8_t *ids[2];        // the lower and upper section's ids (y << 8 | z << 4 | x), all air, or nullptr
	const std::uint32_t *counts; // per id: 1 + (ticks on load) << 16, 0 for air
	std::uint32_t total[2];      // out: their sums
};
static_assert(sizeof(void *) != 4 || (offsetof(Kernel, ids) == 4 && offsetof(Kernel, counts) == 12 && offsetof(Kernel, total) == 16),
              "DsiImportKernel.s reads these offsets");
extern "C" unsigned dsiImportScan(const std::uint8_t *source);
extern "C" void dsiImportSections(Kernel *kernel);
extern "C" int dsiColumnTops(const std::uint8_t *blocks, int height, const std::uint8_t *flags, std::int16_t *heightMap);

// The metadata of one section (nibbles, low one = even x, zeroed), kept only
// under a block. columns: bit x << 4 | z of the ones that may have some, the
// others are not read; nullptr for all.
inline void importMetadata(const std::uint8_t *source, const std::uint8_t *metadata, const std::uint32_t *columns,
                           std::uint8_t *nibbles)
{
	for (int x = 0; x < 16; ++x)
	{
		std::uint32_t todo = columns != nullptr ? (columns[x >> 1] >> ((x & 1) << 4)) & 0xffffu : 0xffffu;
		for (; todo != 0u; todo &= todo - 1u)
		{
			const int z = __builtin_ctz(todo);
			const std::size_t at = static_cast<std::size_t>(x << 11 | z << 7);
			std::uint32_t m[4];
			std::memcpy(m, __builtin_assume_aligned(metadata + at, 4), 16);
			if ((m[0] | m[1] | m[2] | m[3]) == 0u)
				continue;
			const std::uint8_t *const blocks = source + at;
			for (int row = 0; row < 16; ++row)
			{
				const unsigned value = (m[row >> 2] >> ((row & 3) << 3)) & 0xfu;
				if (value == 0u || blocks[row] == 0u)
					continue;
				const int index = (row << 8) | (z << 4) | x;
				std::uint8_t &packed = nibbles[index >> 1];
				packed = (index & 1) != 0
					? static_cast<std::uint8_t>((packed & 0x0fu) | (value << 4))
					: static_cast<std::uint8_t>((packed & 0xf0u) | value);
			}
		}
	}
}

} // namespace DsiChunkImport
