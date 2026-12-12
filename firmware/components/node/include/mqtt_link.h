#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "settings.h"

/* What the link tells its owner; any of them may be NULL. */
typedef struct {
    /* In the MQTT client task after every connection to the broker: the place to subscribe. */
    void (*on_connect)(void);
    /* In the MQTT client task for every message on a subscribed topic; both strings end in '\0'. */
    void (*on_message)(const char *topic, const char *payload);
    /* In the MQTT client task when a link the broker had answered ends, after held_us. */
    void (*on_drop)(int64_t held_us);
    /* In the timer task once the present link has held LINK_HELD_US (link_health.h). */
    void (*on_held)(void);
} mqtt_link_events_t;

/*
 * Topics are <prefix>/<node>/<subtopic>. <prefix>/<node>/status holds "online"
 * while the node is connected and "offline" (the broker's last will) after it
 * disappears.
 *
 * The node logs in with its own name as the user, so the broker's access rules
 * keep every node inside its own topics.
 */
esp_err_t mqtt_link_start(const settings_t *settings, const mqtt_link_events_t *events);

/* "<prefix>/<node>", for anyone who has to name the node's topics to others. */
const char *mqtt_link_base(void);

bool mqtt_link_connected(void);

/* For messages up to a few hundred bytes, at an absolute topic; call from on_connect. */
void mqtt_link_subscribe(const char *topic);

/*
 * Sends a retained message right away from the calling task; without a broker
 * the message is dropped, since the next cycle brings a fresher one.
 */
void mqtt_link_publish(const char *subtopic, const char *payload);

/*
 * Rescue: from now on only the status and mqtt_link_publish_essential go out;
 * everything else, from any task, is dropped. The node's own work goes on.
 */
void mqtt_link_hush(void);

/* As mqtt_link_publish, but sent in rescue too: for the firmware state alone. */
void mqtt_link_publish_essential(const char *subtopic, const char *payload);

/* Retained, delivered at least once, at an absolute topic: for configuration such as discovery. */
void mqtt_link_publish_config(const char *topic, const char *payload);

/*
 * Sends now, not retained, at most once, and only while connected: for a stream
 * such as the console, where a lost piece matters less than a stale one. Blocks
 * the caller while it sends; false if nothing was sent.
 */
bool mqtt_link_send(const char *subtopic, const char *data, size_t len);
