#include "wifi.h"

#include <cstring>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "config.h"

namespace {
constexpr char kTag[] = "wifi_app";

// Set by the event handler when DHCP assigns a lease.
static volatile bool s_got_ip = false;

// Log every WiFi/IP event with full detail — ground truth for connectivity.
void event_handler(void* arg, esp_event_base_t base, int32_t event_id, void* event_data)
{
    if (base == WIFI_EVENT) {
        switch (event_id) {
        case WIFI_EVENT_STA_START:
            ESP_LOGI(kTag, "event: STA_START");
            // ESP-IDF v6.1: the driver does not auto-connect after
            // esp_wifi_start(); the app must request the connection
            // (the official station example does the same here).
            esp_wifi_connect();
            break;
        case WIFI_EVENT_STA_CONNECTED: {
            auto* e = static_cast<wifi_event_sta_connected_t*>(event_data);
            ESP_LOGI(kTag, "event: STA_CONNECTED ssid='%s' chan=%u auth=%d bssid=" MACSTR,
                     e->ssid, e->channel, e->authmode, MAC2STR(e->bssid));
            break;
        }
        case WIFI_EVENT_STA_DISCONNECTED: {
            auto* e = static_cast<wifi_event_sta_disconnected_t*>(event_data);
            ESP_LOGW(kTag, "event: STA_DISCONNECTED reason=%u rssi=%d ssid='%s'",
                     e->reason, e->rssi, e->ssid);
            // Unattended device: keep retrying. The driver paces attempts
            // internally; a short guard prevents tight loops.
            static TickType_t last_attempt = 0;
            TickType_t now = xTaskGetTickCount();
            if (now - last_attempt >= pdMS_TO_TICKS(1000)) {
                last_attempt = now;
                esp_wifi_connect();
            }
            break;
        }
        case WIFI_EVENT_STA_AUTHMODE_CHANGE: {
            auto* e = static_cast<wifi_event_sta_authmode_change_t*>(event_data);
            ESP_LOGW(kTag, "event: AUTHMODE_CHANGE %d -> %d", e->old_mode, e->new_mode);
            break;
        }
        case WIFI_EVENT_SCAN_DONE: {
            auto* e = static_cast<wifi_event_sta_scan_done_t*>(event_data);
            ESP_LOGI(kTag, "event: SCAN_DONE status=%d number=%u", e->status, e->number);
            break;
        }
        default:
            ESP_LOGI(kTag, "event: wifi event %ld", (long)event_id);
            break;
        }
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        s_got_ip = true;
        auto* e = static_cast<ip_event_got_ip_t*>(event_data);
        ESP_LOGI(kTag, "event: GOT_IP " IPSTR " gw=" IPSTR " mask=" IPSTR,
                 IP2STR(&e->ip_info.ip), IP2STR(&e->ip_info.gw), IP2STR(&e->ip_info.netmask));
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_LOST_IP) {
        ESP_LOGW(kTag, "event: LOST_IP");
    } else {
        ESP_LOGI(kTag, "event: base='%s' id=%ld", base, (long)event_id);
    }
}
}  // namespace

bool wifi_wait_for_ip(uint32_t timeout_ms)
{
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    while (!s_got_ip) {
        if (xTaskGetTickCount() >= deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return true;
}

esp_err_t wifi_connect()
{
    const char *ssid = WIFI_SSID_MACRO;
    const char *password = WIFI_PASSWORD_MACRO;
    bool associated = false;

    if (ssid[0] == '\0') {
        ESP_LOGW(kTag, "No WiFi credentials configured; continuing offline");
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    // esp_netif_create_default_wifi_sta() registers default WiFi event
    // handlers, which require the default event loop to exist first.
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    // Log every WiFi/IP event with full detail.
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                         &event_handler, nullptr, nullptr);
    esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID,
                                         &event_handler, nullptr, nullptr);

    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        return err;
    }

    wifi_config_t wifi_config = {};
    std::strncpy(reinterpret_cast<char *>(wifi_config.sta.ssid),
                 ssid, sizeof(wifi_config.sta.ssid) - 1);
    std::strncpy(reinterpret_cast<char *>(wifi_config.sta.password),
                 password, sizeof(wifi_config.sta.password) - 1);
    // Accept WPA2 and stronger; the target AP negotiates WPA3-SAE H2E.
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        goto cleanup;
    }
    err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (err != ESP_OK) {
        goto cleanup;
    }

    ESP_LOGI(kTag, "Connecting to WiFi SSID '%s'", ssid);
    err = esp_wifi_start();
    if (err != ESP_OK) {
        goto cleanup;
    }

    // esp_wifi_start() is asynchronous; the STA_START handler calls
    // esp_wifi_connect(). Wait for the station to associate.
    for (int attempt = 0; attempt < 30; ++attempt) {
        wifi_ap_record_t ap_info = {};
        if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
            associated = true;
            ESP_LOGI(kTag, "Associated: chan=%d rssi=%d",
                     ap_info.primary, ap_info.rssi);
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    if (associated) {
        ESP_LOGI(kTag, "WiFi connected");
    } else {
        ESP_LOGW(kTag, "Not associated after 15 s; running offline");
    }
    return ESP_OK;

cleanup:
    ESP_LOGW(kTag, "WiFi connection failed: %s", esp_err_to_name(err));
    return err;
}
