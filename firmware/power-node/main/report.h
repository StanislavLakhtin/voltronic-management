#pragma once

#include <stddef.h>

#include "line_state.h"
#include "window.h"

/*
 * What the node tells the broker, sent by its own task (the pusher), so the
 * aggregator never waits for the network. Events go ahead of summaries: a line
 * going low or lost reaches Home Assistant before any summary still queued.
 *
 *   <prefix>/<node>/<line>                summary of the last window, JSON
 *   <prefix>/<node>/<line>/state          normal | low | high | lost, retained
 *   <prefix>/<node>/<line>/status         online | offline: does its PZEM answer
 *   <prefix>/<node>/<line>/event          each change of condition, JSON, not retained
 *   <prefix>/<node>/<line>/limits/<name>  low, recover, high in volts, retained;
 *                                         Home Assistant sets them at …/<name>/set
 */

/* Creates the queues and the pusher task; call once the lines are known. */
void report_start(void);

/* Both copy what they are given and return at once. */
void report_event(size_t line, const line_event_t *event);
void report_summary(size_t line, const summary_t *summary);

/* For node_role_t: Home Assistant descriptions, limits, conditions, subscriptions. */
void report_on_connect(const char *node_name);
void report_on_message(const char *topic, const char *payload);
