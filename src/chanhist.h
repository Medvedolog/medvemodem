/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef MEDVEMODEM_CHANHIST_H
#define MEDVEMODEM_CHANHIST_H

#include <stdbool.h>
#include <stddef.h>
#include <json-c/json.h>

/*
 * Channel and whitelist mode history (r63/r64, tester Yuri 2026-12-17).
 * Pure logic: keeps a persistent journal of uplink switches (with reasons),
 * channel drop/recovery episodes (merged into one row with duration), full
 * no-internet outages, whitelist mode on/off transitions (with signals and
 * duration), backup intervals, and service-offline gaps (never counted as
 * no-internet). Bounded to ~1 MB on flash.
 */

#define MM_CHANHIST_MAX_BYTES (1024 * 1024)
#define MM_CHANHIST_MAX_EVENTS 4000
#define MM_CHANHIST_KEEP_S (31LL * 86400)
#define MM_CHANHIST_GAP_MIN_S 15
#define MM_CHANHIST_STEP_S 30		/* the wall clock moved this much against the monotonic one: it was set */
#define MM_CHANHIST_GONE_S 3600		/* a channel is checked every 5 min at most: unseen this long, it is gone */

/* Initialize/resume journal at daemon start; records a "service" gap if last_seen is in the past. */
void mm_chanhist_init(json_object *book, long long now_s);

/* Mark clean shutdown timestamp and prune before flushing to flash. */
void mm_chanhist_stop(json_object *book, long long now_s);

/* Hold the wall clock against the monotonic one, before every other call: on a step (NTP on a router without an RTC)
 * what this run recorded moves with it. True when it did. */
bool mm_chanhist_clock(json_object *book, long long now_s, long long mono_ms);

/* The recorders below return true when the journal itself changed, not only its last_seen marks. */

/* Update last_seen watermark in RAM; a channel no longer checked is closed where it was last seen. */
bool mm_chanhist_touch(json_object *book, long long now_s);

/* The operator removed this modem: its channels and their own drops go; the switches stay, they are the router's. */
bool mm_chanhist_forget(json_object *book, const char *id);

/* Record a channel reachability state ("ok", "limited", "down"); merges duplicates and drop+recovery. */
bool mm_chanhist_channel(json_object *book, long long now_s, const char *dev, const char *id,
			 const char *name, const char *state, const char *reason, const char *detail);

/* Record full no-internet state (all channels down vs at least one answering). */
bool mm_chanhist_outage(json_object *book, long long now_s, bool all_down,
			const char *last_dev, const char *last_name,
			const char *rec_dev, const char *rec_name);

/* Record primary channel switch A -> B with reason ("no_answer", "limited", "pin", "manual", "failback", "quota"). */
bool mm_chanhist_switch(json_object *book, long long now_s,
			const char *from_dev, const char *from_name,
			const char *to_dev, const char *to_name,
			const char *reason, const char *detail);

/* Record how a recovery step of a modem ended (recstage.c): state "ok", "stopped" or "unused", the stage it stopped at,
 * the seconds to the internet or -1. */
bool mm_chanhist_recovery(json_object *book, long long now_s, const char *id, const char *name, const char *level,
			  const char *state, const char *at, int internet_s);

/* Track whether traffic is currently on a backup channel instead of the configured primary. */
bool mm_chanhist_backup(json_object *book, long long now_s, bool on_backup);

/* Record whitelist mode (wlmode) transition on/off with reason, decision signals, and server. */
bool mm_chanhist_wlmode(json_object *book, long long now_s, bool on,
			const char *reason, const char *signals, const char *server);

/* Drop expired (>31d) entries and trim oldest entries to stay within max_bytes. */
void mm_chanhist_prune(json_object *book, long long now_s, size_t max_bytes);

/* Build period view ("day"|"week"|"month", filter "all"|"wl", newest-first up to limit). Caller frees. */
json_object *mm_chanhist_view(json_object *book, const char *period, const char *filter,
			      int limit, long long now_s);

#endif
