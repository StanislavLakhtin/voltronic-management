#include "ha_discovery.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "mqtt_link.h"

static const char *TAG = "discovery";

#define DISCOVERY_PREFIX "homeassistant"
#define PAYLOAD_MAX 8192

/*
 * QPIGS reply fields, counted from 0 after splitting on spaces. Example from
 * the GD11048MHB:
 *   000.0 00.0 229.8 49.9 0459 0456 004 360 51.90 000 051 0050 00.0 053.1
 *   00.00 00012 00010000 00 00 00000 010
 * Field 0 and 1 (grid voltage and frequency) are left out: the grid never
 * reaches the inverter input here, they are always zero.
 */
typedef struct {
    const char *key;            /* entity identifier inside the device */
    const char *name;
    uint8_t field;
    const char *unit;
    const char *device_class;   /* NULL: a plain number */
    uint8_t precision;          /* digits after the point Home Assistant shows */
} qpigs_sensor_t;

static const qpigs_sensor_t QPIGS_SENSORS[] = {
    {"output_voltage",            "Output voltage",            2,  "V",   "voltage",        1},
    {"output_frequency",          "Output frequency",          3,  "Hz",  "frequency",      1},
    {"output_apparent_power",     "Output apparent power",     4,  "VA",  "apparent_power", 0},
    {"output_power",              "Output power",              5,  "W",   "power",          0},
    {"output_load",               "Output load",               6,  "%",   NULL,             0},
    {"battery_voltage",           "Battery voltage",           8,  "V",   "voltage",        2},
    {"battery_charge_current",    "Battery charge current",    9,  "A",   "current",        0},
    {"battery_charge",            "Battery charge",            10, "%",   "battery",        0},
    {"heat_sink_temperature",     "Heat sink temperature",     11, "°C",  "temperature",    0},
    {"solar_current",             "Solar current",             12, "A",   "current",        1},
    {"solar_voltage",             "Solar voltage",             13, "V",   "voltage",        1},
    {"battery_discharge_current", "Battery discharge current", 15, "A",   "current",        0},
    {"solar_power",               "Solar power",               19, "W",   "power",          0},
};

/*
 * QPIWS answers a string of '0' and '1', one character per warning, bit 0
 * first. NULL marks a bit that tells nothing here: reserved by the protocol,
 * or always on at this plant, where it would only hide real warnings.
 * Bits 30 and 31 are reserved and left out.
 */
static const char *const QPIWS_WARNINGS[] = {
    NULL,   /* 0: on at night on the GD11048MHB, probably no solar input; not confirmed */
    "Inverter fault",
    "Bus voltage high",
    "Bus voltage low",
    "Bus soft start failed",
    NULL,   /* 5: line fail, always on: the grid never reaches the inverter input */
    "Output short circuit",
    "Output voltage low",
    "Output voltage high",
    "Over temperature",
    "Fan locked",
    "Battery voltage high",
    "Battery low",
    NULL,   /* 13: reserved */
    "Battery under shutdown",
    NULL,   /* 15: reserved */
    "Overload",
    "Memory fault",
    "Inverter over current",
    "Inverter soft start failed",
    "Self test failed",
    "Output DC voltage high",
    "Battery disconnected",
    "Current sensor failed",
    "Battery short circuit",
    "Power limit",
    "Solar voltage high",
    "Charger overload fault",
    "Charger overload",
    "Battery too low to charge",
};

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

/* QMOD answers one letter. */
#define MODE_TEMPLATE                                                              \
    "{{ {'P': 'Power on', 'S': 'Standby', 'L': 'Line', 'B': 'Battery', "           \
    "'F': 'Fault', 'H': 'Power saving', 'D': 'Shutdown'}.get(value, value) }}"

/* Text that grows by printf and remembers if it ever ran out of room. */
typedef struct {
    char buf[PAYLOAD_MAX];
    size_t len;
} payload_t;

static void add(payload_t *p, const char *format, ...)
{
    if (p->len >= sizeof p->buf) {
        return;
    }
    va_list args;
    va_start(args, format);
    int n = vsnprintf(p->buf + p->len, sizeof p->buf - p->len, format, args);
    va_end(args);
    p->len = n < 0 ? sizeof p->buf : p->len + (size_t)n;
}

static void publish(const char *node_name, const char *object, const payload_t *p)
{
    if (p->len >= sizeof p->buf) {
        ESP_LOGE(TAG, "%s: description longer than %d bytes, not sent", object, PAYLOAD_MAX);
        return;
    }
    char topic[128];
    snprintf(topic, sizeof topic, DISCOVERY_PREFIX "/device/%s/%s/config", node_name, object);
    mqtt_link_publish_config(topic, p->buf);
}

/*
 * Template text that walks the warnings set in a QPIWS reply, binding the
 * index to i. The caller writes the loop body and closes it, so the "Problem"
 * and "Warnings" entities agree by construction.
 */
static void add_warning_loop(payload_t *p)
{
    add(p, "{%% set names = [");
    for (size_t i = 0; i < COUNT(QPIWS_WARNINGS); i++) {
        add(p, "%s'%s'", i == 0 ? "" : ", ", QPIWS_WARNINGS[i] != NULL ? QPIWS_WARNINGS[i] : "");
    }
    add(p, "] %%}{%% for i in range(names | count) if names[i] and value[i:i+1] == '1' %%}");
}

