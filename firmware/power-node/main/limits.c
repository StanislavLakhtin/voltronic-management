#include "limits.h"

#include <string.h>

const char *const LIMIT_NAMES[LIMIT_COUNT] = {"low", "recover", "high"};

static float *field(line_limits_t *l, limit_key_t key)
{
    switch (key) {
        case LIMIT_LOW: return &l->low_v;
        case LIMIT_RECOVER: return &l->recover_v;
        case LIMIT_HIGH: return &l->high_v;
        case LIMIT_COUNT: break;
    }
    return NULL;
}

float limits_get(const line_limits_t *limits, limit_key_t key)
{
    line_limits_t copy = *limits;
    return *field(&copy, key);
}

static bool usable(const line_limits_t *l)
{
    return l->low_v >= LIMITS_MIN_V && l->high_v <= LIMITS_MAX_V && l->low_v < l->recover_v &&
           l->recover_v <= l->high_v - LINE_HIGH_HYSTERESIS_V;
}

bool limits_set(line_limits_t *limits, const char *name, float value)
{
    for (limit_key_t key = 0; key < LIMIT_COUNT; key++) {
        if (strcmp(name, LIMIT_NAMES[key]) == 0) {
            line_limits_t changed = *limits;
            *field(&changed, key) = value;
            if (!usable(&changed)) {
                return false;
            }
            *limits = changed;
            return true;
        }
    }
    return false;
}
