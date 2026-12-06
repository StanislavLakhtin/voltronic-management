#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "modbus.h"
#include "pzem.h"

/*
 * One UART, 9600 baud 8N1, for every PZEM, each on its own pair of wires: the
 * GPIO matrix moves the UART to a line's pins before asking its module. So
 * every module is alone on its wires and answers the general address 0xF8,
 * whatever address it left the factory with; no module needs an address of its
 * own, each keeps its own TX pull-up, and a module that fails holding its TX
 * low silences only its own line. Only the bus task uses it, so no lock.
 */
esp_err_t pzem_bus_open(int uart);

/*
 * Asks the module on these pins for its ten registers. MODBUS_SHORT with
 * nothing received means silence: for a PZEM, no voltage on its line.
 * reply_us: from the end of sending to the last byte received.
 */
modbus_status_t pzem_bus_read(int tx_pin, int rx_pin, pzem_reading_t *reading, int64_t *reply_us);
