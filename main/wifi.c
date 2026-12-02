#include "wifi.h"

#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "ping/ping_sock.h"

static const char *TAG = "wifi";

#define PING_INTERVAL_MS 1000

static esp_netif_t *netif;
static esp_ping_handle_t ping;
static bool joined;   /* event task only */

/* Written by the event and ping tasks, read by the poller. */
static portMUX_TYPE counts_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t disconnects, pings, replies, reply_ms_sum;

/* Parses "aa:bb:cc:dd:ee:ff"; refuses multicast addresses, which a station cannot use. */
static bool parse_mac(const char *text, uint8_t mac[6])
{
    char tail;
    int n = sscanf(text, "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx%c",
                   &mac[0], &mac[1], &mac[2], &mac[3], &mac[4], &mac[5], &tail);
    return n == 6 && !(mac[0] & 0x01);
}

static void count_ping(esp_ping_handle_t handle, bool replied)
{
    uint32_t ms = 0;
    if (replied) {
        esp_ping_get_profile(handle, ESP_PING_PROF_TIMEGAP, &ms, sizeof ms);
    }
    taskENTER_CRITICAL(&counts_lock);
    pings++;
    replies += replied;
    reply_ms_sum += ms;
    taskEXIT_CRITICAL(&counts_lock);
}

static void on_reply(esp_ping_handle_t handle, void *arg)
{
    count_ping(handle, true);
}

static void on_timeout(esp_ping_handle_t handle, void *arg)
{
    count_ping(handle, false);
}

/* Once, at the first address: the node never leaves the network it was built for. */
static void start_pinging(const esp_ip4_addr_t *gateway)
{
    if (ping != NULL) {
        return;
    }
    esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
    config.count = ESP_PING_COUNT_INFINITE;
    config.interval_ms = PING_INTERVAL_MS;
    config.data_size = 32;
    config.target_addr.type = IPADDR_TYPE_V4;
    config.target_addr.u_addr.ip4.addr = gateway->addr;
    const esp_ping_callbacks_t callbacks = {.on_ping_success = on_reply, .on_ping_timeout = on_timeout};
    if (esp_ping_new_session(&config, &callbacks, &ping) != ESP_OK || esp_ping_start(ping) != ESP_OK) {
        ESP_LOGW(TAG, "cannot ping the gateway, packet loss stays unknown");
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        joined = true;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = data;
        ESP_LOGW(TAG, "disconnected, reason %d, rejoining", event->reason);
        taskENTER_CRITICAL(&counts_lock);
        disconnects += joined;   /* a lost link, not one more failed attempt to join */
        taskEXIT_CRITICAL(&counts_lock);
        joined = false;
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = data;
        ESP_LOGI(TAG, "got address " IPSTR, IP2STR(&event->ip_info.ip));
        start_pinging(&event->ip_info.gw);
    }
}

esp_err_t wifi_start(const settings_t *settings)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(netif, settings->name);

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));   /* the node's settings are the only source */
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));

    /* A refused address must not take a remote node off the network: it keeps
     * the board's own address then, and stays reachable for logs and updates. */
    uint8_t mac[6];
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    if (settings->wifi_mac[0] != '\0') {
        uint8_t wanted[6];
        esp_err_t err = parse_mac(settings->wifi_mac, wanted)
                      ? esp_wifi_set_mac(WIFI_IF_STA, wanted) : ESP_ERR_INVALID_ARG;
        if (err == ESP_OK) {
            memcpy(mac, wanted, sizeof mac);
        } else {
            ESP_LOGE(TAG, "MAC \"%s\" refused (%s), keeping the board's own " MACSTR,
                     settings->wifi_mac, esp_err_to_name(err), MAC2STR(mac));
        }
    }
    ESP_LOGI(TAG, "station MAC " MACSTR ", joining \"%s\"", MAC2STR(mac), settings->wifi_ssid);

    wifi_config_t config = {0};
    strlcpy((char *)config.sta.ssid, settings->wifi_ssid, sizeof config.sta.ssid);
    strlcpy((char *)config.sta.password, settings->wifi_password, sizeof config.sta.password);
    config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;    /* the hotel has several access points */
    config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
    return esp_wifi_start();
}

bool wifi_report(wifi_report_t *report)
{
    wifi_ap_record_t ap;
    esp_netif_ip_info_t ip;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK || esp_netif_get_ip_info(netif, &ip) != ESP_OK) {
        return false;
    }
    *report = (wifi_report_t){.channel = ap.primary, .rssi = ap.rssi, .ip = ip.ip};
    strlcpy(report->ssid, (const char *)ap.ssid, sizeof report->ssid);
    memcpy(report->bssid, ap.bssid, sizeof report->bssid);
    esp_wifi_get_mac(WIFI_IF_STA, report->mac);

    taskENTER_CRITICAL(&counts_lock);
    report->disconnects = disconnects;
    report->pings = pings;
    report->replies = replies;
    report->reply_ms_sum = reply_ms_sum;
    pings = replies = reply_ms_sum = 0;
    taskEXIT_CRITICAL(&counts_lock);
    return true;
}
