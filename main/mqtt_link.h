#pragma once

#include "esp_err.h"

/*
 * Topics are <prefix>/<node>/<subtopic>. <prefix>/<node>/status holds "online"
 * while the node is connected and "offline" (the broker's last will) after it
 * disappears.
 */
esp_err_t mqtt_link_start(const char *node_name);

/*
 * Hands a retained message to the client's outbox and returns at once: the
 * client task sends it when the broker is reachable. Never blocks the poller.
 */
void mqtt_link_publish(const char *subtopic, const char *payload);
