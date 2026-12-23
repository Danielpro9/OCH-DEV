#pragma once

#include "IRecipe.h"

class ItemStack;

// net.minecraft.src.ShapelessRecipes
class ShapelessRecipes : public IRecipe
{
public:
    // At most 9 ingredients (copied).
    ShapelessRecipes(ItemStack *output, const RecipeCell *cells, int_t count);
    ~ShapelessRecipes();

    ItemStack* getRecipeOutput() override;
    bool matches(InventoryCrafting *inventorycrafting) override;
    ItemStack* getCraftingResult(InventoryCrafting *inventorycrafting) override;
    int_t getRecipeSize() override;

private:
    ItemStack *recipeOutput;
    std::uint8_t recipeCount;
    RecipeCell recipeItems[9];
};
