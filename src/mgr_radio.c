/* SPDX-License-Identifier: GPL-3.0-only */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <libubox/ulog.h>

#include "at.h"
#include "daemon.h"
#include "radio.h"

/*
 * The radio settings manager (spec 25.9.12 stage 2, daemon.h): a change, the
 * wait for the connection, the rollback; journalled so a restart of the
 * engine keeps the way back (audit F03).
 */

#define RADIO_WAIT_S 120		/* the connection must come back within this, or the change goes back */
#define RADIO_WAIT_RESTART_S 240	/* ... after a module restart (a cell lock on the T99W175) */
#ifndef RADIO_WAIT_MIN_S
#define RADIO_WAIT_MIN_S 30	/* (tests: shorter) */
#endif
#ifndef RADIO_SETTLE_MS
#define RADIO_SETTLE_MS 20000	/* the modem re-registers: no verdict before this (tests: shorter) */
#endif
#define RADIO_STEP_MS 30000	/* one mmcli or modem_ctrl.sh write */
/* a change that is over (kept, rolled back) offers «Вернуть как было» this long, and not after a restart of the engine
 * (the owner, 2026-10-26: «Изменение оставлено» stayed on a T77 after a reboot) */
#define RADIO_DONE_S 3600

static json_object *radio_txn;		/* device_id -> the last change of its radio settings */

/*
 * The cell-lock guard (the owner, 2026-10-28): a modem locked to a
 * cell that goes away (a sector switched off, the operator's works) sits without a network until someone notices. A
 * lock MedveModem set and that was kept is armed here with the way back read before it; when the modem has had no
 * registration for core.radio_lock_guard minutes, the old settings are written back (not «everything auto»). A few
 * tries 10 minutes apart, then it gives up; the guard is gone once the lock is undone, by it or by anyone.
 */
#ifndef RADIO_GUARD_UNIT_MS
#define RADIO_GUARD_UNIT_MS 60000	/* a guard minute (tests: shorter) */
#endif
#define RADIO_GUARD_DEFAULT "10"
#define RADIO_GUARD_TRIES 3
#define RADIO_GUARD_AGAIN_MIN 10	/* between tries */
static json_object *radio_guard;	/* device_id -> {via, dialect, back, lock, prev_lock, tries}, journalled */
static json_object *guard_clock;	/* device_id -> {since, next, read, armed} monotonic ms, RAM only */

static json_object *radio_txn_of(const char *id)
{
	return radio_txn ? json_object_object_get(radio_txn, id) : NULL;
}

/*
 * The changes are journalled in the state directory before the first write
 * and at every step (audit F03): an engine that restarts in the middle still
 * knows the way back. Only the steps are kept: the owner, its ModemManager
 * index, the tty or the QModem section are resolved again when they run.
 */
static bool radio_txn_save(void)
{
	char path[PATH_MAX];

	snprintf(path, sizeof(path), "%s/radio-txn.json", state_dir);
	if (!radio_txn || !json_object_object_length(radio_txn)) {
		unlink(path);
		return true;
	}
	/* written whole and synced, or not at all (the r58 audit: a full flash left no way back after a crash) */
	if (state_file_put(state_dir, "radio-txn.json", radio_txn, 0644))
		return true;
	ULOG_ERR("cannot write %s: %s\n", path, strerror(errno));
	return false;
}

static bool radio_done(json_object *t)
{
	const char *s = jstr(t, "state");

	return s && (!strcmp(s, "kept") || !strcmp(s, "rolled_back") || !strcmp(s, "not_held"));
}

/* the changes that are over: all of them at start, else those older than RADIO_DONE_S */
static void radio_forget_done(bool all)
{
	json_object *gone = json_object_new_array();
	long long now = (long long)time(NULL);
	size_t i;

	json_object_object_foreach(radio_txn, id, t)
		/* one whose settings are not written yet is not over (an outside audit, 2026-12-24) */
		if (radio_done(t) && !json_object_get_boolean(json_object_object_get(t, "persist_pending")) && (all || now - json_object_get_int64(json_object_object_get(t, "at")) >= RADIO_DONE_S))
			json_object_array_add(gone, json_object_new_string(id));
	for (i = 0; i < json_object_array_length(gone); i++)
		json_object_object_del(radio_txn, json_object_get_string(json_object_array_get_idx(gone, i)));
	if (json_object_array_length(gone))
		radio_txn_save();
	json_object_put(gone);
}

static void radio_guard_save(void)
{
	char path[PATH_MAX];

	snprintf(path, sizeof(path), "%s/radio-guard.json", state_dir);
	if (!radio_guard || !json_object_object_length(radio_guard)) {
		unlink(path);
		return;
	}
	if (!state_file_put(state_dir, "radio-guard.json", radio_guard, 0644))
		ULOG_ERR("cannot write %s: %s\n", path, strerror(errno));
}

/* minutes without a registration before the lock goes back; 0: off */
static int radio_guard_minutes(void)
{
	int m = atoi(core_opt("radio_lock_guard", RADIO_GUARD_DEFAULT));

	return m < 0 ? 0 : m > 120 ? 120 : m;
}

static json_object *radio_guard_clock(const char *id)
{
	json_object *c;

	if (!guard_clock)
		guard_clock = json_object_new_object();
	if (!(c = json_object_object_get(guard_clock, id))) {
		c = json_object_new_object();
		json_object_object_add(guard_clock, id, c);
	}
	return c;
}

static long long clock_get(json_object *c, const char *k)
{
	return json_object_get_int64(json_object_object_get(c, k));
}

static void clock_set(json_object *c, const char *k, long long v)
{
	json_object_object_add(c, k, json_object_new_int64(v));
}

/* the guard's kind: a cell lock's (absent: written before r160) or a band restriction's (the owner, 2026-11-06,
 * band failover: a band lock that loses the network goes back like a cell lock) */
static bool guard_bands(json_object *g)
{
	return jstr(g, "kind") && !strcmp(jstr(g, "kind"), "bands");
}

static const char *guard_event(json_object *g)
{
	return guard_bands(g) ? "band-guard" : "radio-guard";
}

static void radio_guard_drop(const char *id, const char *why)
{
	if (!radio_guard || !json_object_object_get(radio_guard, id))
		return;
	ULOG_INFO("radio %s: the cell-lock guard is off (%s)\n", id, why);
	json_object_object_del(radio_guard, id);
	if (guard_clock)
		json_object_object_del(guard_clock, id);
	radio_guard_save();
}

/*
 * a change is over and stays (kept, or applied with no connection to watch): a lock arms the guard with the way back
 * read before it; an unlock disarms it; a change of the modes or bands alone keeps the guard with a way back that
 * undoes the lock only (computed when that change started, "guard_back"), so it never brings old bands back
 */
static void radio_settled(const char *id, json_object *t)
{
	json_object *want = json_object_object_get(t, "want"), *cl = NULL, *g;

	if (!json_object_object_get_ex(want, "cell_lock", &cl)) {
		json_object *bands = json_object_object_get(want, "bands");

		g = radio_guard ? json_object_object_get(radio_guard, id) : NULL;
		/* a band restriction arms a band guard with the settings read before it; «any» bands disarm it; a later
		 * restriction keeps the first way back (to the bands before any restriction) */
		if (!g && json_object_is_type(bands, json_type_array) && json_object_array_length(bands) &&
		    json_object_object_get(t, "back")) {
			if (!radio_guard)
				radio_guard = json_object_new_object();
			g = json_object_new_object();
			json_object_object_add(g, "kind", json_object_new_string("bands"));
			json_object_object_add(g, "via", json_object_get(json_object_object_get(t, "via")));
			json_object_object_add(g, "dialect", json_object_get(json_object_object_get(t, "dialect")));
			json_object_object_add(g, "back", json_object_get(json_object_object_get(t, "back")));
			/* the bands before any restriction: a later change of the modes rebuilds the way back from them */
			json_object_object_add(g, "prev_bands", json_object_get(json_object_object_get(json_object_object_get(t, "previous"), "bands")));
			json_object_object_add(g, "tries", json_object_new_int(0));
			json_object_object_add(radio_guard, id, g);
			clock_set(radio_guard_clock(id), "armed", now_mono_ms());
			clock_set(radio_guard_clock(id), "since", 0);
			radio_guard_save();
			ULOG_INFO("radio %s: the band-lock guard is armed\n", id);
			return;
		}
		if (g && guard_bands(g)) {
			if (json_object_is_type(bands, json_type_string) && !strcmp(json_object_get_string(bands), "any"))
				radio_guard_drop(id, "the bands are any again");
			else if (json_object_object_get(t, "guard_back")) {
				/* the audit of r162 (item 4): a change of the modes after the restriction stays; the way back is
				 * the bands before it with the modes as they are now */
				json_object_object_add(g, "back", json_object_get(json_object_object_get(t, "guard_back")));
				radio_guard_save();
				ULOG_INFO("radio %s: the band guard's way back follows the later change\n", id);
			}
			return;
		}
		if (!g)
			return;
		if (!json_object_object_get(t, "guard_back")) {
			radio_guard_drop(id, "the lock's way back could not be planned after another change");
			return;
		}
		json_object_object_add(g, "back", json_object_get(json_object_object_get(t, "guard_back")));
		radio_guard_save();
		return;
	}
	if (!json_object_is_type(cl, json_type_object)) {
		radio_guard_drop(id, "the cell lock is off");
		return;
	}
	if (!radio_guard)
		radio_guard = json_object_new_object();
	g = json_object_new_object();
	json_object_object_add(g, "via", json_object_get(json_object_object_get(t, "via")));
	json_object_object_add(g, "dialect", json_object_get(json_object_object_get(t, "dialect")));
	json_object_object_add(g, "back", json_object_get(json_object_object_get(t, "back")));
	json_object_object_add(g, "lock", json_object_get(cl));
	json_object_object_add(g, "prev_lock", json_object_get(json_object_object_get(json_object_object_get(t, "previous"), "cell_lock")));
	json_object_object_add(g, "tries", json_object_new_int(0));
	json_object_object_add(radio_guard, id, g);
	clock_set(radio_guard_clock(id), "armed", now_mono_ms());
	clock_set(radio_guard_clock(id), "since", 0);
	radio_guard_save();
	ULOG_INFO("radio %s: the cell-lock guard is armed\n", id);
}

/*
 * is the modem on a network: 1 yes, 0 no, -1 not known. A working connection is a yes; ModemManager's registration
 * when it holds the modem (a disabled, locked or failed modem is not the lock's doing: not known); else the engine's
 * AT reading, asked for once a guard minute while the connection is down
 */
