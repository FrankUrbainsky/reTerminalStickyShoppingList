#include "sticky_mic.h"

#include <atomic>
#include <cstring>

#include "driver/gpio.h"
#include "driver/i2s_pdm.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pin_config.h"

namespace {

constexpr char kTag[] = "sticky_mic";
constexpr uint32_t kSampleRateHz = 16000;
// 16 kHz * 16-bit mono = 32000 bytes per second of capture.
constexpr size_t kBytesPerMs = kSampleRateHz * sizeof(int16_t) / 1000;
// Read granularity: 100 ms of audio per i2s_channel_read() call.
constexpr size_t kChunkBytes = kBytesPerMs * 100;

i2s_chan_handle_t s_chan = nullptr;
uint8_t *s_buf = nullptr;  // PSRAM capture buffer; owned while recording
size_t s_cap = 0;
std::atomic<size_t> s_len{0};
std::atomic<bool> s_recording{false};
SemaphoreHandle_t s_done_sem = nullptr;
bool s_pins_ready = false;

// Fills the capture buffer until sticky_mic_stop() clears the flag or the
// byte cap (set from the requested max duration) is reached. The channel is
// created fresh per recording session so no stale DMA samples survive.
void capture_task(void *)
{
    uint8_t chunk[kChunkBytes];
    size_t off = 0;
    bool timed_out = false;
    esp_err_t read_err = ESP_OK;

    while (s_recording.load()) {
        size_t got = 0;
        read_err = i2s_channel_read(s_chan, chunk, sizeof(chunk), &got,
                                    /*timeout_ms=*/200);
        if (read_err != ESP_OK) {
            ESP_LOGE(kTag, "i2s read failed: %s", esp_err_to_name(read_err));
            break;
        }
        if (got > 0) {
            const size_t room = s_cap - off;
            const size_t take = got < room ? got : room;
            memcpy(s_buf + off, chunk, take);
            off += take;
            if (take < got) {
                timed_out = true;  // duration cap reached
                break;
            }
        }
    }

    s_len.store(off);
    s_recording.store(false);
    if (timed_out) {
        ESP_LOGI(kTag, "capture capped at %u bytes", (unsigned)off);
    }
    if (s_done_sem != nullptr) {
        xSemaphoreGive(s_done_sem);
    }
    vTaskDelete(NULL);
}

esp_err_t ensure_channel()
{
    if (s_chan != nullptr) {
        return ESP_OK;
    }
    if (!s_pins_ready) {
        // Power the PDM microphone (PIN_MIC_EN). Left high permanently:
        // a PDM mic draws microamps, and re-enabling per recording would
        // add a bias-settling transient to every capture.
        gpio_config_t io = {};
        io.pin_bit_mask = 1ULL << PIN_MIC_EN;
        io.mode = GPIO_MODE_OUTPUT;
        const esp_err_t gpio_err = gpio_config(&io);
        if (gpio_err != ESP_OK) {
            ESP_LOGW(kTag, "mic power pin %d config failed: %s", PIN_MIC_EN,
                     esp_err_to_name(gpio_err));
        } else {
            gpio_set_level(static_cast<gpio_num_t>(PIN_MIC_EN), 1);
            s_pins_ready = true;
        }
    }

    i2s_chan_config_t chan_cfg =
        I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    esp_err_t err = i2s_new_channel(&chan_cfg, nullptr, &s_chan);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "i2s_new_channel failed: %s", esp_err_to_name(err));
        return err;
    }

    i2s_pdm_rx_config_t pdm_cfg = {};
    pdm_cfg.clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(kSampleRateHz);
    pdm_cfg.slot_cfg = I2S_PDM_RX_SLOT_PCM_FMT_DEFAULT_CONFIG(
        I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
    pdm_cfg.gpio_cfg.clk = static_cast<gpio_num_t>(PIN_MIC_CLK);
    // The S3 exposes up to four PDM data lines; this board wires one
    // (PIN_MIC_DATA). Unused lines must stay GPIO_NUM_NC so the driver
    // skips them — zero-filling would claim GPIO0 (sensor I2C SCL).
    pdm_cfg.gpio_cfg.dins[0] = static_cast<gpio_num_t>(PIN_MIC_DATA);
    for (int i = 1; i < SOC_I2S_PDM_MAX_RX_LINES; ++i) {
        pdm_cfg.gpio_cfg.dins[i] = GPIO_NUM_NC;
    }

    err = i2s_channel_init_pdm_rx_mode(s_chan, &pdm_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "i2s PDM RX init failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_chan);
        s_chan = nullptr;
        return err;
    }
    err = i2s_channel_enable(s_chan);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "i2s channel enable failed: %s",
                 esp_err_to_name(err));
        i2s_del_channel(s_chan);
        s_chan = nullptr;
        return err;
    }
    ESP_LOGI(kTag, "PDM RX ready (clk=%d data=%d, %u Hz mono)", PIN_MIC_CLK,
             PIN_MIC_DATA, kSampleRateHz);
    return ESP_OK;
}

}  // namespace

