#!/usr/bin/env python3
"""Gives one PZEM-004T V3.0 its Modbus address, once, before it joins the others.

Every PZEM leaves the factory with the same address, so on a shared line each
needs its own: 1 for the first line of the node, 2 for the second, 3 for the
third. Connect ONE module alone, through a USB-TTL adapter (TX to RX, RX to TX,
GND, and 3.3 V to its 5V pin), with 230 V on its L and N: its measuring side,
the one that answers, is powered from the line it measures.

    . ~/esp/esp-idf/export.sh                     # brings pyserial
    python tools/pzem_address.py /dev/cu.usbserial-XXXX 2

Reads the module's current address, writes the new one, reads it back.
"""
import sys
import time

import serial

ANY = 0xF8               # answered by whichever PZEM is alone on the line
ADDRESS_REGISTER = 0x0002


def crc(data):
    value = 0xFFFF
    for byte in data:
        value ^= byte
        for _ in range(8):
            value = (value >> 1) ^ 0xA001 if value & 1 else value >> 1
    return bytes([value & 0xFF, value >> 8])


def frame(address, function, first, second):
    body = bytes([address, function, first >> 8, first & 0xFF, second >> 8, second & 0xFF])
    return body + crc(body)


def exchange(port, request, reply_len):
    port.reset_input_buffer()
    port.write(request)
    reply = port.read(reply_len)
    if len(reply) < 5:
        sys.exit("no answer: is 230 V on the module's L and N, are TX and RX crossed, is it alone?")
    if reply[1] & 0x80:
        sys.exit(f"the module refused, exception code {reply[2]}")
    if len(reply) != reply_len or crc(reply[:-2]) != reply[-2:]:
        sys.exit(f"damaged answer: {reply.hex(' ')}")
    return reply


def read_address(port, address):
    reply = exchange(port, frame(address, 0x03, ADDRESS_REGISTER, 1), 7)   # read one holding register
    return reply[3] << 8 | reply[4]


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    new = int(sys.argv[2], 0)
    if not 0x01 <= new <= 0xF7:
        sys.exit("the address must be from 1 to 247")
    with serial.Serial(sys.argv[1], 9600, timeout=0.5) as port:
        print(f"current address: {read_address(port, ANY)}")
        exchange(port, frame(ANY, 0x06, ADDRESS_REGISTER, new), 8)        # write one holding register
        time.sleep(0.2)
        print(f"new address: {read_address(port, new)}; write it on the module")


if __name__ == "__main__":
    main()
