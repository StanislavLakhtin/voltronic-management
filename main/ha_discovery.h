#pragma once

/*
 * Home Assistant MQTT discovery: describes the node and every inverter channel
 * as devices with their sensors, so they appear in Home Assistant without any
 * configuration on the server. The sensors read the raw replies the node
 * already publishes; the knowledge of which QPIGS field means what lives here.
 *
 * Call on every connection to the broker. The messages are retained and the
 * same each time, so repeating them is harmless.
 */
/* ports: the letters of the node's ports, "ABC", one inverter device each. */
void ha_discovery_announce(const char *node_name, const char *ports);
