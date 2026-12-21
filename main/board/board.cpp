#include "board.h"

#include "battery.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pin_config.h"

namespace {

constexpr char kTag[] = "board";

i2c_master_bus_handle_t s_sensor_i2c_bus = nullptr;

}  // namespace

esp_err_t board_init()
{
    // esp_sleep_get_wakeup_causes() returns a bitmask. On a cold boot it sets
    // BIT(ESP_SLEEP_WAKEUP_UNDEFINED) (bit 0), so "woke from deep sleep" means
    // some cause bit *other than* that placeholder is set.
    const uint32_t wakeup_causes = esp_sleep_get_wakeup_causes();
    const bool woke_from_deep_sleep =
        (wakeup_causes & ~static_cast<uint32_t>(BIT(ESP_SLEEP_WAKEUP_UNDEFINED))) != 0;

    if (woke_from_deep_sleep) {
        ESP_LOGI(kTag, "Woke from deep sleep (causes 0x%08lx)",
                 static_cast<unsigned long>(wakeup_causes));
        // POWER_HOLD and POWER_LOCK were retained across deep sleep. Preload
        // both output levels before releasing the holds so the board never
        // briefly drops its own power latch.
        gpio_set_direction(static_cast<gpio_num_t>(PIN_POWER_HOLD),
                           GPIO_MODE_OUTPUT);
        gpio_set_level(static_cast<gpio_num_t>(PIN_POWER_HOLD), 1);
        gpio_set_direction(static_cast<gpio_num_t>(PIN_POWER_LOCK),
                           GPIO_MODE_OUTPUT);
        gpio_set_level(static_cast<gpio_num_t>(PIN_POWER_LOCK), 1);
    }

    gpio_deep_sleep_hold_dis();
    constexpr gpio_num_t kPossiblyHeldPins[] = {
        static_cast<gpio_num_t>(PIN_POWER_HOLD),
        static_cast<gpio_num_t>(PIN_POWER_LOCK),
        static_cast<gpio_num_t>(PIN_POWER_BTN),
        static_cast<gpio_num_t>(PIN_EPD_EN),
        static_cast<gpio_num_t>(PIN_TOUCH_EN),
        static_cast<gpio_num_t>(PIN_TOUCH_RST),
        static_cast<gpio_num_t>(PIN_MIC_EN),
        static_cast<gpio_num_t>(PIN_BUZZER),
    };
    for (gpio_num_t pin : kPossiblyHeldPins) {
        gpio_hold_dis(pin);
    }

    // Hold the board power first, then allow the rails to settle before
    // configuring buses and peripherals.
    gpio_config_t power_config = {};
    power_config.pin_bit_mask =
        (1ULL << PIN_POWER_HOLD) | (1ULL << PIN_POWER_LOCK);
    power_config.mode = GPIO_MODE_OUTPUT;
    power_config.pull_up_en = GPIO_PULLUP_DISABLE;
    power_config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    power_config.intr_type = GPIO_INTR_DISABLE;

    esp_err_t result = gpio_config(&power_config);
    if (result != ESP_OK) {
        return result;
    }

    result = gpio_set_level(static_cast<gpio_num_t>(PIN_POWER_HOLD), 1);
    if (result != ESP_OK) {
        return result;
    }
    result = gpio_set_level(static_cast<gpio_num_t>(PIN_POWER_LOCK), 1);
    if (result != ESP_OK) {
        return result;
    }
    vTaskDelay(pdMS_TO_TICKS(100));

    result = gpio_install_isr_service(0);
    if (result != ESP_OK && result != ESP_ERR_INVALID_STATE) {
        return result;
    }

    // The sensor bus (I2C1) hosts SHT40/PCF8563/BQ27220. The touch panel
    // has its own I2C0 bus created by sticky_touch_init().
    i2c_master_bus_config_t sensor_bus_config = {};
    sensor_bus_config.i2c_port = I2C_NUM_1;
    sensor_bus_config.sda_io_num = static_cast<gpio_num_t>(PIN_SENSOR_SDA);
    sensor_bus_config.scl_io_num = static_cast<gpio_num_t>(PIN_SENSOR_SCL);
    sensor_bus_config.clk_source = I2C_CLK_SRC_DEFAULT;
    sensor_bus_config.glitch_ignore_cnt = 7;
    sensor_bus_config.flags.enable_internal_pullup = 1;
    result = i2c_new_master_bus(&sensor_bus_config, &s_sensor_i2c_bus);
    if (result != ESP_OK) {
        return result;
    }

    vTaskDelay(pdMS_TO_TICKS(100));
    return ESP_OK;
}

i2c_master_bus_handle_t board_sensor_i2c_bus()
{
    return s_sensor_i2c_bus;
}

esp_err_t board_enter_deep_sleep()
{
    // Hold every pad state across deep sleep: POWER_HOLD/POWER_LOCK must stay
    // asserted or the board drops its own power latch, and GPIO4's pull-up
    // keeps the wake input defined while the power button is not pressed.
    gpio_deep_sleep_hold_en();
    const esp_err_t result = esp_sleep_enable_ext1_wakeup(
        (1ULL << PIN_POWER_BTN), ESP_EXT1_WAKEUP_ANY_LOW);
    if (result != ESP_OK) {
        return result;
    }
    // Wake once per day on our own to check the BQ27220 state of charge;
    // main.cpp distinguishes the timer wake (battery check, back to sleep)
    // from the EXT1 power-button wake (normal boot).
    if (esp_sleep_enable_timer_wakeup(kBatteryCheckIntervalUs) != ESP_OK) {
        ESP_LOGW(kTag, "timer wake setup failed; no daily battery check");
    }
    ESP_LOGI(kTag, "Entering deep sleep; wake: power button (GPIO %d) + 24h timer",
             PIN_POWER_BTN);
    esp_deep_sleep_start();
    return ESP_ERR_INVALID_STATE;  // unreachable on success
}