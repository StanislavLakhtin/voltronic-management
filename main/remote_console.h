#pragma once

/*
 * Everything the node prints, its own lines and the system's log alike, goes
 * to the USB console as before and also to <prefix>/<node>/log, so the node
 * can be watched without a cable:
 *
 *   mosquitto_sub -h <server> -u <user> -P '<password>' -t 'solar/+/log'
 *
 * While the broker is away the latest few kilobytes wait in memory, older
 * lines give way to newer ones, and they leave as soon as it is back.
 *
 * Call first in app_main, before anything is printed.
 */
void remote_console_start(void);
