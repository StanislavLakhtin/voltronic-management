#include "node.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "discovery.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "firmware.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link_health.h"
#include "mqtt_link.h"
#include "remote_console.h"
#include "settings.h"
#include "wifi.h"

static const char *TAG = "node";

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))
#define REPORT_STACK 4096

#define RESCUE_MINUTES 30

static const node_role_t *role;
static settings_t settings;

/*
 * What a software restart keeps: the count of quick drops and the order to
 * start in rescue. RTC memory survives esp_restart but not a power cut. The
 * key is made of the firmware's own hash, so a new firmware starts clean: an
 * update is the way out of rescue.
 */
typedef struct {
    uint32_t key;
    link_health_t health;
    bool rescue_next;
} kept_t;

static RTC_NOINIT_ATTR kept_t kept;
static bool rescue;   /* this run is a rescue */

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
    const char *value;          /* NULL: value_json.<key> */
} wifi_sensor_t;

/*
 * The node has no clock, only the time since it started; Home Assistant has the
 * clock. Together they give the moment of start, to the minute, so the state
 * does not change with every report: Home Assistant shows it as "2 hours ago".
 */
#define STARTED "((((as_timestamp(now()) - value_json.uptime_s) / 60) | round(0) | int) * 60) | timestamp_local"

static const wifi_sensor_t WIFI_SENSORS[] = {
    {"rssi",        "Wi-Fi signal",       "dBm", "signal_strength", "measurement", NULL},
    {"loss",        "Packet loss",        "%",   NULL,              "measurement", NULL},
    {"reply_ms",    "Gateway reply time", "ms",  "duration",        "measurement", NULL},
    {"disconnects", "Wi-Fi disconnects",  NULL,  NULL,              "total_increasing", NULL},
    {"ssid",        "Wi-Fi network",      NULL,  NULL,              NULL, NULL},
    {"bssid",       "Access point",       NULL,  NULL,              NULL, NULL},
    {"channel",     "Wi-Fi channel",      NULL,  NULL,              NULL, NULL},
    {"ip",          "IP address",         NULL,  NULL,              NULL, NULL},
    {"mac",         "MAC address",        NULL,  NULL,              NULL, NULL},
    {"started",     "Started",            NULL,  "timestamp",       NULL, STARTED},
    {"reset",       "Start reason",       NULL,  NULL,              NULL, NULL},
};

/* Why the node last started: a power cut and a brownout look different from a restart. */
static const char *start_reason(void)
{
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON:   return "power on";
        case ESP_RST_BROWNOUT:  return "brownout";
        case ESP_RST_SW:        return "restart";
        case ESP_RST_PANIC:     return "crash";
        case ESP_RST_INT_WDT:
        case ESP_RST_TASK_WDT:
        case ESP_RST_WDT:       return "watchdog";
        case ESP_RST_EXT:       return "reset pin";
        case ESP_RST_DEEPSLEEP: return "deep sleep";
        default:                return "unknown";
    }
}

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
                          "\"value_template\":\"{{ %s%s }}\",\"entity_category\":\"diagnostic\"",
                      i == 0 ? "" : ",", s->key, settings.name, s->key, s->name,
                      s->value != NULL ? "" : "value_json.", s->value != NULL ? s->value : s->key);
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
    if (rescue) {
        ESP_LOGW(TAG, "rescue: connected, waiting for an update; nothing else is sent");
        return;
    }
    announce();
    if (role->on_connect != NULL) {
        role->on_connect(settings.name);
    }
}

static void on_drop(int64_t held_us)
{
    if (rescue) {
        return;   /* rescue is already the answer; it ends by itself */
    }
    bool restart = link_health_dropped(&kept.health, held_us);
    if (kept.health.quick_drops > 0) {
        ESP_LOGW(TAG, "dropped within %lld s of connecting, %u of %d in a row before rescue",
                 LINK_QUICK_US / 1000000, kept.health.quick_drops, LINK_RESCUE_AFTER);
    }
    if (restart) {
        ESP_LOGE(TAG, "the broker keeps dropping the node: restarting into rescue");
        kept.rescue_next = true;
        vTaskDelay(pdMS_TO_TICKS(500));   /* let the console show it */
        esp_restart();
    }
}

/*
 * A link held in rescue says nothing of the firmware: rescue sends next to
 * nothing. It never confirms one on trial; nor can it meet one, since the
 * restart into rescue makes the bootloader take back the previous firmware.
 */
static void on_held(void)
{
    link_health_held(&kept.health);
    if (!rescue) {
        firmware_link_held();
    }
}

static void rescue_over(void *arg)
{
    ESP_LOGW(TAG, "rescue: %d minutes without an update, restarting as usual", RESCUE_MINUTES);
    esp_restart();
}

/* Reads what the last run left; this run is a rescue if it was ordered. */
static void keep_start(void)
{
    const uint8_t *sha = esp_app_get_description()->app_elf_sha256;
    uint32_t key = 0x52455343;   /* "RESC" */
    for (size_t i = 0; i < sizeof esp_app_get_description()->app_elf_sha256; i++) {
        key = key * 31 + sha[i];
    }
    if (kept.key != key) {   /* a power cut or another firmware: nothing kept */
        memset(&kept, 0, sizeof kept);
        kept.key = key;
    }
    rescue = kept.rescue_next;
    kept.rescue_next = false;   /* one run of rescue per order */
    if (!rescue) {
        return;
    }
    kept.health = (link_health_t){0};
    mqtt_link_hush();
    ESP_LOGW(TAG, "rescue: the broker dropped the node %d times in a row; for %d minutes, or until an update, "
                  "only the firmware state is sent", LINK_RESCUE_AFTER, RESCUE_MINUTES);
    esp_timer_handle_t timer;
    const esp_timer_create_args_t args = {.callback = rescue_over, .name = "rescue"};
    if (esp_timer_create(&args, &timer) == ESP_OK) {
        esp_timer_start_once(timer, (uint64_t)RESCUE_MINUTES * 60 * 1000000);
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

    char text[384];
    snprintf(text, sizeof text,
             "{\"rssi\":%d,\"loss\":%s,\"reply_ms\":%s,\"disconnects\":%" PRIu32 ","
             "\"ssid\":\"%s\",\"bssid\":\"" MACSTR "\",\"channel\":%u,"
             "\"ip\":\"" IPSTR "\",\"mac\":\"" MACSTR "\",\"uptime_s\":%lld,\"reset\":\"%s\"}",
             r.rssi, loss, reply_ms, r.disconnects, ssid, MAC2STR(r.bssid), r.channel,
             IP2STR(&r.ip), MAC2STR(r.mac), esp_timer_get_time() / 1000000, start_reason());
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
    keep_start();
}

esp_err_t node_connect(void)
{
    esp_err_t err = settings_load(&settings);
    if (err == ESP_OK) {
        err = wifi_start(&settings);
    }
    if (err == ESP_OK) {
        const mqtt_link_events_t events = {
            .on_connect = on_connect, .on_message = on_message, .on_drop = on_drop, .on_held = on_held,
        };
        err = mqtt_link_start(&settings, &events);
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
