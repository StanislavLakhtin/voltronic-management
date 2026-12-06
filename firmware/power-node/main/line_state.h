#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * What a line is like now, judged on every sample against its limits. No I/O,
 * no clock of its own: tested on the laptop (test/test_line_state.c).
 *
 *   lost     its PZEM is silent: no voltage, or below about 80 V where the
 *            module itself stops
 *   low      below the low limit: before the stabilizer, the time to move
 *            the groups to solar before it cuts out (ours do near 90 V)
 *   high     above the high limit
 *   normal   in between
 *
 * Hysteresis keeps a voltage near a limit from flapping: from low the line is
 * normal again only at the recover limit or above, from high only at
 * LINE_HIGH_HYSTERESIS_V under the high limit. From normal, anything between
 * the low and the high limit stays normal. A line first seen, or back from
 * lost, between low and recover counts as low: not yet trusted.
 *
 * How long a line must stay normal before the groups go back is the decider's
 * choice (Home Assistant), not the node's: the node says what it sees now.
 */

#define LINE_HIGH_HYSTERESIS_V 10.0f

typedef enum { LINE_UNKNOWN, LINE_NORMAL, LINE_LOW, LINE_HIGH, LINE_LOST } line_condition_t;

const char *line_condition_name(line_condition_t condition);

typedef struct {
    float low_v;       /* below: low */
    float recover_v;   /* from low: normal again at this or above */
    float high_v;      /* above: high */
} line_limits_t;

typedef struct {
    line_condition_t condition;
    int64_t since_us;   /* monotonic time the condition began */
} line_state_t;

typedef struct {
    line_condition_t condition, previous;
    float voltage;                /* the sample that changed it; 0 when lost */
    int64_t previous_lasted_us;   /* how long the previous condition held; 0 for the first */
} line_event_t;

/* Takes one sample; true and *event filled when the condition changed. */
bool line_state_update(line_state_t *state, const line_limits_t *limits, bool answered, float voltage,
                       int64_t now_us, line_event_t *event);
