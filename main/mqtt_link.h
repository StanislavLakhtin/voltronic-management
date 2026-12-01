#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "settings.h"

/* Runs in the MQTT client task after every connection to the broker: the place to subscribe. */
typedef void (*mqtt_link_on_connect_t)(void);

/* Runs in the MQTT client task for every message on a subscribed topic; both strings end in '\0'. */
typedef void (*mqtt_link_on_message_t)(const char *topic, const char *payload);

/*
 * Topics are <prefix>/<node>/<subtopic>. <prefix>/<node>/status holds "online"
 * while the node is connected and "offline" (the broker's last will) after it
 * disappears.
 *
 * The node logs in with its own name as the user, so the broker's access rules
 * keep every node inside its own topics.
 */
esp_err_t mqtt_link_start(const settings_t *settings, mqtt_link_on_connect_t on_connect,
                          mqtt_link_on_message_t on_message);

/* "<prefix>/<node>", for anyone who has to name the node's topics to others. */
const char *mqtt_link_base(void);

bool mqtt_link_connected(void);

/* For messages up to a few hundred bytes, at an absolute topic; call from on_connect. */
void mqtt_link_subscribe(const char *topic);

/*
 * Hands a retained message to the client's outbox and returns at once: the
 * client task sends it when the broker is reachable. Never blocks the poller.
 */
void mqtt_link_publish(const char *subtopic, const char *payload);

/* Retained, delivered at least once, at an absolute topic: for configuration such as discovery. */
void mqtt_link_publish_config(const char *topic, const char *payload);

/*
 * Sends now, not retained, at most once, and only while connected: for a stream
 * such as the console, where a lost piece matters less than a stale one. Blocks
 * the caller while it sends; false if nothing was sent.
 */
bool mqtt_link_send(const char *subtopic, const char *data, size_t len);
