#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "modbus.h"
#include "pzem.h"

/*
 * The UART all PZEM modules share: 9600 baud, 8N1, one exchange at a time.
 * Only the bus task uses it, so it needs no lock.
 */
esp_err_t pzem_bus_open(int uart, int tx_pin, int rx_pin);

/*
 * Asks the module at address for its ten registers. MODBUS_SHORT with nothing
 * received means silence: for a PZEM, no voltage on its line. reply_us: from
 * the end of sending to the last byte received.
 */
modbus_status_t pzem_bus_read(uint8_t address, pzem_reading_t *reading, int64_t *reply_us);
