#pragma once

#include <cstdint>

#include "java/Type.h"

class InventoryCrafting;
class ItemStack;

// One ingredient of a recipe: all that matching reads of it -- the item id (0:
// no ingredient) and the damage it must have (-1: any). Four bytes kept in the
// recipe itself, instead of a pointer to a 24-byte ItemStack of its own on
// the heap (~1000 of them: ~25 KB of the plain DS's RAM).
struct RecipeCell
{
	std::int16_t id;
	std::int16_t damage;
};

// net.minecraft.src.IRecipe
class IRecipe
{
public:
	virtual ~IRecipe() = default;
	virtual bool matches(InventoryCrafting *inventorycrafting) = 0;
	virtual ItemStack *getCraftingResult(InventoryCrafting *inventorycrafting) = 0;
	virtual int_t getRecipeSize() = 0;
	virtual ItemStack *getRecipeOutput() = 0;
};
