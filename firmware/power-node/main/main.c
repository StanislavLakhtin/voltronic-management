/*
 * Power node: one ESP32 reads up to three PZEM-004T V3.0, one PZEM per line
 * (the output of a stabilizer, or a grid input), each on its own pair of
 * wires, all through one UART that visits them in turn (pzem_bus.h). Wiring
 * and the reasons behind it: firmware/power-node/README.md, hardware/power-node.svg.
 *
 * The work is a pipeline, one task per stage, so a slow broker never delays
 * the bus and a silent module never delays the sending:
 *
 *   bus task ──samples──► watcher ──► MQTT
 *
 * There is one UART, so one task asks the modules in turn, as fast as they
 * answer. This first stage is for the bench: the watcher prints every change
 * of the readings with the time since the previous one, statistics every
 * 30 s, and the moment a module falls silent (no voltage on its line), which
 * gives the two numbers the next stages are built on: how often a PZEM
 * renews its readings and how soon it goes quiet after the voltage is gone.
 *
 *   <prefix>/<node>/<line>/status   online | offline: does the line's PZEM answer
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "mqtt_link.h"
#include "node.h"
#include "pzem.h"
#include "pzem_bus.h"
#include "settings.h"

static const char *TAG = "power";

#define LINES_MAX 3
#define LINE_NAME_MAX 8
#define SAMPLES_QUEUE 16
#define STATS_EVERY_US (30 * 1000000LL)
#define TASK_STACK 4096

typedef struct {
    char name[LINE_NAME_MAX];   /* "L1": a topic level, a word in the log */
    int tx_pin, rx_pin;         /* its PZEM's own pair of wires */
} line_t;

/* The pairs of pins, in the order of the lines. */
static const int LINE_PINS[LINES_MAX][2] = {
    {CONFIG_POWER_LINE1_TX, CONFIG_POWER_LINE1_RX},
    {CONFIG_POWER_LINE2_TX, CONFIG_POWER_LINE2_RX},
    {CONFIG_POWER_LINE3_TX, CONFIG_POWER_LINE3_RX},
};

static line_t lines[LINES_MAX];
static size_t line_count;

/* One exchange with one PZEM, as the bus task saw it. */
typedef struct {
    uint8_t line;
    modbus_status_t status;   /* MODBUS_SHORT: silence */
    pzem_reading_t reading;   /* valid when status is MODBUS_OK */
    int64_t at_us;            /* esp_timer time of the answer, or of giving up */
    int64_t reply_us;
} sample_t;

static QueueHandle_t samples;

/* ------------------------------------------------------------------ lines */

/*
 * The node's lines from its setting "lines", names separated by spaces, for
 * example "L1 L2 L3" or "GRID"; CONFIG_POWER_LINES when it is not set. The first
 * line is the PZEM on the first pair of pins, the second on the second.
 */