esp_err_t sticky_mic_start(uint32_t max_ms)
{
    if (s_recording.load()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (max_ms == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_done_sem == nullptr) {
        s_done_sem = xSemaphoreCreateBinary();
        if (s_done_sem == nullptr) {
            return ESP_ERR_NO_MEM;
        }
    }
    // Start every session from a drained semaphore. A previous session's
    // capture task may have ended on its own (duration cap or read error)
    // and left a completion signal pending; consuming it here keeps the
    // give/take pairing exact so stop() always waits for the live task.
    xSemaphoreTake(s_done_sem, 0);

    const esp_err_t err = ensure_channel();
    if (err != ESP_OK) {
        return err;
    }

    const size_t cap = static_cast<size_t>(max_ms) * kBytesPerMs;
    if (s_buf == nullptr || cap > s_cap) {
        uint8_t *grown = static_cast<uint8_t *>(heap_caps_realloc(
            s_buf, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (grown == nullptr) {
            grown = static_cast<uint8_t *>(malloc(cap));
        }
        if (grown == nullptr) {
            ESP_LOGE(kTag, "no memory for %u-byte capture buffer",
                     (unsigned)cap);
            return ESP_ERR_NO_MEM;
        }
        s_buf = grown;
        s_cap = cap;
    }
    s_len.store(0);
    s_recording.store(true);

    BaseType_t created =
        xTaskCreate(capture_task, "sticky_mic", 8192, nullptr, 5, nullptr);
    if (created != pdTRUE) {
        // No task will consume the buffer; return it to the heap so the
        // module is left in the clean "no session" state.
        s_recording.store(false);
        free(s_buf);
        s_buf = nullptr;
        s_cap = 0;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(kTag, "recording started (max %u ms, buffer %u bytes)",
             (unsigned)max_ms, (unsigned)s_cap);
    return ESP_OK;
}

esp_err_t sticky_mic_stop(uint8_t **pcm, size_t *pcm_len)
{
    if (pcm == nullptr || pcm_len == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    // A session is active iff a capture buffer exists. The task may still
    // be running (button held) or may already have ended on its own
    // (duration cap / read error); either way the buffered audio is here
    // to be handed over, so gate on the buffer, not the run flag.
    if (s_buf == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    const bool was_recording = s_recording.exchange(false);

    if (was_recording && s_done_sem != nullptr) {
        // The capture task ends within one read timeout (200 ms) after the
        // flag clears; wait for it to hand over the buffer.
        if (xSemaphoreTake(s_done_sem, pdMS_TO_TICKS(2000)) != pdTRUE) {
            ESP_LOGW(kTag, "capture task did not finish in time");
        }
    }

    *pcm = s_buf;
    *pcm_len = s_len.load();
    // Ownership of the buffer transfers to the caller (it frees it); the
    // next start() allocates a fresh one.
    s_buf = nullptr;
    s_cap = 0;
    s_len.store(0);

    // Tear the channel down with the session: the mic keeps producing
    // samples while nobody reads, so a fresh DMA ring per recording keeps
    // stale quiet-period audio from leaking into the next capture.
    // The driver refuses to delete a channel that is still enabled
    // (ESP_ERR_INVALID_STATE), and a failed delete would leak the channel
    // in RUNNING state, occupying the controller and breaking the next
    // session's init — so disable first, then delete.
    if (s_chan != nullptr) {
        const esp_err_t dis_err = i2s_channel_disable(s_chan);
        if (dis_err != ESP_OK) {
            ESP_LOGW(kTag, "i2s_channel_disable failed: %s",
                     esp_err_to_name(dis_err));
        }
        const esp_err_t del_err = i2s_del_channel(s_chan);
        if (del_err != ESP_OK) {
            ESP_LOGW(kTag, "i2s_del_channel failed: %s",
                     esp_err_to_name(del_err));
        }
        s_chan = nullptr;
    }
    ESP_LOGI(kTag, "capture stopped (%u bytes)", (unsigned)*pcm_len);
    return ESP_OK;
}

bool sticky_mic_is_recording()
{
    return s_recording.load();
}