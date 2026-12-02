#include "pi30.h"

#include <stdbool.h>
#include <string.h>

/* '(' '\r' '\n' must never appear inside the CRC: such a byte is bumped by one. */
static uint8_t avoid_reserved(uint8_t byte)
{
    return (byte == 0x28 || byte == 0x0D || byte == 0x0A) ? byte + 1 : byte;
}

/* CRC-16/XMODEM with the Voltronic rule for reserved bytes, written big endian. */
static void crc16(const uint8_t *data, size_t len, uint8_t out[2])
{
    uint16_t crc = 0;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    out[0] = avoid_reserved(crc >> 8);
    out[1] = avoid_reserved(crc & 0xFF);
}

size_t pi30_frame(const char *command, uint8_t *out, size_t out_size)
{
    size_t len = strlen(command);
    if (len + 3 > out_size) {
        return 0;
    }
    memcpy(out, command, len);
    crc16(out, len, &out[len]);
    out[len + 2] = '\r';
    return len + 3;
}

static void copy_text(const uint8_t *from, size_t len, char *to, size_t to_size)
{
    size_t n = len < to_size - 1 ? len : to_size - 1;
    memcpy(to, from, n);
    to[n] = '\0';
}

pi30_status_t pi30_check(const uint8_t *raw, size_t len, char *payload, size_t payload_size)
{
    payload[0] = '\0';
    if (len == 0 || raw[len - 1] != '\r') {
        copy_text(raw, len, payload, payload_size);
        return PI30_CUT;
    }
    size_t body_len = len - 1;
    if (raw[0] != '(') {
        copy_text(raw, body_len, payload, payload_size);
        return PI30_NO_START;
    }
    if (body_len < 3) {
        copy_text(raw + 1, body_len - 1, payload, payload_size);
        return PI30_BAD_CRC;
    }

    /* The CRC covers '(' and the text, the last two bytes before '\r' are the CRC. */
    uint8_t expected[2];
    crc16(raw, body_len - 2, expected);
    bool crc_ok = memcmp(expected, &raw[body_len - 2], 2) == 0;

    if (!crc_ok) {
        copy_text(raw + 1, body_len - 1, payload, payload_size);
        return PI30_BAD_CRC;
    }
    copy_text(raw + 1, body_len - 3, payload, payload_size);
    return strcmp(payload, "NAK") == 0 ? PI30_NAK : PI30_OK;
}

const char *pi30_status_name(pi30_status_t status)
{
    switch (status) {
        case PI30_OK:       return "ok";
        case PI30_NAK:      return "NAK (command not supported)";
        case PI30_BAD_CRC:  return "CRC absent or wrong";
        case PI30_NO_START: return "no start byte '('";
        case PI30_CUT:      return "cut off before \\r";
    }
    return "?";
}

/*
 * QPIWS answers a string of '0' and '1', one character per warning, bit 0
 * first. NULL marks a bit that tells nothing here: reserved by the protocol,
 * or always on at this plant, where it would only hide real warnings.
 * Bits 30 and 31 are reserved and left out.
 */
static const char *const QPIWS_WARNINGS[] = {
    NULL,   /* 0: on at night on the GD11048MHB, probably no solar input; not confirmed */
    "Inverter fault",
    "Bus voltage high",
    "Bus voltage low",
    "Bus soft start failed",
    NULL,   /* 5: line fail, always on: the grid never reaches the inverter input */
    "Output short circuit",
    "Output voltage low",
    "Output voltage high",
    "Over temperature",
    "Fan locked",
    "Battery voltage high",
    "Battery low",
    NULL,   /* 13: reserved */
    "Battery under shutdown",
    NULL,   /* 15: reserved */
    "Overload",
    "Memory fault",
    "Inverter over current",
    "Inverter soft start failed",
    "Self test failed",
    "Output DC voltage high",
    "Battery disconnected",
    "Current sensor failed",
    "Battery short circuit",
    "Power limit",
    "Solar voltage high",
    "Charger overload fault",
    "Charger overload",
    "Battery too low to charge",
};

#define COUNT(array) (sizeof(array) / sizeof((array)[0]))

size_t pi30_warnings(const char *qpiws, const char **names, size_t max)
{
    size_t n = 0;
    for (size_t i = 0; i < COUNT(QPIWS_WARNINGS) && qpiws[i] != '\0' && n < max; i++) {
        if (QPIWS_WARNINGS[i] != NULL && qpiws[i] == '1') {
            names[n++] = QPIWS_WARNINGS[i];
        }
    }
    return n;
}
