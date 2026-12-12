#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * Whether the node's link to the broker works, judged by how long it holds.
 * Plain logic without input or output, tested on a laptop (test/test_link_health.c).
 *
 * A broker that answers and then drops the node within seconds, time after
 * time, means something the node sends breaks the link. A firmware update is
 * the way out of that, and the update needs a link that holds: after
 * LINK_RESCUE_AFTER such drops in a row the node restarts into rescue, where
 * it sends nothing but its firmware state (see node.h).
 *
 * A link that held LINK_QUICK_US or longer worked, whatever ended it later:
 * Wi-Fi, the broker restarting. It starts the count over. A link that holds
 * LINK_HELD_US is proof enough that the firmware works (see firmware.h).
 */

#define LINK_QUICK_US (15LL * 1000000)
#define LINK_RESCUE_AFTER 5
#define LINK_HELD_US (3LL * 60 * 1000000)

typedef struct {
    uint8_t quick_drops;   /* links in a row the broker dropped within LINK_QUICK_US */
} link_health_t;

/* A link ended after held_us microseconds. True when the node should restart into rescue. */
bool link_health_dropped(link_health_t *health, int64_t held_us);

/* The present link has held LINK_HELD_US: whatever came before is forgiven. */
void link_health_held(link_health_t *health);