static int radio_guard_registered(const char *id, json_object *rec, json_object *clock, long long now)
{
	json_object *u = uplinks ? json_object_object_get(uplinks, id) : NULL, *r = json_object_object_get(u, "reach");
	json_object *mm = mm_devices ? json_object_object_get(mm_devices, id) : NULL, *m, *reg;
	const char *lv = jstr(r, "level"), *st, *why = NULL, *node;
	int seen = 0;

	if (lv && (!strcmp(lv, "ok") || !strcmp(lv, "limited")))
		return 1;
	if (mm) {
		const char *rg = jstr(mm, "registration");

		st = jstr(mm, "state");
		if ((rg && (!strcmp(rg, "home") || !strcmp(rg, "roaming"))) ||
		    (st && (!strcmp(st, "registered") || !strcmp(st, "connecting") || !strcmp(st, "connected"))))
			return 1;
		return st && (!strcmp(st, "searching") || !strcmp(st, "enabled")) ? 0 : -1;
	}
	if ((m = metrics_cached(id, 2 * RADIO_GUARD_UNIT_MS)) && (reg = json_object_object_get(m, "registration")) &&
	    json_object_is_type(reg, json_type_object)) {
		json_object_object_foreach(reg, k, v) {
			const char *x = json_object_get_string(v);

			(void)k;
			if (x && (!strcmp(x, "home") || !strcmp(x, "roaming")))
				return 1;
			seen = 1;
		}
		if (seen)
			return 0;
	}
	/* no fresh reading: one in the background over the engine's AT port, if it has one and is free */
	if (now >= clock_get(clock, "read") && !at_running(id, AT_METRICS) && !at_running(id, AT_RADIO)) {
		json_object *srv = served(rec), *cmds;
		size_t i;

		clock_set(clock, "read", now + RADIO_GUARD_UNIT_MS);
		if ((node = engine_at_port(srv, &why))) {
			cmds = json_object_new_array();
			for (i = 0; mm_at_metrics_commands[i]; i++)
				json_object_array_add(cmds, json_object_new_string(mm_at_metrics_commands[i]));
			at_begin(NULL, NULL, rec, AT_METRICS, node, cmds, NULL, MM_AT_RADIO_MS, NULL);
		}
		json_object_put(srv);
	}
	return -1;
}

static int radio_run(struct ubus_context *ctx, struct ubus_request_data *req, json_object *rec, json_object *srv,
		     const char *via, const char *dialect, json_object *steps, const char *op);
static bool radio_txn_set(json_object *t, const char *state, const char *why);

/* the uplink tick: an armed lock whose modem has had no network long enough goes back */
static void radio_guard_tick(void)
{
	int minutes = radio_guard_minutes();
	long long now = now_mono_ms();
	json_object *gone;
	size_t i;

	if (!radio_guard || !json_object_object_length(radio_guard))
		return;
	gone = json_object_new_array();
	json_object_object_foreach(radio_guard, id, g) {
		json_object *rec = mm_registry_find(&registry, id), *clock = radio_guard_clock(id), *t = radio_txn_of(id);
		json_object *rc = radio_cache ? json_object_object_get(radio_cache, id) : NULL, *cl = NULL, *srv;
		const char *st = t ? jstr(t, "state") : NULL;
		int reg, tries;
		char why[128];

		/* a band restriction undone by someone else: a reading after the arming says any bands */
		if (guard_bands(g) && rc && clock_get(rc, "at") > clock_get(clock, "armed") && rec &&
		    json_object_get_int64(json_object_object_get(rc, "generation")) == json_object_get_int64(json_object_object_get(rec, "generation")) &&
		    json_object_get_boolean(json_object_object_get(json_object_object_get(rc, "radio"), "bands_any"))) {
			json_object_array_add(gone, json_object_new_string(id));
			continue;
		}
		/* undone by someone else (the modem's page, QModem, a reset): a reading after the arming says no lock */
		if (!guard_bands(g) && rc && clock_get(rc, "at") > clock_get(clock, "armed") && rec &&
		    json_object_get_int64(json_object_object_get(rc, "generation")) == json_object_get_int64(json_object_object_get(rec, "generation")) &&
		    json_object_object_get(json_object_object_get(rc, "radio"), "cell_lock_rats") &&
		    json_object_object_get_ex(json_object_object_get(rc, "radio"), "cell_lock", &cl) && !json_object_is_type(cl, json_type_object)) {
			json_object_array_add(gone, json_object_new_string(id));
			continue;
		}
		if (!minutes || !rec || !json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id) ||
		    at_running(id, AT_RADIO) || (st && (!strcmp(st, "applying") || !strcmp(st, "waiting") ||
							 !strcmp(st, "rolling_back") || !strcmp(st, "failed")))) {
			clock_set(clock, "since", 0);
			continue;
		}
		if ((reg = radio_guard_registered(id, rec, clock, now)) == 1)
			clock_set(clock, "since", 0);
		if (reg)
			continue;
		if (!clock_get(clock, "since"))
			clock_set(clock, "since", now);
		if (now - clock_get(clock, "since") < (long long)minutes * RADIO_GUARD_UNIT_MS || now < clock_get(clock, "next"))
			continue;
		tries = json_object_get_int(json_object_object_get(g, "tries")) + 1;
		json_object_object_add(g, "tries", json_object_new_int(tries));
		radio_guard_save();
		clock_set(clock, "next", now + (long long)RADIO_GUARD_AGAIN_MIN * RADIO_GUARD_UNIT_MS);
		snprintf(why, sizeof(why), "no network for %d min", minutes);
		if (tries == 1)
			mm_history_add(&history, id, (long long)time(NULL), now, guard_event(g), why);
		history_dirty = true;
		ULOG_WARN("radio %s: %s with the %s lock: the settings before it go back (try %d)\n", id, why,
			  guard_bands(g) ? "band" : "cell", tries);
		srv = served(rec);
		if (radio_run(NULL, NULL, rec, srv, jstr(g, "via"), jstr(g, "dialect"), json_object_object_get(g, "back"), "guard") !=
		    UBUS_STATUS_OK || !at_running(id, AT_RADIO)) {
			if (tries >= RADIO_GUARD_TRIES) {
				mm_history_add(&history, id, (long long)time(NULL), now, guard_event(g), "could not start");
				json_object_array_add(gone, json_object_new_string(id));
			}
		}
		json_object_put(srv);
	}
	for (i = 0; i < json_object_array_length(gone); i++)
		radio_guard_drop(json_object_get_string(json_object_array_get_idx(gone, i)), "the lock is undone");
	json_object_put(gone);
}

/* the guard's write finished: the lock is gone, or a later try (a few, then it gives up) */
static bool radio_guard_done(struct at_job *j, bool ok, const char *error)
{
	json_object *g = radio_guard ? json_object_object_get(radio_guard, j->device_id) : NULL, *t = radio_txn_of(j->device_id);
	const char *st = t ? jstr(t, "state") : NULL;

	if (ok) {
		bool bands = guard_bands(g);

		mm_history_add(&history, j->device_id, (long long)time(NULL), now_mono_ms(), guard_event(g), "done");
		history_dirty = true;
		ULOG_WARN("radio %s: the %s lock is taken back by its guard\n", j->device_id, bands ? "band" : "cell");
		/* the lock's own change shows as taken back: «Вернуть как было» has nothing left to do */
		if (st && (!strcmp(st, "kept") || !strcmp(st, "applied"))) {
			radio_txn_set(t, "rolled_back", bands ? "the band lock guard took it back: no network" :
				      "the cell lock guard took it back: no network");
			broadcast("medvemodem.radio", t);
		}
		/* the kept bands go too: the next attachment must not get the restriction back without its guard (the r36
		 * audit); the modes stay as the operator chose them */
		if (bands) {
			static const char *const k[] = { "radio_bands" };
			static const char *const none[] = { NULL };

			device_options_set(j->device_id, k, none, 1);
		}
		radio_guard_drop(j->device_id, "taken back");
		return true;
	}
	ULOG_WARN("radio %s: the %s guard could not write the old settings: %s\n", j->device_id, guard_bands(g) ? "band-lock" : "cell-lock",
		  error ? error : "the modem refused them");
	if (g && json_object_get_int(json_object_object_get(g, "tries")) >= RADIO_GUARD_TRIES) {
		mm_history_add(&history, j->device_id, (long long)time(NULL), now_mono_ms(), guard_event(g), "failed");
		history_dirty = true;
		radio_guard_drop(j->device_id, "it gave up");
	}
	return false;
}

/*
 * at start: a change caught writing or rolling back is written back (the next
 * uplink ticks, once its modem is present); a waiting one waits again from
 * now, its connection not checked yet
 */
static void radio_guard_load(void);

/* this boot's id (the kernel's random boot_id): a change journalled in another boot has a monotonic start of that boot,
 * meaningless now (the r57 audit: its age counted by the old clock) */
static const char *radio_boot(void)
{
	static char id[64];
	char path[PATH_MAX];
	FILE *f;

	snprintf(path, sizeof(path), "%s/sys/kernel/random/boot_id", proc_dir);
	if (!id[0] && (f = fopen(path, "r"))) {
		if (!fgets(id, sizeof(id), f))
			id[0] = 0;
		id[strcspn(id, "\n")] = 0;
		fclose(f);
	}
	return id;
}

void radio_mgr_start(void)
{
	char path[PATH_MAX];
	json_object *o;

	radio_guard_load();

	snprintf(path, sizeof(path), "%s/radio-txn.json", state_dir);
	o = json_object_from_file(path);
	if (!o || !json_object_is_type(o, json_type_object)) {
		json_object_put(o);
		return;
	}
	json_object_object_foreach(o, id, t) {
		char state[24];

		/* started in another boot (or by an engine before r58, which kept no boot), or no boot id to tell: no age
		 * (the r58 audit: two boots without a readable boot_id both wrote "") */
		if (!*radio_boot() || !jstr(t, "boot") || strcmp(jstr(t, "boot"), radio_boot()))
			json_object_object_del(t, "started_mono");

		snprintf(state, sizeof(state), "%s", jstr(t, "state") ? jstr(t, "state") : "");	/* replaced below */
		if (!*state || !json_object_object_get(t, "back")) {
			continue;
		} else if (!strcmp(state, "applying") || !strcmp(state, "rolling_back")) {
			json_object_object_add(t, "state", json_object_new_string("failed"));
			json_object_object_add(t, "why", json_object_new_string("the engine restarted during the change; the settings read before it are written back"));
			mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "radio-rollback", "after a restart");
			history_dirty = true;
		} else if (!strcmp(state, "waiting")) {
			json_object_object_add(t, "applied_mono", json_object_new_int64(now_mono_ms()));
		}
		ULOG_WARN("radio %s: change journalled as %s before the restart\n", id, state);
	}
	json_object_put(radio_txn);
	radio_txn = o;
	radio_forget_done(true);
}

static void radio_guard_load(void)
{
	char path[PATH_MAX];
	json_object *o;

	snprintf(path, sizeof(path), "%s/radio-guard.json", state_dir);
	o = json_object_from_file(path);
	if (!o || !json_object_is_type(o, json_type_object)) {
		json_object_put(o);
		return;
	}
	json_object_put(radio_guard);
	radio_guard = o;
	json_object_object_foreach(o, id, g) {
		(void)g;
		clock_set(radio_guard_clock(id), "armed", now_mono_ms());
		ULOG_INFO("radio %s: the cell-lock guard is armed (kept across the restart)\n", id);
	}
}

static bool radio_txn_set(json_object *t, const char *state, const char *why)
{
	json_object_object_add(t, "state", json_object_new_string(state));
	json_object_object_add(t, "at", json_object_new_int64((long long)time(NULL)));
	if (why)
		json_object_object_add(t, "why", json_object_new_string(why));
	else
		json_object_object_del(t, "why");
	return radio_txn_save();
}

