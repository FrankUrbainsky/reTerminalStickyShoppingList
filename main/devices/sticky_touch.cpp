#include "sticky_touch.h"

#include <algorithm>
#include <atomic>
#include <cstdint>

#include "app_event.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gt911.h"
#include "pin_config.h"
#include "sticky_display.h"

namespace {

constexpr char kTag[] = "sticky_touch";
constexpr int kMinimumSwipeDistance = 120;
constexpr TickType_t kPollInterval = pdMS_TO_TICKS(30);
constexpr uint32_t kTaskStackSize = 4096;
constexpr UBaseType_t kTaskPriority = 5;
constexpr TickType_t kStopTimeout = pdMS_TO_TICKS(200);

i2c_master_bus_handle_t s_touch_bus = nullptr;
GT911 s_controller;
TaskHandle_t s_touch_task = nullptr;
std::atomic<bool> s_stop_requested{false};
std::atomic<bool> s_task_running{false};
std::atomic<bool> s_polling_paused{false};
bool s_controller_ready = false;
bool s_touching = false;
uint16_t s_start_x = 0;
uint16_t s_start_y = 0;
uint16_t s_last_x = 0;
uint16_t s_last_y = 0;
// Raw component coordinates (panel space: x 0..800, y 0..480) of the last
// touch report, for coordinate-calibration diagnostics.
uint16_t s_panel_x = 0;
uint16_t s_panel_y = 0;

uint16_t scale_coordinate(uint16_t value,
                          uint16_t source_max,
                          uint16_t target_max)
{
    const uint16_t clamped = std::min(value, source_max);
    return static_cast<uint16_t>(
        (static_cast<uint32_t>(clamped) * target_max + source_max / 2U) /
        source_max);
}

void transform_touch_coordinate(uint16_t touch_x,
                                uint16_t touch_y,
                                uint16_t &page_x,
                                uint16_t &page_y)
{
    // The GT911 component reports points in the landscape panel space:
    // touch_x spans the card's long axis (0..800), touch_y its short axis
    // (0..480). The touch overlay is mounted rotated 180 degrees relative to
    // the book-style portrait page — both of its axes run opposite to the
    // page's axes (verified empirically: a tap on the first, eighth and last
    // list row reported page-y 646, 361 and 47, i.e. 799 minus the physical
    // position). Recover the sensor coordinates and flip both axes into the
    // 480 x 800 page space.
    const uint16_t sensor_x =
        scale_coordinate(touch_x, kPanelWidth, kStickyDisplayWidth - 1U);
    const uint16_t sensor_y =
        scale_coordinate(touch_y, kPanelHeight, kStickyDisplayHeight - 1U);

    if (kBookRotateClockwise) {
        // Device mounted with its top edge pointing right: the page's short
        // axis is x, its long axis is y; the 180-degree mount inverts both.
        page_x = sensor_x;
        page_y = sensor_y;
    } else {
        page_x = static_cast<uint16_t>(kStickyDisplayWidth - 1U) - sensor_x;
        page_y = static_cast<uint16_t>(kStickyDisplayHeight - 1U) - sensor_y;
    }
}

bool classify_tap()
{
    // A tap is a release with little movement on both page axes. Page-space
    // coordinates (480 x 800 portrait) are handed to the app layer.
    constexpr int kTapMaxDistance = 60;
    const int delta_long = static_cast<int>(s_last_y) - s_start_y;
    const int delta_short = static_cast<int>(s_last_x) - s_start_x;
    const int long_distance = delta_long < 0 ? -delta_long : delta_long;
    const int short_distance = delta_short < 0 ? -delta_short : delta_short;
    return long_distance <= kTapMaxDistance &&
           short_distance <= kTapMaxDistance;
}

const char *event_name(AppEvent event)
{
    switch (event) {
    case AppEvent::PreviousPage:
        return "PreviousPage";
    case AppEvent::NextPage:
        return "NextPage";
    case AppEvent::RefreshPage:
        return "RefreshPage";
    case AppEvent::TouchTap:
        return "TouchTap";
    case AppEvent::ScrollList:
        return "ScrollList";
    case AppEvent::PreviousDay:
        return "PreviousDay";
    case AppEvent::NextDay:
        return "NextDay";
    case AppEvent::RecipePrevPage:
        return "RecipePrevPage";
    case AppEvent::RecipeNextPage:
        return "RecipeNextPage";
    case AppEvent::SwipeBack:
        return "SwipeBack";
    case AppEvent::OrientationChanged:
        return "OrientationChanged";
    case AppEvent::ClockMinuteTick:
        return "ClockMinuteTick";
    case AppEvent::EnterDeepSleep:
        return "EnterDeepSleep";
    case AppEvent::AiVoiceRequest:
        return "AiVoiceRequest";
    case AppEvent::AiVoiceRecordStop:
        return "AiVoiceRecordStop";
    }
    return "Unknown";
}

void touch_task(void *)
{
    TickType_t next_poll = xTaskGetTickCount();
    while (true) {
        if (s_stop_requested) {
            s_polling_paused.store(true);
            vTaskDelay(kPollInterval);
            next_poll = xTaskGetTickCount();
            continue;
        }
        s_polling_paused.store(false);

        GTPoint point = {};
        const int8_t count = s_controller.read_points(&point, 1);

        if (count == GT911::kNoUpdate) {
            // No fresh report is not a release. Preserve the swipe until a
            // valid zero-point report arrives, as in the official adapter.
        } else if (count > 0) {
            s_panel_x = point.x;
            s_panel_y = point.y;
            transform_touch_coordinate(point.x, point.y, s_last_x, s_last_y);
            if (!s_touching) {
                s_start_x = s_last_x;
                s_start_y = s_last_y;
            }
            s_touching = true;
        } else if (count == 0 && s_touching) {
            s_touching = false;
            const int delta_long = static_cast<int>(s_last_y) - s_start_y;
            const int delta_short = static_cast<int>(s_last_x) - s_start_x;
            const int long_distance = delta_long < 0 ? -delta_long : delta_long;
            const int short_distance = delta_short < 0 ? -delta_short : delta_short;
            const TouchSwipeMode mode = app_event_swipe_mode();
            const bool vertical_swipe =
                long_distance >= kMinimumSwipeDistance &&
                long_distance > short_distance * 2;
            const bool horizontal_swipe =
                short_distance >= kMinimumSwipeDistance &&
                short_distance > long_distance * 2;

            if (vertical_swipe) {
                if (mode == TouchSwipeMode::ListScroll ||
                    mode == TouchSwipeMode::ListScrollBack) {
                    // The shopping list page turns vertical swipes into list
                    // scrolling instead of page switches. Each swipe steps a
                    // fixed number of rows (13 per user request), independent
                    // of the swipe distance.
                    constexpr int kRowsPerSwipe = 13;
                    int rows = kRowsPerSwipe;
                    // Swipe up (y decreases) reveals later items.
                    rows = delta_long < 0 ? rows : -rows;
                    ESP_LOGI(kTag,
                             "Scroll swipe: (%u,%u) -> (%u,%u), rows=%d",
                             s_start_x, s_start_y, s_last_x, s_last_y, rows);
                    if (!app_event_post_scroll(rows)) {
                        ESP_LOGW(kTag, "App event queue is full");
                    }
                } else if (mode == TouchSwipeMode::RecipeNav) {
                    // Recipe drill-down page turning. Empirically calibrated
                    // on the device (user verified all directions 2026-12-19):
                    // forward is delta_long < 0 — the same sign the shopping
                    // list uses to reveal later items.
                    const AppEvent event =
                        delta_long < 0 ? AppEvent::RecipeNextPage
                                        : AppEvent::RecipePrevPage;
                    ESP_LOGI(kTag,
                             "Recipe vertical swipe: (%u,%u) -> (%u,%u), "
                             "event=%s",
                             s_start_x, s_start_y, s_last_x, s_last_y,
                             event_name(event));
                    if (!app_event_post(event)) {
                        ESP_LOGW(kTag, "App event queue is full");
                    }
                }
                // In every other mode the vertical swipe is ignored on
                // purpose: it must not switch pages/apps. Page changes go
                // through the physical Up/Down buttons only.
            } else if (horizontal_swipe && mode == TouchSwipeMode::DayNav) {
                // Meal plan page: swipe along the page's short axis steps the
                // shown day. delta_short is measured in page space; the touch
                // overlay is mounted rotated 180° so its x runs opposite to the
                // physical direction. A right-to-left swipe (the natural
                // "next page" gesture) must advance to the next day.
                const AppEvent event =
                    delta_short > 0 ? AppEvent::NextDay : AppEvent::PreviousDay;
                ESP_LOGI(kTag,
                         "Day swipe: (%u,%u) -> (%u,%u), event=%s",
                         s_start_x, s_start_y, s_last_x, s_last_y,
                         event_name(event));
                if (!app_event_post(event)) {
                    ESP_LOGW(kTag, "App event queue is full");
                }
            } else if (horizontal_swipe && mode == TouchSwipeMode::RecipeNav) {
                // Recipe drill-down page turning: forward is delta_short > 0 —
                // the same sign the meal plan's day navigation uses to advance
                // a day (empirically calibrated on the device, 2026-12-19).
                const AppEvent event =
                    delta_short > 0 ? AppEvent::RecipeNextPage
                                    : AppEvent::RecipePrevPage;
                ESP_LOGI(kTag,
                         "Recipe horizontal swipe: (%u,%u) -> (%u,%u), "
                         "event=%s",
                         s_start_x, s_start_y, s_last_x, s_last_y,
                         event_name(event));
                if (!app_event_post(event)) {
                    ESP_LOGW(kTag, "App event queue is full");
                }
            } else if (horizontal_swipe &&
                       mode == TouchSwipeMode::ListScrollBack) {
                // List-style page with a back gesture: a horizontal swipe
                // along the page's short axis goes back — but only a
                // left-to-right one (the universal "back" direction). Page
                // space X arrives mirrored (a physically-left tap lands at
                // page_x > 240), so left-to-right is delta_short < 0 here.
                // A right-to-left swipe is ignored.
                if (delta_short < 0) {
                    ESP_LOGI(kTag,
                             "Back swipe: (%u,%u) -> (%u,%u)",
                             s_start_x, s_start_y, s_last_x, s_last_y);
                    if (!app_event_post(AppEvent::SwipeBack)) {
                        ESP_LOGW(kTag, "App event queue is full");
                    }
                }
            } else if (horizontal_swipe &&
                       mode == TouchSwipeMode::BackNav) {
                // AI voice response view: any horizontal swipe goes back
                // to the view the session opened from. Unlike ListScrollBack
                // both directions count — this page has no "next" swipe to
                // tell apart from a back swipe, so accepting either avoids
                // guessing which way the user swipes.
                ESP_LOGI(kTag,
                         "Back swipe: (%u,%u) -> (%u,%u)",
                         s_start_x, s_start_y, s_last_x, s_last_y);
                if (!app_event_post(AppEvent::SwipeBack)) {
                    ESP_LOGW(kTag, "App event queue is full");
                }
            } else if (classify_tap()) {
                ESP_LOGI(kTag, "Tap at page (%u,%u) panel=(%u,%u)",
                         s_last_x, s_last_y, s_panel_x, s_panel_y);
                if (!app_event_post_tap(s_last_x, s_last_y)) {
                    ESP_LOGW(kTag, "App event queue is full");
                }
            }
        } else if (count < 0) {
            ESP_LOGW(kTag, "GT911 read failed");
            s_touching = false;
        }

        vTaskDelayUntil(&next_poll, kPollInterval);
    }

}

}  // namespace

