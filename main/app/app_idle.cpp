#include "app_idle.h"

#include "app_event.h"
#include "esp_log.h"
#include "esp_timer.h"

namespace {

constexpr char kTag[] = "app_idle";
esp_timer_handle_t s_timer = nullptr;

// Runs in the esp_timer dispatch task context, so posting to the event
// queue (which takes a portMUX spinlock) is safe from here.
void idle_timeout_callback(void *)
{
    ESP_LOGI(kTag, "Idle timeout reached; requesting deep sleep");
    app_event_post(AppEvent::EnterDeepSleep);
}

}  // namespace

esp_err_t app_idle_init()
{
    if (s_timer != nullptr) {
        return ESP_OK;
    }
    esp_timer_create_args_t args = {};
    args.callback = idle_timeout_callback;
    args.name = "app_idle";
    return esp_timer_create(&args, &s_timer);
}

void app_idle_set_timeout_ms(uint32_t timeout_ms)
{
    if (s_timer == nullptr) {
        return;
    }
    // esp_timer_stop fails when the timer was never started; that is fine.
    (void)esp_timer_stop(s_timer);
    if (timeout_ms == 0) {
        return;
    }
    const esp_err_t result =
        esp_timer_start_once(s_timer, static_cast<int64_t>(timeout_ms) * 1000);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "Could not (re)start the idle timer: %s",
                 esp_err_to_name(result));
    }
}