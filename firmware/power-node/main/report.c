#include "report.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "discovery.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "limits.h"
#include "lines.h"
#include "mqtt_link.h"

static const char *TAG = "report";

#define QUEUE_LEN 8
#define PUSHER_STACK 4096

typedef struct {
    size_t line;
    line_event_t event;
} event_item_t;

typedef struct {
    size_t line;
    summary_t summary;
} summary_item_t;

static QueueHandle_t events, summaries;
static TaskHandle_t pusher;

/* ------------------------------------------------------------ publishing */

#define SUBTOPIC_MAX (LINE_NAME_MAX + 32)

/* "<line>/<what>", or "<line>" alone when what is "". */
static void line_subtopic(char subtopic[SUBTOPIC_MAX], size_t line, const char *what)
{
    snprintf(subtopic, SUBTOPIC_MAX, "%s%s%s", lines[line].name, what[0] ? "/" : "", what);
}

/* Retained: the latest value is what a subscriber coming later has to see. */
static void publish_line(size_t line, const char *what, const char *payload)
{
    char subtopic[SUBTOPIC_MAX];
    line_subtopic(subtopic, line, what);
    mqtt_link_publish(subtopic, payload);
}

static void publish_condition(size_t line, line_condition_t condition)
{
    publish_line(line, "state", line_condition_name(condition));
    publish_line(line, "status", condition == LINE_LOST ? "offline" : "online");
}

static void publish_limits(size_t line)
{
    for (limit_key_t key = 0; key < LIMIT_COUNT; key++) {
        char what[32], value[16];
        snprintf(what, sizeof what, "limits/%s", LIMIT_NAMES[key]);
        snprintf(value, sizeof value, "%.0f", limits_get(&lines[line].limits, key));
        publish_line(line, what, value);
    }
}

static void push_event(const event_item_t *item)
{
    const line_event_t *e = &item->event;
    char json[192];
    /* "at" waits for network time; until then the duration, measured by the node's own clock, is what counts. */
    snprintf(json, sizeof json,
             "{\"condition\":\"%s\",\"previous\":\"%s\",\"voltage\":%.1f,\"previous_lasted_s\":%.1f,\"at\":null}",
             line_condition_name(e->condition), line_condition_name(e->previous), e->voltage,
             e->previous_lasted_us / 1e6);
    printf("%s   >> %s, %.1f V (was %s for %.1f s)\n", lines[item->line].name, line_condition_name(e->condition),
           e->voltage, line_condition_name(e->previous), e->previous_lasted_us / 1e6);
    publish_condition(item->line, e->condition);
    /* Not retained: a change happens once, and a subscriber that comes later must not see it again. */
    char subtopic[SUBTOPIC_MAX];
    line_subtopic(subtopic, item->line, "event");
    mqtt_link_send(subtopic, json, strlen(json));
}

static void push_summary(const summary_item_t *item)
{
    const summary_t *s = &item->summary;
    char json[320];
    snprintf(json, sizeof json,
             "{\"voltage\":%.1f,\"voltage_min\":%.1f,\"voltage_max\":%.1f,\"frequency\":%.2f,"
             "\"current\":%.3f,\"power\":%.1f,\"power_factor\":%.2f,\"energy_wh\":%lu,"
             "\"answers\":%u,\"seconds\":%.1f}",
             s->voltage, s->voltage_min, s->voltage_max, s->frequency, s->current, s->power, s->power_factor,
             (unsigned long)s->energy_wh, s->answers, s->seconds);
    publish_line(item->line, "", json);
}

/* Woken by every new item; every event goes out before the next summary. */
static void pusher_task(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            event_item_t e;
            summary_item_t s;
            if (xQueueReceive(events, &e, 0) == pdTRUE) {
                push_event(&e);
            } else if (xQueueReceive(summaries, &s, 0) == pdTRUE) {
                push_summary(&s);
            } else {
                break;
            }
        }
    }
}

void report_start(void)
{
    events = xQueueCreate(QUEUE_LEN, sizeof(event_item_t));
    summaries = xQueueCreate(QUEUE_LEN, sizeof(summary_item_t));
    if (events == NULL || summaries == NULL ||
        xTaskCreate(pusher_task, "pusher", PUSHER_STACK, NULL, 2, &pusher) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the pusher: nothing will be reported");
        pusher = NULL;
    }
}

void report_event(size_t line, const line_event_t *event)
{
    event_item_t item = {.line = line, .event = *event};
    if (pusher == NULL || xQueueSend(events, &item, 0) != pdTRUE) {
        ESP_LOGW(TAG, "%s: event %s not sent, the queue is full", lines[line].name,
                 line_condition_name(event->condition));
        return;
    }
    xTaskNotifyGive(pusher);
}

void report_summary(size_t line, const summary_t *summary)
{
    summary_item_t item = {.line = line, .summary = *summary};
    if (pusher == NULL || xQueueSend(summaries, &item, 0) != pdTRUE) {
        return;   /* the next window brings a fresher one */
    }
    xTaskNotifyGive(pusher);
}

/* -------------------------------------------------------- Home Assistant */

typedef struct {
    const char *key;   /* the JSON field and the entity at once */
    const char *name;
    const char *unit;           /* NULL: none */
    const char *device_class;   /* NULL: none */
    const char *state_class;
    int precision;
} reading_t;

static const reading_t READINGS[] = {
    {"voltage",      "Voltage",      "V",  "voltage",      "measurement",      1},
    {"voltage_min",  "Voltage min",  "V",  "voltage",      "measurement",      1},
    {"voltage_max",  "Voltage max",  "V",  "voltage",      "measurement",      1},
    {"frequency",    "Frequency",    "Hz", "frequency",    "measurement",      2},
    {"current",      "Current",      "A",  "current",      "measurement",      3},
    {"power",        "Power",        "W",  "power",        "measurement",      0},
    {"power_factor", "Power factor", NULL, "power_factor", "measurement",      2},
    {"energy_wh",    "Energy",       "Wh", "energy",       "total_increasing", 0},
};

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