esp_err_t sticky_touch_init()
{
    if (s_task_running.load()) {
        s_polling_paused.store(false);
        s_stop_requested.store(false);
        return ESP_OK;
    }
    if (s_controller_ready) {
        s_stop_requested.store(false);
        s_touching = false;
        s_task_running.store(true);
        if (xTaskCreate(touch_task, "sticky_touch", kTaskStackSize, nullptr,
                        kTaskPriority, &s_touch_task) != pdPASS) {
            s_task_running.store(false);
            return ESP_ERR_NO_MEM;
        }
        return ESP_OK;
    }
    s_stop_requested = false;
    gpio_config_t power_config = {};
    power_config.pin_bit_mask = 1ULL << PIN_TOUCH_EN;
    power_config.mode = GPIO_MODE_OUTPUT;
    power_config.pull_up_en = GPIO_PULLUP_DISABLE;
    power_config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    power_config.intr_type = GPIO_INTR_DISABLE;

    esp_err_t result = gpio_config(&power_config);
    if (result != ESP_OK) {
        return result;
    }
    result = gpio_set_level(static_cast<gpio_num_t>(PIN_TOUCH_EN), 1);
    if (result != ESP_OK) {
        return result;
    }
    vTaskDelay(pdMS_TO_TICKS(250));

    i2c_master_bus_config_t bus_config = {};
    bus_config.i2c_port = I2C_NUM_0;
    bus_config.sda_io_num = static_cast<gpio_num_t>(PIN_TOUCH_SDA);
    bus_config.scl_io_num = static_cast<gpio_num_t>(PIN_TOUCH_SCL);
    bus_config.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_config.glitch_ignore_cnt = 7;
    bus_config.flags.enable_internal_pullup = 1;
    result = s_touch_bus == nullptr
        ? i2c_new_master_bus(&bus_config, &s_touch_bus) : ESP_OK;
    if (result != ESP_OK) {
        return result;
    }

    if (!s_controller.begin(PIN_TOUCH_INT,
                            PIN_TOUCH_RST,
                            kPanelWidth,
                            kPanelHeight,
                            s_touch_bus)) {
        ESP_LOGE(kTag, "GT911 initialization failed");
        s_controller.deinit();
        return ESP_FAIL;
    }
    s_controller_ready = true;

    uint16_t sensor_width = 0;
    uint16_t sensor_height = 0;
    s_controller.readResolution(sensor_width, sensor_height);
    ESP_LOGI(kTag, "GT911 ready: sensor=%ux%u panel=%ux%u address=0x%02X",
             sensor_width, sensor_height,
             kPanelWidth, kPanelHeight, s_controller.address());

    s_task_running.store(true);
    if (xTaskCreate(touch_task,
                    "sticky_touch",
                    kTaskStackSize,
                    nullptr,
                    kTaskPriority,
                    &s_touch_task) != pdPASS) {
        s_task_running.store(false);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t sticky_touch_stop()
{
    if (!s_task_running.load()) {
        return ESP_OK;
    }

    s_stop_requested = true;
    const TickType_t deadline = xTaskGetTickCount() + kStopTimeout;
    while (!s_polling_paused.load()) {
        if (static_cast<int32_t>(xTaskGetTickCount() - deadline) >= 0) {
            ESP_LOGE(kTag, "Timed out while stopping touch task");
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    ESP_LOGI(kTag, "Touch polling stopped");
    return ESP_OK;
}

esp_err_t sticky_touch_prepare_sleep()
{
    const esp_err_t result = sticky_touch_stop();
    if (result != ESP_OK) {
        return result;
    }
    if (!s_controller_ready) {
        return ESP_OK;
    }
    // The sleep command also drives the INT pin low from the ESP side, so a
    // floating interrupt line cannot matter while the chip is asleep. Waking
    // from deep sleep reboots the firmware, which re-initialises the GT911.
    if (!s_controller.enterSleepMode()) {
        ESP_LOGW(kTag, "GT911 sleep command failed; it stays awake");
    }
    return ESP_OK;
}
