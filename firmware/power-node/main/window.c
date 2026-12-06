#include "window.h"

void window_start(window_t *w, int64_t now_us)
{
    *w = (window_t){.started_us = now_us};
}

void window_add(window_t *w, const pzem_reading_t *r)
{
    if (w->answers == 0 || r->voltage < w->voltage_min) {
        w->voltage_min = r->voltage;
    }
    if (w->answers == 0 || r->voltage > w->voltage_max) {
        w->voltage_max = r->voltage;
    }
    w->answers++;
    w->voltage_sum += r->voltage;
    w->frequency_sum += r->frequency;
    w->current_sum += r->current;
    w->power_sum += r->power;
    w->power_factor_sum += r->power_factor;
    w->energy_wh = r->energy_wh;
}

bool window_take(window_t *w, int64_t now_us, summary_t *s)
{
    bool any = w->answers > 0;
    if (any) {
        double n = w->answers;
        *s = (summary_t){
            .answers = w->answers,
            .seconds = (float)((now_us - w->started_us) / 1e6),
            .voltage = (float)(w->voltage_sum / n),
            .voltage_min = w->voltage_min,
            .voltage_max = w->voltage_max,
            .frequency = (float)(w->frequency_sum / n),
            .current = (float)(w->current_sum / n),
            .power = (float)(w->power_sum / n),
            .power_factor = (float)(w->power_factor_sum / n),
            .energy_wh = w->energy_wh,
        };
    }
    window_start(w, now_us);
    return any;
}
