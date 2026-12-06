/*
 * Host test of the line conditions, the summary window and the limits, no
 * ESP32 needed:
 *
 *   cc -std=c11 -Wall -Wextra -I firmware/power-node/main -o /tmp/test_line_state \
 *      firmware/power-node/test/test_line_state.c firmware/power-node/main/line_state.c \
 *      firmware/power-node/main/window.c firmware/power-node/main/limits.c
 *   /tmp/test_line_state
 */
#include <math.h>
#include <stdio.h>

#include "limits.h"
#include "line_state.h"
#include "window.h"

static int failures;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                 \
        }                                                               \
    } while (0)

/* The defaults: Zanzibar's grid, where 200 V is rare and a stabilizer works from about 150 V. */
static const line_limits_t LIMITS = {.low_v = 100.0f, .recover_v = 150.0f, .high_v = 260.0f};

/* Feeds one sample a second later than the previous; returns the condition after it. */
static line_condition_t feed(line_state_t *s, bool answered, float v, int64_t *now_us, int *events)
{
    line_event_t e;
    *now_us += 1000000;
    if (line_state_update(s, &LIMITS, answered, v, *now_us, &e)) {
        (*events)++;
    }
    return s->condition;
}

static void test_conditions(void)
{
    line_state_t s = {0};
    int64_t t = 0;
    int events = 0;

    CHECK(feed(&s, true, 230, &t, &events) == LINE_NORMAL);   /* first seen in the band */
    CHECK(events == 1);

    /* A slow sag: normal holds through 130 V, low only under 100 V, once. */
    CHECK(feed(&s, true, 130, &t, &events) == LINE_NORMAL);
    CHECK(feed(&s, true, 101, &t, &events) == LINE_NORMAL);
    CHECK(feed(&s, true, 99, &t, &events) == LINE_LOW);
    CHECK(events == 2);

    /* Flapping around the low limit makes no new events. */
    CHECK(feed(&s, true, 101, &t, &events) == LINE_LOW);
    CHECK(feed(&s, true, 99, &t, &events) == LINE_LOW);
    CHECK(feed(&s, true, 149, &t, &events) == LINE_LOW);
    CHECK(events == 2);

    /* Normal again only at the recover limit. */
    CHECK(feed(&s, true, 150, &t, &events) == LINE_NORMAL);
    CHECK(events == 3);

    /* High, and back only 10 V under the high limit. */
    CHECK(feed(&s, true, 261, &t, &events) == LINE_HIGH);
    CHECK(feed(&s, true, 255, &t, &events) == LINE_HIGH);
    CHECK(feed(&s, true, 250, &t, &events) == LINE_NORMAL);
    CHECK(events == 5);

    /* Silence: lost, with how long the previous condition held. */
    line_event_t e;
    t += 5000000;
    CHECK(line_state_update(&s, &LIMITS, false, 0, t, &e));
    CHECK(e.condition == LINE_LOST && e.previous == LINE_NORMAL);
    CHECK(e.previous_lasted_us == 5000000);

    /* Back between low and recover: not yet trusted, low. */
    CHECK(feed(&s, true, 120, &t, &events) == LINE_LOW);
    /* Back straight into the band: normal at once; holding it is the decider's business. */
    CHECK(feed(&s, false, 0, &t, &events) == LINE_LOST);
    CHECK(feed(&s, true, 228, &t, &events) == LINE_NORMAL);
}

static void test_window(void)
{
    window_t w;
    window_start(&w, 0);
    summary_t s;
    CHECK(!window_take(&w, 1000000, &s));   /* nothing answered: nothing to send */

    const pzem_reading_t a = {.voltage = 220, .current = 1, .power = 200, .energy_wh = 10, .frequency = 50, .power_factor = 0.9f};
    const pzem_reading_t b = {.voltage = 240, .current = 3, .power = 600, .energy_wh = 12, .frequency = 50.2f, .power_factor = 1.0f};
    window_add(&w, &a);
    window_add(&w, &b);
    CHECK(window_take(&w, 11000000, &s));
    CHECK(s.answers == 2);
    CHECK(fabsf(s.seconds - 10.0f) < 0.001f);
    CHECK(fabsf(s.voltage - 230) < 0.01f && s.voltage_min == 220 && s.voltage_max == 240);
    CHECK(fabsf(s.current - 2) < 0.001f && fabsf(s.power - 400) < 0.01f);
    CHECK(fabsf(s.frequency - 50.1f) < 0.001f && s.energy_wh == 12);
    CHECK(w.answers == 0 && w.started_us == 11000000);   /* the next window is open */
}

static void test_limits(void)
{
    line_limits_t l = LIMITS;
    CHECK(limits_set(&l, "low", 110) && l.low_v == 110);
    CHECK(limits_get(&l, LIMIT_LOW) == 110);
    CHECK(!limits_set(&l, "low", 70));        /* under what a PZEM can see */
    CHECK(!limits_set(&l, "low", 150));       /* not under recover */
    CHECK(!limits_set(&l, "recover", 255));   /* within the high hysteresis */
    CHECK(!limits_set(&l, "high", 400));
    CHECK(!limits_set(&l, "middle", 150));
    CHECK(l.low_v == 110 && l.recover_v == 150 && l.high_v == 260);   /* refusals changed nothing */
}

int main(void)
{
    test_conditions();
    test_window();
    test_limits();
    printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures != 0;
}