/* a short line of what was set, for the journal: modes and bands, nothing else */
static void radio_summary(json_object *want, char *out, size_t size)
{
	json_object *m = json_object_object_get(want, "modes"), *b = json_object_object_get(want, "bands"), *a;
	size_t used = 0, i;

	out[0] = '\0';
	if (m && (a = json_object_object_get(m, "allowed")))
		for (i = 0; i < json_object_array_length(a) && used + 8 < size; i++)
			used += (size_t)snprintf(out + used, size - used, "%s%s", i ? "+" : "modes ", json_object_get_string(json_object_array_get_idx(a, i)));
	if (m && jstr(m, "preferred") && used + 24 < size)
		used += (size_t)snprintf(out + used, size - used, " pref %s", jstr(m, "preferred"));
	if (json_object_object_get_ex(want, "cell_lock", &a) && used + 48 < size) {
		if (json_object_is_type(a, json_type_object))
			used += (size_t)snprintf(out + used, size - used, "%scell lock %s %lld pci %s", used ? "; " : "",
						 jstr(a, "rat") ? jstr(a, "rat") : "lte",
						 (long long)json_object_get_int64(json_object_object_get(a, "arfcn")),
						 json_object_object_get(a, "pci") ? json_object_get_string(json_object_object_get(a, "pci")) : "any");
		else
			used += (size_t)snprintf(out + used, size - used, "%scell lock off", used ? "; " : "");
	}
	if (jstr(want, "nr_mode") && used + 24 < size)
		used += (size_t)snprintf(out + used, size - used, "%s5g %s", used ? "; " : "", jstr(want, "nr_mode"));
	if (b && json_object_is_type(b, json_type_string) && used + 16 < size)
		used += (size_t)snprintf(out + used, size - used, "%sbands any", used ? "; " : "");
	else if (b && json_object_is_type(b, json_type_array))
		for (i = 0; i < json_object_array_length(b) && used + 16 < size; i++)
			used += (size_t)snprintf(out + used, size - used, "%s%s", i ? "," : used ? "; bands " : "bands ",
						 json_object_get_string(json_object_array_get_idx(b, i)));
}

/*
 * Carry out steps (mm_radio_plan) through the modem's owner. op "set" or
 * "rollback"; ctx NULL when the engine starts it (the automatic rollback).
 * The reads after a write refresh the reading (QModem, AT).
 */
static int radio_run(struct ubus_context *ctx, struct ubus_request_data *req, json_object *rec, json_object *srv,
		     const char *via, const char *dialect, json_object *steps, const char *op)
{
	json_object *cmds = json_object_new_array(), *x = json_object_new_object();
	const char *node = NULL, *why = NULL, *const *reads;
	size_t i, k;
	int timeout = RADIO_STEP_MS;

	json_object_object_add(x, "op", json_object_new_string(op));
	json_object_object_add(x, "steps", json_object_new_int((int)json_object_array_length(steps)));
	for (i = 0; i < json_object_array_length(steps); i++) {
		json_object *st = json_object_array_get_idx(steps, i);
		char line[1024];
		size_t used = 0;

		for (k = 0; k < json_object_array_length(st) && used + 2 < sizeof(line); k++)
			used += (size_t)snprintf(line + used, sizeof(line) - used, "%s%s", k ? "\x1f" : "",
						 json_object_get_string(json_object_array_get_idx(st, k)));
		json_object_array_add(cmds, json_object_new_string(line));
	}
	if (!strcmp(via, "modemmanager")) {
		json_object *mm = json_object_object_get(srv, "modemmanager");
		char index[24];

		json_object *nw = json_object_object_get(json_object_object_get(srv, "radio_settings"), "narrowed");

		json_object *idx = json_object_object_get(mm, "index");

		/* no index yet: a missing one read as 0 would send the steps to another modem (Sol's audit, 2026-12-10) */
		if (!idx || !json_object_is_type(idx, json_type_int) || json_object_get_int64(idx) < 0)
			why = "ModemManager does not hold this modem yet; nothing is sent";
		snprintf(index, sizeof(index), "%lld", (long long)json_object_get_int64(idx));
		json_object_object_add(x, "mm_index", json_object_new_string(index));
		/* a ModemManager narrowed to one mode: the control port a «qmi» step writes the stored preference through */
		if (nw) {
			json_object_object_add(x, "qmi_wdm", json_object_get(json_object_object_get(nw, "wdm")));
			json_object_object_add(x, "qmi_mbim", json_object_get(json_object_object_get(nw, "mbim")));
		}
	} else if (!strcmp(via, "qmodem")) {
		const char *sec = qmodem_section_of(rec);

		if (!sec || !qmodem_installed())
			why = "QModem drives this modem but has no section for it";
		else if (qmodem_foreign_port(rec, sec))
			why = "QModem's section names an AT port that is not this modem's; nothing is sent";
		else {
			json_object_object_add(x, "qmodem_section", json_object_new_string(sec));
			json_object_array_add(cmds, json_object_new_string("get_network_prefer"));
			json_object_array_add(cmds, json_object_new_string("get_lockband"));
		}
	} else {
		node = engine_at_port(srv, &why);
		json_object_object_add(x, "dialect", json_object_new_string(dialect ? dialect : ""));
		timeout = MM_AT_RADIO_MS;
		for (reads = mm_radio_commands(dialect); reads && *reads; reads++)
			json_object_array_add(cmds, json_object_new_string(*reads));
	}
	if (why) {
		json_object_put(cmds);
		json_object_put(x);
		return ctx ? at_refuse(ctx, req, jstr(rec, "device_id"), why, NULL) : UBUS_STATUS_UNKNOWN_ERROR;
	}
	return at_begin(ctx, req, rec, AT_RADIO, node, cmds, NULL, timeout, x);
}

/* a module restart as the last step: its answer may never come, the port goes with the modem */
static bool radio_restarts(json_object *steps)
{
	size_t n = json_object_array_length(steps);
	json_object *last = n ? json_object_array_get_idx(steps, n - 1) : NULL;

	return last && !strcmp(json_object_get_string(json_object_array_get_idx(last, 0)), "AT+CFUN=1,1");
}

/* after the worker: did every write take? (a restart that ends the steps counts once the others did) */
static bool radio_steps_ok(struct at_job *j, json_object *responses, const char *error)
{
	int n = json_object_get_int(json_object_object_get(j->results, "steps")), i;

	for (i = 0; i < n; i++) {
		const char *cmd = json_object_get_string(json_object_array_get_idx(j->cmds, i));
		char key[16];

		if (i == n - 1 && j->node[0] && !strcmp(cmd, "AT+CFUN=1,1") && n > 1 &&
		    (error || !jstr(responses, cmd) || !*jstr(responses, cmd)))
			return true;
		if (error)
			return false;

		snprintf(key, sizeof(key), "step%d", i);
		if (jstr(j->results, "mm_index")) {
			if (!jstr(responses, key) || strcmp(jstr(responses, key), "ok"))
				return false;
		} else if (!j->node[0]) {
			if (!json_object_object_get(responses, key))
				return false;
		} else {
			json_object *pr = mm_at_parse(cmd, jstr(responses, cmd) ? jstr(responses, cmd) : "");
			bool ok = json_object_get_boolean(json_object_object_get(pr, "ok"));

			json_object_put(pr);
			if (!ok)
				return false;
		}
	}
	return n > 0;
}

static bool radio_persist(const char *id, json_object *modes);
static void radio_persist_plan(const char *id, json_object *t, json_object *modes);
static void radio_persist_try(const char *id, json_object *t);
static void radio_keep_at(const char *id, json_object *asked);
static json_object *stored_settings(const char *id);
static void modes_words(json_object *modes, char *buf, size_t size);
static void radio_keep_previous(const char *id, json_object *t);

static void radio_rollback(const char *id, const char *why)
{
	json_object *t = radio_txn_of(id), *rec = mm_registry_find(&registry, id), *srv;

	int tries;
	char reason[160];

	/* the modem is away, or frozen (nobody touches it: an external audit of r18): tried again when it is back */
	if (!t || !rec || !json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id))
		return;
	tries = json_object_get_int(json_object_object_get(t, "tries")) + 1;
	json_object_object_add(t, "tries", json_object_new_int(tries));
	snprintf(reason, sizeof(reason), "%s", why);
	srv = served(rec);
	radio_txn_set(t, "rolling_back", reason);
	if (tries == 1)
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "radio-rollback", reason);
	ULOG_WARN("radio %s: rolling back (%s)\n", id, reason);
	if (radio_run(NULL, NULL, rec, srv, jstr(t, "via"), jstr(t, "dialect"), json_object_object_get(t, "back"), "rollback") !=
	    UBUS_STATUS_OK || !at_running(id, AT_RADIO)) {
		/* the next uplink tick tries again, a few times */
		radio_txn_set(t, tries >= 5 ? "rollback_failed" : "failed", reason);
		if (tries >= 5) {
			mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "radio-rollback", "could not start");
			if (json_object_object_get(t, "applied_mono"))
				radio_keep_previous(id, t);
		}
	}
	json_object_put(srv);
}

/* the settings read before a change, kept as the stored ones again */
/* the modes the interface's settings are to hold: in the journal until they do */
static void persist_values(json_object *modes, char *words, size_t size, const char **values)
{
	const char *pref = jstr(modes, "preferred");

	modes_words(json_object_object_get(modes, "allowed"), words, size);
	values[0] = words[0] ? words : NULL;
	values[1] = words[0] && strchr(words, '|') && pref && strcmp(pref, "none") && strstr(words, pref) ? pref : NULL;
}

static bool persist_same(json_object *s, const char *allowed, const char *preferred)
{
	const char *a = jstr(s, "allowedmode"), *p = jstr(s, "preferredmode");

	return !strcmp(a ? a : "", allowed ? allowed : "") && !strcmp(p ? p : "", preferred ? preferred : "");
}

/* the operator wrote another mode into the settings while ours was owed: theirs (an outside audit, 2026-12-24) */
static bool persist_overtaken(const char *id, json_object *t)
{
	json_object *from = json_object_object_get(t, "persist_from"), *s = stored_settings(id);
	const char *values[2];
	char words[24];

	if (!from)
		return false;		/* a journal of an engine before this one */
	persist_values(json_object_object_get(t, "persist_modes"), words, sizeof(words), values);
	return !persist_same(s, jstr(from, "allowedmode"), jstr(from, "preferredmode")) && !persist_same(s, values[0], values[1]);
}

/* the modem is forgotten: what is still owed to its interface goes with it */
void radio_forget(const char *id)
{
	json_object *t = radio_txn ? json_object_object_get(radio_txn, id) : NULL;

	if (!t || !json_object_object_get(t, "persist_pending"))
		return;
	json_object_object_del(t, "persist_pending");
	if (radio_done(t))
		json_object_object_del(radio_txn, id);
	radio_txn_save();
}

static void radio_persist_plan(const char *id, json_object *t, json_object *modes)
{
	/* what the settings hold now; of two plans in a row, before the first */
	if (!json_object_get_boolean(json_object_object_get(t, "persist_pending"))) {
		json_object *s = stored_settings(id), *from = json_object_new_object();

		if (jstr(s, "allowedmode"))
			json_object_object_add(from, "allowedmode", json_object_new_string(jstr(s, "allowedmode")));
		if (jstr(s, "preferredmode"))
			json_object_object_add(from, "preferredmode", json_object_new_string(jstr(s, "preferredmode")));
		json_object_object_add(t, "persist_from", from);
	}
	json_object_object_add(t, "persist_modes", json_object_get(modes));
	json_object_object_add(t, "persist_pending", json_object_new_boolean(1));
}

