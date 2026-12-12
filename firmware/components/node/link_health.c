#include "link_health.h"

bool link_health_dropped(link_health_t *health, int64_t held_us)
{
    if (held_us >= LINK_QUICK_US) {
        health->quick_drops = 0;
        return false;
    }
    if (health->quick_drops < LINK_RESCUE_AFTER) {
        health->quick_drops++;
    }
    return health->quick_drops >= LINK_RESCUE_AFTER;
}

void link_health_held(link_health_t *health)
{
    health->quick_drops = 0;
}
