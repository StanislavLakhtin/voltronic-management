#include "node.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>

#include "discovery.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "firmware.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mqtt_link.h"
#include "remote_console.h"
#include "settings.h"
#include "wifi.h"

static const char *TAG = "node";

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))
#define REPORT_STACK 4096

static const node_role_t *role;
static settings_t settings;

/*
 * The node's own link, all read from one JSON message on <base>/wifi. The key
 * names the entity and the JSON field at once.
 */
typedef struct {
    const char *key;
    const char *name;
    const char *unit;           /* NULL: text or a plain count */
    const char *device_class;   /* NULL: none */
    const char *state_class;    /* NULL: not kept as statistics */
} wifi_sensor_t;

static const wifi_sensor_t WIFI_SENSORS[] = {
    {"rssi",        "Wi-Fi signal",       "dBm", "signal_strength", "measurement"},
    {"loss",        "Packet loss",        "%",   NULL,              "measurement"},
    {"reply_ms",    "Gateway reply time", "ms",  "duration",        "measurement"},
    {"disconnects", "Wi-Fi disconnects",  NULL,  NULL,              "total_increasing"},
    {"ssid",        "Wi-Fi network",      NULL,  NULL,              NULL},
    {"bssid",       "Access point",       NULL,  NULL,              NULL},
    {"channel",     "Wi-Fi channel",      NULL,  NULL,              NULL},
    {"ip",          "IP address",         NULL,  NULL,              NULL},
    {"mac",         "MAC address",        NULL,  NULL,              NULL},
};

/* The node itself: carries the role's devices, reports its own link and firmware. */
static void announce(void)
{
    static discovery_payload_t p;   /* runs only in the MQTT client task, one at a time */
    const char *base = mqtt_link_base();
    p.len = 0;
    discovery_add(&p, "{\"device\":{\"identifiers\":[\"%s\"],\"name\":\"%s\",\"manufacturer\":\"%s\","
                      "\"model\":\"%s\",\"sw_version\":\"%s\"},",
                  settings.name, settings.name, CONFIG_NODE_BRAND, role->model, esp_app_get_description()->version);
    discovery_add(&p, "\"origin\":{\"name\":\"voltronic-node\"},");
    discovery_add(&p, "\"state_topic\":\"%s/wifi\",", base);
    discovery_add(&p, "\"availability\":[{\"topic\":\"%s/status\"}],", base);
    discovery_add(&p, "\"components\":{");
    for (size_t i = 0; i < COUNT(WIFI_SENSORS); i++) {
        const wifi_sensor_t *s = &WIFI_SENSORS[i];
        discovery_add(&p, "%s\"%s\":{\"platform\":\"sensor\",\"unique_id\":\"%s_%s\",\"name\":\"%s\","
                          "\"value_template\":\"{{ value_json.%s }}\",\"entity_category\":\"diagnostic\"",
                      i == 0 ? "" : ",", s->key, settings.name, s->key, s->name, s->key);
        if (s->unit != NULL) {
            discovery_add(&p, ",\"unit_of_measurement\":\"%s\"", s->unit);
        }
        if (s->device_class != NULL) {
            discovery_add(&p, ",\"device_class\":\"%s\"", s->device_class);
        }
        if (s->state_class != NULL) {
            discovery_add(&p, ",\"state_class\":\"%s\"", s->state_class);
        }
        discovery_add(&p, "}");
    }
    /* Firmware: the node reports its version, the server the newest one for this role, see firmware.h. */
    discovery_add(&p, ",\"firmware\":{\"platform\":\"update\",\"unique_id\":\"%s_firmware\",\"name\":\"Firmware\","
                      "\"device_class\":\"firmware\",\"state_topic\":\"%s/firmware\","
                      "\"latest_version_topic\":\"%s/firmware/%s/version\","
                      "\"command_topic\":\"%s/firmware/install\",\"payload_install\":\"install\"}",
                  settings.name, base, CONFIG_NODE_MQTT_TOPIC_PREFIX, role->name, base);
    discovery_add(&p, "}}");
    discovery_publish(settings.name, "node", &p);
}

static void on_connect(void)
{
    firmware_on_connect(role->name);
    announce();
    if (role->on_connect != NULL) {
        role->on_connect(settings.name);
    }
}

static void on_message(const char *topic, const char *payload)
{
    if (!firmware_on_message(topic, payload) && role->on_message != NULL) {
        role->on_message(topic, payload);
    }
}

/* Copies text into a JSON string body, putting '?' for what would need escaping. */
static void json_safe(char *out, size_t size, const char *in)
{
    size_t i = 0;
    for (; in[i] != '\0' && i + 1 < size; i++) {
        bool plain = (unsigned char)in[i] >= 0x20 && in[i] != '"' && in[i] != '\\';
        out[i] = plain ? in[i] : '?';
    }
    out[i] = '\0';
}

/* The node's own link, one JSON message per period; null where nothing was measured. */
static void publish_wifi(void)
{
    wifi_report_t r;
    if (!wifi_report(&r)) {
        printf("wifi     !! not connected\n");
        return;
    }
    char loss[8] = "null";
    char reply_ms[12] = "null";
    if (r.pings > 0) {
        snprintf(loss, sizeof loss, "%" PRIu32, 100 * (r.pings - r.replies) / r.pings);
    }
    if (r.replies > 0) {
        snprintf(reply_ms, sizeof reply_ms, "%" PRIu32, r.reply_ms_sum / r.replies);
    }
    char ssid[sizeof r.ssid];
    json_safe(ssid, sizeof ssid, r.ssid);

    char text[320];
    snprintf(text, sizeof text,
             "{\"rssi\":%d,\"loss\":%s,\"reply_ms\":%s,\"disconnects\":%" PRIu32 ","
             "\"ssid\":\"%s\",\"bssid\":\"" MACSTR "\",\"channel\":%u,"
             "\"ip\":\"" IPSTR "\",\"mac\":\"" MACSTR "\"}",
             r.rssi, loss, reply_ms, r.disconnects, ssid, MAC2STR(r.bssid), r.channel,
             IP2STR(&r.ip), MAC2STR(r.mac));
    printf("wifi     -> %s\n", text);
    mqtt_link_publish("wifi", text);
}

/* First report one period after start, when Wi-Fi has had time to join. */
static void report_link(void *arg)
{
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        if (xTaskDelayUntil(&wake, pdMS_TO_TICKS(CONFIG_NODE_REPORT_PERIOD_S * 1000)) == pdFALSE) {
            wake = xTaskGetTickCount();
        }
        publish_wifi();
    }
}

void node_begin(const node_role_t *node_role)
{
    role = node_role;
    remote_console_start();
    firmware_start();
}

esp_err_t node_connect(void)
{
    esp_err_t err = settings_load(&settings);
    if (err == ESP_OK) {
        err = wifi_start(&settings);
    }
    if (err == ESP_OK) {
        err = mqtt_link_start(&settings, on_connect, on_message);
    }
    if (err != ESP_OK) {
        return err;
    }
    if (xTaskCreate(report_link, "node report", REPORT_STACK, NULL, 1, NULL) != pdPASS) {
        ESP_LOGE(TAG, "the link is not reported: no memory for its task");
    }
    return ESP_OK;
}

const char *node_name(void)
{
    return settings.name;
}
