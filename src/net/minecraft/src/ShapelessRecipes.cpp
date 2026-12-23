#include "ShapelessRecipes.h"

#include "ItemStack.h"
#include "InventoryCrafting.h"

#include <algorithm>

ShapelessRecipes::ShapelessRecipes(ItemStack *output, const RecipeCell *cells, int_t count) :
    recipeOutput(output),
    recipeCount(static_cast<std::uint8_t>(count)),
    recipeItems{}
{
    std::copy(cells, cells + count, recipeItems);
}

ShapelessRecipes::~ShapelessRecipes()
{
    delete recipeOutput;
}

ItemStack* ShapelessRecipes::getRecipeOutput()
{
    return recipeOutput;
}

bool ShapelessRecipes::matches(InventoryCrafting *inventorycrafting)
{
    // The ingredients not matched yet, in order (a copy on the stack: this
    // runs for every recipe at every change of the crafting grid).
    RecipeCell remaining[9];
    int_t remainingCount = recipeCount;
    std::copy(recipeItems, recipeItems + recipeCount, remaining);

    for (int_t i = 0; i < 3; i++)
    {
        for (int_t j = 0; j < 3; j++)
        {
            ItemStack *present = inventorycrafting->getStackAt(j, i);
            if (present == nullptr)
                continue;

            bool found = false;
            for (int_t r = 0; r < remainingCount; ++r)
            {
                const RecipeCell &required = remaining[r];
                if (present->itemID == required.id &&
                    (required.damage == -1 || present->getItemDamage() == required.damage))
                {
                    found = true;
                    std::copy(remaining + r + 1, remaining + remainingCount, remaining + r);
                    --remainingCount;
                    break;
                }
            }

            if (!found)
                return false;
        }
    }

    return remainingCount == 0;
}

ItemStack* ShapelessRecipes::getCraftingResult(InventoryCrafting *inventorycrafting)
{
    return recipeOutput->copy();
}

int_t ShapelessRecipes::getRecipeSize()
{
    return (int_t)recipeCount;
}
