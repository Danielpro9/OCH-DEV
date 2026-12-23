#include "ShapedRecipes.h"

#include "ItemStack.h"
#include "InventoryCrafting.h"

#include <algorithm>

ShapedRecipes::ShapedRecipes(int_t width, int_t height, const RecipeCell *cells, ItemStack *output) :
    recipeOutputItemID(output->itemID),
    recipeOutput(output),
    recipeWidth(static_cast<std::uint8_t>(width)),
    recipeHeight(static_cast<std::uint8_t>(height)),
    recipeItems{}
{
    std::copy(cells, cells + width * height, recipeItems);
}

ShapedRecipes::~ShapedRecipes()
{
    delete recipeOutput;
}

ItemStack* ShapedRecipes::getRecipeOutput()
{
    return recipeOutput;
}

bool ShapedRecipes::matches(InventoryCrafting *inventorycrafting)
{
    for (int_t i = 0; i <= 3 - recipeWidth; i++)
    {
        for (int_t j = 0; j <= 3 - recipeHeight; j++)
        {
            if (checkMatch(inventorycrafting, i, j, true))
                return true;
            if (checkMatch(inventorycrafting, i, j, false))
                return true;
        }
    }
    return false;
}

bool ShapedRecipes::checkMatch(InventoryCrafting *inventorycrafting, int_t offX, int_t offY, bool mirror)
{
    for (int_t k = 0; k < 3; k++)
    {
        for (int_t l = 0; l < 3; l++)
        {
            int_t i1 = k - offX;
            int_t j1 = l - offY;
            const RecipeCell *required = nullptr;

            if (i1 >= 0 && j1 >= 0 && i1 < recipeWidth && j1 < recipeHeight)
            {
                if (mirror)
                    required = &recipeItems[(recipeWidth - i1 - 1) + j1 * recipeWidth];
                else
                    required = &recipeItems[i1 + j1 * recipeWidth];
                if (required->id == 0)
                    required = nullptr;
            }

            ItemStack *present = inventorycrafting->getStackAt(k, l);

            if (present == nullptr && required == nullptr)
                continue;
            if (present == nullptr || required == nullptr)
                return false;
            if (required->id != present->itemID)
                return false;
            if (required->damage != -1 && required->damage != present->getItemDamage())
                return false;
        }
    }
    return true;
}

ItemStack* ShapedRecipes::getCraftingResult(InventoryCrafting *inventorycrafting)
{
    return new ItemStack(recipeOutput->itemID, recipeOutput->stackSize, recipeOutput->getItemDamage());
}

int_t ShapedRecipes::getRecipeSize()
{
    return recipeWidth * recipeHeight;
}
