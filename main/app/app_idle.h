#pragma once

#include <stdint.h>

#include "esp_err.h"

// Idle watchdog for deep sleep: a one-shot timer that posts
// AppEvent::EnterDeepSleep when it expires. The app layer owns the policy
// (which pages get which timeout) and calls app_idle_set_timeout_ms() on
// every user-activity event and every page change; each call restarts the
// countdown, so the device only sleeps after the configured quiet period.
esp_err_t app_idle_init();

// Sets the idle timeout in milliseconds and (re)starts the countdown.
// A timeout of 0 disables sleeping.
void app_idle_set_timeout_ms(uint32_t timeout_ms);