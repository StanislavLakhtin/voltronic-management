#pragma once

#include <stddef.h>

#include "esp_err.h"

/*
 * What makes one node different from another: its name and the secrets of its
 * network. They live in the node's own memory (NVS, namespace "node"), written
 * once over USB by tools/provision.sh, so the firmware is the same for every
 * node, carries no password and can be handed out for updates.
 */
typedef struct {
    char name[32];            /* host name, MQTT user and client, topic level */
    char wifi_ssid[33];
    char wifi_password[65];   /* empty: an open network */
    char wifi_mac[18];        /* empty: the factory address */
    char mqtt_uri[128];
    char mqtt_password[65];
} settings_t;

/* Fails with a message on the console when the node was never set up. */
esp_err_t settings_load(settings_t *settings);

/*
 * A role's own setting, from the same memory and the same file in nodes/: for
 * example the power node's "lines". May be called before settings_load. Prints nothing,
 * so a secret may be read too; ESP_ERR_NVS_NOT_FOUND when the key is absent,
 * value is "" then.
 */
esp_err_t settings_read(const char *key, char *value, size_t size);
