#include "ha_discovery.h"

#include <stdint.h>
#include <stdio.h>

#include "discovery.h"
#include "mqtt_link.h"

/*
 * What Home Assistant says about the hardware. The inverters carry the plant's
 * brand (CONFIG_NODE_BRAND), like the node: the owner sees his own inverters by
 * name. The model is one for every port, since every inverter of this plant is
 * a GD11048MHB; a node on other inverters needs it changed and a rebuild. The
 * inverter's own QMN answer does not help: it reports the maker's base model.
 */
#define INVERTER_MODEL "GD11048MHB"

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

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

/* QMOD answers one letter; an unknown one is shown as it came. */
#define MODE_TEMPLATE                                                              \
    "{{ {'P': 'Power on', 'S': 'Standby', 'L': 'Line', 'B': 'Battery', "           \
    "'F': 'Fault', 'D': 'Shutdown', 'C': 'Charge', 'Y': 'Bypass', 'E': 'Eco', "    \
    "'H': 'Power saving'}.get(value, value) }}"

/*
 * Problem (on/off, for automations) and Warnings (their names, for people),
 * both read from the list the node decodes, <base>/<port>/warnings. Problem also
 * carries the list as an attribute, so its own card says what the problem is.
 * A state longer than 255 characters is refused, so the text is cut.
 */
static void add_warnings(discovery_payload_t *p, const char *node_name, const char *base, char channel)
{
    discovery_add(p, "\"problem\":{\"platform\":\"binary_sensor\",\"unique_id\":\"%s_%c_problem\",\"name\":\"Problem\","
           "\"device_class\":\"problem\",\"state_topic\":\"%s/%c/warnings\","
           "\"value_template\":\"{{ 'ON' if value_json.warnings else 'OFF' }}\","
           "\"json_attributes_topic\":\"%s/%c/warnings\"},",
        node_name, channel, base, channel, base, channel);
    discovery_add(p, "\"warnings\":{\"platform\":\"sensor\",\"unique_id\":\"%s_%c_warnings\",\"name\":\"Warnings\","
           "\"state_topic\":\"%s/%c/warnings\","
           "\"value_template\":\"{{ (value_json.warnings | join(', ') or 'No warnings')[:255] }}\"},",
        node_name, channel, base, channel);
}

/* One inverter: every sensor reads QPIGS by default; warnings read the node's list, the mode reads QMOD. */
static void announce_inverter(discovery_payload_t *p, const char *node_name, const char *base, char channel)
{
    p->len = 0;
    discovery_add(p, "{\"device\":{\"identifiers\":[\"%s_%c\"],\"name\":\"%s %c\",\"manufacturer\":\"" CONFIG_NODE_BRAND "\","
           "\"model\":\"" INVERTER_MODEL "\",\"via_device\":\"%s\"},",
        node_name, channel, node_name, channel, node_name);
    discovery_add(p, "\"origin\":{\"name\":\"voltronic-node\"},");
    discovery_add(p, "\"state_topic\":\"%s/%c/QPIGS\",", base, channel);
    discovery_add(p, "\"availability_mode\":\"all\",\"availability\":[{\"topic\":\"%s/status\"},{\"topic\":\"%s/%c/status\"}],",
        base, base, channel);
    discovery_add(p, "\"components\":{");
    for (size_t i = 0; i < COUNT(QPIGS_SENSORS); i++) {
        const qpigs_sensor_t *s = &QPIGS_SENSORS[i];
        discovery_add(p, "\"%s\":{\"platform\":\"sensor\",\"unique_id\":\"%s_%c_%s\",\"name\":\"%s\","
               "\"value_template\":\"{{ value.split()[%u] | float }}\",\"unit_of_measurement\":\"%s\","
               "\"state_class\":\"measurement\",\"suggested_display_precision\":%u",
            s->key, node_name, channel, s->key, s->name, s->field, s->unit, s->precision);
        if (s->device_class != NULL) {
            discovery_add(p, ",\"device_class\":\"%s\"", s->device_class);
        }
        discovery_add(p, "},");
    }
    add_warnings(p, node_name, base, channel);
    discovery_add(p, "\"mode\":{\"platform\":\"sensor\",\"unique_id\":\"%s_%c_mode\",\"name\":\"Mode\","
           "\"state_topic\":\"%s/%c/QMOD\",\"value_template\":\"" MODE_TEMPLATE "\"}}}",
        node_name, channel, base, channel);

    char object[2] = {channel, '\0'};
    discovery_publish(node_name, object, p);
}

void ha_discovery_announce(const char *node_name, const char *ports)
{
    static discovery_payload_t payload;   /* runs only in the MQTT client task, one at a time */
    const char *base = mqtt_link_base();

    for (const char *port = ports; *port != '\0'; port++) {
        announce_inverter(&payload, node_name, base, *port);
    }
}
