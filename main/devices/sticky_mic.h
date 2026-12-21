#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_err.h"

// PDM microphone capture for the AI voice view (ESP32-S3 I2S PDM RX).
//
// Captures 16 kHz mono 16-bit little-endian PCM into a PSRAM buffer on a
// dedicated FreeRTOS task. The I2S channel and the mic power pin are
// initialised lazily on the first sticky_mic_start().
esp_err_t sticky_mic_start(uint32_t max_ms);

// Ends capture and transfers ownership of the captured PCM buffer to the
// caller, who must free() it. *pcm_len is the number of bytes captured
// (capped at the sticky_mic_start() limit). Returns ESP_ERR_INVALID_STATE
// when no capture is running.
esp_err_t sticky_mic_stop(uint8_t **pcm, size_t *pcm_len);

// True while a capture is running.
bool sticky_mic_is_recording();