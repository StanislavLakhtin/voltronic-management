#include "modbus.h"

uint16_t modbus_crc(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 1) ? (uint16_t)((crc >> 1) ^ 0xA001) : (uint16_t)(crc >> 1);
        }
    }
    return crc;
}

void modbus_request(uint8_t address, uint8_t function, uint16_t first, uint16_t second,
                    uint8_t out[MODBUS_REQUEST_LEN])
{
    out[0] = address;
    out[1] = function;
    out[2] = (uint8_t)(first >> 8);
    out[3] = (uint8_t)first;
    out[4] = (uint8_t)(second >> 8);
    out[5] = (uint8_t)second;
    uint16_t crc = modbus_crc(out, 6);
    out[6] = (uint8_t)crc;
    out[7] = (uint8_t)(crc >> 8);
}

const char *modbus_status_name(modbus_status_t status)
{
    switch (status) {
        case MODBUS_OK: return "ok";
        case MODBUS_SHORT: return "short reply";
        case MODBUS_BAD_CRC: return "bad CRC";
        case MODBUS_WRONG_ADDRESS: return "wrong address";
        case MODBUS_WRONG_FUNCTION: return "wrong function";
        case MODBUS_EXCEPTION: return "exception";
    }
    return "?";
}

/* The CRC of the first len - 2 bytes, low byte first, equals the last two. */
static int crc_matches(const uint8_t *frame, size_t len)
{
    uint16_t crc = modbus_crc(frame, len - 2);
    return frame[len - 2] == (uint8_t)crc && frame[len - 1] == (uint8_t)(crc >> 8);
}

modbus_status_t modbus_parse_read(const uint8_t *frame, size_t len, uint8_t address,
                                  uint16_t *registers, size_t count, uint8_t *exception)
{
    if (len < MODBUS_EXCEPTION_LEN) {
        return MODBUS_SHORT;
    }
    if (frame[1] == (MODBUS_READ_INPUT | 0x80)) {
        if (!crc_matches(frame, MODBUS_EXCEPTION_LEN)) {
            return MODBUS_BAD_CRC;
        }
        *exception = frame[2];
        return address == MODBUS_ANY_ADDRESS || frame[0] == address ? MODBUS_EXCEPTION : MODBUS_WRONG_ADDRESS;
    }
    size_t expected = MODBUS_READ_REPLY_LEN(count);
    if (len < expected || frame[2] != 2 * count) {
        return MODBUS_SHORT;
    }
    if (!crc_matches(frame, expected)) {
        return MODBUS_BAD_CRC;
    }
    if (address != MODBUS_ANY_ADDRESS && frame[0] != address) {
        return MODBUS_WRONG_ADDRESS;
    }
    if (frame[1] != MODBUS_READ_INPUT) {
        return MODBUS_WRONG_FUNCTION;
    }
    for (size_t i = 0; i < count; i++) {
        registers[i] = (uint16_t)(frame[3 + 2 * i] << 8 | frame[4 + 2 * i]);
    }
    return MODBUS_OK;
}
