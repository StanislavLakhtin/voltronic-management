#include "pzem_bus.h"

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "pzem bus";

static int bus = -1;
static int bus_tx = -1;   /* the pins the UART is on now; -1: none yet */
static int bus_rx = -1;

esp_err_t pzem_bus_open(int uart)
{
    const uart_config_t config = {
        .baud_rate = 9600,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(uart_driver_install(uart, 256, 0, 0, NULL, 0), TAG, "driver");
    ESP_RETURN_ON_ERROR(uart_param_config(uart, &config), TAG, "parameters");
    bus = uart;
    return ESP_OK;
}

/*
 * Moves the UART to a line. The previous transmit pin goes back to a plain
 * input with its pull-up: the module's RX LED, fed from its own 5V pin, then
 * sees no voltage across it and stays dark, as when the line is idle.
 */
static void select_line(int tx_pin, int rx_pin)
{
    if (tx_pin == bus_tx && rx_pin == bus_rx) {
        return;
    }
    if (bus_tx >= 0) {
        gpio_reset_pin(bus_tx);
    }
    uart_set_pin(bus, tx_pin, rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    bus_tx = tx_pin;
    bus_rx = rx_pin;
}

modbus_status_t pzem_bus_read(int tx_pin, int rx_pin, pzem_reading_t *reading, int64_t *reply_us)
{
    select_line(tx_pin, rx_pin);
    uint8_t request[MODBUS_REQUEST_LEN];
    modbus_request(PZEM_ANY_ADDRESS, MODBUS_READ_INPUT, 0x0000, PZEM_REGISTERS, request);
    uart_flush_input(bus);   /* also drops whatever the switch of pins looked like */
    uart_write_bytes(bus, request, sizeof request);
    uart_wait_tx_done(bus, pdMS_TO_TICKS(50));
    int64_t sent_us = esp_timer_get_time();

    /* The first three bytes tell an exception (5 bytes) from data (25 bytes). */
    uint8_t frame[MODBUS_READ_REPLY_LEN(PZEM_REGISTERS)];
    int len = uart_read_bytes(bus, frame, 3, pdMS_TO_TICKS(CONFIG_POWER_REPLY_TIMEOUT_MS));
    if (len == 3) {
        size_t total = frame[1] & 0x80 ? MODBUS_EXCEPTION_LEN : MODBUS_READ_REPLY_LEN(PZEM_REGISTERS);
        int rest = uart_read_bytes(bus, frame + 3, total - 3, pdMS_TO_TICKS(50));
        len += rest > 0 ? rest : 0;
    }
    *reply_us = esp_timer_get_time() - sent_us;
    if (len <= 0) {
        return MODBUS_SHORT;
    }
    uint16_t registers[PZEM_REGISTERS];
    uint8_t exception = 0;
    /* Alone on its wires, the module may answer with its own address: any is fine. */
    modbus_status_t status = modbus_parse_read(frame, (size_t)len, MODBUS_ANY_ADDRESS, registers,
                                               PZEM_REGISTERS, &exception);
    if (status == MODBUS_OK) {
        pzem_decode(registers, reading);
    }
    return status;
}
