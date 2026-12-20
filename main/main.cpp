#include "app/app.h"
#include "app/app_clock.h"
#include "app/app_data.h"
#include "app/app_idle.h"
#include "board/board.h"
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

}  // namespace

extern "C" void app_main()
{
    esp_log_level_set("gpio", ESP_LOG_WARN);
    ESP_LOGI(kTag, "Starting reTerminal Sticky Kitchen Terminal");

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
