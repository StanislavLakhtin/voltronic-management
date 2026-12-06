#pragma once

#include <stddef.h>

#include "line_state.h"

#define LINES_MAX 3
#define LINE_NAME_MAX 8

/* One measured line: a PZEM on its own pair of wires. */
typedef struct {
    char name[LINE_NAME_MAX];   /* "L1", "GRID": a topic level, a word in the log */
    int tx_pin, rx_pin;
    /* Changed from Home Assistant in the MQTT task, read by the aggregator: each
     * value is one aligned word, and limits_set changes them only into a usable set. */
    line_limits_t limits;
    /* Written by the aggregator; read when the broker comes back, to repeat it. */
    volatile line_condition_t condition;
} line_t;

extern line_t lines[LINES_MAX];
extern size_t line_count;
