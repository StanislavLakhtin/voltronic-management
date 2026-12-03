#pragma once

#include <stddef.h>
#include <stdint.h>

#include "driver/spi_master.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

/*
 * Minimal SC16IS752 driver over SPI: one chip, two UART channels (0 = A, 1 = B).
 * The two channels may be used from two tasks at once: every SPI exchange holds
 * the chip's lock, since both channels go through one SPI device.
 */

typedef struct {
    spi_device_handle_t spi;
    uint32_t xtal_hz;
    SemaphoreHandle_t lock;
    StaticSemaphore_t lock_storage;
} sc16is752_t;

typedef struct {
    spi_host_device_t host;
    int mosi, miso, sclk, cs;
    uint32_t xtal_hz;
} sc16is752_config_t;

/* Adds the chip to the SPI bus and checks it answers through its scratch register. */
esp_err_t sc16is752_open(sc16is752_t *chip, const sc16is752_config_t *config);

/* Sets 8N1 at the given baud rate, enables and clears both FIFOs. */
esp_err_t sc16is752_set_baud(const sc16is752_t *chip, uint8_t channel, uint32_t baud);

/* Sends bytes in internal loopback and times them: returns the real baud rate, 0 on failure. */
uint32_t sc16is752_measure_baud(const sc16is752_t *chip, uint8_t channel);

esp_err_t sc16is752_clear_rx(const sc16is752_t *chip, uint8_t channel);

/* Queues bytes for sending; len must fit the 64 byte transmit FIFO. */
esp_err_t sc16is752_write(const sc16is752_t *chip, uint8_t channel, const uint8_t *data, size_t len);

/* Reads until terminator (kept in buf), buf is full, or timeout_ms passes; returns bytes read. */
size_t sc16is752_read_until(const sc16is752_t *chip, uint8_t channel, uint8_t terminator,
                            uint8_t *buf, size_t buf_size, int timeout_ms);
