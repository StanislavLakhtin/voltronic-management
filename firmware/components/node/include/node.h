#pragma once

#include "esp_err.h"

/*
 * What every node of the plant has, whatever its role: settings written once
 * over USB, Wi-Fi, the broker, the console copied to MQTT, firmware updates over
 * the network, and the node itself in Home Assistant with its link and its
 * firmware. A role (inverter node, power node, …) adds only its own work:
 *
 *   node_begin(&ROLE);     first in app_main, before anything is printed
 *   …open the role's own hardware…
 *   node_connect();        joins the network; the node keeps itself there
 *
 * Rescue: when the broker keeps dropping the node within seconds of connecting
 * (link_health.h), the node restarts into rescue. It then joins as usual but
 * sends nothing except its status and firmware state, and skips the role's
 * on_connect, so whatever broke the link cannot break it again and an update
 * over the network gets through. Rescue ends with the update, or after half an
 * hour with a normal restart. The role's own work goes on all the while.
 *
 * Topics: see docs/architecture.md. Firmware for a role is published under
 * <prefix>/firmware/<role>/…, so one release never reaches another role's nodes.
 */
typedef struct {
    const char *name;    /* "inverter-node": the firmware topics and the log */
    const char *model;   /* what Home Assistant calls the node: "Inverter monitor" */
    /* After every connection to the broker, in the MQTT task: announce the
     * role's own devices, subscribe. The node's own device is already announced. */
    void (*on_connect)(const char *node_name);
    /* Every message on a topic the role subscribed to; may be NULL. */
    void (*on_message)(const char *topic, const char *payload);
} node_role_t;

/* Starts the console copy and, on the first run of an update, its trial. */
void node_begin(const node_role_t *role);

/*
 * Loads the settings and joins Wi-Fi and the broker, then reports the link every
 * CONFIG_NODE_REPORT_PERIOD_S. Fails, with the reason on the console, when the
 * node was never set up; the role keeps working without the network then.
 */
esp_err_t node_connect(void);

/* The node's name from its settings; "" before node_connect. */
const char *node_name(void);
