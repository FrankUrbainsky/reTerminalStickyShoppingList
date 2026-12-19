#pragma once

// GPIO map for the Seeed reTerminal Sticky (ESP32-S3).
// Kept in sync with the official OSHW-reTerminal-Sticky example.

// Power
#define PIN_POWER_BTN       4
#define PIN_POWER_HOLD      45
#define PIN_POWER_LOCK      46
#define PIN_EXTERNAL_POWER  9

// I2C1 - Sensor bus
#define PIN_SENSOR_SCL      0
#define PIN_SENSOR_SDA      1

// Buttons
#define PIN_BTN_UP          5
#define PIN_BTN_DOWN        6
#define PIN_BTN_OK          PIN_POWER_BTN

// Buzzer
#define PIN_BUZZER          48

// I2C0 - Touch panel (GT911)
#define PIN_TOUCH_SCL       2
#define PIN_TOUCH_SDA       3
#define PIN_TOUCH_EN        42
#define PIN_TOUCH_INT       21
#define PIN_TOUCH_RST       41

// E-paper SSD1677 / SSD2677 (SPI)
#define PIN_EPD_MOSI        14
#define PIN_EPD_CLK         13
#define PIN_EPD_MISO        12
#define PIN_EPD_CS          15
#define PIN_EPD_DC          16
#define PIN_EPD_RST         17
#define PIN_EPD_BUSY        18
#define PIN_EPD_EN          47

// PDM microphone
#define PIN_MIC_CLK         19
#define PIN_MIC_DATA        20
#define PIN_MIC_EN          38
