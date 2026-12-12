/*
 * cc -std=c11 -Wall -Wextra -I firmware/components/node/include -o /tmp/test_link_health \
 *    firmware/components/node/test/test_link_health.c firmware/components/node/link_health.c && /tmp/test_link_health
 */
#include <stdio.h>
#include <stdlib.h>

#include "link_health.h"

static int failures;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            failures++;                                                \
        }                                                              \
    } while (0)

#define SECONDS(s) ((int64_t)(s) * 1000000)

/* What happened on 12 December: dropped within a second, every time. */
static void quick_drops_lead_to_rescue(void)
{
    link_health_t h = {0};
    for (int i = 1; i < LINK_RESCUE_AFTER; i++) {
        CHECK(!link_health_dropped(&h, SECONDS(1)));
    }
    CHECK(link_health_dropped(&h, SECONDS(1)));
}

/* Rescue keeps being asked for while the drops go on: the caller acts on the first. */
static void the_count_does_not_run_past_its_limit(void)
{
    link_health_t h = {0};
    for (int i = 0; i < 300; i++) {
        link_health_dropped(&h, 0);
    }
    CHECK(h.quick_drops == LINK_RESCUE_AFTER);
    CHECK(link_health_dropped(&h, 0));
}

/* Wi-Fi coming and going, links of minutes: nothing to rescue from. */
static void links_that_worked_start_the_count_over(void)
{
    link_health_t h = {0};
    for (int i = 1; i < LINK_RESCUE_AFTER; i++) {
        link_health_dropped(&h, SECONDS(2));
    }
    CHECK(!link_health_dropped(&h, LINK_QUICK_US));
    CHECK(h.quick_drops == 0);
    for (int i = 1; i < LINK_RESCUE_AFTER; i++) {
        CHECK(!link_health_dropped(&h, SECONDS(2)));
    }
}

static void just_under_quick_still_counts(void)
{
    link_health_t h = {0};
    link_health_dropped(&h, LINK_QUICK_US - 1);
    CHECK(h.quick_drops == 1);
}

/* A link that has held long is forgiven what came before, even before it ends. */
static void a_held_link_forgives(void)
{
    link_health_t h = {0};
    for (int i = 1; i < LINK_RESCUE_AFTER; i++) {
        link_health_dropped(&h, 0);
    }
    link_health_held(&h);
    CHECK(h.quick_drops == 0);
    CHECK(!link_health_dropped(&h, 0));
}

static void the_limits_make_sense(void)
{
    CHECK(LINK_RESCUE_AFTER > 1);
    CHECK(LINK_QUICK_US < LINK_HELD_US);
}

int main(void)
{
    quick_drops_lead_to_rescue();
    the_count_does_not_run_past_its_limit();
    links_that_worked_start_the_count_over();
    just_under_quick_still_counts();
    a_held_link_forgives();
    the_limits_make_sense();
    if (failures) {
        printf("%d failed\n", failures);
        return EXIT_FAILURE;
    }
    printf("all passed\n");
    return EXIT_SUCCESS;
}
