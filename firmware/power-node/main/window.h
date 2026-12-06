#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "pzem.h"

/*
 * The summary of one line over a window of time: what goes to MQTT instead of
 * every sample. No I/O: tested on the laptop (test/test_line_state.c).
 */
typedef struct {
    unsigned answers;
    float voltage_min, voltage_max;
    double voltage_sum, frequency_sum, current_sum, power_sum, power_factor_sum;
    uint32_t energy_wh;   /* the module's counter at the last answer */
    int64_t started_us;
} window_t;

typedef struct {
    unsigned answers;
    float seconds;        /* how long the window was open */
    float voltage, voltage_min, voltage_max;
    float frequency, current, power, power_factor;   /* averages */
    uint32_t energy_wh;
} summary_t;

void window_start(window_t *w, int64_t now_us);
void window_add(window_t *w, const pzem_reading_t *r);

/* Closes the window into *summary and opens the next one; false if it held no answer. */
bool window_take(window_t *w, int64_t now_us, summary_t *summary);