static void radio_persist_try(const char *id, json_object *t)
{
	json_object *rec = mm_registry_find(&registry, id), *srv;
	bool known;

	if (persist_overtaken(id, t)) {
		ULOG_INFO("radio %s: the network mode was set by hand meanwhile, the one owed is dropped\n", id);
		json_object_object_del(t, "persist_pending");
		radio_txn_save();
		return;
	}
	/* not found yet after a restart, away or frozen: radio_persist() has nothing to do then, which is not «written» */
	if (!rec || !json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id))
		return;
	srv = served(rec);
	known = !!jstr(json_object_object_get(srv, "session"), "proto");
	json_object_put(srv);
	if (known && radio_persist(id, json_object_object_get(t, "persist_modes"))) {
		json_object_object_del(t, "persist_pending");
		radio_txn_save();
	}
}

static void radio_keep_previous(const char *id, json_object *t)
{
	json_object *want = json_object_object_get(t, "want"), *prev = json_object_object_get(t, "previous");
	const char *via = jstr(t, "via");

	if (via && !strcmp(via, "at") && !json_object_object_get_ex(want, "cell_lock", NULL)) {
		json_object *was = json_object_new_object();

		if (json_object_object_get(want, "modes"))
			json_object_object_add(was, "modes", json_object_get(json_object_object_get(prev, "modes")));
		if (json_object_object_get(want, "bands"))
			json_object_object_add(was, "bands", json_object_get(json_object_object_get(prev, "bands")));
		radio_keep_at(id, was);
		json_object_put(was);
	}
	/* a journal of an engine before this one may lack persist_modes: a change that was applied with modes kept them */
	if (via && !strcmp(via, "modemmanager") && (json_object_object_get(t, "persist_modes") ||
	    (json_object_object_get(t, "applied_mono") && json_object_object_get(want, "modes")))) {
		radio_persist_plan(id, t, json_object_object_get(prev, "modes"));
		radio_txn_save();	/* before the write: a restart in the middle writes it again */
		radio_persist_try(id, t);
	}
}

/* a band of a technology the modes asked leave off is not written (r57) nor read back: the FM350 drops it */
static bool radio_band_on(json_object *modes, const char *band)
{
	const char *m = !strncmp(band, "utran-", 6) ? "3g" : !strncmp(band, "eutran-", 7) ? "4g" :
			!strncmp(band, "ngran-", 6) ? "5g" : "2g";
	size_t i;

	if (!json_object_is_type(modes, json_type_array) || !json_object_array_length(modes))
		return true;
	for (i = 0; i < json_object_array_length(modes); i++) {
		const char *x = json_object_get_string(json_object_array_get_idx(modes, i));

		if (x && (!strcmp(x, "any") || !strcmp(x, m)))
			return true;
	}
	return false;
}

static size_t radio_bands_on(json_object *modes, json_object *bands)
{
	size_t i, n = 0;

	for (i = 0; i < json_object_array_length(bands); i++)
		n += radio_band_on(modes, json_object_get_string(json_object_array_get_idx(bands, i)));
	return n;
}

/* the FM350's reading after its write is what was asked: every band asked and none else, the technologies asked */
static bool radio_gtact_held(json_object *t, json_object *responses)
{
	json_object *want = json_object_object_get(t, "want"), *r = json_object_new_object(), *now, *wb, *nb, *wm, *nm, *on;
	bool held = true;
	size_t i, k;

	json_object_object_add(r, "AT+GTACT?", json_object_new_string(jstr(responses, "AT+GTACT?")));
	now = mm_radio_from_at("fibocom-mtk", r);
	json_object_put(r);
	if (!now)
		return false;
	wb = json_object_object_get(want, "bands");
	nb = json_object_object_get(now, "bands");
	wm = json_object_object_get(json_object_object_get(want, "modes"), "allowed");
	nm = json_object_object_get(json_object_object_get(now, "modes"), "allowed");
	on = json_object_is_type(wm, json_type_array) ? wm : nm;	/* bands alone: the technologies the modem holds */
	if (json_object_is_type(wb, json_type_array)) {
		held = json_object_is_type(nb, json_type_array) && radio_bands_on(on, nb) == radio_bands_on(on, wb);
		for (i = 0; held && i < json_object_array_length(wb); i++) {
			const char *b = json_object_get_string(json_object_array_get_idx(wb, i));

			if (!radio_band_on(on, b))
				continue;
			held = false;
			for (k = 0; k < json_object_array_length(nb) && !held; k++)
				held = !strcmp(b, json_object_get_string(json_object_array_get_idx(nb, k)));
		}
	}
	if (held && json_object_is_type(wm, json_type_array) && json_object_is_type(nm, json_type_array) &&
	    !(json_object_array_length(wm) == 1 && !strcmp(json_object_get_string(json_object_array_get_idx(wm, 0)), "any"))) {
		held = json_object_array_length(nm) == json_object_array_length(wm);
		for (i = 0; held && i < json_object_array_length(wm); i++) {
			const char *m = json_object_get_string(json_object_array_get_idx(wm, i));

			held = false;
			for (k = 0; k < json_object_array_length(nm) && !held; k++)
				held = !strcmp(m, json_object_get_string(json_object_array_get_idx(nm, k)));
		}
	}
	json_object_put(now);
	return held;
}

bool radio_txn_done(struct at_job *j, json_object *responses, const char *error, json_object *reply)
{
	json_object *t = radio_txn_of(j->device_id);
	const char *op = jstr(j->results, "op");
	bool ok = radio_steps_ok(j, responses, error);

	if (op && !strcmp(op, "guard"))
		return radio_guard_done(j, ok, ok ? NULL : error);
	if (op && !strcmp(op, "reapply")) {
		mm_history_add(&history, j->device_id, (long long)time(NULL), now_mono_ms(), "radio-change",
			       ok ? "the stored network mode written again" : "the stored network mode not written again");
		return ok;
	}
	/* r34.1: an FM350 / RW350 write read back: a form the firmware ignores answers OK (a colleague's finding) */
	if (ok && t && op && !strcmp(op, "set") && jstr(responses, "AT+GTACT?") && !radio_gtact_held(t, responses)) {
		ok = false;
		error = "the modem answered OK but kept its settings (read back)";
	}
	/* the FM350's 5G architecture read back after its write: E5GOPT's mask as asked */
	if (ok && t && op && !strcmp(op, "set") && jstr(responses, "AT+E5GOPT?") &&
	    jstr(json_object_object_get(t, "want"), "nr_mode")) {
		const char *m = jstr(json_object_object_get(t, "want"), "nr_mode"), *e = strstr(jstr(responses, "AT+E5GOPT?"), "+E5GOPT:");
		long v = e ? strtol(e + 8, NULL, 10) : -1;

		if (v != (!strcmp(m, "sa+nsa") ? 7 : !strcmp(m, "sa") ? 3 : 5)) {
			ok = false;
			error = "the modem answered OK but kept its settings (read back)";
		}
	}
	if (!t)
		return false;
	if (ok)
		error = NULL;	/* the restart took the port: expected */
	if (!strcmp(op, "set")) {
		if (!ok) {
			json_object_object_add(reply, "error", json_object_new_string(error ? error : "the modem refused the change"));
			/* a part may have taken: the next tick writes back what was read (this job still holds the slot) */
			radio_txn_set(t, "failed", "the change was refused; the settings read before it are written back");
			mm_history_add(&history, j->device_id, (long long)time(NULL), now_mono_ms(), "radio-change", "refused");
			broadcast("medvemodem.radio", t);
			return false;
		}
		json_object_object_add(t, "applied_mono", json_object_new_int64(now_mono_ms()));
		/* r34.1: the settings of a modem on the engine's AT port kept in its own settings, written again when lost */
		if (jstr(t, "via") && !strcmp(jstr(t, "via"), "at") && !json_object_object_get_ex(json_object_object_get(t, "want"), "cell_lock", NULL))
			radio_keep_at(j->device_id, json_object_object_get(t, "want"));
		/* the technologies taken, the order the modem's own: that order is kept, OpenWrt's proto fails on another */
		if (jstr(responses, "preferred_held") && json_object_object_get(json_object_object_get(t, "want"), "modes")) {
			json_object_object_add(json_object_object_get(json_object_object_get(t, "want"), "modes"), "preferred",
					       json_object_new_string(jstr(responses, "preferred_held")));
			ULOG_INFO("radio %s: the technologies are taken, the modem keeps %s first\n", j->device_id,
				  jstr(responses, "preferred_held"));
		}
		/* (a) a mode through ModemManager: kept where proto modemmanager reads it */
		if (jstr(t, "via") && !strcmp(jstr(t, "via"), "modemmanager") &&
		    json_object_object_get(json_object_object_get(t, "want"), "modes")) {
			radio_persist_plan(j->device_id, t, json_object_object_get(json_object_object_get(t, "want"), "modes"));
		}
		/* journalled with all of the above: an engine restarted while it waits knows what the settings held (an outside
		 * audit, 2026-12-24: the way back left the mode that lost the internet in them) */
		radio_txn_set(t, json_object_get_boolean(json_object_object_get(t, "watch")) ? "waiting" : "applied", NULL);
		if (json_object_get_boolean(json_object_object_get(t, "persist_pending")))
			radio_persist_try(j->device_id, t);
		if (!strcmp(jstr(t, "state"), "applied"))
			radio_settled(j->device_id, t);
		json_object_object_add(reply, "change", json_object_get(t));
	} else {
		radio_txn_set(t, ok ? "rolled_back" : "rollback_failed", ok ? jstr(t, "why") : error ? error : "the modem refused the old settings");
		/* a way back that failed keeps the old settings too: the change that lost the internet is not written again at the
		 * next connect (an outside audit, 2026-12-23) */
		if (ok || json_object_object_get(t, "applied_mono"))
			radio_keep_previous(j->device_id, t);
		mm_history_add(&history, j->device_id, (long long)time(NULL), now_mono_ms(), "radio-rollback", ok ? "done" : "failed");
		ULOG_WARN("radio %s: rollback %s\n", j->device_id, ok ? "done" : "failed");
	}
	broadcast("medvemodem.radio", t);
	return ok;
}

/*
 * The modes a change wrote are the modes the modem has now (r34.1, the owner's bench 2026-12-01: OpenWrt's proto
 * modemmanager writes its interface's allowedmode, «any» when unset, at every connect; «3g» was gone 5 s later and the
 * change was called kept because the connection came back). True when the change wrote no modes, wrote «any», or the
 * reading is not there to compare.
 */
static bool radio_modes_held(const char *id, json_object *t)
{
	json_object *want = json_object_object_get(json_object_object_get(json_object_object_get(t, "want"), "modes"), "allowed");
	json_object *rec = mm_registry_find(&registry, id), *srv, *now;
	size_t i, n = json_object_is_type(want, json_type_array) ? json_object_array_length(want) : 0, m;
	bool held = true;

	if (!n || !rec || !jstr(t, "via") || strcmp(jstr(t, "via"), "modemmanager"))
		return true;
	for (i = 0; i < n; i++)
		if (!strcmp(json_object_get_string(json_object_array_get_idx(want, i)), "any"))
			return true;
	srv = served(rec);
	now = json_object_object_get(json_object_object_get(json_object_object_get(srv, "radio_settings"), "modes"), "allowed");
	m = json_object_is_type(now, json_type_array) ? json_object_array_length(now) : 0;
	if (m) {
		held = m == n;
		for (i = 0; i < n && held; i++) {
			const char *w = json_object_get_string(json_object_array_get_idx(want, i));
			size_t k;

			held = false;
			for (k = 0; k < m && !held; k++)
				held = !strcmp(w, json_object_get_string(json_object_array_get_idx(now, k)));
		}
	}
	json_object_put(srv);
	return held;
}

