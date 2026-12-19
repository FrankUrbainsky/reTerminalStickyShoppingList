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
};

// The meal plan for the day currently shown, fetched from Mealie.
struct MealPlanData {
    char date[16];               // "2026-12-18" of the shown day
    MealPlanEntry entries[6];
    int entry_count = 0;
    bool valid = false;
    esp_err_t error = ESP_ERR_INVALID_STATE;
};

// A recipe fetched from Mealie (drill-down).
struct RecipeData {
    char name[128];
    char ingredients[8][96];  // up to 8 ingredient lines
    int ingredient_count = 0;
    bool valid = false;
    esp_err_t error = ESP_ERR_INVALID_STATE;
};

struct AppState {
    PageId current_page = PageId::ShoppingList;
    int meal_plan_day_offset = 0;  // 0 = today, -1 = yesterday, etc.
    int selected_recipe_id = -1;   // When on Recipe page
    // Index of the first visible shopping-list row (touch swipe scrolling).
    int shopping_list_scroll = 0;

    ShoppingListData shopping_list;
    MealPlanData meal_plan;
    RecipeData recipe;
};
