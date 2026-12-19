#pragma once

#include <cstdint>

#include "esp_err.h"

// Which screen is currently displayed.
enum class PageId {
    ShoppingList,   // Koffan shopping list
    MealPlan,       // Mealie meal plan (day view)
    Recipe,         // Mealie recipe detail (drill-down from MealPlan)
    AiVoice,        // Open WebUI voice assistant
};

// A single shopping-list item fetched from Koffan.
struct ShoppingItem {
    int id = 0;                 // Koffan item id (for toggling)
    char name[128];
    bool completed = false;
    int quantity = 0;
};

// The complete shopping list fetched from Koffan.
struct ShoppingListData {
    ShoppingItem items[128];
    int count = 0;
    bool valid = false;
    esp_err_t error = ESP_ERR_INVALID_STATE;
};

// One meal-plan entry (breakfast / lunch / dinner / ...) for a day.
struct MealPlanEntry {
    char category[24];       // German label, e.g. "Abendessen"
    char recipe_name[96];    // empty for free-text entries
    char recipe_id[40];      // Mealie UUID; empty for free-text entries
};

// The meal plan for the day currently shown, fetched from Mealie.
struct MealPlanData {
    char date[16];               // "2026-12-18" of the shown day
    MealPlanEntry entries[6];
    int entry_count = 0;
    bool valid = false;
    esp_err_t error = ESP_ERR_INVALID_STATE;
};

// A recipe fetched from Mealie (drill-down from MealPlan). The drill-down is
// paginated: current_page 0 shows the ingredients (tap to check off), pages
// 1..step_count show one recipe step per page.
struct RecipeData {
    static constexpr int kMaxIngredients = 32;
    static constexpr int kMaxSteps = 16;

    char id[40];  // Mealie UUID of the fetched recipe
    char name[128];

    // Ingredient lines: Mealie's pre-formatted "display" strings, e.g.
    // "2 Stück  Zucchini". The checked flags are local RAM state only —
    // Mealie has no per-ingredient completion endpoint — and survive while
    // the same recipe stays loaded.
    char ingredients[kMaxIngredients][160];
    bool ingredient_checked[kMaxIngredients] = {};
    int ingredient_count = 0;

    // Steps: one page per step. title is the heading (Mealies "summary"
    // field in practice, falling back to "title"), text is the body; embedded
    // newlines are treated as word separators by the text wrapper.
    char step_titles[kMaxSteps][64];
    char step_texts[kMaxSteps][384];
    int step_count = 0;
    int current_page = 0;  // 0 = ingredients, 1..step_count = steps

    bool valid = false;
    esp_err_t error = ESP_ERR_INVALID_STATE;
};

struct AppState {
    PageId current_page = PageId::ShoppingList;
    int meal_plan_day_offset = 0;  // 0 = today, -1 = yesterday, etc.
    // Index of the first visible shopping-list row (touch swipe scrolling).
    int shopping_list_scroll = 0;

    ShoppingListData shopping_list;
    MealPlanData meal_plan;
    RecipeData recipe;
};
