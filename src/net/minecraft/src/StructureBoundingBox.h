#pragma once

#include <cstddef>
#include <string>

#include "java/Type.h"

// net.minecraft.src.StructureBoundingBox
class StructureBoundingBox
{
public:
	StructureBoundingBox();
	StructureBoundingBox(const StructureBoundingBox &other) = default;
	StructureBoundingBox(int_t minX, int_t minY, int_t minZ,
	                     int_t maxX, int_t maxY, int_t maxZ);
	StructureBoundingBox(int_t minX, int_t minZ, int_t maxX, int_t maxZ);

	static StructureBoundingBox getNewBoundingBox();
	static StructureBoundingBox getComponentToAddBoundingBox(
		int_t x, int_t y, int_t z,
		int_t offsetX, int_t offsetY, int_t offsetZ,
		int_t sizeX, int_t sizeY, int_t sizeZ,
		int_t coordBaseMode);

	bool intersectsWith(const StructureBoundingBox &other) const;
	bool intersectsWith(int_t minX, int_t minZ, int_t maxX, int_t maxZ) const;
	void expandTo(const StructureBoundingBox &other);
	void offset(int_t x, int_t y, int_t z);
	// Inline: the structure pieces test every block they place against the
	// chunk's bounds (~90k calls a 25-chunk generation, out of line).
	bool isVecInside(int_t x, int_t y, int_t z) const
	{
		return x >= minX && x <= maxX &&
		       z >= minZ && z <= maxZ &&
		       y >= minY && y <= maxY;
	}

	int_t getXSize() const;
	int_t getYSize() const;
	int_t getZSize() const;
	int_t getCenterX() const;
	int_t getCenterY() const;
	int_t getCenterZ() const;
	std::string toString() const;

	int_t minX;
	int_t minY;
	int_t minZ;
	int_t maxX;
	int_t maxY;
	int_t maxZ;
};

// A structure piece's bounding box, held in the piece (StructureComponent::
// boundingBox) and passed around by value. It was a heap block of its own
// (std::unique_ptr) for every piece and every placement tried, and an operator
// new and delete pair is ~450 instructions on the plain DS: 30 chunks of Breeze
// made ~1500 of them. In the piece: -3.1% of Breeze's generation instructions
// on the DS, -2.4% OptiCraft, -0.5% Java on the DSi, the same blocks; and each
// piece is 8 bytes smaller on the heap than the piece plus its box were. The
// unique_ptr's syntax is kept: ->, *, get(), the null tests and reset().
class PieceBox
{
public:
	PieceBox() = default;
	PieceBox(std::nullptr_t) {}
	PieceBox(const StructureBoundingBox &box) : value(box), valid(true) {}
	PieceBox(int_t minX, int_t minY, int_t minZ, int_t maxX, int_t maxY, int_t maxZ)
		: value(minX, minY, minZ, maxX, maxY, maxZ), valid(true) {}

	void reset() { valid = false; }
	StructureBoundingBox *get() const { return valid ? &value : nullptr; }
	StructureBoundingBox *operator->() const { return &value; }
	StructureBoundingBox &operator*() const { return value; }
	explicit operator bool() const { return valid; }
	bool operator==(std::nullptr_t) const { return !valid; }
	bool operator!=(std::nullptr_t) const { return valid; }

private:
	// mutable: a const piece hands out its box as the unique_ptr did.
	mutable StructureBoundingBox value;
	bool valid = false;
};
