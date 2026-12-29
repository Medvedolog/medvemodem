// SPDX-License-Identifier: GPL-3.0-only
/*
 * Channel and whitelist mode history manager (r63/r64, tester Yuri 2026-12-17).
 * Owns: RAM journal (chanhist.c), mirrored in <run>/channel-history.json once a
 * minute when dirty and flushed to flash (<state>/channel-history.json) once an
 * hour when something happened and on clean shutdown, capped at ~1 MB. A quiet hour
 * writes <state>/channel-seen.json alone, a few bytes: after a power cut it says how
 * long the service had worked. Survives reboots and restarts.
 */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <libubox/ulog.h>

#include "chanhist.h"
#include "daemon.h"

#define CHANHIST_RUN_MS 60000LL		/* mirror to tmpfs at most once a minute */
#ifndef CHANHIST_FLASH_MS
#define CHANHIST_FLASH_MS 3600000LL	/* flush to flash once an hour */
#endif

#define CHANHIST_RETRY_MS (CHANHIST_FLASH_MS / 12)	/* a write that failed: again in 5 minutes, not in an hour (audit of r70) */

static json_object *book;
static char cur_dev[32], cur_name[128];	/* the channel that carried the traffic last, its name kept after it is gone */
static bool run_dirty, flash_dirty;
static long long run_saved_ms = -1, flash_saved_ms = -1;

static void chanhist_save(bool to_flash)
{
	if (!book)
		return;
	mm_chanhist_prune(book, (long long)time(NULL), MM_CHANHIST_MAX_BYTES);
	if (run_dir && *run_dir) {
		mkdir(run_dir, 0755);
		if (state_file_put(run_dir, "channel-history.json", book, 0644))
			run_dirty = false;
	}
	run_saved_ms = now_mono_ms();
	if (to_flash && state_dir && *state_dir) {
		mkdir(state_dir, 0755);
		flash_saved_ms = now_mono_ms();
		if (state_file_put(state_dir, "channel-history.json", book, 0644)) {
			flash_dirty = false;
		} else {
			ULOG_WARN("chanhist: %s/channel-history.json not written; will retry\n", state_dir);
			flash_saved_ms -= CHANHIST_FLASH_MS - CHANHIST_RETRY_MS;
		}
	}
}

/* now, with the clock's step (NTP) taken into the journal first */
static long long stamp(void)
{
	long long now = (long long)time(NULL);

	if (mm_chanhist_clock(book, now, now_mono_ms()))
		run_dirty = flash_dirty = true;
	return now;
}

/* the hourly mark of a quiet journal */
static void seen_save(void)
{
	json_object *o = json_object_new_object();

	flash_saved_ms = now_mono_ms();
	json_object_object_add(o, "last_seen", json_object_get(json_object_object_get(book, "last_seen")));
	if (state_dir && *state_dir) {
		mkdir(state_dir, 0755);
		if (!state_file_put(state_dir, "channel-seen.json", o, 0644)) {
			ULOG_WARN("chanhist: %s/channel-seen.json not written; will retry\n", state_dir);
			flash_saved_ms -= CHANHIST_FLASH_MS - CHANHIST_RETRY_MS;
		}
	}
	json_object_put(o);
}

static void seen_load(void)
{
	char path[512];
	json_object *o, *v, *w = NULL;

	snprintf(path, sizeof(path), "%s/channel-seen.json", state_dir);
	o = json_object_from_file(path);
	if (json_object_is_type(o, json_type_object) && json_object_object_get_ex(o, "last_seen", &v) &&
	    json_object_is_type(v, json_type_int) && json_object_object_get_ex(book, "last_seen", &w) &&
	    json_object_get_int64(v) > json_object_get_int64(w))
		json_object_object_add(book, "last_seen", json_object_get(v));
	json_object_put(o);
}

void chanhist_mgr_start(void)
{
	char path[512];

	book = NULL;
	if (run_dir && *run_dir) {
		snprintf(path, sizeof(path), "%s/channel-history.json", run_dir);
		book = json_object_from_file(path);
	}
	if (!json_object_is_type(book, json_type_object)) {
		json_object_put(book);
		book = NULL;
		if (state_dir && *state_dir) {
			snprintf(path, sizeof(path), "%s/channel-history.json", state_dir);
			book = json_object_from_file(path);
			if (json_object_is_type(book, json_type_object))
				seen_load();
		}
	}
	if (!json_object_is_type(book, json_type_object)) {
		json_object_put(book);
		book = json_object_new_object();
	}
	mm_chanhist_init(book, (long long)time(NULL));
	stamp();
	run_dirty = true;
	flash_dirty = true;
	run_saved_ms = now_mono_ms();
	flash_saved_ms = now_mono_ms();
}

void chanhist_mgr_stop(void)
{
	cur_dev[0] = cur_name[0] = 0;
	if (!book)
		return;
	mm_chanhist_stop(book, stamp());
	chanhist_save(true);
	json_object_put(book);
	book = NULL;
}

