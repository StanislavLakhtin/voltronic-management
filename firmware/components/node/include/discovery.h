#pragma once

#include <stddef.h>

/*
 * Home Assistant MQTT discovery, device-based: one retained message per device
 * at homeassistant/device/<node>/<object>/config describes the device and all
 * its entities. The node announces its own device; a role announces the devices
 * it watches the same way, with "via_device" set to the node's name.
 */

#define DISCOVERY_PAYLOAD_MAX 8192

/* Text that grows by printf and remembers if it ever ran out of room. */
typedef struct {
    char buf[DISCOVERY_PAYLOAD_MAX];
    size_t len;
} discovery_payload_t;

void discovery_add(discovery_payload_t *p, const char *format, ...) __attribute__((format(printf, 2, 3)));

/* Sends the description, or logs that it did not fit and sends nothing. */
void discovery_publish(const char *node_name, const char *object, const discovery_payload_t *p);
