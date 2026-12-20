#pragma once

#include "app_event.h"
#include "app_state.h"

class Canvas;

// Draws the selected page into the supplied canvas. Does not refresh hardware.
void render_current_page(Canvas &canvas, const AppState &state);

// Refreshes the selected page on the physical panel.
esp_err_t refresh_current_page(const AppState &state);

// Moves the Up/Down page cursor through the main cycle
// (ShoppingList -> MealPlan -> Homebox). The Recipe drill-down shares the
// MealPlan slot, so moving from there rejoins the main cycle. AiVoice is not
// part of the cycle; it only appears when an actual AI voice response arrives.
void select_previous_page(AppState &state);
void select_next_page(AppState &state);

// Handles one queued event. User actions refetch data and refresh the page;
// background clock events are ignored for now.
esp_err_t handle_app_event(Canvas &canvas,
                           AppState &state,
                           AppEvent event);