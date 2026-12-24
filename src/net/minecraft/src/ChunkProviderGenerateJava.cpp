// Java 1.2.5 overworld terrain on the DSi, for worlds created with "Terrain
// generation: Java 1.2.5" (WorldGenProfile::kJava). The build's default is the
// heightmap generator (ChunkProviderGenerateLite.cpp); this is the other one,
// chosen per world.
//
// Java builds the terrain from a 5x17x5 lattice of densities per chunk:
//  - a biome blend over a 10x10 biome window (min/max height of each biome),
//  - noise6, a 16-octave 2D noise that shifts the terrain up or down,
//  - three 3D noises: a selector (8 octaves) blending two 16-octave fields,
// then interpolates the lattice to blocks (stone where the density is > 0,
// water below sea level elsewhere).
//
// What is done differently, and why it keeps the same terrain:
//  - noise5 (10 octaves, scale 1.121) is computed by Java and never read: not
//    sampled here at all;
//  - the 3D noises are summed in integers by dsi/world/DsiDensityField.h, the
//    Nether's machinery, without the fields' two finest octaves (fieldSkip =
//    2, a lone surface block at most; the selector keeps all eight):
//    each field is only summed where the selector reads it (exact), lattice
//    columns a neighbouring chunk already summed are copied (exact), and the
//    top lattice layer is skipped (Java fades it to -10 with weight 1, exact);
//    integer rounding instead of double can move a single surface block where
//    a density sits within ~1/1000 of zero;
//  - the lattice is summed two octaves per generation step and the blocks are
//    filled a row of cells per step, so a chunk never costs one long frame.
// Everything that draws from the chunk's Random (the surface pass, caves,
// ravines, structures, populate) runs Java's code in Java's order.

#include "ChunkProviderGenerate.h"
#include <cstring>

#if PLATFORM_RUNTIME_JAVA_TERRAIN

#include <algorithm>
#include <cstdint>

#include "BiomeGenBase.h"
#include "Block.h"
#include "WorldChunkManager.h"
#include "dsi/world/DsiDensityField.h"
#include "java/Arithmetic.h"
#include "java/Math.h"
#include "platform/WorldLoadTrace.h"

namespace
{
constexpr int_t kCells = 4;          // 4x4 cells of 4 blocks across a chunk
constexpr int_t kNoiseWidth = kCells + 1;
constexpr int_t kNoiseHeight = 17;   // 16 cells of 8 blocks, 128 blocks
constexpr int_t kNoiseDepth = kCells + 1;
constexpr int_t kSeaLevel = 63;

// Java's lattice scales for the three 3D noises (684.412 / 80 and / 160 for the
// selector, 684.412 for both fields), times 65536 (DsiDensityScales).
const DsiDensityScales kJavaScales = {
	static_cast<std::uint32_t>(684.412 / 80.0 * 65536.0 + 0.5),
	static_cast<std::uint32_t>(684.412 / 160.0 * 65536.0 + 0.5),
	static_cast<std::uint32_t>(684.412 * 65536.0 + 0.5),
	static_cast<std::uint32_t>(684.412 * 65536.0 + 0.5)};
} // namespace

void ChunkProviderGenerate::javaPrepareTerrain(int_t chunkX, int_t chunkZ)
{
	const int_t noiseX = JavaArithmetic::intMul(chunkX, kCells);
	const int_t noiseZ = JavaArithmetic::intMul(chunkZ, kCells);

	// Java: biomesForGeneration = getBiomesForGeneration(x * 4 - 2, z * 4 - 2, 10, 10).
	generationWorldChunkManager()->getBiomesForGeneration(
		biomesForGeneration,
		JavaArithmetic::intSub(noiseX, 2),
		JavaArithmetic::intSub(noiseZ, 2),
		kNoiseWidth + 5,
		kNoiseDepth + 5);

}

// noise6 and the density setup, the step after the biome blend.
void ChunkProviderGenerate::javaPrepareDepth(int_t chunkX, int_t chunkZ, bool javaShaping)
{
	const int_t noiseX = JavaArithmetic::intMul(chunkX, kCells);
	const int_t noiseZ = JavaArithmetic::intMul(chunkZ, kCells);

	// noise6: 16 octaves, 200 x 200, amplitude 0.5.
	javaDepth = javaNoise->depth.getBiomeGenForCoordsFloat(javaDepth, noiseX, noiseZ,
		kNoiseWidth, kNoiseDepth, 200.0f, 200.0f, 0.5f);

	// The selector and the two fields, summed by javaDensityStep(). The top
	// layer (y = 16) is faded to -10 with weight 1 by the shaping: not sampled.
	// The two finest of the fields' sixteen octaves are left out (fieldSkip
	// 2): weights 1 and 2 of 65535, a density change of about 1/170 of a
	// block's -- a lone surface block can differ, the shapes cannot -- for a
	// sixth fewer field samples. The selector keeps all eight.
	javaDensity->begin(kNoiseWidth, kNoiseHeight, kNoiseDepth, static_cast<std::uint64_t>(1) << 16, 2, 0);
	javaDensity->useColumnCache(&javaNoise->low, noiseX, noiseZ);
	if (javaShaping)
	{
		javaComputeColumnTerms();
		restrictDensityToNeeded();
	}
}

