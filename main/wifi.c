#include "wifi.h"

#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

static const char *TAG = "wifi";

/* Parses "aa:bb:cc:dd:ee:ff"; refuses multicast addresses, which a station cannot use. */
static bool parse_mac(const char *text, uint8_t mac[6])
{
    char tail;
    int n = sscanf(text, "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx%c",
                   &mac[0], &mac[1], &mac[2], &mac[3], &mac[4], &mac[5], &tail);
    return n == 6 && !(mac[0] & 0x01);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = data;
        ESP_LOGW(TAG, "disconnected, reason %d, rejoining", event->reason);
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = data;
        ESP_LOGI(TAG, "got address " IPSTR, IP2STR(&event->ip_info.ip));
    }
}

esp_err_t wifi_start(const char *host_name)
{
    if (strlen(CONFIG_NODE_WIFI_SSID) == 0) {
        ESP_LOGE(TAG, "no network name in menuconfig");
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(netif, host_name);

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));   /* menuconfig is the only source */
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    uint8_t mac[6];
    if (strlen(CONFIG_NODE_WIFI_MAC) == 0) {
        esp_wifi_get_mac(WIFI_IF_STA, mac);
    } else if (!parse_mac(CONFIG_NODE_WIFI_MAC, mac) || esp_wifi_set_mac(WIFI_IF_STA, mac) != ESP_OK) {
        ESP_LOGE(TAG, "MAC \"%s\" is not a valid unicast address", CONFIG_NODE_WIFI_MAC);
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGI(TAG, "station MAC " MACSTR ", joining \"%s\"", MAC2STR(mac), CONFIG_NODE_WIFI_SSID);

    wifi_config_t config = {0};
    strlcpy((char *)config.sta.ssid, CONFIG_NODE_WIFI_SSID, sizeof config.sta.ssid);
    strlcpy((char *)config.sta.password, CONFIG_NODE_WIFI_PASSWORD, sizeof config.sta.password);
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;    /* the hotel has several access points */
    config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    return esp_wifi_start();
}

bool wifi_rssi(int *rssi)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) {
        return false;
    }
    *rssi = ap.rssi;
    return true;
}