/*
 * The network mode the operator chose for a modem under ModemManager, kept where OpenWrt's proto modemmanager reads it
 * (r34.1; the owner, 2026-12-01: «делай а с подстраховкой б»): config device / option allowedmode and preferredmode,
 * then the interface written again from them (netcfg.c, mm_modes_options), as «Применить» does. The proto writes it at
 * every connect from then on. «any» or every mode removes them.
 */
static void modes_words(json_object *allowed, char *out, size_t size)
{
	static const char *const order[] = { "2g", "3g", "4g", "5g" };
	bool has[4] = { false }, any = false;
	size_t i, k, n = json_object_is_type(allowed, json_type_array) ? json_object_array_length(allowed) : 0;
	int used = 0;

	/* each technology once, whatever the request repeats; a non-string is no technology (the r36 audit: «4g» sent many
	 * times walked the offset past the buffer) */
	for (i = 0; i < n; i++) {
		const char *w = json_object_get_string(json_object_array_get_idx(allowed, i));

		if (!w)
			continue;
		any = any || !strcmp(w, "any");
		for (k = 0; k < 4; k++)
			has[k] = has[k] || !strcmp(w, order[k]);
	}
	out[0] = '\0';
	if (any || (has[0] && has[1] && has[2] && has[3]))
		return;
	for (k = 0; k < 4; k++) {
		int r;

		if (!has[k])
			continue;
		r = snprintf(out + used, size - (size_t)used, "%s%s", used ? "|" : "", order[k]);
		if (r < 0 || (size_t)r >= size - (size_t)used) {
			out[0] = '\0';	/* never a cut list */
			return;
		}
		used += r;
	}
}

static bool under_mm_proto(json_object *rec)
{
	json_object *srv = served(rec);
	const char *p = jstr(json_object_object_get(srv, "session"), "proto");
	bool yes = p && !strcmp(p, "modemmanager");

	json_object_put(srv);
	return yes;
}

/* true when written and applied (or nothing to do); false: try again at the next tick */
static bool radio_persist(const char *id, json_object *modes)
{
	static const char *const keys[] = { "allowedmode", "preferredmode" };
	json_object *rec = mm_registry_find(&registry, id), *r;
	const char *values[2], *st;
	char words[24];
	bool done;

	if (!rec || !modes || frozen(id) || !under_mm_proto(rec))
		return true;
	persist_values(modes, words, sizeof(words), values);
	if (!device_options_set(id, keys, values, 2))
		return false;
	r = config_apply_device(id);
	st = jstr(r, "status") ? jstr(r, "status") : "";
	done = strcmp(st, "busy");
	/* kept only when the transaction wrote it or found it there; any other status is said as such, not as kept (the r36
	 * audit); the safety net (b) still gives the mode to the modem each session */
	if (!strcmp(st, "committed") || !strcmp(st, "unchanged"))
		ULOG_INFO("radio %s: the network mode %s kept in the interface's settings (%s)\n", id, words[0] ? words : "any", st);
	else if (done)
		ULOG_WARN("radio %s: the network mode %s not written into the interface (%s)\n", id, words[0] ? words : "any",
			  *st ? st : "?");
	json_object_put(r);
	return done;
}

/* the operator's settings of a device (config device), or NULL */
static json_object *stored_settings(const char *id)
{
	json_object *img = medvemodem_uci();

	if (!img)
		return NULL;
	json_object_object_foreach(img, sec, s) {
		(void)sec;
		if (jstr(s, ".type") && !strcmp(jstr(s, ".type"), "device") && jstr(s, "id") && !strcmp(jstr(s, "id"), id))
			return s;
	}
	return NULL;
}

/*
 * The FM350's kept bands for its native dial (a colleague's FM350 notes: after a restart the modem is back on every band;
 * they are written before the dial, so the modem comes up once, not once and again after a write). {"rat": the kept
 * modes' GTACT code, when kept; "codes": the kept bands as GTACT codes} for the dial's worker, or NULL.
 */
json_object *radio_dial_restore(const char *id, json_object *rec)
{
	static const char *const sets[][3] = { { "3g" }, { "4g" }, { "3g", "4g" }, { "5g" }, { "3g", "5g" },
					       { "4g", "5g" }, { "3g", "4g", "5g" } };
	static const long codes_of[] = { 1, 2, 4, 14, 16, 17, 20 };
	json_object *ss = stored_settings(id), *srv, *on = NULL, *out;
	const char *wm = jstr(ss, "radio_modes"), *wb = jstr(ss, "radio_bands"), *dialect;
	char copy[400], codes[400] = "", *save = NULL, *w;
	size_t used = 0, k;
	long rat = -1;
	bool fm;

	if ((!wb || !*wb) && (!wm || !*wm))
		return NULL;
	srv = served(rec);
	dialect = jstr(json_object_object_get(json_object_object_get(srv, "profile"), "radio"), "dialect");
	fm = dialect && !strcmp(dialect, "fibocom-mtk");
	json_object_put(srv);
	if (!fm)
		return NULL;
	if (wm) {
		on = json_object_new_array();
		snprintf(copy, sizeof(copy), "%s", wm);
		for (w = strtok_r(copy, "|", &save); w; w = strtok_r(NULL, "|", &save))
			json_object_array_add(on, json_object_new_string(w));
		if (strstr(wm, "any"))
			rat = 20;
		for (k = 0; k < sizeof(sets) / sizeof(sets[0]) && rat < 0; k++) {
			size_t m, n = 0;
			bool all = true;

			for (m = 0; m < 3 && sets[k][m]; m++, n++)
				all = all && strstr(wm, sets[k][m]);
			if (all && n == json_object_array_length(on))
				rat = codes_of[k];
		}
	}
	save = NULL;
	snprintf(copy, sizeof(copy), "%s", wb ? wb : "");
	for (w = strtok_r(copy, " ", &save); w && used + 8 < sizeof(codes); w = strtok_r(NULL, " ", &save)) {
		const char *dash = strrchr(w, '-');
		long b = dash ? strtol(dash + 1, NULL, 10) : 0;

		if (b <= 0 || (on && !radio_band_on(on, w)))
			continue;
		used += (size_t)snprintf(codes + used, sizeof(codes) - used, "%s%ld", used ? "," : "",
					 !strncmp(w, "eutran-", 7) ? 100 + b : !strncmp(w, "ngran-", 6) ? (b < 10 ? 500 + b : 5000 + b) : b);
	}
	json_object_put(on);
	/* the modes alone (every band chosen keeps none, the r59A audit): the rat is still written before the dial */
	if (!codes[0] && rat <= 0)
		return NULL;
	out = json_object_new_object();
	if (rat > 0)
		json_object_object_add(out, "rat", json_object_new_int64(rat));
	json_object_object_add(out, "codes", json_object_new_string(codes));
	return out;
}

/*
 * (b) the safety net: a connected modem under proto modemmanager whose modes are not the stored ones (its interface not
 * written again yet, a reload not made, someone else's write) gets them through ModemManager once per session, said in
 * the journal. Not while a change of its runs.
 */
static json_object *reapplied;	/* device_id -> the session's since it was done for */
static json_object *reapply_tries;	/* device_id -> {since, n}: writes that could not start this session */

static void radio_safety_net(void)
{
	if (!registry.devices)
		return;
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *ss = stored_settings(id);
		const char *want = jstr(ss, "allowedmode"), *wpref = jstr(ss, "preferredmode"), *st;
		json_object *t = radio_txn_of(id), *srv, *sess, *rs, *now, *steps, *step;
		char words[24], line[64], pref[48];
		long long since;

		if (!want || !*want || !json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id) ||
		    rec_busy(id) || at_running(id, AT_RADIO))
			continue;
		st = jstr(t, "state");
		if (st && (!strcmp(st, "applying") || !strcmp(st, "waiting") || !strcmp(st, "rolling_back") ||
			   /* about to be written back by the rollback: not by this one meanwhile (the owner's T99W175, 2026-12-23) */
			   !strcmp(st, "failed")))
			continue;
		/* the mode that belongs in the settings is not written yet: what they hold is the wrong one */
		if (json_object_get_boolean(json_object_object_get(t, "persist_pending")))
			continue;
		srv = served(rec);
		sess = json_object_object_get(srv, "session");
		rs = json_object_object_get(srv, "radio_settings");
		now = json_object_object_get(json_object_object_get(rs, "modes"), "allowed");
		since = json_object_get_int64(json_object_object_get(sess, "since"));
		modes_words(now, words, sizeof(words));
		if (!jstr(sess, "proto") || strcmp(jstr(sess, "proto"), "modemmanager") || !jstr(sess, "state") ||
		    strcmp(jstr(sess, "state"), "connected") || !json_object_is_type(now, json_type_array) || !strcmp(words, want) ||
		    !jstr(rs, "via") || strcmp(jstr(rs, "via"), "modemmanager") ||
		    (reapplied && json_object_get_int64(json_object_object_get(reapplied, id)) == since)) {
			json_object_put(srv);
			continue;
		}
		snprintf(line, sizeof(line), "--set-allowed-modes=%s", want);
		snprintf(pref, sizeof(pref), "--set-preferred-mode=%s",
			 strchr(want, '|') && wpref && strstr(want, wpref) && strlen(wpref) == 2 ? wpref : "none");
		steps = json_object_new_array();
		step = json_object_new_array();
		json_object_array_add(step, json_object_new_string(line));
		json_object_array_add(step, json_object_new_string(pref));
		json_object_array_add(steps, step);
		ULOG_WARN("radio %s: modes %s, not the stored %s: written again through ModemManager\n", id, words[0] ? words : "any", want);
		/* once a session when it started; a write that could not start is asked again on a later tick (the r36 audit) */
		{
			json_object *k = reapply_tries ? json_object_object_get(reapply_tries, id) : NULL, *x;
			int tries = json_object_get_int64(json_object_object_get(k, "since")) == since ?
				    json_object_get_int(json_object_object_get(k, "n")) + 1 : 1;

			if (radio_run(NULL, NULL, rec, srv, "modemmanager", jstr(rs, "dialect"), steps, "reapply") == 0 || tries >= 3) {
				if (!reapplied)
					reapplied = json_object_new_object();
				json_object_object_add(reapplied, id, json_object_new_int64(since));
			} else {
				if (!reapply_tries)
					reapply_tries = json_object_new_object();
				x = json_object_new_object();
				json_object_object_add(x, "since", json_object_new_int64(since));
				json_object_object_add(x, "n", json_object_new_int(tries));
				json_object_object_add(reapply_tries, id, x);
			}
		}
		json_object_put(steps);
		json_object_put(srv);
	}
}

/*
 * A modem on the engine's own AT port that forgets its settings at a restart (the FM350's band mask, a colleague's
 * finding; an RM520N's mode_pref) keeps them in its settings (r34.1): config device / option radio_modes («3g|4g») and
 * radio_bands («eutran-3 eutran-7»), the ones a change asked; «any» removes them. Each attachment the engine reads the
 * modem once it is connected and writes them again where they differ, said in the journal.
 */