// Which lattice samples' noise the shaping can need. The density is
// mix - offset (then the top layers' fade), where mix is one of the two
// fields / 512 or a blend of them. One octave's Q16 noise is within +-1.25:
// at a point of its cell it is the trilinear blend (fade weights) of the eight
// corners' gradient values, each at most the sum of the two largest of the
// point's offsets from that corner (Java's gradients are sums of two of x, y,
// z); that bound's maximum over the cell is 1.0364 (a 201^3 grid; its
// gradient is below 15, so between grid points it rises by under 0.07), and
// the integer lerps and fades move it by a few 1/65536. So every field octave
// i adds at most 81920 * 2^i / 256 to its sum, and with the octaves 2..15
// summed |mix| < 10485760 + a few in Q16 -- whatever the noise. A sample whose density is therefore above 32 (or below -32) for any
// noise is stone (air) for certain, and a 4x8x4 cell whose eight corners are
// all certain the same way is filled whole by javaFillCells() without reading
// them (its uniform-cell rule, same margin). The samples only such cells use
// are not summed (they stay 0, so the shaping writes a value inside the same
// bound: the same uniform fill). Exact: every block is what the full noise
// gives.
namespace
{
// The shaping's density at lattice height y for a mix (Q16) anywhere in
// [mixLo, mixHi]: +1 when it is above 32 for every such mix (stone), -1 when
// below -32 (air), 0 otherwise -- javaFillCells()'s uniform-cell margin. The
// same operations as the shaping, which are all monotone in the mix. The top
// two layers' fade (d * 2/3 - 655360/3 and d/3 - 655360*2/3, in int64 with
// truncating division) is above 32 exactly from kStoneFrom and below -32
// exactly up to kAirTo (checked below), so no division is done here.
constexpr std::int64_t fadedTopLayer(int_t layer, std::int64_t d)
{
	return layer == 1 ? d * 2 / 3 - 655360 / 3 : (layer == 2 ? d / 3 - 655360 * 2 / 3 : d);
}
// layer 0: y below kNoiseHeight - 3; 1: y = kNoiseHeight - 3; 2: kNoiseHeight - 2.
constexpr std::int64_t kStoneFrom[3] = {33, 327729, 1310817};
constexpr std::int64_t kAirTo[3] = {-33, 327631, 1310621};
static_assert(fadedTopLayer(0, kStoneFrom[0]) > 32 && fadedTopLayer(0, kStoneFrom[0] - 1) <= 32, "");
static_assert(fadedTopLayer(1, kStoneFrom[1]) > 32 && fadedTopLayer(1, kStoneFrom[1] - 1) <= 32, "");
static_assert(fadedTopLayer(2, kStoneFrom[2]) > 32 && fadedTopLayer(2, kStoneFrom[2] - 1) <= 32, "");
static_assert(fadedTopLayer(0, kAirTo[0]) < -32 && fadedTopLayer(0, kAirTo[0] + 1) >= -32, "");
static_assert(fadedTopLayer(1, kAirTo[1]) < -32 && fadedTopLayer(1, kAirTo[1] + 1) >= -32, "");
static_assert(fadedTopLayer(2, kAirTo[2]) < -32 && fadedTopLayer(2, kAirTo[2] + 1) >= -32, "");

int densityCertainty(std::int32_t centerQ16, std::int32_t slopeQ16, int_t y, std::int64_t mixLo, std::int64_t mixHi)
{
	constexpr std::int64_t kSafe = std::int64_t(1) << 30;
	if (y == kNoiseHeight - 1)
		return -1; // a constant -10
	std::int32_t offset = static_cast<std::int32_t>(
		(static_cast<std::int64_t>((y << 16) - centerQ16) * slopeQ16) >> 16);
	if (offset < 0)
		offset *= 4;
	const std::int64_t lo = mixLo - offset, hi = mixHi - offset;
	if (lo <= -kSafe || hi >= kSafe)
		return 0; // outside what the int32 shaping is checked for
	const int_t layer = y < kNoiseHeight - 3 ? 0 : y - (kNoiseHeight - 4);
	return lo >= kStoneFrom[layer] ? 1 : (hi <= kAirTo[layer] ? -1 : 0);
}

// The samples some cell with an uncertain corner reads: a 4x8x4 cell whose
// eight corners are certain the same way is filled whole without them. Bit y
// of stone[c] (air[c]): sample y of lattice column c is certain stone (air);
// a cell column's whole cells are the bits where both its layers are, in all
// four corner columns.
void neededFromCertainty(const std::uint32_t *stone, const std::uint32_t *air, std::uint64_t *needed)
{
	constexpr std::uint32_t kCellBits = (1u << (kNoiseHeight - 1)) - 1u;
	for (int_t c = 0; c < kNoiseWidth * kNoiseDepth; ++c)
		needed[c] = 0;
	for (int_t cx = 0; cx < kCells; ++cx)
		for (int_t cz = 0; cz < kCells; ++cz)
		{
			const int_t c00 = cx * kNoiseDepth + cz, c01 = c00 + 1;
			const int_t c10 = c00 + kNoiseDepth, c11 = c10 + 1;
			const std::uint32_t s = stone[c00] & stone[c01] & stone[c10] & stone[c11];
			const std::uint32_t a = air[c00] & air[c01] & air[c10] & air[c11];
			const std::uint32_t partial = ~((s & (s >> 1)) | (a & (a >> 1))) & kCellBits;
			const std::uint64_t bits = partial | (partial << 1);
			needed[c00] |= bits;
			needed[c01] |= bits;
			needed[c10] |= bits;
			needed[c11] |= bits;
		}
}
} // namespace

