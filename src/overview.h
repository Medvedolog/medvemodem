/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef MEDVEMODEM_OVERVIEW_H
#define MEDVEMODEM_OVERVIEW_H

#include <stdbool.h>
#include <json-c/json.h>

/*
 * The report's common part (the owner, 2026-12-24; docs/REPORT-SAMPLE-R71.md): the router, the stability by day, week and
 * month, the modems in a line each, and a summary in words. Nothing is asked of a modem for it: the engine's last readings,
 * its channel history and the router's own files. What was not read is said to be unknown, never guessed.
 */

/* The router itself: model, CPU, uptime, load, the busiest program (its name only), memory, space, USB devices. */
json_object *mm_overview_router(void);

/*
 * Pure. facts: {now, version, running, uptime_s, system, router, health (health_status()), devices [], uplink,
 * history {day, week, month}}. A new object {summary [lines], brief [lines], router, stability, modems}; no name the
 * operator gave, no number, address or serial goes into it.
 */
json_object *mm_overview_build(json_object *facts, bool ru);

#endif
