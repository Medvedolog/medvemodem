/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Internal core-to-core interface for ModemManager worker supervision,
 * device inhibition, and backend hook runner.
 *
 * NOT for mgr_*.c modules (enforced by tests/test_structure.py).
 */
#ifndef MEDVEMODEM_CORE_MM_H
#define MEDVEMODEM_CORE_MM_H

#include <stdbool.h>
#include <stddef.h>

#include <json-c/json.h>
#include <libubus.h>

#define MM_WORKER_TIMEOUT_MS 15000
#define MM_FRESH_MS 15000

/* Owned by core_mm.c (mm_backend, mm_devices, mm_devices_at, mm_running, mmcli_path, qmicli_path,
 * uplink_override_ms, mm_schedule, mm_maybe_refresh, hook_run, uci_plain_name are also in daemon.h) */
extern int mm_timeout_ms;
extern int mm_gentle_ms;
extern long long mm_empty_at;
extern int mm_followups;
extern int antennas_on;
extern json_object *mm_unmapped;
extern json_object *mm_conflicts;
extern int mm_modems;
extern json_object *mm_withdrawn;
extern json_object *esim_holds;

void core_mm_init(void);
void core_mm_stop(void);
void core_mm_cleanup(void);
bool mm_stale(void);
void mm_report_ports(const char *id);
void inhibits_rearm_after_mm_restart(void);

/* Provided by medvemodemd.c (until remaining stages) */
extern json_object *mm_reported;
extern json_object *frozen_map;
extern json_object *frozen_withdrawn;
extern json_object *known_models;
extern bool known_dirty;
extern json_object *sim_secret;
static inline const char *sim_spn_of(const char *id) { return sim_secret ? jstr(json_object_object_get(sim_secret, id), "spn") : NULL; }
extern json_object *deactivated;
extern struct ubus_object object;

void mm_waiters_answer(void);
void mm_kick_check(void);
void ifup_after_take(const char *id);
void identity_sync(void);
bool mm_returning(const char *id);
void hostfix_sync(void);
void watch_sync(void);
void iface_sync(void);
void apn_auto_sync(void);
void auto_connect_sync(void);
void known_save(void);
void note_stability(const char *id);
void history_save(void);
void gone_down_sync(void);
void discovery_pass(const char *why);
json_object *profile_from_mm(json_object *rec, json_object *mm);

void load_note_mm_start(long long start_ms, bool cells_run);
void load_note_mm_done(long long elapsed_ms, bool killed);

#endif
