#include "port.h"

#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "port";

#define UART_RX_BUFFER 256   /* the driver needs more than the 128 byte hardware FIFO */

/* SC16IS752 channel */

static void sc16_clear_rx(const port_t *port)
{
    sc16is752_clear_rx(port->sc16.chip, port->sc16.channel);
}

static void sc16_write(const port_t *port, const uint8_t *data, size_t len)
{
    sc16is752_write(port->sc16.chip, port->sc16.channel, data, len);
}

static size_t sc16_read_until(const port_t *port, uint8_t terminator, uint8_t *buf, size_t size, int timeout_ms)
{
    return sc16is752_read_until(port->sc16.chip, port->sc16.channel, terminator, buf, size, timeout_ms);
}

static const port_ops_t SC16_OPS = {sc16_clear_rx, sc16_write, sc16_read_until};

port_t port_sc16is752(char name, const sc16is752_t *chip, uint8_t channel)
{
    return (port_t){.name = name, .ops = &SC16_OPS, .sc16 = {chip, channel}};
}

/* ESP32 UART */

static void native_clear_rx(const port_t *port)
{
    uart_flush_input(port->uart);
}

static void native_write(const port_t *port, const uint8_t *data, size_t len)
{
    uart_write_bytes(port->uart, data, len);
}

static size_t native_read_until(const port_t *port, uint8_t terminator, uint8_t *buf, size_t size, int timeout_ms)
{
    size_t count = 0;
    int64_t deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (count < size) {
        int64_t left_ms = (deadline_us - esp_timer_get_time()) / 1000;
        if (left_ms <= 0 || uart_read_bytes(port->uart, &buf[count], 1, pdMS_TO_TICKS(left_ms) + 1) != 1) {
            break;   /* time is up */
        }
        if (buf[count++] == terminator) {
            break;
        }
    }
    return count;
}

static const port_ops_t UART_OPS = {native_clear_rx, native_write, native_read_until};

esp_err_t port_uart_open(port_t *port, char name, uart_port_t uart, int tx_pin, int rx_pin, uint32_t baud)
{
    const uart_config_t config = {
        .baud_rate = (int)baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(uart_driver_install(uart, UART_RX_BUFFER, 0, 0, NULL, 0), TAG, "driver");
    ESP_RETURN_ON_ERROR(uart_param_config(uart, &config), TAG, "settings");
    ESP_RETURN_ON_ERROR(uart_set_pin(uart, tx_pin, rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE), TAG, "pins");
    *port = (port_t){.name = name, .ops = &UART_OPS, .uart = uart};
    return ESP_OK;
}
