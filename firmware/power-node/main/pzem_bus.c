#include "pzem_bus.h"

#include "driver/uart.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "pzem bus";

static int bus = -1;

esp_err_t pzem_bus_open(int uart, int tx_pin, int rx_pin)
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
    ESP_RETURN_ON_ERROR(uart_set_pin(uart, tx_pin, rx_pin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE), TAG, "pins");
    bus = uart;
    return ESP_OK;
}

modbus_status_t pzem_bus_read(uint8_t address, pzem_reading_t *reading, int64_t *reply_us)
{
    uint8_t request[MODBUS_REQUEST_LEN];
    modbus_request(address, MODBUS_READ_INPUT, 0x0000, PZEM_REGISTERS, request);
    uart_flush_input(bus);
    uart_write_bytes(bus, request, sizeof request);
    uart_wait_tx_done(bus, pdMS_TO_TICKS(50));
    int64_t sent_us = esp_timer_get_time();

    /* The first three bytes tell an exception (5 bytes) from data (25 bytes). */
    uint8_t frame[MODBUS_READ_REPLY_LEN(PZEM_REGISTERS)];
    TickType_t wait = pdMS_TO_TICKS(CONFIG_POWER_REPLY_TIMEOUT_MS);
    int len = uart_read_bytes(bus, frame, 3, wait);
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
    modbus_status_t status = modbus_parse_read(frame, (size_t)len, address, registers, PZEM_REGISTERS, &exception);
    if (status == MODBUS_OK) {
        pzem_decode(registers, reading);
    }
    return status;
}
