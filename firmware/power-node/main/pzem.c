#include "pzem.h"

static uint32_t low_first(const uint16_t *words)
{
    return (uint32_t)words[1] << 16 | words[0];
}

void pzem_decode(const uint16_t r[PZEM_REGISTERS], pzem_reading_t *reading)
{
    reading->voltage = r[0] / 10.0f;
    reading->current = low_first(&r[1]) / 1000.0f;
    reading->power = low_first(&r[3]) / 10.0f;
    reading->energy_wh = low_first(&r[5]);
    reading->frequency = r[7] / 10.0f;
    reading->power_factor = r[8] / 100.0f;
    reading->alarm = r[9] == 0xFFFF;
}

bool pzem_follows(const pzem_reading_t *before, const pzem_reading_t *after, double seconds)
{
    if (after->energy_wh < before->energy_wh) {
        return false;   /* the counter never goes back */
    }
    double most_wh = 1.0 + PZEM_MAX_POWER_W * seconds / 3600.0;   /* a whole Wh may tick over at any moment */
    return after->energy_wh - before->energy_wh <= most_wh;
}