static void radio_keep_at(const char *id, json_object *asked)
{
	static const char *const keys[] = { "radio_modes", "radio_bands" };
	json_object *m = json_object_object_get(json_object_object_get(asked, "modes"), "allowed"), *b = json_object_object_get(asked, "bands");
	char modes[32] = "", bands[400] = "";
	const char *values[2] = { NULL, NULL };
	size_t i, used = 0;
	int n = 0;

	if (m) {
		modes_words(m, modes, sizeof(modes));
		values[0] = modes[0] ? modes : NULL;
		n = 1;
	}
	if (b) {
		/* a band of a technology taken off is not kept: the modem never shows it, and each attachment would
		 * call the choice lost and write it again with a reconnect (the owner's FM350 on r58, LTE only) */
		for (i = 0; json_object_is_type(b, json_type_array) && i < json_object_array_length(b) && used + 24 < sizeof(bands); i++)
			if (radio_band_on(m, json_object_get_string(json_object_array_get_idx(b, i))))
				used += (size_t)snprintf(bands + used, sizeof(bands) - used, "%s%s", used ? " " : "",
							 json_object_get_string(json_object_array_get_idx(b, i)));
		values[1] = bands[0] ? bands : NULL;	/* «any»: the modem's own set, nothing kept */
		if (!m) {
			/* only the bands asked: the modes stay as they are kept */
			const char *k[1] = { keys[1] };

			device_options_set(id, k, &values[1], 1);
			return;
		}
		n = 2;
	}
	if (n)
		device_options_set(id, keys, values, n);
}

/*
 * Every band the FM350 has for the technologies kept on is its factory set: written as «0» (bands «any»), the one write
 * that lets it gather its carriers again, and nothing kept to write back after its restart (a colleague's FM350 notes:
 * the same list written again left it on one band). The page sends the whole list when nothing was taken off.
 */
static void radio_full_is_any(const char *dialect, json_object *rs, json_object *want)
{
	json_object *b = json_object_object_get(want, "bands"), *sup = json_object_object_get(rs, "supported_bands");
	json_object *modes = json_object_object_get(json_object_object_get(want, "modes"), "allowed");
	size_t i, k, n = 0;

	if (!dialect || strcmp(dialect, "fibocom-mtk") || !json_object_is_type(b, json_type_array) ||
	    !json_object_is_type(sup, json_type_array) || json_object_object_get_ex(want, "cell_lock", NULL))
		return;
	if (!json_object_is_type(modes, json_type_array))
		modes = json_object_object_get(json_object_object_get(rs, "modes"), "allowed");
	for (i = 0; i < json_object_array_length(sup); i++) {
		const char *x = json_object_get_string(json_object_array_get_idx(sup, i));
		bool found = false;

		if (!radio_band_on(modes, x))
			continue;
		n++;
		for (k = 0; k < json_object_array_length(b) && !found; k++)
			found = !strcmp(x, json_object_get_string(json_object_array_get_idx(b, k)));
		if (!found)
			return;
	}
	if (n)
		json_object_object_add(want, "bands", json_object_new_string("any"));
}

static json_object *kept_at_done;	/* device_id -> the attachment's generation it was checked for */
static json_object *kept_at_tries;	/* device_id -> {gen, n}: writes that could not start for that attachment */

static bool same_words(json_object *list, const char *words, const char *sep, json_object *on)
{
	size_t i, n = 0;
	char copy[400], *save = NULL, *w;

	snprintf(copy, sizeof(copy), "%s", words);
	for (w = strtok_r(copy, sep, &save); w; w = strtok_r(NULL, sep, &save)) {
		bool found = false;

		if (on && !radio_band_on(on, w))
			continue;	/* kept by r58 and earlier with its technology off: never shown by the modem */
		n++;
		for (i = 0; json_object_is_type(list, json_type_array) && i < json_object_array_length(list) && !found; i++)
			found = !strcmp(w, json_object_get_string(json_object_array_get_idx(list, i)));
		if (!found)
			return false;
	}
	return json_object_is_type(list, json_type_array) && json_object_array_length(list) == n;
}

static void radio_keep_at_tick(void)
{
	if (!registry.devices)
		return;
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *ss = stored_settings(id), *srv, *rs, *cached, *want, *plan, *x, *on_modes;
		const char *wm = jstr(ss, "radio_modes"), *wb = jstr(ss, "radio_bands"), *st, *node, *no = NULL;
		long long gen = json_object_get_int64(json_object_object_get(rec, "generation"));
		char why[160], line[300];

		if ((!wm && !wb) || !json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id) || rec_busy(id) ||
		    at_running(id, AT_RADIO) || (kept_at_done && json_object_object_get(kept_at_done, id) &&
						 json_object_get_int64(json_object_object_get(kept_at_done, id)) == gen))
			continue;
		st = jstr(radio_txn_of(id), "state");
		if (st && (!strcmp(st, "applying") || !strcmp(st, "waiting") || !strcmp(st, "rolling_back")))
			continue;
		srv = served(rec);
		rs = json_object_object_get(srv, "radio_settings");
		/* «none» before this attachment's first reading, «at» after it */
		if (!jstr(rs, "via") || (strcmp(jstr(rs, "via"), "at") && strcmp(jstr(rs, "via"), "none")) || !jstr(rs, "dialect") ||
		    strcmp(jstr(json_object_object_get(srv, "session"), "state") ? jstr(json_object_object_get(srv, "session"), "state") : "", "connected") ||
		    !(node = engine_at_port(srv, &no))) {
			json_object_put(srv);
			continue;
		}
		cached = json_object_object_get(radio_cache, id);
		if (!cached || json_object_get_int64(json_object_object_get(cached, "generation")) != gen) {
			/* this attachment's reading first */
			const char *const *list = mm_radio_commands(jstr(rs, "dialect"));
			json_object *cmds = json_object_new_array();

			for (; list && *list; list++)
				json_object_array_add(cmds, json_object_new_string(*list));
			x = json_object_new_object();
			json_object_object_add(x, "dialect", json_object_new_string(jstr(rs, "dialect")));
			if (json_object_array_length(cmds))
				at_begin(NULL, NULL, rec, AT_RADIO, node, cmds, NULL, MM_AT_RADIO_MS, x);
			else {
				json_object_put(cmds);
				json_object_put(x);
			}
			json_object_put(srv);
			continue;
		}
		if (!kept_at_done)
			kept_at_done = json_object_new_object();
		json_object_object_add(kept_at_done, id, json_object_new_int64(gen));
		want = json_object_new_object();
		/* the technologies the bands are compared for: the kept modes, else what the modem holds */
		on_modes = json_object_get(json_object_object_get(json_object_object_get(rs, "modes"), "allowed"));
		if (wm) {
			char copy[32], *save = NULL, *w;

			json_object_put(on_modes);
			on_modes = json_object_new_array();
			snprintf(copy, sizeof(copy), "%s", wm);
			for (w = strtok_r(copy, "|", &save); w; w = strtok_r(NULL, "|", &save))
				json_object_array_add(on_modes, json_object_new_string(w));
		}
		if (wm && !same_words(json_object_object_get(json_object_object_get(rs, "modes"), "allowed"), wm, "|", NULL)) {
			json_object *m = json_object_new_object(), *a = json_object_new_array();
			char copy[32], *save = NULL, *w;

			snprintf(copy, sizeof(copy), "%s", wm);
			for (w = strtok_r(copy, "|", &save); w; w = strtok_r(NULL, "|", &save))
				json_object_array_add(a, json_object_new_string(w));
			json_object_object_add(m, "allowed", a);
			json_object_object_add(want, "modes", m);
		}
		if (wb && !same_words(json_object_object_get(rs, "bands"), wb, " ", on_modes)) {
			json_object *a = json_object_new_array();
			char copy[400], *save = NULL, *w;

			snprintf(copy, sizeof(copy), "%s", wb);
			for (w = strtok_r(copy, " ", &save); w; w = strtok_r(NULL, " ", &save))
				if (radio_band_on(on_modes, w))
					json_object_array_add(a, json_object_new_string(w));
			if (json_object_array_length(a))
				json_object_object_add(want, "bands", a);
			else
				json_object_put(a);
		}
		radio_full_is_any(jstr(rs, "dialect"), rs, want);
		if (json_object_object_length(want) && (plan = mm_radio_plan("at", jstr(rs, "dialect"), rs, want, why, sizeof(why)))) {
			snprintf(line, sizeof(line), "the kept settings written again after the modem lost them%s%s",
				 wb ? ": bands " : "", wb ? wb : "");
			ULOG_WARN("radio %s: %s\n", id, line);
			mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "radio-change", "the kept settings written again");
			history_dirty = true;
			/* not started (the port held a moment by another job): asked again on a later tick, three times at most for
			 * this attachment (the r36 audit: one refusal ended it for the whole session) */
			if (radio_run(NULL, NULL, rec, srv, "at", jstr(rs, "dialect"), json_object_object_get(plan, "steps"), "reapply") != 0) {
				json_object *k = kept_at_tries ? json_object_object_get(kept_at_tries, id) : NULL, *n;
				int tries = json_object_get_int64(json_object_object_get(k, "gen")) == gen ?
					    json_object_get_int(json_object_object_get(k, "n")) + 1 : 1;

				if (!kept_at_tries)
					kept_at_tries = json_object_new_object();
				n = json_object_new_object();
				json_object_object_add(n, "gen", json_object_new_int64(gen));
				json_object_object_add(n, "n", json_object_new_int(tries));
				json_object_object_add(kept_at_tries, id, n);
				if (tries < 3)
					json_object_object_del(kept_at_done, id);
			} else if (kept_at_tries) {
				json_object_object_del(kept_at_tries, id);
			}
			json_object_put(plan);
		}
		json_object_put(want);
		json_object_put(on_modes);
		json_object_put(srv);
	}
}

/* the uplink tick: a waiting change is kept once its modem answers again, rolled back when the time is up */
void radio_mgr_tick(void)
{
	long long now = now_mono_ms();

	radio_guard_tick();
	/* a stored mode the interface did not take yet (another transaction ran); before the safety net, which gives the modem
	 * what is stored (an outside audit, 2026-12-24) */
	if (radio_txn) {
		json_object_object_foreach(radio_txn, pid, pt)
			if (json_object_get_boolean(json_object_object_get(pt, "persist_pending")))
				radio_persist_try(pid, pt);
	}
	radio_safety_net();
	radio_keep_at_tick();
	if (!radio_txn)
		return;
	radio_forget_done(false);
	json_object_object_foreach(radio_txn, id, t) {
		const char *state = jstr(t, "state");
		long long applied = json_object_get_int64(json_object_object_get(t, "applied_mono"));
		json_object *u = uplinks ? json_object_object_get(uplinks, id) : NULL, *r = json_object_object_get(u, "reach");

		if (state && !strcmp(state, "failed") && !at_running(id, AT_RADIO)) {
			radio_rollback(id, jstr(t, "why") ? jstr(t, "why") : "the change failed");
			continue;
		}
		if (!state || strcmp(state, "waiting"))
			continue;
		/* a check made after the modem settled, and it answered */
		if (now - applied >= RADIO_SETTLE_MS && r && jstr(r, "level") && !json_object_object_get(r, "pending") &&
		    (!strcmp(jstr(r, "level"), "ok") || !strcmp(jstr(r, "level"), "limited")) &&
		    json_object_get_int64(json_object_object_get(r, "mono")) > applied + RADIO_SETTLE_MS / 2) {
			/* judged by a reading made after the write: the one before it still has the old modes, and the change was
			 * called «not held» while the modem had taken it (the asan job, 2026-12-27). ModemManager that does not
			 * answer at all holds the verdict no longer than a minute past the wait */
			if (!mm_read_since(id, applied) && jstr(t, "via") && !strcmp(jstr(t, "via"), "modemmanager") &&
			    now - applied < (json_object_get_int64(json_object_object_get(t, "wait_s")) + 60) * 1000)
				continue;
			if (!radio_modes_held(id, t)) {
				/* nothing to roll back: what the modem has is what its protocol set */
				radio_txn_set(t, "not_held", "the interface's protocol set the network mode again when it reconnected");
				mm_history_add(&history, id, (long long)time(NULL), now, "radio-change", "not held: reset on reconnect");
				ULOG_WARN("radio %s: the modes written are not the modem's after its reconnect\n", id);
				broadcast("medvemodem.radio", t);
				continue;
			}
			radio_txn_set(t, "kept", NULL);
			radio_settled(id, t);
			mm_history_add(&history, id, (long long)time(NULL), now, "radio-kept", "the connection came back");
			broadcast("medvemodem.radio", t);
		} else if (now - applied >= json_object_get_int64(json_object_object_get(t, "wait_s")) * 1000) {
			char why[96];

			snprintf(why, sizeof(why), "the connection did not come back in %lld s",
				 (long long)json_object_get_int64(json_object_object_get(t, "wait_s")));
			radio_rollback(id, why);
		}
	}
}