void chanhist_tick(void)
{
	long long mono = now_mono_ms();

	if (!book)
		return;
	if (mm_chanhist_touch(book, stamp()))
		flash_dirty = true;
	run_dirty = true;	/* the last_seen marks: a crash is told from a stop by them */
	if (flash_saved_ms < 0 || mono - flash_saved_ms >= CHANHIST_FLASH_MS) {
		if (flash_dirty) {
			chanhist_save(true);
			return;
		}
		seen_save();
	}
	if (run_dirty && (run_saved_ms < 0 || mono - run_saved_ms >= CHANHIST_RUN_MS))
		chanhist_save(false);
}

void chanhist_channel(const char *dev, const char *id, const char *name,
		      const char *state, const char *reason, const char *detail)
{
	if (!book)
		return;
	if (mm_chanhist_channel(book, stamp(), dev, id, name, state, reason, detail))
		run_dirty = flash_dirty = true;
}

/* the operator forgot or removed the modem (the owner's r70, 2026-12-23: a phone removed by hand stayed in the history) */
void chanhist_forget(const char *id)
{
	if (book && mm_chanhist_forget(book, id))
		run_dirty = flash_dirty = true;
}

void chanhist_outage(bool all_down, const char *last_dev, const char *last_name,
		     const char *rec_dev, const char *rec_name)
{
	if (!book)
		return;
	if (mm_chanhist_outage(book, stamp(), all_down, last_dev, last_name, rec_dev, rec_name))
		run_dirty = flash_dirty = true;
}

void chanhist_switch(const char *from_dev, const char *from_name,
		     const char *to_dev, const char *to_name,
		     const char *reason, const char *detail)
{
	if (!book)
		return;
	snprintf(cur_dev, sizeof(cur_dev), "%s", to_dev ? to_dev : "");
	snprintf(cur_name, sizeof(cur_name), "%s", to_name ? to_name : "");
	if (mm_chanhist_switch(book, stamp(), from_dev, from_name, to_dev, to_name, reason, detail))
		run_dirty = flash_dirty = true;
}

/*
 * The channel of the default route as each pass sees it. Failover's moves and the operator's order record themselves;
 * a modem pulled out or without power takes its route along, the kernel sends the traffic to the next one, and nobody
 * moved anything: the history kept the operator's switches alone (the owner's r70, 2026-12-23). from_routed: the old
 * channel still has a default route, so a better one came back before it. A pass without a default route changes nothing.
 */
void chanhist_carrier(const char *dev, const char *name, bool (*from_routed)(const char *dev))
{
	if (!book || !dev || !*dev)
		return;
	if (*cur_dev && strcmp(cur_dev, dev)) {
		char was[sizeof(cur_dev)], was_name[sizeof(cur_name)];

		snprintf(was, sizeof(was), "%s", cur_dev);
		snprintf(was_name, sizeof(was_name), "%s", cur_name);
		chanhist_switch(was, was_name, dev, name, from_routed(was) ? "failback" : "gone", NULL);
		return;
	}
	snprintf(cur_dev, sizeof(cur_dev), "%s", dev);
	/* a modem on its way out answers to its device alone: its name stays */
	if (name && *name && (strcmp(name, dev) || !*cur_name))
		snprintf(cur_name, sizeof(cur_name), "%s", name);
}

void chanhist_recovery(const char *id, const char *name, const char *level, const char *state, const char *at, int internet_s)
{
	if (book && mm_chanhist_recovery(book, stamp(), id, name, level, state, at, internet_s))
		run_dirty = flash_dirty = true;
}

void chanhist_backup(bool on_backup)
{
	if (!book)
		return;
	if (mm_chanhist_backup(book, stamp(), on_backup))
		run_dirty = flash_dirty = true;
}

void chanhist_wlmode(bool on, const char *reason, const char *signals, const char *server)
{
	if (!book)
		return;
	if (mm_chanhist_wlmode(book, stamp(), on, reason, signals, server))
		run_dirty = flash_dirty = true;
}

enum { CH_PERIOD, CH_FILTER, CH_LIMIT, __CH_MAX };
const struct blobmsg_policy chanhist_policy[3] = {
	[CH_PERIOD] = { .name = "period", .type = BLOBMSG_TYPE_STRING },
	[CH_FILTER] = { .name = "filter", .type = BLOBMSG_TYPE_STRING },
	[CH_LIMIT]  = { .name = "limit",  .type = BLOBMSG_TYPE_INT32 },
};

int m_channel_history(struct ubus_context *ctx, struct ubus_object *obj, struct ubus_request_data *req,
		      const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__CH_MAX];
	const char *period, *filter;
	int limit, rc;
	json_object *o;

	(void)obj;
	(void)method;
	blobmsg_parse(chanhist_policy, __CH_MAX, tb, blob_data(msg), blob_len(msg));
	period = tb[CH_PERIOD] ? blobmsg_get_string(tb[CH_PERIOD]) : "day";
	filter = tb[CH_FILTER] ? blobmsg_get_string(tb[CH_FILTER]) : "all";
	limit = tb[CH_LIMIT] ? (int)blobmsg_get_u32(tb[CH_LIMIT]) : 100;
	o = mm_chanhist_view(book, period, filter, limit, stamp());
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}
