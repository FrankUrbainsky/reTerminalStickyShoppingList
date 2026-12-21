#include "battery.h"

#include "board.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

namespace {

constexpr char kTag[] = "battery";
// 7-bit address without the R/W bit (the IDF driver takes the raw address).
constexpr uint16_t kGaugeAddress = 0x55;
// COMMAND_STATE_OF_CHARGE in the gauge's register map; a plain read word,
// LSB first, no unsealing required.
constexpr uint8_t kRegStateOfCharge = 0x2C;
constexpr int kI2cTimeoutMs = 50;

i2c_master_dev_handle_t s_gauge = nullptr;

esp_err_t ensure_gauge()
{
    if (s_gauge != nullptr) {
        return ESP_OK;
    }
    i2c_device_config_t dev_config = {};
    dev_config.device_address = kGaugeAddress;
    // The driver rejects a zero/invalid SCL frequency outright (IDF >= 5.4);
    // 100 kHz standard mode is plenty for a once-a-day SOC read.
    dev_config.scl_speed_hz = 100000;
    const esp_err_t result =
        i2c_master_bus_add_device(board_sensor_i2c_bus(), &dev_config, &s_gauge);
    if (result != ESP_OK) {
        ESP_LOGW(kTag, "BQ27220 add failed: %s", esp_err_to_name(result));
        return result;
    }
    ESP_LOGI(kTag, "BQ27220 fuel gauge attached (0x%02x)", kGaugeAddress);
    return ESP_OK;
}

}  // namespace

esp_err_t battery_state_of_charge(int *percent)
{
    if (percent == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t attach = ensure_gauge();
    if (attach != ESP_OK) {
        return attach;
    }

    const uint8_t reg = kRegStateOfCharge;
    uint8_t raw[2] = {};
    const esp_err_t result =
        i2c_master_transmit_receive(s_gauge, &reg, sizeof(reg), raw,
                                    sizeof(raw), kI2cTimeoutMs);
    if (result != ESP_OK) {
        ESP_LOGW(kTag, "SOC read failed: %s", esp_err_to_name(result));
        return result;
    }

    int soc = raw[0] | (static_cast<int>(raw[1]) << 8);
    if (soc < 0) {
        soc = 0;
    } else if (soc > 100) {
        soc = 100;
    }
    *percent = soc;
    return ESP_OK;
}