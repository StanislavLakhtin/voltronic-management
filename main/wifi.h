#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_netif_ip_addr.h"
#include "settings.h"

/* Joins the network from the node's settings and keeps rejoining it after every loss. */
esp_err_t wifi_start(const settings_t *settings);

/*
 * The link as the node sees it. Once the node has an address it pings its
 * gateway every second; the router sits right behind the access point, so
 * lost pings are lost radio packets.
 */
typedef struct {
    char ssid[33];
    uint8_t bssid[6];        /* the access point the node is joined to */
    uint8_t channel;
    int8_t rssi;             /* dBm */
    uint8_t mac[6];          /* the node's own */
    esp_ip4_addr_t ip;
    uint32_t disconnects;    /* since start */
    uint32_t pings;          /* since the previous report */
    uint32_t replies;        /* since the previous report */
    uint32_t reply_ms_sum;   /* since the previous report: replies * average round trip */
} wifi_report_t;

/* Fills the report and starts a new ping count; false while not connected. */
bool wifi_report(wifi_report_t *report);