/* the device record's view of the last change */
json_object *radio_change_view(const char *id)
{
	json_object *t = radio_txn_of(id), *o;
	long long applied;

	if (!t)
		return NULL;
	o = json_object_new_object();
	json_object_object_foreach(t, k, v)
		if (strcmp(k, "back") && strcmp(k, "applied_mono") && strcmp(k, "started_mono") && strcmp(k, "boot") && strcmp(k, "previous") &&
		    strcmp(k, "guard_back"))
			json_object_object_add(o, k, json_object_get(v));
	/* how long ago, by the engine's own clock: the browser's and the router's may differ (the r57 audit) */
	if (json_object_object_get(t, "started_mono") && json_object_get_int64(json_object_object_get(t, "started_mono")) <= now_mono_ms())
		json_object_object_add(o, "age_s", json_object_new_int64(
			(now_mono_ms() - json_object_get_int64(json_object_object_get(t, "started_mono"))) / 1000));
	applied = json_object_get_int64(json_object_object_get(t, "applied_mono"));
	if (applied && jstr(t, "state") && !strcmp(jstr(t, "state"), "waiting")) {
		long long left = json_object_get_int64(json_object_object_get(t, "wait_s")) - (now_mono_ms() - applied) / 1000;
		json_object_object_add(o, "left_s", json_object_new_int64(left > 0 ? left : 0));
	}
	return o;
}

enum { RSET_ID, RSET_WAIT, __RSET_MAX };
const struct blobmsg_policy radio_set_policy[2] = {
	[RSET_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[RSET_WAIT] = { .name = "wait_s", .type = BLOBMSG_TYPE_INT32 },
};

/*
 * radio_set {id, modes?: {allowed, preferred?}, bands?: [..] | "any", wait_s?}:
 * the operator's change. Refused unless the reading is recent, the owner can
 * carry it out and the way back can be written; while the modem had a working
 * connection, it must come back within wait_s or the change goes back.
 */
int m_radio_set(struct ubus_context *ctx, struct ubus_object *obj,
		       struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__RSET_MAX];
	json_object *rec, *srv, *rs, *want = NULL, *plan, *back, *prev, *t, *cached, *u, *r, *guard_back = NULL;
	const char *id, *via, *dialect, *state;
	char why[256], *text;
	int rc, wait = RADIO_WAIT_S;
	bool watch;

	(void)obj; (void)method;
	blobmsg_parse(radio_set_policy, __RSET_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[RSET_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = present_record(tb[RSET_ID])))
		return mm_registry_find(&registry, blobmsg_get_string(tb[RSET_ID])) ?
			at_refuse(ctx, req, blobmsg_get_string(tb[RSET_ID]), "device not present", NULL) : UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	if (tb[RSET_WAIT]) {
		wait = (int)blobmsg_get_u32(tb[RSET_WAIT]);
		if (wait < RADIO_WAIT_MIN_S || wait > 600)
			return at_refuse(ctx, req, id, "wait_s: 30 to 600", NULL);
	}
	t = radio_txn_of(id);
	state = t ? jstr(t, "state") : NULL;
	if (state && (!strcmp(state, "applying") || !strcmp(state, "waiting") || !strcmp(state, "rolling_back")))
		return at_refuse(ctx, req, id, "a change of this modem's radio settings is still running", NULL);
	text = blobmsg_format_json(msg, true);
	want = text ? json_tokener_parse(text) : NULL;
	free(text);
	if (want) {
		json_object_object_del(want, "id");
		json_object_object_del(want, "wait_s");
		json_object_object_del(want, "raw");	/* only the engine writes raw values back */
		json_object_object_del(want, "ubus_rpc_session");	/* rpcd's, from LuCI: not a setting (bench 2026-10-26) */
	}
	srv = served(rec);
	rs = json_object_object_get(srv, "radio_settings");
	via = jstr(rs, "via");
	dialect = jstr(rs, "dialect");
	cached = json_object_object_get(radio_cache, id);
	/* a cell lock alone on a T99 that ModemManager holds: ModemManager has none, so it goes over the engine's AT
	 * port as for a T99 without it, from the engine's own reading (modes and bands stay ModemManager's) */
	if (!strcmp(via, "modemmanager") && mm_lock_dialect(dialect) && want && json_object_object_length(want) == 1 &&
	    json_object_object_get_ex(want, "cell_lock", NULL)) {
		const char *no = NULL;

		if (!engine_at_port(srv, &no)) {
			rc = at_refuse(ctx, req, id, no, NULL);
			goto out;
		}
		if (!cached || strcmp(jstr(cached, "via") ? jstr(cached, "via") : "", "at")) {
			rc = at_refuse(ctx, req, id, "read the settings first (ubus call medvemodem radio): the cell lock is read over AT", NULL);
			goto out;
		}
		via = "at";
		rs = json_object_object_get(cached, "radio");
	}
	if (strcmp(via, "modemmanager") &&
	    (!cached || now_mono_ms() - json_object_get_int64(json_object_object_get(cached, "at")) > MM_RADIO_MAX_AGE_MS)) {
		rc = at_refuse(ctx, req, id, "read the settings first (ubus call medvemodem radio): a change starts from a recent reading", NULL);
		goto out;
	}
	radio_full_is_any(dialect, rs, want);
	if (!(plan = mm_radio_plan(via, dialect, rs, want, why, sizeof(why)))) {
		rc = at_refuse(ctx, req, id, why, NULL);
		goto out;
	}
	/* the way back, from what was read: no change without it */
	prev = json_object_new_object();
	json_object_object_add(prev, "modes", json_object_get(json_object_object_get(rs, "modes")));
	if (json_object_get_boolean(json_object_object_get(rs, "bands_any")) && !strcmp(via, "modemmanager"))
		json_object_object_add(prev, "bands", json_object_new_string("any"));
	else
		json_object_object_add(prev, "bands", json_object_get(json_object_object_get(rs, "bands")));
	if (json_object_object_get(rs, "raw"))
		json_object_object_add(prev, "raw", json_object_get(json_object_object_get(rs, "raw")));
	if (json_object_object_get_ex(want, "cell_lock", NULL)) {
		json_object *cl = json_object_object_get(rs, "cell_lock");

		json_object_object_add(prev, "cell_lock", cl ? json_object_get(cl) : json_object_new_string("none"));
	}
	if (json_object_object_get_ex(want, "nr_mode", NULL) && jstr(rs, "nr_mode"))
		json_object_object_add(prev, "nr_mode", json_object_new_string(jstr(rs, "nr_mode")));
	/* a module restart re-enumerates and dials again: give the connection longer to come back */
	if (!tb[RSET_WAIT] && radio_restarts(json_object_object_get(plan, "steps")))
		wait = RADIO_WAIT_RESTART_S;
	if (!(back = mm_radio_plan(via, dialect, rs, prev, why, sizeof(why)))) {
		char msg2[300];

		snprintf(msg2, sizeof(msg2), "the change could not be undone: %s", why);
		json_object_put(plan);
		json_object_put(prev);
		rc = at_refuse(ctx, req, id, msg2, NULL);
		goto out;
	}
	/* an armed lock stays guarded through a change of the modes or bands: its way back then undoes the lock alone */
	{
		json_object *g = radio_guard ? json_object_object_get(radio_guard, id) : NULL;

		/* a band guard: back to the bands before any restriction, the modes as this change leaves them */
		if (g && guard_bands(g) && json_object_object_get(g, "prev_bands") && !json_object_object_get_ex(want, "cell_lock", NULL)) {
			json_object *only = json_object_new_object(), *gb, *wm = json_object_object_get(want, "modes");
			char no[256];

			json_object_object_add(only, "modes", json_object_get(wm ? wm : json_object_object_get(rs, "modes")));
			/* no "raw": the reading's own words would write the restriction back as it is now */
			json_object_object_add(only, "bands", json_object_get(json_object_object_get(g, "prev_bands")));
			gb = mm_radio_plan(via, dialect, rs, only, no, sizeof(no));
			json_object_put(only);
			if (!gb)
				ULOG_WARN("radio %s: the band guard's way back could not be planned again: %s\n", id, no);
			guard_back = gb ? json_object_get(json_object_object_get(gb, "steps")) : NULL;
			json_object_put(gb);
		}
		if (g && !guard_bands(g) && !json_object_object_get_ex(want, "cell_lock", NULL)) {
			json_object *only = json_object_new_object(), *gb;
			char no[256];

			json_object_object_add(only, "cell_lock", json_object_get(json_object_object_get(g, "prev_lock")));
			if (!json_object_object_get(only, "cell_lock"))
				json_object_object_add(only, "cell_lock", json_object_new_string("none"));
			/* the lock's own reading: a T99's lock goes over AT while ModemManager has its modes */
			gb = mm_radio_plan(jstr(g, "via"), jstr(g, "dialect"),
					   strcmp(jstr(g, "via") ? jstr(g, "via") : "", via) ? json_object_object_get(cached, "radio") : rs,
					   only, no, sizeof(no));
			json_object_put(only);
			guard_back = gb ? json_object_get(json_object_object_get(gb, "steps")) : NULL;
			json_object_put(gb);
		}
	}
	/* a modem that had a working connection must get it back */
	u = uplinks ? json_object_object_get(uplinks, id) : NULL;
	r = json_object_object_get(u, "reach");
	watch = r && jstr(r, "level") && (!strcmp(jstr(r, "level"), "ok") || !strcmp(jstr(r, "level"), "limited"));
	if (!radio_txn)
		radio_txn = json_object_new_object();
	t = json_object_new_object();
	json_object_object_add(t, "via", json_object_new_string(via));
	json_object_object_add(t, "dialect", dialect ? json_object_new_string(dialect) : NULL);
	json_object_object_add(t, "want", json_object_get(want));
	json_object_object_add(t, "previous", prev);
	json_object_object_add(t, "back", json_object_get(json_object_object_get(back, "steps")));
	if (guard_back)
		json_object_object_add(t, "guard_back", guard_back);
	json_object_object_add(t, "watch", json_object_new_boolean(watch));
	json_object_object_add(t, "wait_s", json_object_new_int(wait));
	json_object_object_add(t, "started", json_object_new_int64((long long)time(NULL)));
	json_object_object_add(t, "started_mono", json_object_new_int64(now_mono_ms()));
	json_object_object_add(t, "boot", json_object_new_string(radio_boot()));
	json_object_object_add(radio_txn, id, t);
	json_object_put(back);
	/* journalled before the first write, and no change without its way back on the flash: an engine that stops in the
	 * middle could not undo it */
	if (!radio_txn_set(t, "applying", NULL)) {
		json_object_object_del(radio_txn, id);
		radio_txn_save();
		rc = at_refuse(ctx, req, id, "the way back cannot be saved on the router's storage (full?): nothing changed", NULL);
		json_object_put(plan);
		goto out;
	}
	rc = radio_run(ctx, req, rec, srv, via, dialect, json_object_object_get(plan, "steps"), "set");
	/* refused before anything was written (a port held, a recovery running): no change to wait for */
	if (!at_running(id, AT_RADIO)) {
		json_object_object_del(radio_txn, id);
		radio_txn_save();
	} else {
		radio_summary(want, why, sizeof(why));
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "radio-change", why);
		ULOG_WARN("radio %s: change via %s (%s), %s\n", id, via, why, watch ? "the connection is watched" : "no connection to watch");
	}
	json_object_put(plan);
