#pragma once

#include <stdbool.h>

#include "line_state.h"

/*
 * Changing a line's limits by name, as Home Assistant sends them: "low",
 * "recover" or "high" with a value in volts. A change that would break their
 * order (low < recover <= high - hysteresis) or leave the PZEM's range is
 * refused whole, so the limits are always usable. No I/O: tested on the laptop.
 */

#define LIMITS_MIN_V 80.0f    /* below this a PZEM stops answering: the line reads lost */
#define LIMITS_MAX_V 300.0f

typedef enum { LIMIT_LOW, LIMIT_RECOVER, LIMIT_HIGH, LIMIT_COUNT } limit_key_t;

extern const char *const LIMIT_NAMES[LIMIT_COUNT];   /* "low", "recover", "high" */

float limits_get(const line_limits_t *limits, limit_key_t key);

/* name: one of LIMIT_NAMES. False, limits untouched, if the name or the result is wrong. */
bool limits_set(line_limits_t *limits, const char *name, float value);
