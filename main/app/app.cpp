#include "app.h"

#include "app_data.h"
#include "app_idle.h"
#include "board.h"
#include "canvas.h"
#include "esp_log.h"
#include "homebox_page.h"
#include "meal_plan_page.h"
#include "page.h"
#include "recipe_page.h"
#include "shopping_list_page.h"
#include "sticky_buzzer.h"
#include "sticky_display.h"
#include "sticky_mic.h"
#include "sticky_touch.h"

namespace {

constexpr char kTag[] = "app";
// Up/Down cycle pages: ShoppingList, MealPlan, Homebox. AiVoice is excluded
// from the cycle — it only appears when an actual AI voice response arrives.
constexpr int kCyclePageCount = 3;

const char *page_name(PageId page)
{
    switch (page) {
    case PageId::ShoppingList:
        return "ShoppingList";
    case PageId::MealPlan:
        return "MealPlan";
    case PageId::Recipe:
        return "Recipe";
    case PageId::Homebox:
        return "Homebox";
    case PageId::AiVoice:
        return "AiVoice";
    }
    return "Unknown";
}

// Per-page idle timeout before the device deep-sleeps (user policy: the
// two reading pages — recipe drill-down and the AI voice view — get 30
// minutes; everything else 10).
constexpr uint32_t kIdleTimeoutMs = 10u * 60u * 1000u;
constexpr uint32_t kIdleTimeoutLongMs = 30u * 60u * 1000u;

// Hard cap on a single AI voice recording. The PDM capture fills a PSRAM
// buffer of max_ms * 32 bytes (16 kHz, 16-bit mono); 15 s is ~480 KB and
// bounds both the upload size and the worst-case STT/LLM round trip.
constexpr uint32_t kAiVoiceMaxRecordMs = 15000;

uint32_t idle_timeout_ms_for(const AppState &state)
{
    switch (state.current_page) {
    case PageId::Recipe:
    case PageId::AiVoice:
        return kIdleTimeoutLongMs;
    default:
        return kIdleTimeoutMs;
    }
}

// True for events that represent user activity and restart the idle
// countdown. Sensor ticks and the sleep request itself do not count.
bool is_user_activity(AppEvent event)
{
    switch (event) {
    case AppEvent::PreviousPage:
    case AppEvent::NextPage:
    case AppEvent::RefreshPage:
    case AppEvent::TouchTap:
    case AppEvent::ScrollList:
    case AppEvent::PreviousDay:
    case AppEvent::NextDay:
    case AppEvent::RecipePrevPage:
    case AppEvent::RecipeNextPage:
    case AppEvent::SwipeBack:
    case AppEvent::AiVoiceRequest:
    case AppEvent::AiVoiceRecordStop:
        return true;
    case AppEvent::OrientationChanged:
    case AppEvent::ClockMinuteTick:
    case AppEvent::EnterDeepSleep:
        return false;
    }
    return false;
}

// Slot of a page inside the Up/Down cycle. The Recipe drill-down belongs to
// the MealPlan slot: pressing Up/Down there rejoins the main cycle.
int cycle_slot(PageId page)
{
    switch (page) {
    case PageId::ShoppingList:
        return 0;
    case PageId::MealPlan:
    case PageId::Recipe:
        return 1;
    case PageId::Homebox:
    case PageId::AiVoice:
        // AiVoice is not part of the Up/Down cycle; mapping it onto the last
        // slot makes Up/Down from there rejoin the main cycle.
        return 2;
    }
    return 0;
}

PageId page_for_cycle_slot(int slot)
{
    switch (slot) {
    case 0:
        return PageId::ShoppingList;
    case 1:
        return PageId::MealPlan;
    case 2:
        return PageId::Homebox;
    default:
        return PageId::ShoppingList;
    }
}

// Keeps the shopping-list scroll offset within [0, count - visible].
void clamp_shopping_list_scroll(AppState &state)
{
    const int visible = shopping_list_visible_rows();
    const int max_scroll =
        state.shopping_list.count > visible
            ? state.shopping_list.count - visible
            : 0;
    if (state.shopping_list_scroll > max_scroll) {
        state.shopping_list_scroll = max_scroll;
    }
    if (state.shopping_list_scroll < 0) {
        state.shopping_list_scroll = 0;
    }
}

// Fetches the Koffan list fresh and positions the scroll window on the
// row a voice action just touched: after the unticked-first sort the
// added (or newly unchecked) item is the last unchecked row. Used by the
// AI-action post-navigation block and by the stock sheet's Ja band.
void fetch_shopping_list_positioned(AppState &state)
{
    update_shopping_list(state);
    int last_unchecked = -1;
    for (int i = 0; i < state.shopping_list.count; ++i) {
        if (!state.shopping_list.items[i].completed) {
            last_unchecked = i;
        }
    }
    if (last_unchecked >= 0) {
        state.shopping_list_scroll =
            last_unchecked - shopping_list_visible_rows() + 1;
    }
    clamp_shopping_list_scroll(state);
}

// Keeps the Homebox item scroll offset within [0, count - visible].
void clamp_homebox_item_scroll(AppState &state)
{
    const int visible = homebox_visible_rows();
    const int max_scroll =
        state.homebox.item_count > visible
            ? state.homebox.item_count - visible
            : 0;
    if (state.homebox.item_scroll > max_scroll) {
        state.homebox.item_scroll = max_scroll;
    }
    if (state.homebox.item_scroll < 0) {
        state.homebox.item_scroll = 0;
    }
}

// End-of-list snap shared by the shopping list and the Homebox item view:
// when a swipe toward either end leaves at most one visible page (kVisibleRows
// items) still to scroll to that end, jump straight to it. Without this the
// last leg took two swipes ("13 and 3"): the first moved 13 rows, the second
// clamped onto the end.
int scroll_offset_with_snap(int before, int rows, int count, int visible)
{
    const int max_scroll = count > visible ? count - visible : 0;
    if (rows > 0 && max_scroll - before <= visible) {
        return max_scroll;  // snap to the bottom
    }
    if (rows < 0 && before <= visible) {
        return 0;  // snap to the top
    }
    int offset = before + rows;
    if (offset > max_scroll) {
        offset = max_scroll;
    }
    if (offset < 0) {
        offset = 0;
    }
    return offset;
}

// Fetches the Homebox data for the current sub-view: the container overview
// always, plus the opened container's items when one is selected. The
// sub-view persists across cycle visits, so a stale selection is guarded
// against the freshly fetched container list.
void fetch_homebox_page(AppState &state)
{
    HomeboxData &hb = state.homebox;
    // A fetch re-reads the server state: close any open overlay so it
    // can never reference a stale row after the list changed. The stock
    // sheet declines with it: re-entering the page is a fresh context.
    hb.overlay_open = false;
    hb.stock_confirm_open = false;
    update_homebox_overview(state);
    if (hb.selected_container >= hb.container_count) {
        // The container list shrank (or emptied) while the page was away.
        ESP_LOGW(kTag, "Homebox: container %d no longer exists; overview",
                 hb.selected_container);
        hb.selected_container = -1;
    }
    if (hb.selected_container >= 0) {
        const esp_err_t result = update_homebox_items(state);
        if (result != ESP_OK) {
            // Item fetch failed: fall back to the overview so the screen
            // always shows something coherent.
            ESP_LOGW(kTag, "Homebox items unavailable (%s); overview shown",
                     esp_err_to_name(result));
            hb.selected_container = -1;
        }
    }
}

// How the touch layer should treat swipes on the current page. The Homebox
// mode depends on the sub-view: the overview's few rows always fit on
// screen, so swipes are ignored there; the item view scrolls vertically and
// treats a horizontal left-to-right swipe as "back".
TouchSwipeMode swipe_mode_for_page(const AppState &state)
{
    switch (state.current_page) {
    case PageId::ShoppingList:
        return TouchSwipeMode::ListScroll;
    case PageId::MealPlan:
        return TouchSwipeMode::DayNav;
    case PageId::Recipe:
        return TouchSwipeMode::RecipeNav;
    case PageId::Homebox:
        return homebox_overview_shown(state) ? TouchSwipeMode::PageSwitch
                                              : TouchSwipeMode::ListScrollBack;
    case PageId::AiVoice:
        return TouchSwipeMode::PageSwitch;
    }
    return TouchSwipeMode::PageSwitch;
}

// Fetch whatever data the selected page needs to display. force_refresh is
// honoured by the meal plan (OK button): the day cache is dropped so the
// window is fetched anew.
void fetch_current_page_data(AppState &state, bool force_refresh = false)
{
    switch (state.current_page) {
    case PageId::ShoppingList:
        update_shopping_list(state);
        clamp_shopping_list_scroll(state);
        break;
    case PageId::MealPlan:
        update_meal_plan(state, force_refresh);
        break;
    case PageId::Recipe:
        // Only reachable with the drill-down open (the OK button while a
        // recipe is loaded; the Up/Down cycle never selects Recipe): fetch
        // the recipe anew. An empty id leaves the state untouched.
        update_recipe(state,
                      state.recipe.id[0] != '\0' ? state.recipe.id : nullptr);
        break;
    case PageId::Homebox:
        fetch_homebox_page(state);
        break;
    case PageId::AiVoice:
        // The voice view has no page-enter fetch: its content arrives
        // from the STT + LLM round trip triggered by the record button.
        break;
    }
    // Match the touch swipe behaviour to the page just fetched: the
    // shopping list scrolls on vertical swipes, the Homebox item view
    // scrolls on vertical swipes and goes back on a horizontal
    // left-to-right one, the meal plan steps days on horizontal swipes,
    // the recipe drill-down pages through on swipes in either direction,
    // and everything else ignores swipes — vertical swipes never switch
    // pages on their own; that is the physical Up/Down buttons' job alone.
    app_event_set_swipe_mode(swipe_mode_for_page(state));
}

}  // namespace

