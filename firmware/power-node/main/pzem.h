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