static void load_lines(void)
{
    char text[64];
    if (settings_read("lines", text, sizeof text) != ESP_OK || text[0] == '\0') {
        strlcpy(text, CONFIG_POWER_LINES, sizeof text);
    }
    for (char *save = NULL, *word = strtok_r(text, " ", &save); word != NULL && line_count < LINES_MAX;
         word = strtok_r(NULL, " ", &save)) {
        size_t len = strlen(word);
        if (len >= LINE_NAME_MAX || strspn(word, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != len) {
            ESP_LOGE(TAG, "line name \"%s\" skipped: up to %d letters, digits, '-' or '_'", word, LINE_NAME_MAX - 1);
            continue;
        }
        strlcpy(lines[line_count].name, word, LINE_NAME_MAX);
        lines[line_count].tx_pin = LINE_PINS[line_count][0];
        lines[line_count].rx_pin = LINE_PINS[line_count][1];
        ESP_LOGI(TAG, "line %s: PZEM on TX GPIO%d, RX GPIO%d", lines[line_count].name,
                 lines[line_count].tx_pin, lines[line_count].rx_pin);
        line_count++;
    }
}

/* -------------------------------------------------------------- bus task */

/* Asks every module in turn, as fast as they answer; never waits on the others' stages. */
static void bus_task(void *arg)
{
    unsigned dropped = 0;
    for (;;) {
        for (size_t i = 0; i < line_count; i++) {
            sample_t s = {.line = (uint8_t)i};
            s.status = pzem_bus_read(lines[i].tx_pin, lines[i].rx_pin, &s.reading, &s.reply_us);
            s.at_us = esp_timer_get_time();
            if (xQueueSend(samples, &s, 0) != pdTRUE && dropped++ % 100 == 0) {
                ESP_LOGW(TAG, "the watcher falls behind: %u samples dropped", dropped);
            }
        }
        vTaskDelay(1);   /* a breath for lower tasks when every module answers at once */
    }
}

/* --------------------------------------------------------------- watcher */

typedef struct {
    bool answering;
    bool known;                /* at least one exchange seen */
    pzem_reading_t last;
    int64_t last_answer_us;
    int64_t last_change_us;
    /* since the last statistics line */
    unsigned answers, changes, failures;
    int64_t change_min_us, change_max_us, change_sum_us;
    int64_t reply_sum_us;
} watch_t;

static watch_t watch[LINES_MAX];

static void publish_status(size_t i)
{
    char subtopic[LINE_NAME_MAX + 8];
    snprintf(subtopic, sizeof subtopic, "%s/status", lines[i].name);
    mqtt_link_publish(subtopic, watch[i].answering ? "online" : "offline");
}

static bool same(const pzem_reading_t *a, const pzem_reading_t *b)
{
    return a->voltage == b->voltage && a->current == b->current && a->power == b->power &&
           a->energy_wh == b->energy_wh && a->frequency == b->frequency && a->power_factor == b->power_factor;
}

static void print_stats(size_t i)
{
    watch_t *w = &watch[i];
    if (w->changes > 0) {
        printf("%s   30 s: %u answers, %u failed, %u changes every %lld..%lld ms, %lld on average; reply %lld ms\n",
               lines[i].name, w->answers, w->failures, w->changes, w->change_min_us / 1000, w->change_max_us / 1000,
               w->change_sum_us / w->changes / 1000, w->answers ? w->reply_sum_us / w->answers / 1000 : 0);
    } else {
        printf("%s   30 s: %u answers, %u failed, no change\n", lines[i].name, w->answers, w->failures);
    }
    w->answers = w->changes = w->failures = 0;
    w->change_min_us = INT64_MAX;
    w->change_max_us = w->change_sum_us = w->reply_sum_us = 0;
}

static void on_answer(size_t i, const sample_t *s)
{
    watch_t *w = &watch[i];
    const pzem_reading_t *r = &s->reading;
    if (!w->answering) {
        if (w->known) {
            printf("%s   back after %lld ms of silence\n", lines[i].name, (s->at_us - w->last_answer_us) / 1000);
        }
        w->answering = true;
        publish_status(i);
    }
    w->answers++;
    w->reply_sum_us += s->reply_us;
    if (!w->known || !same(r, &w->last)) {
        int64_t since = w->known ? s->at_us - w->last_change_us : 0;
        if (w->known) {
            w->changes++;
            w->change_sum_us += since;
            w->change_min_us = since < w->change_min_us ? since : w->change_min_us;
            w->change_max_us = since > w->change_max_us ? since : w->change_max_us;
        }
#if CONFIG_POWER_BENCH
        printf("%s   %.1f V  %.3f A  %.1f W  %lu Wh  %.1f Hz  pf %.2f%s   +%lld ms, reply %lld ms\n",
               lines[i].name, r->voltage, r->current, r->power, (unsigned long)r->energy_wh, r->frequency,
               r->power_factor, r->alarm ? "  ALARM" : "", since / 1000, s->reply_us / 1000);
#endif
        w->last = *r;
        w->last_change_us = s->at_us;
    }
    w->last_answer_us = s->at_us;
    w->known = true;
}

static void on_failure(size_t i, const sample_t *s)
{
    watch_t *w = &watch[i];
    w->failures++;
    if (s->status != MODBUS_SHORT) {   /* something came, but not a good reply: a bus problem */
        printf("%s   !! %s\n", lines[i].name, modbus_status_name(s->status));
        return;
    }
    if (w->answering || !w->known) {
        if (w->known) {
            printf("%s   !! silent: last answer %lld ms ago, last change %lld ms ago, last %.1f V\n",
                   lines[i].name, (s->at_us - w->last_answer_us) / 1000, (s->at_us - w->last_change_us) / 1000,
                   w->last.voltage);
        } else {
            printf("%s   !! silent from the start\n", lines[i].name);
        }
        w->answering = false;
        w->known = true;
        publish_status(i);
    }
}

static void watch_task(void *arg)
{
    for (size_t i = 0; i < line_count; i++) {
        watch[i].change_min_us = INT64_MAX;
    }
    int64_t next_stats_us = esp_timer_get_time() + STATS_EVERY_US;
    for (;;) {
        sample_t s;
        if (xQueueReceive(samples, &s, pdMS_TO_TICKS(1000)) == pdTRUE) {
            if (s.status == MODBUS_OK) {
                on_answer(s.line, &s);
            } else {
                on_failure(s.line, &s);
            }
        }
        if (esp_timer_get_time() >= next_stats_us) {
            next_stats_us += STATS_EVERY_US;
            for (size_t i = 0; i < line_count; i++) {
                print_stats(i);
            }
        }
    }
}

/* ------------------------------------------------------------------ node */

/* After every connection: the retained statuses may have been missed while away. */
static void on_connect(const char *node_name)
{
    for (size_t i = 0; i < line_count; i++) {
        if (watch[i].known) {
            publish_status(i);
        }
    }
}

static const node_role_t ROLE = {
    .name = "power-node",
    .model = "Grid monitor",
    .on_connect = on_connect,
};

void app_main(void)
{
    node_begin(&ROLE);
    node_connect();   /* loads the settings too; without them the bench still works */
    load_lines();
    if (line_count == 0) {
        ESP_LOGE(TAG, "no lines to watch: set \"lines\" in the node's settings");
        return;
    }
    if (pzem_bus_open(CONFIG_POWER_UART) != ESP_OK) {
        ESP_LOGE(TAG, "the PZEM bus did not open");
        return;
    }
    samples = xQueueCreate(SAMPLES_QUEUE, sizeof(sample_t));
    if (samples == NULL || xTaskCreate(watch_task, "watcher", TASK_STACK, NULL, 2, NULL) != pdPASS ||
        xTaskCreate(bus_task, "pzem bus", TASK_STACK, NULL, 3, NULL) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the tasks");
    }
}
