#pragma once

#include "IRecipe.h"
#include <vector>

class ItemStack;

// net.minecraft.src.ShapedRecipes
class ShapedRecipes : public IRecipe
{
public:
    // `cells`: the width * height ingredients, row by row (copied).
    ShapedRecipes(int_t width, int_t height, const RecipeCell *cells, ItemStack *output);
    ~ShapedRecipes();

    ItemStack* getRecipeOutput() override;
    bool matches(InventoryCrafting *inventorycrafting) override;
    ItemStack* getCraftingResult(InventoryCrafting *inventorycrafting) override;
    int_t getRecipeSize() override;

    const int_t recipeOutputItemID;

private:
    bool checkMatch(InventoryCrafting *inventorycrafting, int_t offX, int_t offY, bool mirror);

    ItemStack *recipeOutput;
    std::uint8_t recipeWidth;
    std::uint8_t recipeHeight;
    RecipeCell recipeItems[9];
};