out:
	json_object_put(want);
	json_object_put(srv);
	return rc;
}

enum { RCONF_ID, RCONF_ACTION, __RCONF_MAX };
const struct blobmsg_policy radio_confirm_policy[2] = {
	[RCONF_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[RCONF_ACTION] = { .name = "action", .type = BLOBMSG_TYPE_STRING },
};

/* radio_confirm {id, action: keep | rollback}: the operator ends the wait, or takes the change back */
int m_radio_confirm(struct ubus_context *ctx, struct ubus_object *obj,
			   struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__RCONF_MAX];
	json_object *rec, *t, *o;
	const char *id, *action, *state;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(radio_confirm_policy, __RCONF_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[RCONF_ID] || !tb[RCONF_ACTION])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = present_record(tb[RCONF_ID])))
		return UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	action = blobmsg_get_string(tb[RCONF_ACTION]);
	t = radio_txn_of(id);
	state = t ? jstr(t, "state") : NULL;
	if (!state || (strcmp(state, "waiting") && strcmp(state, "applied") && strcmp(state, "kept") && strcmp(state, "not_held")))
		return at_refuse(ctx, req, id, "no change to keep or take back", NULL);
	if (!strcmp(action, "keep")) {
		if (strcmp(state, "kept")) {
			radio_txn_set(t, "kept", "kept by the operator");
			radio_settled(id, t);
			mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "radio-kept", "by the operator");
			broadcast("medvemodem.radio", t);
		}
	} else if (!strcmp(action, "rollback")) {
		/* frozen: radio_rollback waits for the unfreeze; said, not answered as if it ran (Gemini, after r20) */
		if (frozen(id))
			return at_refuse(ctx, req, id, "the modem is frozen by the operator", NULL);
		radio_rollback(id, "taken back by the operator");
	} else {
		return UBUS_STATUS_INVALID_ARGUMENT;
	}
	o = json_object_new_object();
	json_object_object_add(o, "device_id", json_object_new_string(id));
	json_object_object_add(o, "change", radio_change_view(id));
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/*
 * The modem's radio settings, the same block whoever drives it (spec 25.9.12):
 * network mode (allowed technologies and the preferred one), bands now and
 * possible, and how they were read (via). ModemManager's own report for a
 * modem it holds; for one QModem or the engine drives, the last reading of
 * `ubus call medvemodem radio` (QModem's modem_ctrl.sh, or the profile's AT
 * dialect), with its age. writable: a change can be carried out (stage 2,
 * radio_set); change: the last one and where it stands.
 */
json_object *radio_view(json_object *dev)
{
	json_object *o = json_object_new_object(), *mm = json_object_object_get(dev, "modemmanager");
	json_object *prof = json_object_object_get(json_object_object_get(dev, "profile"), "radio");
	json_object *cached = radio_cache ? json_object_object_get(radio_cache, jstr(dev, "device_id") ? jstr(dev, "device_id") : "") : NULL;
	const char *ctl = jstr(json_object_object_get(dev, "owner"), "control"), *dialect = prof ? jstr(prof, "dialect") : NULL;
	const char *via = "none", *why = NULL;
	bool qm = ctl && !strcmp(ctl, "qmodem");

	if (cached && json_object_get_int64(json_object_object_get(cached, "generation")) !=
		      json_object_get_int64(json_object_object_get(dev, "generation")))
		cached = NULL;
	if (mm && ctl && !strcmp(ctl, "modemmanager"))
		via = "modemmanager";
	else if (cached && !strcmp(jstr(cached, "via"), qm ? "qmodem" : "at"))
		via = jstr(cached, "via");
	else if (qm)
		why = "QModem drives this modem: not read yet, `ubus call medvemodem radio` reads it through QModem";
	else if (dialect && mm_radio_commands(dialect))
		why = "not read yet: `ubus call medvemodem radio` reads it over AT";
	else if (prof)
		why = "the engine has no AT reader for this modem's dialect yet";
	/* a HiLink or UFI is driven by its own router: «nobody drives it» read wrong (the owner, 2026-10-20) */
	else if (ctl && !strcmp(ctl, "hilink"))
		why = "the modem's own router holds the radio settings: set them on its web page";
	else
		why = "no owner reports the radio settings";
	json_object_object_add(o, "via", json_object_new_string(via));
	json_object_object_add(o, "dialect", dialect ? json_object_new_string(dialect) : NULL);
	if (!strcmp(via, "modemmanager")) {
		json_object_object_add(o, "modes", json_object_get(json_object_object_get(mm, "current_modes")));
		json_object *nw = mm_modes_narrowed(json_object_object_get(mm, "supported_modes"), json_object_object_get(mm, "supported_bands"),
						    json_object_object_get(mm, "port_types"));

		if (nw) {
			/* ModemManager narrowed to the one mode the modem stored: offer what its bands allow; a mode MM does not
			 * offer is written to the modem through QMI (mm_radio_plan) */
			json_object *pos = json_object_object_get(nw, "possible"), *combos = json_object_new_array(), *all, *no2g;
			size_t i;

			for (i = 0; i < json_object_array_length(pos); i++) {
				json_object *c = json_object_new_object(), *a = json_object_new_array();

				json_object_array_add(a, json_object_get(json_object_array_get_idx(pos, i)));
				json_object_object_add(c, "allowed", a);
				json_object_object_add(c, "preferred", NULL);
				json_object_array_add(combos, c);
			}
			all = json_object_new_object();
			json_object_object_add(all, "allowed", json_object_get(pos));
			json_object_object_add(all, "preferred", NULL);
			json_object_array_add(combos, all);
			if (json_object_array_length(pos) > 2 && !strcmp(json_object_get_string(json_object_array_get_idx(pos, 0)), "2g")) {
				json_object *a = json_object_new_array();

				no2g = json_object_new_object();
				for (i = 1; i < json_object_array_length(pos); i++)
					json_object_array_add(a, json_object_get(json_object_array_get_idx(pos, i)));
				json_object_object_add(no2g, "allowed", a);
				json_object_object_add(no2g, "preferred", NULL);
				json_object_array_add(combos, no2g);
			}
			json_object_object_add(o, "supported_modes", combos);
			json_object_object_add(o, "narrowed", nw);
		} else {
			json_object_object_add(o, "supported_modes", json_object_get(json_object_object_get(mm, "supported_modes")));
		}
		json_object_object_add(o, "bands", json_object_get(json_object_object_get(mm, "current_bands")));
		json_object_object_add(o, "supported_bands", json_object_get(json_object_object_get(mm, "supported_bands")));
		/* ModemManager has no cell lock: a T99's own (AT^LTE_LOCK?) comes from the engine's AT reading beside it */
		if (cached && !strcmp(jstr(cached, "via"), "at") &&
		    json_object_object_get(json_object_object_get(cached, "radio"), "cell_lock_rats")) {
			json_object *cr = json_object_object_get(cached, "radio");

			json_object_object_add(o, "cell_lock", json_object_get(json_object_object_get(cr, "cell_lock")));
			json_object_object_add(o, "cell_lock_rats", json_object_get(json_object_object_get(cr, "cell_lock_rats")));
		}
	} else if (strcmp(via, "none")) {
		json_object_object_foreach(json_object_object_get(cached, "radio"), k, v)
			json_object_object_add(o, k, json_object_get(v));
		json_object_object_add(o, "age_s", json_object_new_int64((now_mono_ms() -
			json_object_get_int64(json_object_object_get(cached, "at"))) / 1000));
	}
	/* stage 2: who can carry out a change (`ubus call medvemodem radio_set`) */
	{
		const char *nowrite = NULL;

		if (!strcmp(via, "none"))
			nowrite = "read the settings first";
		else if (!strcmp(via, "at") && !(dialect && (!strcmp(dialect, "quectel") ||
							   !strcmp(dialect, "quectel-ep06") || !strncmp(dialect, "foxconn-", 8) ||
							   !strcmp(dialect, "fibocom-mtk"))))
			nowrite = "writing this modem's AT dialect is not done yet";
		else if (!strcmp(via, "at") && !strcmp(dialect, "quectel-ep06") &&
			 !json_object_object_get(json_object_object_get(cached, "radio"), "cell_lock_rats"))
			nowrite = "this EP06 firmware did not return a safe QNWLOCK state";
		else if (!strcmp(via, "at") && !strcmp(dialect, "quectel") &&
			 !json_object_object_get(json_object_object_get(json_object_object_get(cached, "radio"), "raw"), "mode_pref") &&
			 !json_object_object_get(json_object_object_get(cached, "radio"), "cell_lock_rats"))
			nowrite = "this Quectel generation (QCFG) is read only for now";
		else if (!strcmp(via, "at") && !strcmp(dialect, "fibocom-mtk") &&
			 !json_object_object_get(json_object_object_get(json_object_object_get(cached, "radio"), "raw"), "gtact"))
			nowrite = "the modem did not answer AT+GTACT?: read only";
		else if (!strcmp(via, "at") && strncmp(dialect, "foxconn-", 8) == 0 &&
			 !json_object_object_get(json_object_object_get(json_object_object_get(cached, "radio"), "raw"), "slmode"))
			nowrite = "the modem did not answer AT^SLMODE?: read only";
		if (dialect && !strcmp(via, "at") && (!strcmp(dialect, "quectel-ep06") ||
						     (!strcmp(dialect, "quectel") && !json_object_object_get(json_object_object_get(
							     json_object_object_get(cached, "radio"), "raw"), "mode_pref"))))
			json_object_object_add(o, "cell_lock_only", json_object_new_boolean(true));
		json_object_object_add(o, "writable", json_object_new_boolean(!nowrite));
		if (nowrite)
			json_object_object_add(o, "why_read_only", json_object_new_string(nowrite));
	}
	{
		json_object *change = radio_change_view(jstr(dev, "device_id") ? jstr(dev, "device_id") : "");

		if (change)
			json_object_object_add(o, "change", change);
	}
	if (why)
		json_object_object_add(o, "why", json_object_new_string(why));
	return o;
}

void radio_mgr_stop(void)
{
	json_object_put(radio_txn);
	radio_txn = NULL;
	json_object_put(radio_guard);
	radio_guard = NULL;
	json_object_put(guard_clock);
	guard_clock = NULL;
}