/*
 * One device per line, carried by the node. The readings are unavailable while
 * the line's PZEM is silent; the condition and the limits stay available, since
 * "lost" is exactly what the condition has to say.
 */
static void announce_line(discovery_payload_t *p, const char *node, const char *base, size_t line)
{
    const char *name = lines[line].name;
    p->len = 0;
    discovery_add(p, "{\"device\":{\"identifiers\":[\"%s_%s\"],\"name\":\"%s %s\",\"manufacturer\":\"%s\","
                     "\"model\":\"PZEM-004T\",\"via_device\":\"%s\"},",
                  node, name, node, name, CONFIG_NODE_BRAND, node);
    discovery_add(p, "\"origin\":{\"name\":\"voltronic-node\"},");
    discovery_add(p, "\"state_topic\":\"%s/%s\",", base, name);
    discovery_add(p, "\"availability_mode\":\"all\",\"availability\":[{\"topic\":\"%s/status\"},{\"topic\":\"%s/%s/status\"}],",
                  base, base, name);
    discovery_add(p, "\"components\":{");
    for (size_t i = 0; i < COUNT(READINGS); i++) {
        const reading_t *r = &READINGS[i];
        discovery_add(p, "\"%s\":{\"platform\":\"sensor\",\"unique_id\":\"%s_%s_%s\",\"name\":\"%s\","
                         "\"value_template\":\"{{ value_json.%s }}\",\"device_class\":\"%s\","
                         "\"state_class\":\"%s\",\"suggested_display_precision\":%d",
                      r->key, node, name, r->key, r->name, r->key, r->device_class, r->state_class, r->precision);
        if (r->unit != NULL) {
            discovery_add(p, ",\"unit_of_measurement\":\"%s\"", r->unit);
        }
        discovery_add(p, "},");
    }
    discovery_add(p, "\"condition\":{\"platform\":\"sensor\",\"unique_id\":\"%s_%s_condition\",\"name\":\"Condition\","
                     "\"state_topic\":\"%s/%s/state\",\"device_class\":\"enum\","
                     "\"options\":[\"normal\",\"low\",\"high\",\"lost\"],"
                     "\"availability\":[{\"topic\":\"%s/status\"}]}",
                  node, name, base, name, base);
    for (limit_key_t key = 0; key < LIMIT_COUNT; key++) {
        const char *k = LIMIT_NAMES[key];
        discovery_add(p, ",\"limit_%s\":{\"platform\":\"number\",\"unique_id\":\"%s_%s_limit_%s\","
                         "\"name\":\"Limit %s\",\"entity_category\":\"config\",\"mode\":\"box\","
                         "\"min\":%.0f,\"max\":%.0f,\"step\":1,\"unit_of_measurement\":\"V\",\"retain\":true,"
                         "\"state_topic\":\"%s/%s/limits/%s\",\"command_topic\":\"%s/%s/limits/%s/set\","
                         "\"availability\":[{\"topic\":\"%s/status\"}]}",
                      k, node, name, k, k, LIMITS_MIN_V, LIMITS_MAX_V, base, name, k, base, name, k, base);
    }
    discovery_add(p, "}}");
    discovery_publish(node, name, p);
}

void report_on_connect(const char *node_name)
{
    static discovery_payload_t payload;   /* the MQTT task only, one at a time */
    const char *base = mqtt_link_base();
    for (size_t i = 0; i < line_count; i++) {
        announce_line(&payload, node_name, base, i);
        publish_limits(i);
        if (lines[i].condition != LINE_UNKNOWN) {
            publish_condition(i, lines[i].condition);   /* retained ones may have been missed */
        }
    }
    char topic[128];
    snprintf(topic, sizeof topic, "%s/+/limits/+/set", base);
    mqtt_link_subscribe(topic);
}

/* <base>/<line>/limits/<name>/set, a number of volts: a limit from Home Assistant. */
void report_on_message(const char *topic, const char *payload)
{
    const char *base = mqtt_link_base();
    size_t base_len = strlen(base);
    if (strncmp(topic, base, base_len) != 0 || topic[base_len] != '/') {
        return;
    }
    char path[64];
    strlcpy(path, topic + base_len + 1, sizeof path);
    char *save = NULL;
    char *line_name = strtok_r(path, "/", &save);
    char *limits_word = strtok_r(NULL, "/", &save);
    char *limit = strtok_r(NULL, "/", &save);
    char *set = strtok_r(NULL, "/", &save);
    if (line_name == NULL || limits_word == NULL || limit == NULL || set == NULL ||
        strcmp(limits_word, "limits") != 0 || strcmp(set, "set") != 0) {
        return;
    }
    for (size_t i = 0; i < line_count; i++) {
        if (strcmp(lines[i].name, line_name) != 0) {
            continue;
        }
        char *end = NULL;
        float volts = strtof(payload, &end);
        if (end == payload || !limits_set(&lines[i].limits, limit, volts)) {
            ESP_LOGW(TAG, "%s: limit %s = \"%.16s\" refused: keeps low < recover <= high - %.0f, within %.0f..%.0f V",
                     line_name, limit, payload, LINE_HIGH_HYSTERESIS_V, LIMITS_MIN_V, LIMITS_MAX_V);
        } else {
            ESP_LOGI(TAG, "%s: limit %s = %.0f V", line_name, limit, volts);
        }
        publish_limits(i);   /* Home Assistant shows what is in force, refused or not */
        return;
    }
}
