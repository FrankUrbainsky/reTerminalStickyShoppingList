#pragma once

#include "app_state.h"
#include "canvas.h"

// Renders the Mealie recipe detail (drill-down) into the canvas.
void recipe_page_render(Canvas &canvas, const AppState &state);

// Touch hit test in page space (480 x 800 portrait): returns the tapped
// ingredient's index (0-based), or -1 when the tap is not on an ingredient
// row (header band, a step page, or the empty state).
int recipe_ingredient_index_at(const AppState &state, int page_y);