#include "line_state.h"

const char *line_condition_name(line_condition_t condition)
{
    switch (condition) {
        case LINE_NORMAL: return "normal";
        case LINE_LOW: return "low";
        case LINE_HIGH: return "high";
        case LINE_LOST: return "lost";
        case LINE_UNKNOWN: break;
    }
    return "unknown";
}

/* A fresh judgement, with no history to lean on: between low and recover is not yet trusted. */
static line_condition_t judge(const line_limits_t *l, float v)
{
    if (v > l->high_v) {
        return LINE_HIGH;
    }
    return v >= l->recover_v ? LINE_NORMAL : LINE_LOW;
}

static line_condition_t next_condition(line_condition_t now, const line_limits_t *l, bool answered, float v)
{
    if (!answered) {
        return LINE_LOST;
    }
    switch (now) {
        case LINE_NORMAL:
            return v < l->low_v ? LINE_LOW : v > l->high_v ? LINE_HIGH : LINE_NORMAL;
        case LINE_LOW:
            return v >= l->recover_v ? judge(l, v) : LINE_LOW;
        case LINE_HIGH:
            return v <= l->high_v - LINE_HIGH_HYSTERESIS_V ? judge(l, v) : LINE_HIGH;
        case LINE_LOST:
        case LINE_UNKNOWN:
            break;
    }
    return judge(l, v);
}

bool line_state_update(line_state_t *s, const line_limits_t *limits, bool answered, float voltage,
                       int64_t now_us, line_event_t *event)
{
    line_condition_t next = next_condition(s->condition, limits, answered, voltage);
    if (next == s->condition) {
        return false;
    }
    *event = (line_event_t){
        .condition = next,
        .previous = s->condition,
        .voltage = answered ? voltage : 0.0f,
        .previous_lasted_us = s->condition == LINE_UNKNOWN ? 0 : now_us - s->since_us,
    };
    s->condition = next;
    s->since_us = now_us;
    return true;
}
