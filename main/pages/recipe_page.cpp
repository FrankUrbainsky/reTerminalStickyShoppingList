#include "recipe_page.h"

#include <cstdio>

#include "page.h"

void recipe_page_render(Canvas &canvas, const AppState &state)
{
    canvas.clear(GrayLevel::White);

    // Title bar (book style: 480 x 800 portrait)
    canvas.draw_text(40, 24, "REZEPT", 3, GrayLevel::Black);
    canvas.draw_line(40, 90, 440, 90, GrayLevel::Black);

    if (!state.recipe.valid) {
        canvas.draw_text(40, 120, "KEINE DATEN", 2, GrayLevel::Black);
    } else {
        canvas.draw_text(40, 120, state.recipe.name, 2, GrayLevel::Black);
        int y = 160;
        for (int i = 0; i < state.recipe.ingredient_count && y < 730; ++i) {
            canvas.draw_text(40, y, state.recipe.ingredients[i], 2, GrayLevel::Black);
            y += 40;
        }
    }

}