/* Problem (on/off, for automations) and Warnings (their names, for people). */
static void add_warnings(payload_t *p, const char *node_name, const char *base, char channel)
{
    add(p, "\"problem\":{\"platform\":\"binary_sensor\",\"unique_id\":\"%s_%c_problem\",\"name\":\"Problem\","
           "\"device_class\":\"problem\",\"state_topic\":\"%s/%c/QPIWS\",\"value_template\":\"",
        node_name, channel, base, channel);
    add_warning_loop(p);
    add(p, "{%% if loop.first %%}ON{%% endif %%}{%% else %%}OFF{%% endfor %%}\"},");

    /* A state longer than 255 characters is refused, so the list is cut. */
    add(p, "\"warnings\":{\"platform\":\"sensor\",\"unique_id\":\"%s_%c_warnings\",\"name\":\"Warnings\","
           "\"state_topic\":\"%s/%c/QPIWS\",\"value_template\":\"{%% set text %%}",
        node_name, channel, base, channel);
    add_warning_loop(p);
    add(p, "{{ names[i] }}{{ ', ' if not loop.last else '' }}{%% else %%}None{%% endfor %%}"
           "{%% endset %%}{{ text[:255] }}\"},");
}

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

/* The node itself: carries the inverters and reports its own link. */
static void announce_node(payload_t *p, const char *node_name, const char *base)
{
    p->len = 0;
    add(p, "{\"device\":{\"identifiers\":[\"%s\"],\"name\":\"%s\",\"model\":\"ESP32 + SC16IS752\",\"sw_version\":\"%s\"},",
        node_name, node_name, esp_app_get_description()->version);
    add(p, "\"origin\":{\"name\":\"voltronic-node\"},");
    add(p, "\"state_topic\":\"%s/wifi\",", base);
    add(p, "\"availability\":[{\"topic\":\"%s/status\"}],", base);
    add(p, "\"components\":{");
    for (size_t i = 0; i < COUNT(WIFI_SENSORS); i++) {
        const wifi_sensor_t *s = &WIFI_SENSORS[i];
        add(p, "%s\"%s\":{\"platform\":\"sensor\",\"unique_id\":\"%s_%s\",\"name\":\"%s\","
               "\"value_template\":\"{{ value_json.%s }}\",\"entity_category\":\"diagnostic\"",
            i == 0 ? "" : ",", s->key, node_name, s->key, s->name, s->key);
        if (s->unit != NULL) {
            add(p, ",\"unit_of_measurement\":\"%s\"", s->unit);
        }
        if (s->device_class != NULL) {
            add(p, ",\"device_class\":\"%s\"", s->device_class);
        }
        if (s->state_class != NULL) {
            add(p, ",\"state_class\":\"%s\"", s->state_class);
        }
        add(p, "}");
    }
    /* Firmware: the node reports its version, the server the newest one, see firmware.h. */
    add(p, ",\"firmware\":{\"platform\":\"update\",\"unique_id\":\"%s_firmware\",\"name\":\"Firmware\","
           "\"device_class\":\"firmware\",\"state_topic\":\"%s/firmware\","
           "\"latest_version_topic\":\"" CONFIG_NODE_MQTT_TOPIC_PREFIX "/firmware/version\","
           "\"command_topic\":\"%s/firmware/install\",\"payload_install\":\"install\"}",
        node_name, base, base);
    add(p, "}}");
    publish(node_name, "node", p);
}

/* One inverter: every sensor reads QPIGS by default; warnings read QPIWS, the mode reads QMOD. */
static void announce_inverter(payload_t *p, const char *node_name, const char *base, char channel)
{
    p->len = 0;
    add(p, "{\"device\":{\"identifiers\":[\"%s_%c\"],\"name\":\"%s %c\",\"model\":\"Voltronic PI30\","
           "\"via_device\":\"%s\"},", node_name, channel, node_name, channel, node_name);
    add(p, "\"origin\":{\"name\":\"voltronic-node\"},");
    add(p, "\"state_topic\":\"%s/%c/QPIGS\",", base, channel);
    add(p, "\"availability_mode\":\"all\",\"availability\":[{\"topic\":\"%s/status\"},{\"topic\":\"%s/%c/status\"}],",
        base, base, channel);
    add(p, "\"components\":{");
    for (size_t i = 0; i < COUNT(QPIGS_SENSORS); i++) {
        const qpigs_sensor_t *s = &QPIGS_SENSORS[i];
        add(p, "\"%s\":{\"platform\":\"sensor\",\"unique_id\":\"%s_%c_%s\",\"name\":\"%s\","
               "\"value_template\":\"{{ value.split()[%u] | float }}\",\"unit_of_measurement\":\"%s\","
               "\"state_class\":\"measurement\",\"suggested_display_precision\":%u",
            s->key, node_name, channel, s->key, s->name, s->field, s->unit, s->precision);
        if (s->device_class != NULL) {
            add(p, ",\"device_class\":\"%s\"", s->device_class);
        }
        add(p, "},");
    }
    add_warnings(p, node_name, base, channel);
    add(p, "\"mode\":{\"platform\":\"sensor\",\"unique_id\":\"%s_%c_mode\",\"name\":\"Mode\","
           "\"state_topic\":\"%s/%c/QMOD\",\"value_template\":\"" MODE_TEMPLATE "\"}}}",
        node_name, channel, base, channel);

    char object[2] = {channel, '\0'};
    publish(node_name, object, p);
}

void ha_discovery_announce(const char *node_name, const char *ports)
{
    static payload_t payload;   /* runs only in the MQTT client task, one at a time */
    const char *base = mqtt_link_base();

    announce_node(&payload, node_name, base);
    for (const char *port = ports; *port != '\0'; port++) {
        announce_inverter(&payload, node_name, base, *port);
    }
}