// Which lattice samples' noise the shaping can need, before any is summed:
// the mix within +-kMixBound, whatever the noise (see above). The samples
// only certain cells use are not summed; while the fields are summed
// (coarsest octaves first), refineDensity() narrows this again from the
// partial sums.
void ChunkProviderGenerate::restrictDensityToNeeded()
{
	constexpr std::int64_t kMixBound = 10485760 + 4096;
	for (int_t c = 0; c < kNoiseWidth * kNoiseDepth; ++c)
	{
		std::uint32_t stone = 0, air = 0;
		for (int_t y = 0; y < kNoiseHeight; ++y)
		{
			const int sign = densityCertainty(densityCenterQ16[c], densitySlopeQ16[c], y, -kMixBound, kMixBound);
			if (sign > 0)
				stone |= 1u << y;
			else if (sign < 0)
				air |= 1u << y;
		}
		densityStone[c] = stone;
		densityAir[c] = air;
	}
	std::uint64_t needed[kNoiseWidth * kNoiseDepth];
	neededFromCertainty(densityStone, densityAir, needed);
	javaDensity->restrictToNeeded(needed);
	javaDensity->setRefiner(&ChunkProviderGenerate::refineDensityThunk, this);
}

void ChunkProviderGenerate::refineDensityThunk(void *ctx, DsiDensityField &field, std::int64_t remainingBound)
{
	static_cast<ChunkProviderGenerate *>(ctx)->refineDensity(field, remainingBound);
}

// After a pair of field octaves: a sample not yet certain becomes so when its
// partial sums with any rest within +-remainingBound (per field sum) give a
// certain density. The selector is complete: it says which field(s) the mix
// reads. A field sum s gives s >> 1 in Q16 (the shaping's / 512).
void ChunkProviderGenerate::refineDensity(DsiDensityField &field, std::int64_t remainingBound)
{
	const std::int32_t *const selector = field.rawSums();
	const int_t points = field.pointCount();
	const std::int32_t *const lowSums = selector + points;
	const std::int32_t *const highSums = selector + points * 2;
	bool changed = false;
	for (int_t c = 0; c < kNoiseWidth * kNoiseDepth; ++c)
	{
		// The samples still summed here that are not certain yet.
		std::uint32_t open = static_cast<std::uint32_t>(field.columnValid(c)) & ~(densityStone[c] | densityAir[c]);
		if (open == 0u)
			continue;
		const std::int64_t rest = field.columnFromCache(c) ? 0 : remainingBound;
		do
		{
			const int_t y = 31 - __builtin_clz(open);
			open &= ~(1u << y);
			const int_t n = c * kNoiseHeight + y;
			const std::int64_t lowLo = (lowSums[n] - rest) >> 1, lowHi = (lowSums[n] + rest) >> 1;
			const std::int64_t highLo = (highSums[n] - rest) >> 1, highHi = (highSums[n] + rest) >> 1;
			std::int64_t mixLo, mixHi;
			if (selector[n] < -2560)
			{
				mixLo = lowLo;
				mixHi = lowHi;
			}
			else if (selector[n] > 2560)
			{
				mixLo = highLo;
				mixHi = highHi;
			}
			else
			{
				mixLo = lowLo < highLo ? lowLo : highLo;
				mixHi = lowHi > highHi ? lowHi : highHi;
			}
			const int sign = densityCertainty(densityCenterQ16[c], densitySlopeQ16[c], y, mixLo, mixHi);
			if (sign > 0)
			{
				densityStone[c] |= 1u << y;
				changed = true;
			}
			else if (sign < 0)
			{
				densityAir[c] |= 1u << y;
				changed = true;
			}
		} while (open != 0u);
	}
	if (!changed)
		return;
	std::uint64_t keep[kNoiseWidth * kNoiseDepth];
	neededFromCertainty(densityStone, densityAir, keep);
	field.dropFieldSamples(keep);
}

bool ChunkProviderGenerate::javaDensityStep(int_t chunkX, int_t chunkZ, int_t &cursor)
{
	return javaDensity->step(javaNoise->selector, javaNoise->low, javaNoise->high,
		JavaArithmetic::intMul(chunkX, kCells), JavaArithmetic::intMul(chunkZ, kCells), kJavaScales, cursor);
}

