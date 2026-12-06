#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * The few Modbus RTU frames a PZEM-004T V3.0 needs: read input registers
 * (function 0x04) and write one holding register (0x06), with the CRC16 every
 * frame ends in. No I/O here, only bytes: the bus is in pzem_bus.c.
 */

#define MODBUS_READ_INPUT 0x04
#define MODBUS_WRITE_SINGLE 0x06
#define MODBUS_REQUEST_LEN 8

/* CRC16 of Modbus (polynomial 0xA001, start 0xFFFF); sent low byte first. */
uint16_t modbus_crc(const uint8_t *data, size_t len);

/* address, function, two 16-bit words, CRC: the shape of both requests below. */
void modbus_request(uint8_t address, uint8_t function, uint16_t first, uint16_t second,
                    uint8_t out[MODBUS_REQUEST_LEN]);

typedef enum {
    MODBUS_OK,
    MODBUS_SHORT,           /* fewer bytes than the frame says it has */
    MODBUS_BAD_CRC,
    MODBUS_WRONG_ADDRESS,   /* another device answered */
    MODBUS_WRONG_FUNCTION,
    MODBUS_EXCEPTION,       /* the device refused: *exception holds its code */
} modbus_status_t;

const char *modbus_status_name(modbus_status_t status);

/* For modbus_parse_read: a reply from any address will do. 0 is the broadcast
 * address, which never answers, so it cannot be a real sender. */
#define MODBUS_ANY_ADDRESS 0

/*
 * Checks a reply to "read input registers" and takes count registers out of it.
 * frame: everything received, address first; address: the expected sender, or
 * MODBUS_ANY_ADDRESS.
 */
modbus_status_t modbus_parse_read(const uint8_t *frame, size_t len, uint8_t address,
                                  uint16_t *registers, size_t count, uint8_t *exception);

/* Length of the reply to a read of count registers, and of an exception reply. */
#define MODBUS_READ_REPLY_LEN(count) (3 + 2 * (count) + 2)
#define MODBUS_EXCEPTION_LEN 5
