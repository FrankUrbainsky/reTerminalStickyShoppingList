#include "sticky_display.h"

#include <cstring>
#include <new>

#include "canvas.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "epaper_panel.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pin_config.h"

namespace {

constexpr size_t kFramebufferStride = kStickyDisplayWidth / 4U;
constexpr size_t kFramebufferSize = kFramebufferStride * kStickyDisplayHeight;
// Panel rows are always kPanelWidth pixels wide, independent of the portrait
// page geometry: 800 px = 100 bytes at 1 bpp, 200 bytes at 2 bpp (Gray4).
constexpr size_t kPanelStrideMono = kPanelWidth / 8U;
constexpr size_t kPanelStrideGray4 = kPanelWidth / 4U;

seeed_epaper_panel_handle_t s_panel = nullptr;
spi_device_handle_t s_spi_device = nullptr;
uint8_t *s_framebuffer = nullptr;
uint8_t *s_rotated_framebuffer = nullptr;
uint8_t *s_gray4_framebuffer = nullptr;
Canvas *s_canvas = nullptr;
constexpr unsigned kPartialRefreshLimit = 20;
unsigned s_partial_refresh_count = 0;
// Refresh cycle: 7 fast monochrome DU partials, then every
// kFullRefreshEvery-th refresh one 4-level Gray4 full drive (0xD7 OTP
// waveform) followed immediately by a silent DU partial refresh of the same
// frame (the settle step: it rails the panel back to hard B/W so the
// intermediate charge of the 4-level drive cannot smear into later partials).
// The first refresh after boot is a monochrome full.
//
// Why the periodic full is the 4-level Gray4 drive: that is the only waveform
// on this panel that can show anti-aliased glyph edges. The SSD1677's 4-level
// OTP waveform has no partial form — master activation redraws the whole
// panel — while the DU partial waveform is a 1-bit drive that rails every
// pixel toward black or white. The 7 partials in between are therefore always
// B/W; the AA exists only on the full-drive slot. If the Gray4/DU mixing ever
// ghosts badly in the field, the periodic slot can fall back to
// sticky_display_refresh_monochrome() (the old mono 0xF4 configuration); the
// all-full 4-level alternative (stable AA on every turn, ~2-3 s per update)
// is to call sticky_display_refresh_gray4() for every refresh.
constexpr unsigned kFullRefreshEvery = 8U;
unsigned s_refreshes_since_full = 0;
bool s_boot_full_pending = true;
bool s_refresh_failed = true;
bool s_spi_bus_initialized = false;
bool s_standby_pending = false;
const char *s_last_refresh_mode = "none";
seeed_epaper_panel_model_t s_model = SEEED_EPAPER_PANEL_SSD1677;

esp_err_t finish_refresh(esp_err_t result, bool partial, bool gray4 = false)
{
    s_refresh_failed = result != ESP_OK;
    if (result != ESP_OK) {
        ESP_LOGE("sticky_display", "Refresh failed: %s; next update requires full refresh",
                 esp_err_to_name(result));
        return result;
    }
    seeed_epaper_refresh_timing_t timing = {};
    if (seeed_epaper_panel_get_last_refresh_timing(s_panel, &timing) == ESP_OK &&
        timing.temperature_valid) {
        ESP_LOGD("sticky_display", "Waveform temperature=%u C source=%s",
                 static_cast<unsigned>(timing.temperature_c),
                 timing.temperature_external ? "SHT40" : "internal");
    }
    s_partial_refresh_count = partial ? s_partial_refresh_count + 1U : 0U;
    s_last_refresh_mode = gray4 ? "gray4 full" : partial ? "mono partial" : "mono full";
    // Match the official lifecycle: standby is an idle action, not part of
    // every refresh. The app calls it once the event queue becomes idle.
    s_standby_pending = true;
    return ESP_OK;
}

// Extracts one 2-bit gray value from the portrait canvas. Pixels are packed
// four per byte, most significant first.
inline uint8_t canvas_gray(const uint8_t *canvas, uint16_t x, uint16_t y)
{
    const uint8_t packed =
        canvas[static_cast<size_t>(y) * kFramebufferStride + x / 4U];
    return static_cast<uint8_t>((packed >> ((3U - (x & 3U)) * 2U)) & 0x03U);
}

// Maps a panel pixel (800x480 landscape geometry) back to the book-style
// portrait page coordinates, honouring the mounting direction.
inline void panel_to_page(uint16_t panel_x,
                          uint16_t panel_y,
                          uint16_t &page_x,
                          uint16_t &page_y)
{
    if (kBookRotateClockwise) {
        page_x = static_cast<uint16_t>(kStickyDisplayWidth - 1U - panel_y);
        page_y = panel_x;
    } else {
        page_x = panel_y;
        page_y = static_cast<uint16_t>(kStickyDisplayHeight - 1U - panel_x);
    }
}

// Transposes the portrait canvas into the panel's monochrome layout
// (800x480, 1 bpp, MSB first). Gray values 2 and 3 map to white; 0 and 1
// map to black, matching the previous conversion behaviour.
void transpose_canvas_to_panel_mono(const uint8_t *canvas, uint8_t *destination)
{
    for (uint16_t panel_y = 0; panel_y < kPanelHeight; ++panel_y) {
        const size_t destination_row =
            static_cast<size_t>(panel_y) * kPanelStrideMono;
        memset(destination + destination_row, 0, kPanelStrideMono);
        for (uint16_t panel_x = 0; panel_x < kPanelWidth; ++panel_x) {
            uint16_t page_x = 0;
            uint16_t page_y = 0;
            panel_to_page(panel_x, panel_y, page_x, page_y);
            const uint8_t gray = canvas_gray(canvas, page_x, page_y);
            const uint8_t bit = gray >= 2U ? 1U : 0U;
            destination[destination_row + panel_x / 8U] |=
                static_cast<uint8_t>(bit << (7U - (panel_x & 7U)));
        }
    }
}

// Transposes the portrait canvas into the panel's four-level layout
// (800x480 landscape, 2 bpp, four pixels per byte, most significant first —
// the same packing the Canvas uses). Unlike the mono path this keeps all four
// gray levels: that is the anti-aliasing data the Gray4 waveform drives.
void transpose_canvas_to_panel_gray4(const uint8_t *canvas, uint8_t *destination)
{
    for (uint16_t panel_y = 0; panel_y < kPanelHeight; ++panel_y) {
        uint8_t *row =
            destination + static_cast<size_t>(panel_y) * kPanelStrideGray4;
        for (uint16_t panel_x = 0; panel_x < kPanelWidth; ++panel_x) {
            uint16_t page_x = 0;
            uint16_t page_y = 0;
            panel_to_page(panel_x, panel_y, page_x, page_y);
            const uint8_t gray = canvas_gray(canvas, page_x, page_y);
            const unsigned shift = 6U - 2U * (panel_x & 3U);
            row[panel_x / 4U] &= static_cast<uint8_t>(~(0x03U << shift));
            row[panel_x / 4U] |= static_cast<uint8_t>(gray << shift);
        }
    }
}

}  // namespace

