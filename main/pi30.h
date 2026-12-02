#pragma once

#include <stddef.h>
#include <stdint.h>

/* Voltronic PI30 framing: request "CMD<crc16><CR>", reply "(<payload><crc16><CR>". */

#define PI30_BAUD 2400
#define PI30_FRAME_MAX 32   /* longest inquiry command plus CRC and CR */

typedef enum {
    PI30_OK,          /* payload holds the reply text */
    PI30_NAK,         /* the inverter refused the command */
    PI30_BAD_CRC,     /* payload holds the text, but the checksum does not match */
    PI30_NO_START,    /* the reply does not begin with '(' */
    PI30_CUT,         /* the reply ended before '\r' */
} pi30_status_t;

/* Builds the request frame for command into out; returns its length or 0 if it does not fit. */
size_t pi30_frame(const char *command, uint8_t *out, size_t out_size);

/* Checks a raw reply (everything read up to and including '\r') and copies its text to payload. */
pi30_status_t pi30_check(const uint8_t *raw, size_t len, char *payload, size_t payload_size);

const char *pi30_status_name(pi30_status_t status);

/*
 * Names of the warnings set in a QPIWS reply ("1" per raised warning, bit 0
 * first), in bit order. Bits that tell nothing at this plant are skipped.
 * Returns how many names were put into names (at most max).
 */
size_t pi30_warnings(const char *qpiws, const char **names, size_t max);