void select_previous_page(AppState &state)
{
    const int slot = (cycle_slot(state.current_page) + kCyclePageCount - 1) %
                     kCyclePageCount;
    state.current_page = page_for_cycle_slot(slot);
    app_idle_set_timeout_ms(idle_timeout_ms_for(state));
}

void select_next_page(AppState &state)
{
    const int slot = (cycle_slot(state.current_page) + 1) % kCyclePageCount;
    state.current_page = page_for_cycle_slot(slot);
    app_idle_set_timeout_ms(idle_timeout_ms_for(state));
}

esp_err_t refresh_current_page(const AppState &state)
{
    // Adaptive refresh cycle (see sticky_display.cpp): every 8th update is a
    // monochrome full refresh (clears accumulated ghosting); the ones in
    // between are fast B/W DU partials.
    ESP_LOGI(kTag, "Refreshing page %s", page_name(state.current_page));
    const esp_err_t result = sticky_display_refresh();
    ESP_LOGI(kTag, "Refresh done: %s", sticky_display_last_refresh_mode());
    return result;
}

// Tap handling, dispatched per page. Returns ESP_OK for ignored taps.
esp_err_t handle_tap(Canvas &canvas, AppState &state, int page_x, int page_y)
{
    switch (state.current_page) {
    case PageId::ShoppingList: {
        const int index = shopping_list_item_index_at(state, page_y);
        if (index < 0) {
            return ESP_OK;
        }
        ShoppingItem &item = state.shopping_list.items[index];
        if (item.id <= 0) {
            ESP_LOGW(kTag, "Tapped item '%s' has no Koffan id; ignoring",
                     item.name);
            return ESP_OK;
        }
        const esp_err_t result = koffan_toggle_item(item.id);
        if (result != ESP_OK) {
            return result;  // the main loop logs the failure
        }
        item.completed = !item.completed;
        ESP_LOGI(kTag, "Toggled '%s' -> completed=%d", item.name,
                 static_cast<int>(item.completed));
        // Toggling re-orders in place only: the unticked-first regrouping is
        // applied on the next scroll or page switch (see the ScrollList case),
        // not on every tap, so rows stay put while the user ticks items off.
        render_current_page(canvas, state);
        return refresh_current_page(state);
    }
    case PageId::MealPlan: {
        int entry_index = -1;
        const MealPlanHit hit = meal_plan_hit_test(page_x, page_y, entry_index);
        if (hit == MealPlanHit::Entry) {
            // Drill into the tapped recipe. Free-text entries carry no
            // recipe id: nothing to open, the tap is ignored.
            if (entry_index < 0 ||
                entry_index >= state.meal_plan.entry_count ||
                state.meal_plan.entries[entry_index].recipe_id[0] == '\0') {
                return ESP_OK;
            }
            const MealPlanEntry &entry = state.meal_plan.entries[entry_index];
            ESP_LOGI(kTag, "Drilling into recipe '%s' (%s)", entry.recipe_name,
                     entry.recipe_id);
            update_recipe(state, entry.recipe_id);
            state.current_page = PageId::Recipe;
            app_idle_set_timeout_ms(idle_timeout_ms_for(state));
            // Swipes now page through the drill-down. The tap path bypasses
            // fetch_current_page_data, so set the touch mode directly.
            app_event_set_swipe_mode(TouchSwipeMode::RecipeNav);
            render_current_page(canvas, state);
            return refresh_current_page(state);
        }
        if (hit == MealPlanHit::None) {
            return ESP_OK;
        }
        shift_iso_date(state.meal_plan.date,
                       hit == MealPlanHit::PreviousDay ? -1 : 1);
        ESP_LOGI(kTag, "Meal plan day now '%s'", state.meal_plan.date);
        update_meal_plan(state);
        render_current_page(canvas, state);
        return refresh_current_page(state);
    }
    case PageId::Recipe: {
        // Ingredient check-off on the drill-down's first page; taps on the
        // header or a step page are ignored.
        const int index = recipe_ingredient_index_at(state, page_y);
        if (index < 0) {
            return ESP_OK;
        }
        bool &checked = state.recipe.ingredient_checked[index];
        checked = !checked;
        ESP_LOGI(kTag, "Ingredient %d '%s' checked=%d", index,
                 state.recipe.ingredients[index], static_cast<int>(checked));
        render_current_page(canvas, state);
        return refresh_current_page(state);
    }
    case PageId::Homebox: {
        int index = -1;
        const HomeboxHit hit = homebox_hit_test(state, page_x, page_y, index);
        switch (hit) {
        case HomeboxHit::Container: {
            if (index < 0 || index >= state.homebox.container_count) {
                return ESP_OK;
            }
            ESP_LOGI(kTag, "Opening Homebox container '%s'",
                     state.homebox.containers[index].name);
            // Touch navigation starts a fresh browsing context: drop any
            // AI search highlight from a previous session.
            state.homebox.search_id_count = 0;
            state.homebox.selected_container = index;
            const esp_err_t result = update_homebox_items(state);
            if (result != ESP_OK) {
                // Item fetch failed: fall back to the overview so the
                // screen always shows something coherent.
                ESP_LOGW(kTag, "Homebox items unavailable (%s); overview",
                         esp_err_to_name(result));
                state.homebox.selected_container = -1;
                return result;
            }
            // The item view scrolls on vertical swipes and goes back on a
            // horizontal left-to-right swipe.
            app_event_set_swipe_mode(TouchSwipeMode::ListScrollBack);
            render_current_page(canvas, state);
            return refresh_current_page(state);
        }
        case HomeboxHit::Item: {
            if (index < 0 || index >= state.homebox.item_count) {
                return ESP_OK;
            }
            // Tapping a row opens its action overlay; the overlay's buttons
            // execute the action immediately — there is no separate
            // confirmation step.
            ESP_LOGI(kTag, "Homebox action overlay: item '%s'",
                     state.homebox.items[index].name);
            state.homebox.overlay_open = true;
            state.homebox.overlay_item_index = index;
            render_current_page(canvas, state);
            return refresh_current_page(state);
        }
        case HomeboxHit::OverlayPrimary:
        case HomeboxHit::OverlayCompanion: {
            const int item_index = state.homebox.overlay_item_index;
            state.homebox.overlay_open = false;
            if (item_index < 0 || item_index >= state.homebox.item_count) {
                render_current_page(canvas, state);
                return ESP_OK;
            }
            // quantity > 1 offers a decrease, otherwise a deletion; the
            // companion band additionally puts the item on the Koffan
            // shopping list.
            const int quantity = state.homebox.items[item_index].quantity;
            const bool decrease = quantity > 1;
            const bool add_zettel = hit == HomeboxHit::OverlayCompanion;
            const esp_err_t result =
                homebox_apply_action(state, item_index, decrease, add_zettel);
            if (result != ESP_OK) {
                ESP_LOGW(kTag, "Homebox action failed (%s)",
                         esp_err_to_name(result));
                render_current_page(canvas, state);
                return result;
            }
            // A deletion may have shrunk the list below the scroll offset;
            // keep the window on screen.
            clamp_homebox_item_scroll(state);
            render_current_page(canvas, state);
            return refresh_current_page(state);
        }
        case HomeboxHit::OverlayCancel:
            state.homebox.overlay_open = false;
            render_current_page(canvas, state);
            return refresh_current_page(state);
        case HomeboxHit::StockConfirmAdd: {
            // "Ja, doch hinzufügen": commit the pending voice add (a
            // matching completed row is unchecked instead of duplicated,
            // otherwise the item is created), then show the shopping
            // list with the touched row in view — the same positioning
            // the AI-action path applies after an add.
            const bool changed =
                ai_commit_list_add(state, state.homebox.stock_confirm_name,
                                   state.homebox.stock_confirm_qty);
            state.homebox.stock_confirm_open = false;
            if (changed) {
                state.current_page = PageId::ShoppingList;
                fetch_shopping_list_positioned(state);
                app_event_set_swipe_mode(swipe_mode_for_page(state));
            }
            render_current_page(canvas, state);
            return refresh_current_page(state);
        }
        case HomeboxHit::StockConfirmSkip:
            // "Nein": the item stays off the shopping list; the sheet
            // closes and the highlighted rows remain browsable.
            state.homebox.stock_confirm_open = false;
            render_current_page(canvas, state);
            return refresh_current_page(state);
        case HomeboxHit::None:
            break;
        }
        return ESP_OK;
    }
    case PageId::AiVoice:
        break;  // no tap actions yet
    }
    return ESP_OK;
}