// Java's initializeNoiseField() after its noise sampling: the biome blend and
// the vertical shaping, into javaFieldQ16 (layout (x * 5 + z) * 17 + y).
const ChunkProviderGenerate::JavaBiomeTerms &ChunkProviderGenerate::javaBiomeTermsFor(BiomeGenBase *biome,
	int_t offset, bool halved)
{
	const int_t id = biome->biomeID & 0xff;
	std::unique_ptr<JavaBiomeTerms[]> &table = javaBiomeTerms[static_cast<std::size_t>(id)];
	if (!table)
	{
		table.reset(new JavaBiomeTerms[50]);
		for (int_t o = 0; o < 25; ++o)
		{
			for (int_t h = 0; h < 2; ++h)
			{
				float weight = javaBiomeWeights[static_cast<std::size_t>(o)] / (biome->minHeight + 2.0f);
				if (h != 0)
					weight /= 2.0f;
				JavaBiomeTerms &t = table[o * 2 + h];
				t.weight = weight;
				t.maxTimesWeight = biome->maxHeight * weight;
				t.minTimesWeight = biome->minHeight * weight;
			}
		}
	}
	return table[offset * 2 + (halved ? 1 : 0)];
}

// The height class of a biome (JavaColumnMemo): the column sums depend on a
// neighbour only through its minHeight and maxHeight -- javaBiomeTermsFor()'s
// weight and products, and the halving test against the centre's minHeight
// -- so biomes that share both (plains, forest, ice plains...) give the same
// sums, and a neighbourhood is keyed by its classes, not its biomes.
__attribute__((noinline)) std::uint8_t ChunkProviderGenerate::javaHeightClass(BiomeGenBase *biome)
{
	JavaColumnMemo &memo = *javaColumnMemo;
	std::uint8_t &slot = memo.classOf[biome->biomeID & 0xff];
	if (slot != 0)
		return slot;
	auto bits = [](float f)
	{
		std::uint32_t u;
		std::memcpy(&u, &f, sizeof(u));
		return u;
	};
	for (std::size_t c = 0; c < memo.classes.size(); ++c)
	{
		const BiomeGenBase *other = memo.classes[c].biome;
		if (bits(other->minHeight) == bits(biome->minHeight) && bits(other->maxHeight) == bits(biome->maxHeight))
		{
			slot = static_cast<std::uint8_t>(c + 1);
			return slot;
		}
	}
	// minHeight as an integer in the float's order (no NaN here): the bits
	// for a positive value, minus the magnitude's bits for a negative one, so
	// both zeros give 0 -- "a > b" of the floats is "order(a) > order(b)".
	const std::uint32_t u = bits(biome->minHeight);
	const std::int32_t order = (u & 0x80000000u) == 0u ? static_cast<std::int32_t>(u)
	                                                    : -static_cast<std::int32_t>(u & 0x7FFFFFFFu);
	memo.classes.push_back(JavaColumnMemo::Class{biome, &javaBiomeTermsFor(biome, 0, false), order});
	slot = static_cast<std::uint8_t>(memo.classes.size());
	return slot;
}

