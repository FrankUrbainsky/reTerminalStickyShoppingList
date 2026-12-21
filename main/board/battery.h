#pragma once

#include <cstdint>

#include "esp_err.h"

// BQ27220 fuel gauge on the shared sensor bus (I2C1, 7-bit address 0x55).
// The gauge is the natural battery source for the once-per-24h check: it
// reports a state of charge directly, no ADC calibration dance needed.

// Interval between the self-wake battery checks (24 h). The ESP32-S3's
// deep-sleep timer runs off the internal RC oscillator and drifts a few
// percent; for a once-a-day cadence that is irrelevant.
constexpr uint64_t kBatteryCheckIntervalUs = 86400ULL * 1000ULL * 1000ULL;

// Below this state of charge the e-ink sleep state shows the full-screen
// empty-battery warning instead of holding the last normal page.
constexpr int kLowBatteryPercent = 20;

// Reads the gauge's state of charge (clamped to 0..100). Returns a non-OK
// error when the gauge does not answer on the sensor bus.
esp_err_t battery_state_of_charge(int *percent);

// True when `percent` counts as low (see kLowBatteryPercent).
inline bool battery_is_low(int percent)
{
    return percent < kLowBatteryPercent;
}