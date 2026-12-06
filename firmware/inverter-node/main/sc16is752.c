#include "sc16is752.h"

#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "sc16is752";

enum {
    REG_RHR_THR = 0x00,
    REG_FCR = 0x02,
    REG_LCR = 0x03,
    REG_MCR = 0x04,
    REG_LSR = 0x05,
    REG_SPR = 0x07,
    REG_DLL = 0x00,   /* with LCR.DLAB set */
    REG_DLH = 0x01,   /* with LCR.DLAB set */
};

#define LCR_8N1 0x03
#define LCR_DLAB 0x80
#define FCR_ENABLE 0x01
#define FCR_CLEAR_RX 0x02
#define FCR_CLEAR_TX 0x04
#define MCR_LOOPBACK 0x10
#define LSR_DATA_READY 0x01
#define LSR_TX_EMPTY 0x40
#define FIFO_SIZE 64

/* SPI address byte: [7] read, [6:3] register, [2:1] channel. */
static uint8_t address(uint8_t reg, uint8_t channel, bool read)
{
    return (read ? 0x80 : 0x00) | (uint8_t)((reg & 0x0F) << 3) | (uint8_t)((channel & 0x03) << 1);
}

/*
 * The only way to the chip. ESP-IDF does not guard polling transactions on one
 * device from several tasks, and channels A and B share this device.
 */
static esp_err_t transmit(const sc16is752_t *chip, spi_transaction_t *t)
{
    xSemaphoreTake(chip->lock, portMAX_DELAY);
    esp_err_t err = spi_device_polling_transmit(chip->spi, t);
    xSemaphoreGive(chip->lock);
    return err;
}

static esp_err_t reg_write(const sc16is752_t *chip, uint8_t reg, uint8_t channel, uint8_t value)
{
    uint8_t tx[2] = {address(reg, channel, false), value};
    spi_transaction_t t = {.length = 16, .tx_buffer = tx};
    return transmit(chip, &t);
}

static esp_err_t reg_read(const sc16is752_t *chip, uint8_t reg, uint8_t channel, uint8_t *value)
{
    uint8_t tx[2] = {address(reg, channel, true), 0};
    uint8_t rx[2] = {0};
    spi_transaction_t t = {.length = 16, .tx_buffer = tx, .rx_buffer = rx};
    esp_err_t err = transmit(chip, &t);
    *value = rx[1];
    return err;
}

esp_err_t sc16is752_open(sc16is752_t *chip, const sc16is752_config_t *config)
{
    spi_bus_config_t bus = {
        .mosi_io_num = config->mosi,
        .miso_io_num = config->miso,
        .sclk_io_num = config->sclk,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
    };
    esp_err_t err = spi_bus_initialize(config->host, &bus, SPI_DMA_DISABLED);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {   /* the bus may already be up */
        return err;
    }

    spi_device_interface_config_t device = {
        .clock_speed_hz = 1000 * 1000,
        .mode = 0,
        .spics_io_num = config->cs,
        .queue_size = 1,
    };
    ESP_RETURN_ON_ERROR(spi_bus_add_device(config->host, &device, &chip->spi), TAG, "add device");
    chip->xtal_hz = config->xtal_hz;
    chip->lock = xSemaphoreCreateMutexStatic(&chip->lock_storage);

    for (uint8_t channel = 0; channel < 2; channel++) {
        uint8_t echo = 0;
        reg_write(chip, REG_SPR, channel, 0x5A);
        reg_read(chip, REG_SPR, channel, &echo);
        if (echo != 0x5A) {
            ESP_LOGE(TAG, "channel %c: scratch register read back 0x%02X instead of 0x5A, "
                          "check SPI wiring and chip select", 'A' + channel, echo);
            return ESP_ERR_NOT_FOUND;
        }
    }
    return ESP_OK;
}

esp_err_t sc16is752_set_baud(const sc16is752_t *chip, uint8_t channel, uint32_t baud)
{
    uint32_t divisor = chip->xtal_hz / (16 * baud);
    if (divisor == 0 || divisor > 0xFFFF) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(reg_write(chip, REG_MCR, channel, 0), TAG, "MCR");   /* no prescaler, no loopback */
    ESP_RETURN_ON_ERROR(reg_write(chip, REG_LCR, channel, LCR_DLAB), TAG, "LCR");
    ESP_RETURN_ON_ERROR(reg_write(chip, REG_DLL, channel, divisor & 0xFF), TAG, "DLL");
    ESP_RETURN_ON_ERROR(reg_write(chip, REG_DLH, channel, divisor >> 8), TAG, "DLH");
    ESP_RETURN_ON_ERROR(reg_write(chip, REG_LCR, channel, LCR_8N1), TAG, "LCR");
    return reg_write(chip, REG_FCR, channel, FCR_ENABLE | FCR_CLEAR_RX | FCR_CLEAR_TX);
}

uint32_t sc16is752_measure_baud(const sc16is752_t *chip, uint8_t channel)
{
    /* In loopback the TX pin stays idle, so nothing reaches the inverter while we time it. */
    static const size_t BYTES = 16;
    uint8_t probe[16];
    memset(probe, 0x55, sizeof probe);

    reg_write(chip, REG_MCR, channel, MCR_LOOPBACK);
    int64_t start_us = esp_timer_get_time();
    sc16is752_write(chip, channel, probe, BYTES);

    uint8_t lsr = 0;
    int64_t deadline_us = start_us + 2000 * 1000;
    do {
        reg_read(chip, REG_LSR, channel, &lsr);
    } while (!(lsr & LSR_TX_EMPTY) && esp_timer_get_time() < deadline_us);
    int64_t elapsed_us = esp_timer_get_time() - start_us;

    reg_write(chip, REG_MCR, channel, 0);
    sc16is752_clear_rx(chip, channel);

    if (!(lsr & LSR_TX_EMPTY) || elapsed_us <= 0) {
        return 0;
    }
    return (uint32_t)(BYTES * 10 * 1000000LL / elapsed_us);   /* start + 8 data + stop bits */
}

esp_err_t sc16is752_clear_rx(const sc16is752_t *chip, uint8_t channel)
{
    return reg_write(chip, REG_FCR, channel, FCR_ENABLE | FCR_CLEAR_RX);
}

esp_err_t sc16is752_write(const sc16is752_t *chip, uint8_t channel, const uint8_t *data, size_t len)
{
    if (len > FIFO_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }
    /* One SPI burst: the address byte, then every byte goes into the transmit FIFO. */
    uint8_t tx[1 + FIFO_SIZE];
    tx[0] = address(REG_RHR_THR, channel, false);
    memcpy(&tx[1], data, len);
    spi_transaction_t t = {.length = 8 * (1 + len), .tx_buffer = tx};
    return transmit(chip, &t);
}

size_t sc16is752_read_until(const sc16is752_t *chip, uint8_t channel, uint8_t terminator,
                            uint8_t *buf, size_t buf_size, int timeout_ms)
{
    size_t count = 0;
    int64_t deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (count < buf_size && esp_timer_get_time() < deadline_us) {
        uint8_t lsr = 0;
        if (reg_read(chip, REG_LSR, channel, &lsr) != ESP_OK || !(lsr & LSR_DATA_READY)) {
            vTaskDelay(1);   /* the 64 byte FIFO holds 260 ms at 2400 baud, one tick loses nothing */
            continue;
        }
        reg_read(chip, REG_RHR_THR, channel, &buf[count]);
        if (buf[count++] == terminator) {
            break;
        }
    }
    return count;
}
