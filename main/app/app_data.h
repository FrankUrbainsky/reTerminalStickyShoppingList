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

// Creates a Koffan shopping-list item (POST /api/v1/items) in section 1.
esp_err_t koffan_create_item(const char *name, int quantity);

// --- Homebox ---

// Fetches the Homebox entity tree, locates the kitchen location by name,
// and stores its sub-containers (the boxes) in state.homebox. Called when
// the Homebox page is entered or refreshed.
void update_homebox_overview(AppState &state);

// Fetches the items of the currently selected container (GET /api/v1/
// entities?parentIds=...), stores them sorted by name, and resets the
// item scroll. Returns ESP_OK on success; on failure the item list is
// cleared and the error returned (the caller falls back to the overview).
esp_err_t update_homebox_items(AppState &state);

// Applies a confirmed inventory action to an item: decrease patches the
// quantity down by one (never below zero), delete removes the entity.
// When add_zettel is true, the item is additionally created on the
// Koffan shopping list (quantity 1) after a successful Homebox action;
// a Koffan failure is logged but does not roll back the Homebox action.
// The local state is only touched when the Homebox request succeeded.
esp_err_t homebox_apply_action(AppState &state, int item_index,
                               bool decrease, bool add_zettel);

// --- AI voice ---

// Runs the AI voice round trip: stops the mic capture, uploads the
// recording as WAV to the STT service, asks the LLM about the
// transcription, and fills state.ai_voice (status Ready, or Error with
// the failure code the page translates into German). Called by the app
// when the record button is released.
esp_err_t ai_voice_process(AppState &state);

// Shifts an ISO date "YYYY-MM-DD" in place by delta days. Leaves the string
// untouched when it does not parse.
void shift_iso_date(char *date, int delta);

// Formats an ISO date "YYYY-MM-DD" as a German short date, e.g.
// "Fr 18.12.2026". Falls back to the raw string when it does not parse.
void format_date_german(const char *iso_date, char *out, size_t out_size);