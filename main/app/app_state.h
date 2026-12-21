#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_err.h"

// Which screen is currently displayed.
enum class PageId {
    ShoppingList,   // Koffan shopping list
    MealPlan,       // Mealie meal plan (day view)
    Recipe,         // Mealie recipe detail (drill-down from MealPlan)
    Homebox,        // Homebox inventory (Küche containers and items)
    AiVoice,        // Voice assistant (PDM mic -> STT -> Ollama; not in the Up/Down cycle)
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

// A Homebox sub-container (a location used as a box) under the kitchen
// location. Containers are fetched from the entity tree at runtime and
// looked up by name — their UUIDs are never hardcoded.
struct HomeboxContainer {
    char id[40];  // Homebox UUID
    char name[96];
};

// One inventory item inside a Homebox container.
struct HomeboxItem {
    char id[40];  // Homebox UUID
    char name[96];
    int quantity = 0;
};

// The Homebox inventory view: an overview of the kitchen location's
// sub-containers, and the item list of whichever container is open.
// Tapping an item row opens an action overlay whose buttons execute
// immediately (quantity decrease / deletion, optionally with a Koffan
// shopping-list add). Going back from the item view is a horizontal
// left-to-right swipe (no back button).
struct HomeboxData {
    static constexpr int kMaxContainers = 8;
    static constexpr int kMaxItems = 32;

    char location_name[96];  // the located container's name, e.g. "Küche"
    HomeboxContainer containers[kMaxContainers];
    int container_count = 0;
    // Index of the opened container (-1 = overview shown).
    int selected_container = -1;
    HomeboxItem items[kMaxItems];
    int item_count = 0;
    // Index of the first visible item row (touch swipe scrolling).
    int item_scroll = 0;
    // Entity ids matched by the last AI inventory search (up to
    // kMaxSearchIds). The item view inverts the rows whose id is in this
    // set, so the highlight follows the server's actual matches (which
    // may have hit name, description, or another field). Filled afresh
    // by each search_inventory / add_to_list action; cleared when a
    // container is opened by touch.
    static constexpr int kMaxSearchIds = 8;
    char search_ids[kMaxSearchIds][40];
    int search_id_count = 0;
    // Pending voice-driven stock confirmation: an add_to_list action
    // found the article in a kitchen container, so the item view shows
    // the matched rows highlighted (search_ids) plus a bottom sheet
    // asking whether to add it to the shopping list anyway. The Koffan
    // add happens only on the Ja band. Cleared by either band, a back
    // swipe, or the next Homebox page fetch.
    bool stock_confirm_open = false;
    char stock_confirm_name[160] = {};
    int stock_confirm_qty = 1;
    // Action overlay state: opened by tapping an item row; its buttons
    // execute the action right away (see handle_tap).
    bool overlay_open = false;
    int overlay_item_index = -1;
    bool valid = false;
    esp_err_t error = ESP_ERR_INVALID_STATE;
};

// Lifecycle of the AI voice view: the record button (OK/power long-press)
// captures audio while held; releasing runs the STT + LLM round trip.
// The view is not part of the Up/Down page cycle.
enum class AiVoiceStatus : uint8_t {
    Idle,        // page never visited in this boot
    Recording,   // mic capture running (button held)
    Processing,  // STT + LLM round trip in flight
    Ready,       // a response is displayed
    Error,       // last round trip failed
};

// State of the AI voice view: the transcription of the recording and the
// LLM's answer, plus the failure of the last round trip if any.
struct AiVoiceData {
    static constexpr std::size_t kMaxTranscription = 512;
    static constexpr std::size_t kMaxResponse = 1024;

    char transcription[kMaxTranscription] = {};
    char response[kMaxResponse] = {};
    AiVoiceStatus status = AiVoiceStatus::Idle;
    esp_err_t error = ESP_OK;
    // Page to return to when a voice session ends without showing an answer
    // (a too-short capture, a cancelled or timed-out round trip). Set by the
    // app layer when a recording session begins; never shown as a page of its
    // own — the AiVoice view only appears while a session is live.
    PageId return_page = PageId::ShoppingList;
};

struct AppState {
    PageId current_page = PageId::ShoppingList;
    int meal_plan_day_offset = 0;  // 0 = today, -1 = yesterday, etc.
    // Index of the first visible shopping-list row (touch swipe scrolling).
    int shopping_list_scroll = 0;

    ShoppingListData shopping_list;
    MealPlanData meal_plan;
    RecipeData recipe;
    HomeboxData homebox;
    AiVoiceData ai_voice;
};