static esp_err_t initialize_display()
{
    if (s_panel != nullptr && s_canvas != nullptr) {
        return ESP_OK;
    }

    gpio_config_t power_config = {};
    power_config.pin_bit_mask = 1ULL << PIN_EPD_EN;
    power_config.mode = GPIO_MODE_OUTPUT;
    power_config.pull_up_en = GPIO_PULLUP_DISABLE;
    power_config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    power_config.intr_type = GPIO_INTR_DISABLE;
    ESP_RETURN_ON_ERROR(gpio_config(&power_config), "sticky_display", "configure display power");
    ESP_RETURN_ON_ERROR(gpio_set_level(static_cast<gpio_num_t>(PIN_EPD_EN), 1),
                        "sticky_display", "enable display power");
    vTaskDelay(pdMS_TO_TICKS(100));

    spi_bus_config_t bus_config = {};
    bus_config.mosi_io_num = PIN_EPD_MOSI;
    bus_config.miso_io_num = PIN_EPD_MISO;
    bus_config.sclk_io_num = PIN_EPD_CLK;
    // ESP-IDF requires every unused SPI data pin to be -1. Leaving these
    // zero-initialized assigns GPIO0 to the SPI bus, but GPIO0 is also the
    // sensor I2C SCL pin. That made SHT40 work before display init and fail
    // immediately afterwards.
    bus_config.quadwp_io_num = -1;
    bus_config.quadhd_io_num = -1;
    bus_config.data4_io_num = -1;
    bus_config.data5_io_num = -1;
    bus_config.data6_io_num = -1;
    bus_config.data7_io_num = -1;
    bus_config.max_transfer_sz = kPanelWidth * kPanelHeight / 8;
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &bus_config, SPI_DMA_CH_AUTO),
                        "sticky_display", "initialize SPI2");
    s_spi_bus_initialized = true;

    spi_device_interface_config_t device_config = {};
    device_config.clock_speed_hz = 10 * 1000 * 1000;
    device_config.mode = 0;
    device_config.spics_io_num = PIN_EPD_CS;
    // Match the official SSD-family adapter: read panel ID and temperature
    // over the bidirectional MOSI line, while MicroSD keeps its own SPI config.
    device_config.flags = SPI_DEVICE_HALFDUPLEX | SPI_DEVICE_3WIRE;
    device_config.queue_size = 4;
    ESP_RETURN_ON_ERROR(spi_bus_add_device(SPI2_HOST, &device_config, &s_spi_device),
                        "sticky_display", "add display to SPI2");

    seeed_epaper_panel_config_t panel_config = {};
    panel_config.spi_handle = s_spi_device;
    panel_config.pin_cs = static_cast<gpio_num_t>(PIN_EPD_CS);
    panel_config.pin_dc = static_cast<gpio_num_t>(PIN_EPD_DC);
    panel_config.pin_rst = static_cast<gpio_num_t>(PIN_EPD_RST);
    panel_config.pin_busy = static_cast<gpio_num_t>(PIN_EPD_BUSY);
    panel_config.pin_enable = GPIO_NUM_NC;
    // Use the official SSD-family probe defaults. The component selects the
    // final BUSY polarity and reset timing after detecting SSD1677/SSD2677.
    // A stuck busy line must not wedge the main task for half a minute: 8 s
    // is several times the slowest legitimate refresh (full ~2-3 s), and the
    // recovery path (promote to full + re-init) takes over right after.
    panel_config.busy_timeout_ms = 8000;
    panel_config.reset_low_ms = 20;
    panel_config.reset_high_ms = 10;
    panel_config.busy_level = 0;
    panel_config.busy_level_valid = true;
    panel_config.enable_level = 1;
    panel_config.enable_level_valid = true;
    panel_config.manual_cs = false;
    panel_config.mirror_x = true;
    ESP_RETURN_ON_ERROR(
        seeed_epaper_new_panel(SEEED_EPAPER_PANEL_SSD1677, &panel_config, &s_panel),
        "sticky_display", "create auto-detected SSD panel");

    seeed_epaper_panel_model_t detected_model;
    ESP_RETURN_ON_ERROR(seeed_epaper_panel_get_model(s_panel, &detected_model),
                        "sticky_display", "get detected panel model");
    s_model = detected_model;
    ESP_LOGI("sticky_display", "Detected e-paper controller: %s",
             detected_model == SEEED_EPAPER_PANEL_SSD2677 ? "SSD2677" : "SSD1677");

    s_framebuffer = static_cast<uint8_t *>(
        heap_caps_malloc(kFramebufferSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    s_rotated_framebuffer = static_cast<uint8_t *>(
        heap_caps_malloc(kFramebufferSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    s_gray4_framebuffer = static_cast<uint8_t *>(
        heap_caps_malloc(kPanelStrideGray4 * kPanelHeight,
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (s_framebuffer == nullptr || s_rotated_framebuffer == nullptr ||
        s_gray4_framebuffer == nullptr) {
        heap_caps_free(s_framebuffer);
        heap_caps_free(s_rotated_framebuffer);
        heap_caps_free(s_gray4_framebuffer);
        s_framebuffer = nullptr;
        s_rotated_framebuffer = nullptr;
        s_gray4_framebuffer = nullptr;
        return ESP_ERR_NO_MEM;
    }

    s_canvas = new (std::nothrow)
        Canvas(kStickyDisplayWidth, kStickyDisplayHeight, s_framebuffer, kFramebufferSize);
    if (s_canvas == nullptr) {
        heap_caps_free(s_framebuffer);
        heap_caps_free(s_rotated_framebuffer);
        s_framebuffer = nullptr;
        s_rotated_framebuffer = nullptr;
        return ESP_ERR_NO_MEM;
    }
    s_canvas->clear();
    // The SHT40 sensor driver is not wired up yet; the component's internal
    // temperature estimate drives the waveform in the meantime.
    ESP_LOGI("sticky_display", "Waveform temperature: controller internal fallback");
    return ESP_OK;
}

esp_err_t sticky_display_init()
{
    const esp_err_t result = initialize_display();
    if (result == ESP_OK) return ESP_OK;
    delete s_canvas;
    s_canvas = nullptr;
    heap_caps_free(s_framebuffer);
    heap_caps_free(s_rotated_framebuffer);
    heap_caps_free(s_gray4_framebuffer);
    s_framebuffer = nullptr;
    s_rotated_framebuffer = nullptr;
    s_gray4_framebuffer = nullptr;
    if (s_panel != nullptr) {
        seeed_epaper_panel_del(s_panel);
        s_panel = nullptr;
    }
    if (s_spi_device != nullptr) {
        spi_bus_remove_device(s_spi_device);
        s_spi_device = nullptr;
    }
    if (s_spi_bus_initialized) {
        spi_bus_free(SPI2_HOST);
        s_spi_bus_initialized = false;
    }
    return result;
}

Canvas *sticky_display_canvas()
{
    return s_canvas;
}

const char *sticky_display_last_refresh_mode()
{
    return s_last_refresh_mode;
}

esp_err_t sticky_display_refresh_gray4()
{
    if (s_panel == nullptr || s_canvas == nullptr ||
        s_gray4_framebuffer == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    // Stage the full four-level frame: the component splits the canvas's 2 bpp
    // data into the DTM1 (0x24) / DTM2 (0x26) RAM planes, then the Gray4 commit
    // drives every pixel from the plane pair through the panel's OTP 4-level
    // waveform (0xD7). Every refresh re-drives the whole panel, so nothing
    // accumulates between refreshes.
    transpose_canvas_to_panel_gray4(s_canvas->data(), s_gray4_framebuffer);

    const seeed_epaper_area_t full_screen = {
        0, 0, kPanelWidth, kPanelHeight,
    };
    ESP_LOGD("sticky_display", "Refresh: gray4 full (4-level)");
    const esp_err_t write_result = seeed_epaper_panel_write_bitmap_gray4(
        s_panel, &full_screen, s_gray4_framebuffer, kPanelStrideGray4);
    if (write_result != ESP_OK) {
        return finish_refresh(write_result, false);
    }
    return finish_refresh(seeed_epaper_panel_commit(
        s_panel, &full_screen, SEEED_EPAPER_REFRESH_GRAY4), false, true);
}

esp_err_t sticky_display_refresh()
{
    // Cycle (see the note at the top of this file): a 4-level Gray4 full drive
    // every kFullRefreshEvery-th update — the only slot where the panel shows
    // anti-aliasing — with fast monochrome DU partials in between. The first
    // refresh after boot is always a mono full: a partial only drives pixels
    // that differ from the previous plane, so it cannot clear whatever the
    // panel physically shows after power-on.
    if (s_boot_full_pending) {
        s_boot_full_pending = false;
        s_refreshes_since_full = 0;
        return sticky_display_refresh_monochrome();
    }
    if (++s_refreshes_since_full >= kFullRefreshEvery) {
        s_refreshes_since_full = 0;
        const esp_err_t gray4_result = sticky_display_refresh_gray4();
        if (gray4_result != ESP_OK) {
            return gray4_result;
        }
        ESP_LOGI("sticky_display", "Cycle slot: 4-level Gray4 full + settle partial");
        // Settle step: follow the 4-level drive with a silent monochrome DU
        // partial refresh of the same frame. The DU waveform rails every pixel
        // back toward hard black/white, wiping the intermediate charge the OTP
        // 4-level drive leaves in the pixel state, so the next batch of
        // partials starts from a clean B/W baseline (no gray smears).
        return sticky_display_refresh_partial();
    }
    return sticky_display_refresh_partial();
}

esp_err_t sticky_display_refresh_partial()
{
    if (s_refresh_failed || s_partial_refresh_count >= kPartialRefreshLimit) {
        ESP_LOGI("sticky_display", "Promote partial to full: recovery=%d count=%u",
                 s_refresh_failed, s_partial_refresh_count);
        return sticky_display_refresh_monochrome();
    }
    if (s_panel == nullptr || s_canvas == nullptr ||
        s_rotated_framebuffer == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    // Submit a complete monochrome comparison frame for either controller.
    // The official component handles the controller-specific previous/current
    // data format. Callers should change only the intended Canvas area.
    transpose_canvas_to_panel_mono(s_canvas->data(), s_rotated_framebuffer);

    const seeed_epaper_area_t full_screen = {
        0, 0, kPanelWidth, kPanelHeight,
    };
    ESP_LOGD("sticky_display", "Refresh: monochrome partial (%u/%u)",
             s_partial_refresh_count + 1U, kPartialRefreshLimit);
    return finish_refresh(seeed_epaper_panel_refresh_area(
        s_panel,
        &full_screen,
        s_rotated_framebuffer,
        kPanelStrideMono,
        SEEED_EPAPER_PIXEL_FORMAT_MONO1_MSB,
        SEEED_EPAPER_REFRESH_PARTIAL), true);
}

esp_err_t sticky_display_refresh_monochrome()
{
    if (s_panel == nullptr || s_canvas == nullptr ||
        s_rotated_framebuffer == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    transpose_canvas_to_panel_mono(s_canvas->data(), s_rotated_framebuffer);

    const seeed_epaper_area_t full_screen = {
        0, 0, kPanelWidth, kPanelHeight,
    };
    ESP_LOGD("sticky_display", "Refresh: monochrome full");
    return finish_refresh(seeed_epaper_panel_refresh_area(
        s_panel,
        &full_screen,
        s_rotated_framebuffer,
        kPanelStrideMono,
        SEEED_EPAPER_PIXEL_FORMAT_MONO1_MSB,
        SEEED_EPAPER_REFRESH_FULL), false);
}

esp_err_t sticky_display_clear()
{
    if (s_panel == nullptr || s_canvas == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    s_canvas->clear();
    return finish_refresh(seeed_epaper_panel_clear(
        s_panel, true, SEEED_EPAPER_REFRESH_FULL), false);
}

esp_err_t sticky_display_sleep()
{
    if (s_panel == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_RETURN_ON_ERROR(
        seeed_epaper_panel_sleep(s_panel),
        "sticky_display", "put panel to sleep");
    s_standby_pending = false;
    // Keep the panel rail enabled after its documented deep-sleep command,
    // as in the official firmware. Avoid an extra abrupt rail shutdown.
    return ESP_OK;
}

esp_err_t sticky_display_standby()
{
    if (s_panel == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_standby_pending) {
        return ESP_OK;
    }
    // The SSD1677 0x03 standby sequence times out on the tested board: once
    // the panel is asleep its BUSY line never reaches the ready state, so the
    // driver's busy wait blocks the caller for the full 8 s timeout. This runs
    // on the main loop's idle path, so it froze the app and dropped touch
    // events after every idle period. Omit this redundant app-level standby
    // job for SSD1677; the panel idles fine without it. (The periodic full in
    // the fast cycle is the 4-level Gray4 0xD7 drive, which re-drives the
    // whole panel every kFullRefreshEvery-th update.)
    if (s_model == SEEED_EPAPER_PANEL_SSD1677) {
        s_standby_pending = false;
        return ESP_OK;
    }
    const esp_err_t result = seeed_epaper_panel_standby(s_panel);
    // A failed idle transition must not block input again every second.
    // The next full refresh rebuilds the component's invalidated session.
    s_standby_pending = false;
    if (result == ESP_OK) {
        ESP_LOGD("sticky_display", "Display entered idle standby");
    } else {
        s_refresh_failed = true;
    }
    return result;
}
