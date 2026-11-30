#pragma once

#include <stdbool.h>

#include "esp_err.h"

/* Joins the network from menuconfig and keeps rejoining it after every loss. */
esp_err_t wifi_start(const char *host_name);

/* Signal level of the access point in dBm; false while not connected. */
bool wifi_rssi(int *rssi);
