/*
 * Power node: one ESP32 reads up to three PZEM-004T V3.0, one PZEM per line
 * (a grid input before the stabilizers, or a stabilizer's output), each on its
 * own pair of wires, all through one UART that visits them in turn
 * (pzem_bus.h). Wiring and the reasons behind it: firmware/power-node/README.md,
 * hardware/power-node.svg.
 *
 * The work is a pipeline, one task per stage, so a slow broker never delays
 * the bus and a silent module never delays the sending:
 *
 *   bus task ──samples──► aggregator ──┬─ events (first) ──┐
 *                                      └─ summaries ───────┴─► pusher ──► MQTT
 *
 * The aggregator judges every sample against the line's limits (line_state.h):
 * a change of condition (normal, low, high, lost) is an event and leaves at
 * once, together with the summary of the window cut short by it. Otherwise a
 * summary leaves every CONFIG_POWER_WINDOW_S. Topics: report.h. The bench
 * output (every change of readings, statistics every 30 s) stays while
 * CONFIG_POWER_BENCH is on.
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "lines.h"
#include "node.h"
#include "pzem.h"
#include "pzem_bus.h"
#include "report.h"
#include "settings.h"
#include "window.h"

static const char *TAG = "power";

#define SAMPLES_QUEUE 16
#define STATS_EVERY_US (30 * 1000000LL)
#define WINDOW_US ((int64_t)CONFIG_POWER_WINDOW_S * 1000000)
#define TASK_STACK 4096

line_t lines[LINES_MAX];
size_t line_count;

/* The pairs of pins, in the order of the lines. */
static const int LINE_PINS[LINES_MAX][2] = {
    {CONFIG_POWER_LINE1_TX, CONFIG_POWER_LINE1_RX},
    {CONFIG_POWER_LINE2_TX, CONFIG_POWER_LINE2_RX},
    {CONFIG_POWER_LINE3_TX, CONFIG_POWER_LINE3_RX},
};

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
 * line is the PZEM on the first pair of pins, the second on the second. Every
 * line starts with the default limits; Home Assistant may change them.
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
        line_t *l = &lines[line_count];
        strlcpy(l->name, word, LINE_NAME_MAX);
        l->tx_pin = LINE_PINS[line_count][0];
        l->rx_pin = LINE_PINS[line_count][1];
        l->limits = (line_limits_t){
            .low_v = CONFIG_POWER_LIMIT_LOW_V,
            .recover_v = CONFIG_POWER_LIMIT_RECOVER_V,
            .high_v = CONFIG_POWER_LIMIT_HIGH_V,
        };
        l->condition = LINE_UNKNOWN;
        ESP_LOGI(TAG, "line %s: PZEM on TX GPIO%d, RX GPIO%d", l->name, l->tx_pin, l->rx_pin);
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
                ESP_LOGW(TAG, "the aggregator falls behind: %u samples dropped", dropped);
            }
        }
        vTaskDelay(1);   /* a breath for lower tasks when every module answers at once */
    }
}

/* ------------------------------------------------------- bench statistics */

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
} bench_t;

static bench_t bench[LINES_MAX];

static bool same(const pzem_reading_t *a, const pzem_reading_t *b)
{
    return a->voltage == b->voltage && a->current == b->current && a->power == b->power &&
           a->energy_wh == b->energy_wh && a->frequency == b->frequency && a->power_factor == b->power_factor;
}

static void print_stats(size_t i)
{
    bench_t *b = &bench[i];
    if (b->changes > 0) {
        printf("%s   30 s: %u answers, %u failed, %u changes every %lld..%lld ms, %lld on average; reply %lld ms\n",
               lines[i].name, b->answers, b->failures, b->changes, b->change_min_us / 1000, b->change_max_us / 1000,
               b->change_sum_us / b->changes / 1000, b->answers ? b->reply_sum_us / b->answers / 1000 : 0);
    } else {
        printf("%s   30 s: %u answers, %u failed, no change\n", lines[i].name, b->answers, b->failures);
    }
    b->answers = b->changes = b->failures = 0;
    b->change_min_us = INT64_MAX;
    b->change_max_us = b->change_sum_us = b->reply_sum_us = 0;
}

static void bench_answer(size_t i, const sample_t *s)
{
    bench_t *b = &bench[i];
    const pzem_reading_t *r = &s->reading;
    if (!b->answering && b->known) {
        printf("%s   back after %lld ms of silence\n", lines[i].name, (s->at_us - b->last_answer_us) / 1000);
    }
    b->answering = true;
    b->answers++;
    b->reply_sum_us += s->reply_us;
    if (!b->known || !same(r, &b->last)) {
        int64_t since = b->known ? s->at_us - b->last_change_us : 0;
        if (b->known) {
            b->changes++;
            b->change_sum_us += since;
            b->change_min_us = since < b->change_min_us ? since : b->change_min_us;
            b->change_max_us = since > b->change_max_us ? since : b->change_max_us;
        }
#if CONFIG_POWER_BENCH
        printf("%s   %.1f V  %.3f A  %.1f W  %lu Wh  %.1f Hz  pf %.2f%s   +%lld ms, reply %lld ms\n",
               lines[i].name, r->voltage, r->current, r->power, (unsigned long)r->energy_wh, r->frequency,
               r->power_factor, r->alarm ? "  ALARM" : "", since / 1000, s->reply_us / 1000);
#endif
        b->last = *r;
        b->last_change_us = s->at_us;
    }
    b->last_answer_us = s->at_us;
    b->known = true;
}