// The shaping's per-column terms (Java's biome blend and depth noise): the
// float code javaShapeDensity() ran per column, the same values. Out of line:
// inlined, it is 2 KB more of the DS's resident generation step, which never
// runs it.
__attribute__((noinline)) void ChunkProviderGenerate::javaComputeColumnTerms()
{
	if (javaBiomeWeights.empty())
	{
		// Java: 10F / MathHelper.sqrt_float(i * i + j * j + 0.2F), sqrt_float
		// being (float)Math.sqrt -- exact here, not the gameplay approximation.
		javaBiomeWeights.resize(25);
		for (int_t offsetX = -2; offsetX <= 2; ++offsetX)
		{
			for (int_t offsetZ = -2; offsetZ <= 2; ++offsetZ)
			{
				const float distance = static_cast<float>(offsetX * offsetX + offsetZ * offsetZ) + 0.2f;
				javaBiomeWeights[static_cast<std::size_t>(offsetX + 2 + (offsetZ + 2) * 5)] =
					10.0f / static_cast<float>(JavaMath::sqrt(static_cast<double>(distance)));
			}
		}
	}
	if (!javaColumnMemo)
	{
		javaColumnMemo = std::make_unique<JavaColumnMemo>();
		// Step k of the summation is offsetX = k / 5, offsetZ = k % 5, whose
		// terms are at (offsetX + offsetZ * 5) * 2.
		for (int_t k = 0; k < 25; ++k)
			javaColumnMemo->termIndex[k] = static_cast<std::uint8_t>((k / 5 + (k % 5) * 5) * 2);
	}
	JavaColumnMemo &memo = *javaColumnMemo;

	const int_t height = kNoiseHeight;
	constexpr int_t kWindow = kNoiseWidth + 5;
	// The biomes the 5x5 neighbourhoods reach (rows and columns 0..8 of the
	// 10x10 window), as height classes.
	std::uint8_t windowClass[kWindow * (kNoiseDepth + 5)];
	for (int_t z = 0; z < kNoiseDepth + 4; ++z)
		for (int_t x = 0; x < kNoiseWidth + 4; ++x)
			windowClass[x + z * kWindow] = javaHeightClass(biomesForGeneration[static_cast<std::size_t>(x + z * kWindow)]);

	int_t biomeNoiseIndex = 0;
	for (int_t localX = 0; localX < kNoiseWidth; ++localX)
	{
		for (int_t localZ = 0; localZ < kNoiseDepth; ++localZ)
		{
			// The column's blended heights and slope depend only on its 5x5
			// neighbourhood's height classes and its centre's: a column whose
			// 26 classes match an earlier column's -- this chunk's or one
			// before -- takes that column's values, the same floats from the
			// same additions in the same order (75 soft-float additions, two
			// divisions, ...). Most of a chunk lies in one class.
			union
			{
				std::uint32_t words[7];
				std::uint8_t bytes[28];
			} key;
			key.words[6] = 0u;
			const std::uint8_t *column = windowClass + localX + localZ * kWindow;
			// Java's summation order: offsetX outer, offsetZ inner (k = offsetX * 5 + offsetZ, offsets from 0).
			for (int_t offsetX = 0; offsetX < 5; ++offsetX)
			{
				const std::uint8_t *row = column + offsetX;
				std::uint8_t *out = key.bytes + offsetX * 5;
				out[0] = row[0];
				out[1] = row[kWindow];
				out[2] = row[2 * kWindow];
				out[3] = row[3 * kWindow];
				out[4] = row[4 * kWindow];
			}
			key.bytes[25] = column[2 + 2 * kWindow];
			// A miss resumes from the entry with this centre that shares the
			// longest run of first neighbours: the sums after them are its
			// (the same additions of the same terms so far).
			const JavaColumnMemo::Entry *known = nullptr;
			const JavaColumnMemo::Entry *resume = nullptr;
			int_t resumeLength = 0;
			for (int_t m = 0; m < memo.count; ++m)
			{
				const JavaColumnMemo::Entry &entry = memo.entries[m];
				int_t w = 0;
				while (w < 7 && entry.key[w] == key.words[w])
					++w;
				if (w == 7)
				{
					known = &entry;
					break;
				}
				// The centre is byte 25: bits 8..15 of word 6.
				if (((entry.key[6] ^ key.words[6]) & 0xFF00u) != 0u)
					continue;
				// The first differing byte of word w (little-endian); in word 6
				// with the centre the same, byte 24.
				const int_t length = w < 6 ? w * 4 + (__builtin_ctz(entry.key[w] ^ key.words[w]) >> 3) : 24;
				if (length > resumeLength)
				{
					resumeLength = length;
					resume = &entry;
				}
			}
			if (known == nullptr)
			{
				JavaColumnMemo::Entry &slot = memo.entries[memo.count < JavaColumnMemo::kEntries
					? memo.count++ : (memo.next++ & (JavaColumnMemo::kEntries - 1))];
				float averageMaxHeight = 0.0f;
				float averageMinHeight = 0.0f;
				float totalWeight = 0.0f;
				if (resumeLength != 0)
				{
					averageMaxHeight = resume->sums[resumeLength - 1][0];
					averageMinHeight = resume->sums[resumeLength - 1][1];
					totalWeight = resume->sums[resumeLength - 1][2];
					if (&slot != resume)
						std::memcpy(slot.sums, resume->sums, sizeof(slot.sums[0]) * static_cast<std::size_t>(resumeLength));
				}
				std::memcpy(slot.key, key.words, sizeof(slot.key));
				const std::int32_t centreOrder = memo.classes[key.bytes[25] - 1].minOrder;
				for (int_t k = resumeLength; k < 25; ++k)
				{
					const JavaColumnMemo::Class &neighbour = memo.classes[key.bytes[k] - 1];
					const int_t termIndex = memo.termIndex[k];
					// weight, maxHeight * weight and minHeight * weight depend only on
					// the offset, the neighbour's heights and whether it is halved
					// (its minHeight above the centre's): the same floats, worked
					// out once per biome (javaBiomeTermsFor()) instead of 625
					// soft-float divisions and 1250 multiplications a chunk.
					const JavaBiomeTerms &terms = neighbour.terms[termIndex + (neighbour.minOrder > centreOrder ? 1 : 0)];
					averageMaxHeight += terms.maxTimesWeight;
					averageMinHeight += terms.minTimesWeight;
					totalWeight += terms.weight;
					slot.sums[k][0] = averageMaxHeight;
					slot.sums[k][1] = averageMinHeight;
					slot.sums[k][2] = totalWeight;
				}
				averageMaxHeight /= totalWeight;
				averageMinHeight /= totalWeight;
				averageMaxHeight = averageMaxHeight * 0.9f + 0.1f;
				averageMinHeight = (averageMinHeight * 4.0f - 1.0f) / 8.0f;
				slot.maxHeight = averageMaxHeight;
				slot.minHeight = averageMinHeight;
				slot.slopeQ16 = static_cast<std::int32_t>(12.0f / static_cast<float>(
					static_cast<terrain_noise_real_t>(averageMaxHeight)) * 65536.0f);
				known = &slot;
			}

			terrain_noise_real_t heightNoise = javaDepth[static_cast<std::size_t>(biomeNoiseIndex)] / static_cast<terrain_noise_real_t>(8000.0f);
			if (heightNoise < static_cast<terrain_noise_real_t>(0.0f))
				heightNoise = -heightNoise * static_cast<terrain_noise_real_t>(0.3f);
			heightNoise = heightNoise * static_cast<terrain_noise_real_t>(3.0f) - static_cast<terrain_noise_real_t>(2.0f);
			if (heightNoise < static_cast<terrain_noise_real_t>(0.0f))
			{
				heightNoise /= static_cast<terrain_noise_real_t>(2.0f);
				if (heightNoise < static_cast<terrain_noise_real_t>(-1.0f))
					heightNoise = static_cast<terrain_noise_real_t>(-1.0f);
				heightNoise /= static_cast<terrain_noise_real_t>(1.4f);
				heightNoise /= static_cast<terrain_noise_real_t>(2.0f);
			}
			else
			{
				if (heightNoise > static_cast<terrain_noise_real_t>(1.0f))
					heightNoise = static_cast<terrain_noise_real_t>(1.0f);
				heightNoise /= static_cast<terrain_noise_real_t>(8.0f);
			}
			++biomeNoiseIndex;

			// The column's centre and height do not depend on y: worked out once
			// a column, in float as Java does (25 a chunk). The 17 lattice
			// points below are Java's formula in Q16 integers on the density
			// field's own integer sums (1/256 units), straight into the Q16
			// lattice javaFillCells() interpolates: no soft-float a point, the
			// same densities to within 1/65536 of a block's.
			terrain_noise_real_t minHeight = static_cast<terrain_noise_real_t>(known->minHeight);
			minHeight += heightNoise * static_cast<terrain_noise_real_t>(0.2f);
			minHeight = minHeight * static_cast<terrain_noise_real_t>(height) / static_cast<terrain_noise_real_t>(16.0f);
			const terrain_noise_real_t center = static_cast<terrain_noise_real_t>(height) * static_cast<terrain_noise_real_t>(0.5f) +
				minHeight * static_cast<terrain_noise_real_t>(4.0f);
			densityCenterQ16[biomeNoiseIndex - 1] = static_cast<std::int32_t>(static_cast<float>(center) * 65536.0f);
			densitySlopeQ16[biomeNoiseIndex - 1] = known->slopeQ16;
		}
	}
}