esp_err_t handle_app_event(Canvas &canvas,
                           AppState &state,
                           AppEvent event)
{
    // Any user activity restarts the idle countdown with the current page's
    // timeout; the device then deep-sleeps after the configured quiet period
    // (10 min, or 30 min on the recipe/AI pages).
    if (is_user_activity(event)) {
        app_idle_set_timeout_ms(idle_timeout_ms_for(state));
    }
    switch (event) {
    case AppEvent::TouchTap: {
        uint16_t tap_x = 0;
        uint16_t tap_y = 0;
        app_event_take_tap(tap_x, tap_y);
        ESP_LOGI(kTag, "Tap at (%u,%u) on page %s", tap_x, tap_y,
                 page_name(state.current_page));
        return handle_tap(canvas, state, tap_x, tap_y);
    }
    case AppEvent::ScrollList: {
        const bool shopping = state.current_page == PageId::ShoppingList;
        const bool homebox_items =
            state.current_page == PageId::Homebox &&
            !homebox_overview_shown(state) &&
            !state.homebox.overlay_open &&
            !state.homebox.stock_confirm_open;  // no scrolling behind a sheet
        if (!shopping && !homebox_items) {
            return ESP_OK;  // stale scroll from a previous page
        }
        const int rows = app_event_take_scroll();
        if (rows == 0) {
            return ESP_OK;
        }
        if (shopping) {
            // Regroup unticked-first at this navigation breakpoint: tapping
            // alone never re-orders the list (see handle_tap), so the
            // reordering is deferred until the user scrolls or switches/
            // redraws the page.
            shopping_list_sort_unchecked_first(state);
        }
        int &scroll =
            shopping ? state.shopping_list_scroll : state.homebox.item_scroll;
        const int count = shopping ? state.shopping_list.count
                                   : state.homebox.item_count;
        const int visible = shopping ? shopping_list_visible_rows()
                                     : homebox_visible_rows();
        // End-of-list snap (see scroll_offset_with_snap): a swipe made while
        // at most one visible page remains to scroll to that end jumps
        // straight onto the end instead of needing a second swipe.
        scroll = scroll_offset_with_snap(scroll, rows, count, visible);
        ESP_LOGI(kTag, "Scroll %+d rows on %s -> first visible row %d", rows,
                 shopping ? "shopping list" : "Homebox items", scroll);
        render_current_page(canvas, state);
        return refresh_current_page(state);
    }
    case AppEvent::PreviousDay:
    case AppEvent::NextDay: {
        if (state.current_page != PageId::MealPlan) {
            return ESP_OK;  // stale day event from a previous page
        }
        // Rapid swipes queue several day events; each one would cost a full
        // render+refresh (~1 s of panel time). Collapse the queued burst into
        // a single net day shift so the display catches up in one refresh
        // instead of lagging seconds behind the finger.
        int total = event == AppEvent::NextDay ? 1 : -1;
        total += app_event_take_day_burst();
        shift_iso_date(state.meal_plan.date, total);
        ESP_LOGI(kTag, "Meal plan day now '%s' (burst %+d)",
                 state.meal_plan.date, total);
        update_meal_plan(state);
        render_current_page(canvas, state);
        return refresh_current_page(state);
    }
    case AppEvent::RecipePrevPage:
    case AppEvent::RecipeNextPage: {
        if (state.current_page != PageId::Recipe) {
            return ESP_OK;  // stale event from a previous page
        }
        // Collapse a burst of rapid swipes into a single net page shift,
        // exactly like the meal-plan day navigation above.
        int total = event == AppEvent::RecipeNextPage ? 1 : -1;
        total += app_event_take_recipe_burst();
        // Drill-down pages run 0 (ingredients) .. step_count (last step).
        const int last_page = state.recipe.step_count;
        const int from_page = state.recipe.current_page;
        int page = from_page + total;
        if (page > last_page) {
            page = last_page;
        }
        if (page < 0) {
            if (from_page == 0) {
                // Swiped back past the first drill-down page: the universal
                // left-to-right "back" gesture exits the recipe and rejoins
                // the meal plan. The day data is cached, so this stays fast.
                ESP_LOGI(kTag, "Recipe left via back swipe; meal plan");
                state.current_page = PageId::MealPlan;
                fetch_current_page_data(state);
                app_idle_set_timeout_ms(idle_timeout_ms_for(state));
                render_current_page(canvas, state);
                return refresh_current_page(state);
            }
            page = 0;
        }
        if (page == from_page) {
            return ESP_OK;  // already at an end; nothing changed
        }
        state.recipe.current_page = page;
        ESP_LOGI(kTag, "Recipe page %d/%d", page, last_page);
        render_current_page(canvas, state);
        return refresh_current_page(state);
    }
    case AppEvent::SwipeBack: {
        // Horizontal left-to-right swipe: the page-appropriate "back"
        // gesture, undoing one level at a time. Currently only the Homebox
        // page defines one (overlay -> item view -> overview); every other
        // page ignores it — the recipe drill-down handles its back-swipe
        // via RecipePrevPage.
        if (state.current_page == PageId::Homebox) {
            if (state.homebox.stock_confirm_open) {
                // Back-swipe declines the pending voice add, like the
                // sheet's Nein band: the question closes, the browse
                // context stays.
                state.homebox.stock_confirm_open = false;
                render_current_page(canvas, state);
                return refresh_current_page(state);
            }
            if (state.homebox.overlay_open) {
                state.homebox.overlay_open = false;
                render_current_page(canvas, state);
                return refresh_current_page(state);
            }
            if (!homebox_overview_shown(state)) {
                state.homebox.selected_container = -1;
                app_event_set_swipe_mode(TouchSwipeMode::PageSwitch);
                render_current_page(canvas, state);
                return refresh_current_page(state);
            }
        }
        return ESP_OK;
    }

    case AppEvent::PreviousPage:
    case AppEvent::NextPage: {
        if (event == AppEvent::PreviousPage) {
            select_previous_page(state);
        } else {
            select_next_page(state);
        }
        fetch_current_page_data(state);
        render_current_page(canvas, state);
        const esp_err_t result = refresh_current_page(state);
        return result;
    }
    case AppEvent::RefreshPage:
        fetch_current_page_data(state, /*force_refresh=*/true);
        render_current_page(canvas, state);
        return refresh_current_page(state);
    case AppEvent::ClockMinuteTick:
        // No page shows a live clock yet; data is fetched on demand.
        return ESP_OK;
    case AppEvent::OrientationChanged:
        ESP_LOGI(kTag, "Orientation change requested (not yet supported)");
        return ESP_OK;
    case AppEvent::AiVoiceRequest: {
        // OK/power long-press: press-and-hold-to-talk. Begin capturing
        // while the button is held; releasing posts AiVoiceRecordStop,
        // which runs the STT + LLM round trip and shows the answer.
        if (sticky_mic_is_recording()) {
            return ESP_OK;  // a capture is already running; ignore
        }
        const esp_err_t mic_err = sticky_mic_start(kAiVoiceMaxRecordMs);
        state.ai_voice.transcription[0] = '\0';
        state.ai_voice.response[0] = '\0';
        state.ai_voice.error = mic_err;
        state.ai_voice.status = mic_err == ESP_OK ? AiVoiceStatus::Recording
                                                  : AiVoiceStatus::Error;
        state.current_page = PageId::AiVoice;
        app_event_set_swipe_mode(swipe_mode_for_page(state));
        app_idle_set_timeout_ms(idle_timeout_ms_for(state));
        if (mic_err == ESP_OK) {
            // Audible feedback that the mic is live; the e-ink refresh
            // that follows is slow enough to otherwise feel unresponsive.
            sticky_buzzer_beep();
        } else {
            ESP_LOGE(kTag, "mic start failed (%s)",
                     esp_err_to_name(mic_err));
        }
        render_current_page(canvas, state);
        return refresh_current_page(state);
    }
    case AppEvent::AiVoiceRecordStop: {
        // The OK button was released. A short press also emits PRESS_UP
        // (and thus this event), so gate on the app-level session: only
        // a held press that actually started a capture leaves the status
        // at Recording here.
        if (state.ai_voice.status != AiVoiceStatus::Recording) {
            return ESP_OK;  // stale RecordStop (short press / no session)
        }
        // Paint the processing screen before the blocking round trip so
        // the user gets feedback while STT + LLM run.
        state.ai_voice.status = AiVoiceStatus::Processing;
        render_current_page(canvas, state);
        refresh_current_page(state);
        const esp_err_t result = ai_voice_process(state);
        ESP_LOGI(kTag, "AI voice round trip finished: %s",
                 esp_err_to_name(result));
        if (result == ESP_OK && state.current_page != PageId::AiVoice) {
            // An executed voice action navigated to a data page: fill it
            // like a normal page entry would. The shopping list needs a
            // fresh fetch and a scroll onto the touched row; the Homebox
            // search action already fetched and positioned its rows (and
            // the stock sheet, if any, is waiting for a tap).
            if (state.current_page == PageId::ShoppingList) {
                fetch_shopping_list_positioned(state);
            }
            app_idle_set_timeout_ms(idle_timeout_ms_for(state));
            app_event_set_swipe_mode(swipe_mode_for_page(state));
        }
        if (result == ESP_OK) {
            // Audible confirmation that the answer is on screen (the
            // press beep already announced the live mic).
            sticky_buzzer_beep();
        }
        render_current_page(canvas, state);
        return refresh_current_page(state);
    }
    case AppEvent::EnterDeepSleep: {
        // Idle timeout reached (app_idle.cpp): park the peripherals and
        // sleep. The power button is the only wake source; waking is a
        // full reboot, so no state has to survive the sleep itself.
        ESP_LOGI(kTag, "Entering deep sleep after idle timeout");
        // The conversation history is RAM-resident and a deep sleep
        // power-cycles it anyway; clearing explicitly keeps the "fresh
        // conversation after sleep" intent obvious in the code.
        ai_voice_history_clear();
        const esp_err_t touch_result = sticky_touch_prepare_sleep();
        if (touch_result != ESP_OK) {
            ESP_LOGW(kTag, "Touch sleep preparation failed (%s); sleeping anyway",
                     esp_err_to_name(touch_result));
        }
        const esp_err_t result = board_enter_deep_sleep();
        // Only reached when deep sleep could not be entered: re-arm input
        // so the queued sleep requests stop consuming events.
        app_event_cancel_sleep();
        ESP_LOGE(kTag, "Deep sleep failed (%s); staying awake",
                 esp_err_to_name(result));
        return result;
    }
    }
    return ESP_OK;
}