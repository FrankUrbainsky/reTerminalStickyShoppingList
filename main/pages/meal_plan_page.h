#pragma once

#include "app_state.h"
#include "canvas.h"

// Touch hit regions of the meal plan page.
enum class MealPlanHit {
    None,
    PreviousDay,
    NextDay,
};

// Renders the Mealie meal plan (day view) into the canvas.
void meal_plan_page_render(Canvas &canvas, const AppState &state);

// Touch hit test in page space (480 x 800 portrait).
MealPlanHit meal_plan_hit_test(int page_x, int page_y);