static void bench_failure(size_t i, const sample_t *s)
{
    bench_t *b = &bench[i];
    b->failures++;
    if (s->status != MODBUS_SHORT) {   /* something came, but not a good reply: a wiring problem */
        printf("%s   !! %s\n", lines[i].name, modbus_status_name(s->status));
        return;
    }
    if (b->answering || !b->known) {
        if (b->known) {
            printf("%s   !! silent: last answer %lld ms ago, last change %lld ms ago, last %.1f V\n",
                   lines[i].name, (s->at_us - b->last_answer_us) / 1000, (s->at_us - b->last_change_us) / 1000,
                   b->last.voltage);
        } else {
            printf("%s   !! silent from the start\n", lines[i].name);
        }
        b->answering = false;
        b->known = true;
    }
}

/* ------------------------------------------------------------ aggregator */

typedef struct {
    line_state_t state;
    window_t window;
    bool has_last;
    pzem_reading_t last;   /* the module's previous answer, credible or not */
    int64_t last_us;
} aggregate_t;

static aggregate_t aggregate[LINES_MAX];

/* Sends the window's summary, if it held any answer, and opens the next one. */
static void close_window(size_t i, int64_t now_us)
{
    summary_t s;
    if (window_take(&aggregate[i].window, now_us, &s)) {
        report_summary(i, &s);
    }
}

static void take_sample(const sample_t *s)
{
    size_t i = s->line;
    aggregate_t *a = &aggregate[i];
    bool answered = s->status == MODBUS_OK;
    /*
     * The first answer after the module was powered is off: on the bench every
     * PZEM gave 0.08-0.15 A and 1.7 W with no load, and a volt too little, then
     * an honest zero. It still tells that the voltage is there, so it counts for
     * the condition, but not for the summary.
     */
    bool first = a->state.condition == LINE_LOST || a->state.condition == LINE_UNKNOWN;
    if (answered) {
        bench_answer(i, s);
        /*
         * An answer counts only if it can follow the one before it. Nonsense
         * says nothing about the voltage either, so it is dropped whole. The
         * very first answer after start has nothing to follow and waits for
         * the next; after nonsense the next honest answer is lost the same way.
         */
        double seconds = (s->at_us - a->last_us) / 1e6;
        bool credible = a->has_last && pzem_follows(&a->last, &s->reading, seconds);
        if (a->has_last && !credible) {
            ESP_LOGW(TAG, "%s: energy %lu Wh after %lu Wh %.1f s before: answer not counted", lines[i].name,
                     (unsigned long)s->reading.energy_wh, (unsigned long)a->last.energy_wh, seconds);
        }
        a->has_last = true;
        a->last = s->reading;
        a->last_us = s->at_us;
        if (!credible) {
            return;
        }
        if (!first) {
            window_add(&a->window, &s->reading);
        }
    } else {
        bench_failure(i, s);
        if (s->status != MODBUS_SHORT) {
            return;   /* a garbled reply says nothing about the voltage */
        }
    }
    line_event_t event;
    if (line_state_update(&a->state, &lines[i].limits, answered, s->reading.voltage, s->at_us, &event)) {
        lines[i].condition = event.condition;
        close_window(i, s->at_us);   /* the summary up to the change goes right after the event */
        report_event(i, &event);
    }
}

static void aggregator_task(void *arg)
{
    int64_t now = esp_timer_get_time();
    for (size_t i = 0; i < line_count; i++) {
        bench[i].change_min_us = INT64_MAX;
        window_start(&aggregate[i].window, now);
    }
    int64_t next_window_us = now + WINDOW_US;
    int64_t next_stats_us = now + STATS_EVERY_US;
    for (;;) {
        sample_t s;
        if (xQueueReceive(samples, &s, pdMS_TO_TICKS(500)) == pdTRUE) {
            take_sample(&s);
        }
        now = esp_timer_get_time();
        if (now >= next_window_us) {
            next_window_us += WINDOW_US;
            for (size_t i = 0; i < line_count; i++) {
                close_window(i, now);
            }
        }
        if (now >= next_stats_us) {
            next_stats_us += STATS_EVERY_US;
            for (size_t i = 0; i < line_count; i++) {
                print_stats(i);
            }
        }
    }
}

/* ------------------------------------------------------------------ node */

static const node_role_t ROLE = {
    .name = "power-node",
    .model = "Grid monitor",
    .on_connect = report_on_connect,
    .on_message = report_on_message,
};

void app_main(void)
{
    node_begin(&ROLE);
    load_lines();   /* before the broker: its first connection announces them */
    if (line_count == 0) {
        ESP_LOGE(TAG, "no lines to watch: set \"lines\" in the node's settings");
    }
    node_connect();   /* without settings the bench still works, on USB only */
    if (line_count == 0) {
        return;
    }
    if (pzem_bus_open(CONFIG_POWER_UART) != ESP_OK) {
        ESP_LOGE(TAG, "the PZEM bus did not open");
        return;
    }
    report_start();
    samples = xQueueCreate(SAMPLES_QUEUE, sizeof(sample_t));
    if (samples == NULL || xTaskCreate(aggregator_task, "aggregator", TASK_STACK, NULL, 3, NULL) != pdPASS ||
        xTaskCreate(bus_task, "pzem bus", TASK_STACK, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the tasks");
    }
}