void ChunkProviderGenerate::javaShapeDensity()
{
	const std::int32_t *const selectorSums = javaDensity->rawSums();
	const std::int32_t *const lowSums = selectorSums + javaDensity->pointCount();
	const std::int32_t *const highSums = selectorSums + javaDensity->pointCount() * 2;

	const int_t height = kNoiseHeight;
	int_t noiseIndex = 0;
	for (int_t column = 0; column < kNoiseWidth * kNoiseDepth; ++column)
	{
		{
			const std::int32_t centerQ16 = densityCenterQ16[column];
			const std::int32_t slopeQ16 = densitySlopeQ16[column];
			for (int_t localY = 0; localY < height; ++localY, ++noiseIndex)
			{
				std::int32_t offset = static_cast<std::int32_t>(
					(static_cast<std::int64_t>((localY << 16) - centerQ16) * slopeQ16) >> 16);
				if (offset < 0)
					offset *= 4;
				// low / 512 and high / 512 in Q16: sum / 256 / 512 * 65536.
				const std::int32_t sel = selectorSums[noiseIndex];
				std::int32_t density;
				if (sel < -2560)          // blend = (sel / 256 / 10 + 1) / 2 < 0
					density = lowSums[noiseIndex] >> 1;
				else if (sel > 2560)      // blend > 1
					density = highSums[noiseIndex] >> 1;
				else
				{
					const std::int32_t low = lowSums[noiseIndex] >> 1;
					const std::int32_t high = highSums[noiseIndex] >> 1;
					const std::int32_t blendQ16 = sel * 64 / 5 + 32768; // sel / 5120 + 0.5
					density = low + static_cast<std::int32_t>(
						(static_cast<std::int64_t>(high - low) * blendQ16) >> 16);
				}
				density -= offset;
				// The top three layers fade to -10: (y - 13) / 3 of the way.
				if (localY == height - 3)
					density = density * 2 / 3 - 655360 / 3;
				else if (localY == height - 2)
					density = density / 3 - 655360 * 2 / 3;
				else if (localY == height - 1)
					density = -655360;
				javaFieldQ16[noiseIndex] = density;
			}
		}
	}
	javaDensity->finishCache();
}

