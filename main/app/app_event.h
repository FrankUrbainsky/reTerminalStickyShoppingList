#pragma once

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

// Small shared queue used by physical buttons and touch input.
enum class AppEvent {
    PreviousPage,
    NextPage,
    RefreshPage,
    TouchTap,          // coordinates via app_event_post_tap/take_tap
    ScrollList,        // row count via app_event_post_scroll/take_scroll
    PreviousDay,       // meal-plan day navigation (horizontal swipe)
    NextDay,
    RecipePrevPage,    // recipe drill-down: swipe back (left / up)
    RecipeNextPage,    // recipe drill-down: swipe forward (right / down)
    SwipeBack,         // horizontal left-to-right swipe: the page-appropriate
                       // "back" gesture (Homebox item view -> overview)
    OrientationChanged,
    ClockMinuteTick,
    EnterDeepSleep,
    AiVoiceRequest,     // OK long-press: start the AI voice recording
    AiVoiceRecordStop,  // OK button released: end capture, run the round trip
};

// How the touch layer should treat swipe gestures on the current page.
enum class TouchSwipeMode {
    PageSwitch,     // vertical swipes are ignored (pages change via buttons)
    ListScroll,     // vertical swipe scrolls the shopping list
    ListScrollBack, // vertical swipe scrolls; a horizontal left-to-right
                    // swipe is the "back" gesture (SwipeBack event)
    DayNav,         // horizontal swipe steps the meal-plan day
    RecipeNav,      // swipes step through the recipe drill-down pages
    BackNav,        // any horizontal swipe is the "back" gesture
                    // (SwipeBack event); vertical swipes ignored
};

esp_err_t app_event_init();
bool app_event_post(AppEvent event);
// Posts a TouchTap carrying page-space coordinates (480 x 800 portrait).
bool app_event_post_tap(uint16_t page_x, uint16_t page_y);
// Consumer-side: reads and clears the most recent tap coordinates.
void app_event_take_tap(uint16_t &page_x, uint16_t &page_y);
// The app layer sets the swipe mode to match the current page.
void app_event_set_swipe_mode(TouchSwipeMode mode);
TouchSwipeMode app_event_swipe_mode();
// Posts a ScrollList carrying a signed row count (positive scrolls toward
// later items). Consumer-side: app_event_take_scroll() reads and clears it.
bool app_event_post_scroll(int rows);
int app_event_take_scroll();
// Consumer-side: collapses a burst of day events (rapid swipes) into a single
// net day shift. Pops day events from the queue head until a non-day event
// appears, which is re-queued at the tail so ordering is preserved.
int app_event_take_day_burst();
// Same pattern as app_event_take_day_burst(), for the recipe drill-down's
// page-turn swipes.
int app_event_take_recipe_burst();
bool app_event_wait(AppEvent &event, TickType_t timeout);
void app_event_cancel_sleep();
void app_event_complete(AppEvent event);
