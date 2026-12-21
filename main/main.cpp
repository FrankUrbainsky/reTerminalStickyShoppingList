#include "app/app.h"
#include "app/app_clock.h"
#include "app/app_data.h"
#include "app/app_idle.h"
#include "board/battery.h"
#include "board/board.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "ui/canvas.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "devices/sticky_buttons.h"
#include "devices/sticky_buzzer.h"
#include "devices/sticky_display.h"
#include "devices/sticky_touch.h"
#include "net/wifi.h"

namespace {

constexpr char kTag[] = "sticky_main";
constexpr TickType_t kDisplayIdleWait = pdMS_TO_TICKS(1000);

void init_optional(const char *name, esp_err_t result)
{
    if (result != ESP_OK) {
        ESP_LOGW(kTag, "%s unavailable: %s", name, esp_err_to_name(result));
    }
}

// True when this boot was caused by the 24 h deep-sleep timer alone — the
// once-per-day battery self-check. A GPIO4 wake sets the EXT1 bit as well
// and takes the normal boot path; a plain power-on sets neither.
bool is_battery_timer_wake()
{
    const uint64_t causes = esp_sleep_get_wakeup_causes();
    return (causes & (1ULL << ESP_SLEEP_WAKEUP_TIMER)) != 0 &&
           (causes & (1ULL << ESP_SLEEP_WAKEUP_EXT1)) == 0;
}

// Full-screen empty-battery warning for the sleeping panel: a thick-outlined
// battery with a hollow (white) interior and a terminal cap, drawn with
// plain rects — no asset needed. E-paper holds the image across deep sleep,
// so the warning stays visible while the device sleeps.
void draw_low_battery_warning(Canvas &canvas)
{
    canvas.clear();
    // Terminal cap, centred above the body.
    canvas.fill_rect(180, 110, 120, 60, GrayLevel::Black);
    // Body: solid black block ...
    canvas.fill_rect(90, 170, 300, 520, GrayLevel::Black);
    // ... hollowed out to 24 px walls, leaving the interior empty.
    canvas.fill_rect(114, 194, 252, 472, GrayLevel::White);
}

// The 24 h battery self-check (timer wake only): no WiFi, no UI event loop.
// Reads the BQ27220 gauge; when the charge is low, paints the warning on
// the panel (which holds it across deep sleep) before going back to sleep.
// Never returns: the retry loop around deep sleep keeps the device alive.
[[noreturn]] void battery_check_and_resleep()
{
    init_optional("board", board_init());  // brings the sensor I2C bus up
    int soc = 0;
    const esp_err_t soc_err = battery_state_of_charge(&soc);
    if (soc_err != ESP_OK) {
        ESP_LOGW(kTag, "Battery check failed: %s",
                 esp_err_to_name(soc_err));
    } else if (battery_is_low(soc)) {
        ESP_LOGW(kTag, "Battery low (%d%%) — warning on the sleeping panel",
                 soc);
        if (sticky_display_init() == ESP_OK) {
            Canvas *canvas = sticky_display_canvas();
            if (canvas != nullptr) {
                draw_low_battery_warning(*canvas);
                init_optional("display refresh",
                             sticky_display_refresh_monochrome());
            }
        }
    } else {
        ESP_LOGI(kTag, "Battery ok (%d%%); panel keeps holding its image",
                 soc);
    }
    while (true) {
        const esp_err_t sleep_err = board_enter_deep_sleep();
        ESP_LOGE(kTag, "deep sleep failed (%s); retrying in 1 s",
                 esp_err_to_name(sleep_err));
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

}  // namespace

extern "C" void app_main()
{
    esp_log_level_set("gpio", ESP_LOG_WARN);
    ESP_LOGI(kTag, "Starting reTerminal Sticky Kitchen Terminal");

    if (is_battery_timer_wake()) {
        ESP_LOGI(kTag, "24h battery self-wake");
        battery_check_and_resleep();  // never returns
    }

    // The WiFi driver stores PHY calibration data in NVS.
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES ||
        nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);

    ESP_ERROR_CHECK(board_init());
    ESP_ERROR_CHECK(wifi_connect());
    ESP_ERROR_CHECK(sticky_display_init());
    ESP_ERROR_CHECK(app_event_init());
    ESP_ERROR_CHECK(app_idle_init());
    ESP_ERROR_CHECK(sticky_buttons_init());
    init_optional("Buzzer", sticky_buzzer_init());
    init_optional("Touch", sticky_touch_init());
    init_optional("Minute clock", app_clock_start(-1));

    Canvas *canvas = sticky_display_canvas();
    ESP_ERROR_CHECK(canvas != nullptr ? ESP_OK : ESP_ERR_INVALID_STATE);

    // Static storage: AppState holds the full Koffan item array (~34 KB with
    // 128 items), far too large for the main task's stack.
    static AppState state;
    // Wait briefly for a DHCP lease so the first paint shows real data.
    if (wifi_wait_for_ip(10000)) {
        ESP_LOGI(kTag, "Network ready before first paint");
    } else {
        ESP_LOGW(kTag, "No IP within 10 s; first paint will be offline");
    }
    const esp_err_t first_result = handle_app_event(*canvas, state, AppEvent::RefreshPage);
    if (first_result != ESP_OK) {
        ESP_LOGE(kTag, "Initial paint failed: %s", esp_err_to_name(first_result));
    } else {
        ESP_LOGI(kTag, "Initial page displayed: %s",
                 sticky_display_last_refresh_mode());
    }

    while (true) {
        AppEvent event;
        if (!app_event_wait(event, kDisplayIdleWait)) {
            const esp_err_t idle_result = sticky_display_standby();
            if (idle_result != ESP_OK) {
                ESP_LOGW(kTag, "Display standby failed: %s", esp_err_to_name(idle_result));
            }
            continue;
        }

        const esp_err_t result = handle_app_event(*canvas, state, event);
        app_event_complete(event);
        if (result != ESP_OK) {
            ESP_LOGE(kTag, "App event failed: %s", esp_err_to_name(result));
        }
    }
}
