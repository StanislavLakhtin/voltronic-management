#pragma once

#include <stddef.h>
#include <stdint.h>

#include "driver/uart.h"
#include "esp_err.h"
#include "sc16is752.h"

/*
 * One serial port to one inverter. The poller, MQTT and Home Assistant see only
 * the port's letter; which chip sits behind it is the port's own business.
 */
typedef struct port port_t;

typedef struct {
    void (*clear_rx)(const port_t *port);
    void (*write)(const port_t *port, const uint8_t *data, size_t len);
    /* Reads until terminator (kept in buf), buf is full, or timeout_ms passes; returns bytes read. */
    size_t (*read_until)(const port_t *port, uint8_t terminator, uint8_t *buf, size_t size, int timeout_ms);
} port_ops_t;

struct port {
    char name;   /* 'A', 'B', 'C': the topic level and the letter in the console */
    const port_ops_t *ops;
    union {
        struct {
            const sc16is752_t *chip;
            uint8_t channel;
        } sc16;
        uart_port_t uart;
    };
};

/* A channel of the SC16IS752; its baud rate is set by sc16is752_set_baud. */
port_t port_sc16is752(char name, const sc16is752_t *chip, uint8_t channel);

/* One of the ESP32's own UARTs, set to 8N1 at the given baud rate on the given pins. */
esp_err_t port_uart_open(port_t *port, char name, uart_port_t uart, int tx_pin, int rx_pin, uint32_t baud);
