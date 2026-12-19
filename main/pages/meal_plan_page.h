#pragma once

#include "app_state.h"
#include "canvas.h"

// Touch hit regions of the meal plan page.
enum class MealPlanHit {
    None,
    PreviousDay,
    NextDay,
    Entry,  // a meal entry block was tapped
};

// Renders the Mealie meal plan (day view) into the canvas.
void meal_plan_page_render(Canvas &canvas, const AppState &state);

// Touch hit test in page space (480 x 800 portrait). When the result is
// Entry, entry_index receives the tapped entry's index in
// state.meal_plan.entries; otherwise it is set to -1.
MealPlanHit meal_plan_hit_test(int page_x, int page_y, int &entry_index);