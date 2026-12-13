#pragma once

#include <stdbool.h>
#include <stdint.h>

/*
 * PZEM-004T V3.0: what its ten input registers mean. Older V1.0 and V2.0
 * speak another protocol on the same wires and are not handled.
 *
 *   reg 0       voltage, 0.1 V
 *   reg 1, 2    current, 0.001 A, low word first
 *   reg 3, 4    power, 0.1 W, low word first
 *   reg 5, 6    energy, 1 Wh, low word first
 *   reg 7       frequency, 0.1 Hz
 *   reg 8       power factor, 0.01
 *   reg 9       its own power alarm, 0xFFFF when on
 */

#define PZEM_REGISTERS 10
#define PZEM_ADDRESS_REGISTER 0x0002   /* holding register with the Modbus address, 0x01-0xF7 */
#define PZEM_ANY_ADDRESS 0xF8          /* answered by whichever PZEM is alone on the line */

typedef struct {
    float voltage;        /* V */
    float current;        /* A */
    float power;          /* W */
    uint32_t energy_wh;   /* since its counter was last reset */
    float frequency;      /* Hz */
    float power_factor;
    bool alarm;
} pzem_reading_t;

void pzem_decode(const uint16_t registers[PZEM_REGISTERS], pzem_reading_t *reading);

/* The module's largest power: 100 A at 260 V. */
#define PZEM_MAX_POWER_W 26000.0

/*
 * Whether `after` can be the module's answer `seconds` after `before`.
 *
 * A PZEM whose line has just come back sometimes answers with a good CRC and
 * nonsense inside: on 13 December L2 came back at 07:37 and an answer a
 * moment later gave 2 147 528 248 Wh instead of 43 576, 1.2 A at a power
 * factor of 0.41; ten seconds later all was right again. Its energy counter is
 * the one field that every next answer is bound by: it never goes back, and it
 * grows no faster than PZEM_MAX_POWER_W allows, counted in whole Wh.
 */
bool pzem_follows(const pzem_reading_t *before, const pzem_reading_t *after, double seconds);
