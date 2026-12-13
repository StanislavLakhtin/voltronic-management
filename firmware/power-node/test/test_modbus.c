/*
 * Host test of the Modbus frames and the PZEM decoding, no ESP32 needed:
 *
 *   cc -std=c11 -Wall -Wextra -I firmware/power-node/main -o /tmp/test_modbus \
 *      firmware/power-node/test/test_modbus.c firmware/power-node/main/modbus.c firmware/power-node/main/pzem.c
 *   /tmp/test_modbus
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "modbus.h"
#include "pzem.h"

static int failures;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            failures++;                                                 \
        }                                                               \
    } while (0)

/* A reply as a PZEM would send it, CRC included. */
static size_t reply(uint8_t address, const uint16_t *regs, size_t count, uint8_t *out)
{
    out[0] = address;
    out[1] = MODBUS_READ_INPUT;
    out[2] = (uint8_t)(2 * count);
    for (size_t i = 0; i < count; i++) {
        out[3 + 2 * i] = (uint8_t)(regs[i] >> 8);
        out[4 + 2 * i] = (uint8_t)regs[i];
    }
    size_t len = 3 + 2 * count;
    uint16_t crc = modbus_crc(out, len);
    out[len] = (uint8_t)crc;
    out[len + 1] = (uint8_t)(crc >> 8);
    return len + 2;
}

int main(void)
{
    /* The request every PZEM-004T V3.0 manual prints: read 10 registers at address 1. */
    uint8_t request[MODBUS_REQUEST_LEN];
    modbus_request(0x01, MODBUS_READ_INPUT, 0x0000, PZEM_REGISTERS, request);
    const uint8_t expected[] = {0x01, 0x04, 0x00, 0x00, 0x00, 0x0A, 0x70, 0x0D};
    CHECK(memcmp(request, expected, sizeof expected) == 0);

    /* The general address: whichever PZEM is alone on the wires answers it. */
    modbus_request(PZEM_ANY_ADDRESS, MODBUS_READ_INPUT, 0x0000, PZEM_REGISTERS, request);
    CHECK(request[0] == 0xF8 && request[1] == 0x04);
    {
        uint16_t crc = modbus_crc(request, 6);
        CHECK(request[6] == (uint8_t)crc && request[7] == (uint8_t)(crc >> 8));
    }

    /* 230.4 V, 1.234 A, 284.3 W, 70000 Wh, 50.0 Hz, pf 0.99, no alarm. */
    const uint16_t regs[PZEM_REGISTERS] = {2304, 1234, 0, 2843, 0, 70000 & 0xFFFF, 70000 >> 16, 500, 99, 0};
    uint8_t frame[64];
    size_t len = reply(0x02, regs, PZEM_REGISTERS, frame);
    CHECK(len == MODBUS_READ_REPLY_LEN(PZEM_REGISTERS));

    uint16_t got[PZEM_REGISTERS];
    uint8_t exception = 0;
    CHECK(modbus_parse_read(frame, len, 0x02, got, PZEM_REGISTERS, &exception) == MODBUS_OK);
    pzem_reading_t r;
    pzem_decode(got, &r);
    CHECK(fabsf(r.voltage - 230.4f) < 0.01f);
    CHECK(fabsf(r.current - 1.234f) < 0.0001f);
    CHECK(fabsf(r.power - 284.3f) < 0.01f);
    CHECK(r.energy_wh == 70000);
    CHECK(fabsf(r.frequency - 50.0f) < 0.01f);
    CHECK(fabsf(r.power_factor - 0.99f) < 0.001f);
    CHECK(!r.alarm);

    /* Asked at the general address 0xF8, a module alone on its wires may answer with its own. */
    CHECK(modbus_parse_read(frame, len, MODBUS_ANY_ADDRESS, got, PZEM_REGISTERS, &exception) == MODBUS_OK);

    /* Another module answered, a byte went bad, the reply was cut. */
    CHECK(modbus_parse_read(frame, len, 0x03, got, PZEM_REGISTERS, &exception) == MODBUS_WRONG_ADDRESS);
    frame[5] ^= 0x01;
    CHECK(modbus_parse_read(frame, len, 0x02, got, PZEM_REGISTERS, &exception) == MODBUS_BAD_CRC);
    frame[5] ^= 0x01;
    CHECK(modbus_parse_read(frame, len - 3, 0x02, got, PZEM_REGISTERS, &exception) == MODBUS_SHORT);

    /* Exception: illegal address (0x02). */
    uint8_t refused[MODBUS_EXCEPTION_LEN] = {0x02, 0x84, 0x02, 0, 0};
    uint16_t crc = modbus_crc(refused, 3);
    refused[3] = (uint8_t)crc;
    refused[4] = (uint8_t)(crc >> 8);
    CHECK(modbus_parse_read(refused, sizeof refused, 0x02, got, PZEM_REGISTERS, &exception) == MODBUS_EXCEPTION);
    CHECK(exception == 0x02);

    /* The energy counter: what L2 said on 13 December, one answer a second apart. */
    pzem_reading_t before = {.energy_wh = 43576}, after = before;
    CHECK(pzem_follows(&before, &after, 1.0));                    /* no load, nothing counted */
    after.energy_wh = 43576 + 7;
    CHECK(pzem_follows(&before, &after, 1.0));                    /* 26 kW for a second is 7.2 Wh */
    after.energy_wh = 43576 + 1;
    CHECK(pzem_follows(&before, &after, 0.01));                   /* a whole Wh may tick over at any moment */
    after.energy_wh = 43576 + 9;
    CHECK(!pzem_follows(&before, &after, 1.0));                   /* faster than the module can count */
    CHECK(pzem_follows(&before, &after, 3600.0 / 26000 * 9));
    after.energy_wh = 2147528248u;
    CHECK(!pzem_follows(&before, &after, 3.0));                   /* the nonsense itself */
    CHECK(!pzem_follows(&after, &before, 10.0));                  /* and back: the counter never goes back */
    after.energy_wh = 43575;
    CHECK(!pzem_follows(&before, &after, 1.0));
    after.energy_wh = 43576 + 26000;
    CHECK(pzem_follows(&before, &after, 3600.0));                 /* a full hour at full power */
    CHECK(pzem_follows(&before, &after, 7200.0));                 /* silence in between: the bound only grows */

    printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures != 0;
}
