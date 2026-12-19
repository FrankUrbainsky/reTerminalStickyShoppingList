#pragma once

#include <cstddef>

#include "app_state.h"
#include "esp_err.h"

// Device-to-state adapters. Each fetches from the corresponding network API
// and stores the result in AppState so pages can render it.

void update_shopping_list(AppState &state);
// Stable-partitions the list: unticked items first (keeping their relative
// order), completed items after. Call after any change to the completed
// flags so the checked section always sits at the bottom.
void shopping_list_sort_unchecked_first(AppState &state);
// Refreshes the meal-plan day cache and fills state.meal_plan for the shown
// day. Day navigation passes force_refresh=false (cache hits serve instantly);
// the OK button passes true to fetch genuinely fresh data.
void update_meal_plan(AppState &state, bool force_refresh = false);
// Fetches the recipe with the given Mealie UUID and fills state.recipe,
// resetting the drill-down to its first page (ingredients). A nullptr or
// empty id leaves the state untouched.
void update_recipe(AppState &state, const char *recipe_id);

// Toggles the completion flag of a Koffan item (POST /items/{id}/toggle).
esp_err_t koffan_toggle_item(int item_id);

// Shifts an ISO date "YYYY-MM-DD" in place by delta days. Leaves the string
// untouched when it does not parse.
void shift_iso_date(char *date, int delta);

// Formats an ISO date "YYYY-MM-DD" as a German short date, e.g.
// "Fr 18.12.2026". Falls back to the raw string when it does not parse.
void format_date_german(const char *iso_date, char *out, size_t out_size);