// Java's generateTerrain() interpolation, for the cell rows cellX in
// [firstCellX, endCellX): stone where the density is positive, water below the
// sea level, air elsewhere (the buffer comes in zeroed).
void ChunkProviderGenerate::javaFillCells(byte_t *blocks, int_t firstCellX, int_t endCellX)
{
	// Java's trilinear fill of the 5x17x5 lattice, in Q16 integers: the float
	// version was three soft-float operations a block, 32768 blocks, ~60 ms a
	// chunk (log b65d6eb3, "JavaFill" 15 ms x 4). The steps are Java's own
	// (1/8 down, 1/4 across), exact shifts here; densities stay well inside
	// +-32768. Only a density within 1/65536 of zero can land on the other
	// side of it than in float -- a lone block at most.
	const byte_t stoneId = static_cast<byte_t>(Block::stone->blockID);
	const byte_t waterId = static_cast<byte_t>(Block::waterStill->blockID);
	// The shaping (javaShapeDensity() / betaShapeDensity()) wrote the Q16 lattice.
	const std::int32_t *const q = javaFieldQ16;
	const auto at = [&](int_t x, int_t z, int_t y) { return q[(x * kNoiseDepth + z) * kNoiseHeight + y]; };
	const bool wordAligned = (reinterpret_cast<std::uintptr_t>(blocks) & 3u) == 0u;
#if defined(DSI_BETA_TERRAIN)
	// Beta 1.7.3: water up to y = 63 (sea level 64).
	const int_t seaLevel = useBetaTerrain ? kSeaLevel + 1 : kSeaLevel;
#else
	constexpr int_t seaLevel = kSeaLevel;
#endif

	typedef std::uint32_t __attribute__((may_alias)) FillWord;
	for (int_t cellX = firstCellX; cellX < endCellX && cellX < kCells; ++cellX)
	{
		for (int_t cellZ = 0; cellZ < kCells; ++cellZ)
		{
			// The cell's 16 columns: its 4 x rows 2048 bytes apart, the 4 z
			// columns of a row 128 apart; cellY * 8 up them.
			byte_t *const cellColumns = blocks + ((cellX * 4) << 11) + ((cellZ * 4) << 7);
			for (int_t cellY = 0; cellY < 16; ++cellY)
			{
				std::int32_t density00 = at(cellX, cellZ, cellY);
				std::int32_t density01 = at(cellX, cellZ + 1, cellY);
				std::int32_t density10 = at(cellX + 1, cellZ, cellY);
				std::int32_t density11 = at(cellX + 1, cellZ + 1, cellY);
				byte_t *const base = cellColumns + cellY * 8;

				// A cell whose eight corners are all well above zero (or all
				// below) is stone throughout (or air and water by height):
				// every value the steps below give lies within the corners'
				// range widened by their rounding, which can take a value at
				// most 16 below the lowest corner (each y step's delta at most
				// 1.125 low over 7 steps, each x and z step's 1.25 over 3) and
				// at most 3 above the highest. 32 either way; a host replica of
				// the steps over 40M random cells found 7 and 0.
				{
					const std::int32_t c000 = density00, c010 = density01, c100 = density10, c110 = density11;
					const std::int32_t c001 = at(cellX, cellZ, cellY + 1), c011 = at(cellX, cellZ + 1, cellY + 1);
					const std::int32_t c101 = at(cellX + 1, cellZ, cellY + 1), c111 = at(cellX + 1, cellZ + 1, cellY + 1);
					// low > 32 || high < -32, from the corner that decides it:
					// with c000 above 32 only the lowest corner can be under,
					// with it below -32 only the highest above, and between
					// the two neither can hold.
					bool uniform = false;
					const bool stone = c000 > 32;
					if (stone)
						uniform = std::min(std::min(std::min(c000, c010), std::min(c100, c110)),
							std::min(std::min(c001, c011), std::min(c101, c111))) > 32;
					else if (c000 < -32)
						uniform = std::max(std::max(std::max(c000, c010), std::max(c100, c110)),
							std::max(std::max(c001, c011), std::max(c101, c111))) < -32;
					if (uniform)
					{
						// Each column's 8 blocks, as two words: stone, or water
						// below the sea level and air above (bottom byte first).
						// Built a byte at a time and the columns' addresses
						// worked out one by one, these were most of the fill.
						const std::uint32_t fill = static_cast<std::uint8_t>(stone ? stoneId : waterId) * 0x01010101u;
						const int_t filled = stone ? 8 : seaLevel - cellY * 8; // blocks of it from the bottom
						// Air: the buffer came in zeroed.
						if (filled <= 0)
							continue;
						const std::uint32_t w0 = filled >= 4 ? fill : filled <= 0 ? 0u : fill & ((1u << (filled * 8)) - 1u);
						const std::uint32_t w1 = filled >= 8 ? fill : filled <= 4 ? 0u : fill & ((1u << ((filled - 4) * 8)) - 1u);
						if (wordAligned)
						{
							byte_t *row = base;
							for (int_t subX = 0; subX < 4; ++subX, row += 2048)
							{
								FillWord *const out = reinterpret_cast<FillWord *>(row);
								out[0] = w0; out[1] = w1;
								out[32] = w0; out[33] = w1;
								out[64] = w0; out[65] = w1;
								out[96] = w0; out[97] = w1;
							}
						}
						else
						{
							for (int_t c = 0; c < 16; ++c)
							{
								byte_t *const out = base + ((c >> 2) << 11) + ((c & 3) << 7);
								for (int_t k = 0; k < 8; ++k)
									out[k] = static_cast<byte_t>((k < 4 ? w0 >> (k * 8) : w1 >> ((k - 4) * 8)) & 0xffu);
							}
						}
						continue;
					}
				}

				// Halved before the difference so it cannot overflow.
				const std::int32_t delta00 = ((at(cellX, cellZ, cellY + 1) >> 1) - (density00 >> 1)) >> 2;
				const std::int32_t delta01 = ((at(cellX, cellZ + 1, cellY + 1) >> 1) - (density01 >> 1)) >> 2;
				const std::int32_t delta10 = ((at(cellX + 1, cellZ, cellY + 1) >> 1) - (density10 >> 1)) >> 2;
				const std::int32_t delta11 = ((at(cellX + 1, cellZ + 1, cellY + 1) >> 1) - (density11 >> 1)) >> 2;

				// The cell's 4x8x4 blocks into a small buffer, [x][z][y], then
				// each of its 16 columns' 8 blocks written in one go: the
				// writes went to 16 different lines per layer (columns are
				// 128 bytes apart), a write-buffer stall each.
				alignas(4) byte_t cellBlocks[16][8];
				for (int_t subY = 0; subY < 8; ++subY)
				{
					const int_t y = cellY * 8 + subY;
					const byte_t empty = y < seaLevel ? waterId : static_cast<byte_t>(0);
					std::int32_t left = density00;
					std::int32_t right = density01;
					const std::int32_t leftDelta = ((density10 >> 1) - (density00 >> 1)) >> 1;
					const std::int32_t rightDelta = ((density11 >> 1) - (density01 >> 1)) >> 1;

					// Unrolled: the loop counters were a third of the work.
#pragma GCC unroll 4
					for (int_t subX = 0; subX < 4; ++subX)
					{
						const std::int32_t depthDelta = ((right >> 1) - (left >> 1)) >> 1;
						std::int32_t density = left;
#pragma GCC unroll 4
						for (int_t subZ = 0; subZ < 4; ++subZ)
						{
							cellBlocks[subX * 4 + subZ][subY] = density > 0 ? stoneId : empty;
							density += depthDelta;
						}
						left += leftDelta;
						right += rightDelta;
					}

					density00 += delta00;
					density01 += delta01;
					density10 += delta10;
					density11 += delta11;
				}
				if (wordAligned)
				{
					byte_t *row = base;
					for (int_t subX = 0; subX < 4; ++subX, row += 2048)
					{
						const FillWord *const in = reinterpret_cast<const FillWord *>(cellBlocks[subX * 4]);
						FillWord *const out = reinterpret_cast<FillWord *>(row);
						out[0] = in[0]; out[1] = in[1];
						out[32] = in[2]; out[33] = in[3];
						out[64] = in[4]; out[65] = in[5];
						out[96] = in[6]; out[97] = in[7];
					}
				}
				else
				{
					for (int_t c = 0; c < 16; ++c)
					{
						byte_t *const out = base + ((c >> 2) << 11) + ((c & 3) << 7);
						for (int_t k = 0; k < 8; ++k)
							out[k] = cellBlocks[c][k];
					}
				}
			}
		}
	}
}

void ChunkProviderGenerate::javaGenerateTerrain(int_t chunkX, int_t chunkZ, byte_t *blocks)
{
	javaPrepareTerrain(chunkX, chunkZ);
	javaPrepareDepth(chunkX, chunkZ);
	int_t cursor = 0;
	while (!javaDensityStep(chunkX, chunkZ, cursor))
	{
	}
	javaShapeDensity();
	javaFillCells(blocks, 0, kCells);
}

// Java's replaceBlocksForBiome() stone noise: 4 octaves at 1/16.
void ChunkProviderGenerate::javaStoneNoise(int_t chunkX, int_t chunkZ)
{
	constexpr terrain_coord_real_t scale = static_cast<terrain_coord_real_t>(1.0f / 32.0f);
	stoneNoise = javaNoise->stone.generateNoiseOctavesFloat(
		stoneNoise,
		static_cast<terrain_coord_real_t>(JavaArithmetic::intMul(chunkX, 16)),
		static_cast<terrain_coord_real_t>(JavaArithmetic::intMul(chunkZ, 16)),
		0.0f,
		16, 16, 1,
		scale * 2.0f, scale * 2.0f, scale * 2.0f);
}

#endif // PLATFORM_RUNTIME_JAVA_TERRAIN
