#pragma once

#include <stdbool.h>

#include "esp_err.h"

// Connects to the home WiFi network defined in config.h.
esp_err_t wifi_connect();

// Blocks until the station has an IP lease (or timeout_ms elapses).
// Returns true if an IP address was obtained.
bool wifi_wait_for_ip(uint32_t timeout_ms);
