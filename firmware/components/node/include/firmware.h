#pragma once

#include <stdbool.h>

/*
 * Firmware updates over the network, driven from Home Assistant.
 *
 * The server publishes, retained, the newest firmware of each role as two messages:
 *   <prefix>/firmware/<role>/version   its version, shown by Home Assistant
 *   <prefix>/firmware/<role>/url       where to download it (tools/release.sh does both)
 * The node reports its own version in <prefix>/<node>/firmware and installs
 * the newest one when Home Assistant sends "install" to
 * <prefix>/<node>/firmware/install.
 *
 * Only an image signed with the project key is accepted, so where it comes from
 * does not matter. A new firmware counts as good once it reaches the broker; one
 * that cannot within FIRMWARE_TRIAL_MINUTES is rolled back on the spot.
 */

/* Call at start: begins the trial if this is the first run of an update. */
void firmware_start(void);

/* Call on every connection to the broker; role names the firmware topics to follow. */
void firmware_on_connect(const char *role);

/* Call for every message the node receives; false if it was not about firmware. */
bool firmware_on_message(const char *topic, const char *payload);
