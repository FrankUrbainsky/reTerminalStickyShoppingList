#pragma once

#include "esp_err.h"

// Powers and initializes GT911, then starts the lightweight polling task.
esp_err_t sticky_touch_init();

// Pauses polling and waits for acknowledgement before deep sleep. The task is
// retained; sticky_touch_init() resumes it if sleep preparation fails.
esp_err_t sticky_touch_stop();

// Stops polling and commands the GT911 into its low-power sleep mode so the
// controller does not dominate the deep-sleep current budget. Waking from deep
// sleep is a full reboot, which re-initialises the controller.
esp_err_t sticky_touch_prepare_sleep();
