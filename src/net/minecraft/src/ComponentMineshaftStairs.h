#pragma once

#include <memory>
#include <vector>

#include "StructureComponent.h"

class Random;
class StructureBoundingBox;

// net.minecraft.src.ComponentMineshaftStairs
class ComponentMineshaftStairs : public StructureComponent
{
public:
	ComponentMineshaftStairs(int_t componentType, Random &random,
	                         PieceBox bounds,
	                         int_t direction);

	static PieceBox findValidPlacement(
		const std::vector<StructureComponent *> &components, Random &random,
		int_t x, int_t y, int_t z, int_t direction);

	void buildComponent(StructureComponent *parent,
	                    std::vector<StructureComponent *> &components,
	                    Random &random) override;
	bool addComponentParts(World *world, Random &random,
	                       const StructureBoundingBox &chunkBounds) override;
};
