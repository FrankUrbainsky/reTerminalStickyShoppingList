#pragma once

#include "app_state.h"
#include "canvas.h"

// Touch hit test: returns the index of the item row at page-space y, or -1
// when no row lies there. Row geometry mirrors shopping_list_page_render.
int shopping_list_item_index_at(const AppState &state, int page_y);

// Number of item rows that fit between title and footer.
int shopping_list_visible_rows();

// Renders the Koffan shopping list into the canvas.
void shopping_list_page_render(Canvas &canvas, const AppState &state);