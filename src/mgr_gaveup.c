/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * A modem the automatic recovery could not bring back (the owner's plan, 2026-12-25; a tester's DW5821e hung overnight
 * and its owner learned of it in the morning): said once when the steps ran out, or when the modem did not return to USB
 * after a step of ours, and once when it works again. The SMS goes from here (mgr_alert.c), the bot reads the device's
 * health.gave_up, so both tell of the same episode.
 *
 * An episode opens after GAVEUP_HOLD_MS of «stalled» (or GAVEUP_GONE_MS of absence after our reset) and closes after
 * GAVEUP_CLEAR_MS without a finding: a modem that comes and goes in between is one episode, not a message each time.
 * A frozen modem is let alone; one pulled out by hand opens nothing.
 *
 * The book is kept in the run directory (tmpfs): a restart of the service within the router's boot neither says an episode
 * again nor forgets one about to be said (the r71 audits). A modem gone before the restart is not in the registry after
 * it, so its word goes by the name kept here.
 */
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <libubox/ulog.h>
#include <libubox/uloop.h>

#include "daemon.h"
#include "history.h"
#include "recovery.h"

#define GAVEUP_HOLD_MS 60000
#define GAVEUP_GONE_MS 180000	/* a reset re-enumerates in seconds, a reboot of the modem takes a minute or two */
#define GAVEUP_CLEAR_MS 300000

/* device_id -> {ran: [levels], name, reset_ms, gone_ms, stall_ms, ok_ms, open: {hint, since_ms}} */
static json_object *book;
static bool loaded;
static char *kept;	/* the book as it is in the file */
static struct uloop_timeout timer;

static long long num(json_object *o, const char *k)
{
	return json_object_get_int64(json_object_object_get(o, k));
}

static void book_path(char *p, size_t size)
{
	snprintf(p, size, "%s/gaveup.json", run_dir);
}

static void book_load(void)
{
	char p[PATH_MAX];

	if (loaded)
		return;
	loaded = true;
	book_path(p, sizeof(p));
	book = json_object_from_file(p);
	if (!json_object_is_type(book, json_type_object)) {
		json_object_put(book);
		book = NULL;
		return;
	}
	/* how long it has been well or stuck counts anew: nobody looked meanwhile */
	json_object_object_foreach(book, id, e) {
		(void)id;
		json_object_object_del(e, "ok_ms");
		json_object_object_del(e, "stall_ms");
	}
}

static void book_keep(void)
{
	char p[PATH_MAX], t[PATH_MAX + 8];
	const char *now = book && json_object_object_length(book) ? json_object_to_json_string_ext(book, JSON_C_TO_STRING_PLAIN) : "";

	if (!strcmp(now, kept ? kept : ""))
		return;
	book_path(p, sizeof(p));
	snprintf(t, sizeof(t), "%s.new", p);
	if (!*now)
		unlink(p);
	else if (json_object_to_file_ext(t, book, JSON_C_TO_STRING_PLAIN) || rename(t, p)) {
		unlink(t);
		return;
	}
	free(kept);
	kept = strdup(now);
}

/* since when this holds: set the first time, dropped when it no longer does */
static long long mark(json_object *e, const char *k, bool holds, long long now)
{
	if (!holds) {
		json_object_object_del(e, k);
		return 0;
	}
	if (!json_object_object_get(e, k))
		json_object_object_add(e, k, json_object_new_int64(now));
	return num(e, k);
}

/* a step the engine ran by itself (not one refused): what the message says was tried */
void gaveup_ran(const char *id, int level)
{
	json_object *e, *ran;
	char name[64];
	const char *label = daemon_modem_label(id, name, sizeof(name));
	size_t i;

	book_load();
	if (!book)
		book = json_object_new_object();
	if (!(e = json_object_object_get(book, id)))
		json_object_object_add(book, id, e = json_object_new_object());
	if (label)
		json_object_object_add(e, "name", json_object_new_string(label));
	if (!(ran = json_object_object_get(e, "ran")))
		json_object_object_add(e, "ran", ran = json_object_new_array());
	if (level >= MM_REC_SOFT_RESET)
		json_object_object_add(e, "reset_ms", json_object_new_int64(now_mono_ms()));
	for (i = 0; i < json_object_array_length(ran); i++)
		if (json_object_get_int(json_object_array_get_idx(ran, i)) == level)
			break;
	if (i == json_object_array_length(ran))
		json_object_array_add(ran, json_object_new_int(level));
	book_keep();
}

/* what helps: the operator's side (the SIM, the balance), or hands on the modem */
static const char *hint_of(json_object *health)
{
	const char *r = jstr(health, "reason"), *ev = jstr(health, "evidence");

	if (r && (!strcmp(r, "registration_denied") || (!strcmp(r, "no_internet") && !(ev && strstr(ev, "NETDEV WATCHDOG")))))
		return "operator";
	return "replug";
}

static void say(const char *id, const char *what)
{
	ULOG_WARN("%s: the automatic recovery: %s\n", id, what);
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "gave-up", what);
	history_dirty = true;
	alert_modem(id, what, jstr(json_object_object_get(book, id), "name"));
}

static bool connected(json_object *rec)
{
	json_object *srv = served(rec);
	const char *st = jstr(json_object_object_get(srv, "session"), "state");
	bool up = st && !strcmp(st, "connected");

	json_object_put(srv);
	return up;
}

/* off the bus within our own reset's window, not pulled out by hand: said after a while. When it is due, 0 for never */
static long long gone_due(json_object *e, long long now, int div)
{
	long long at = mark(e, "gone_ms", true, now);

	return json_object_object_get(e, "reset_ms") && at - num(e, "reset_ms") < GAVEUP_GONE_MS / div ? at + GAVEUP_GONE_MS / div : 0;
}

static void opened(const char *id, json_object *e, const char *hint, const char *reason, long long now)
{
	json_object *open = json_object_new_object();

	json_object_object_add(open, "hint", json_object_new_string(hint));
	if (reason)
		json_object_object_add(open, "reason", json_object_new_string(reason));
	json_object_object_add(open, "since_ms", json_object_new_int64(now));
	json_object_object_add(e, "open", open);
	say(id, hint);
}

static void gaveup_timer_cb(struct uloop_timeout *t)
{
	(void)t;
	gaveup_pass();
}

/* the end of each watch pass, and this module's own timer while something waits */
void gaveup_pass(void)
{
	long long now = now_mono_ms(), next = 0;
	int div = budget_override_ms ? 60 : 1;	/* -B: a minute is a second */

	if (!registry.devices)
		return;
	book_load();
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *e = book ? json_object_object_get(book, id) : NULL, *h, *open;
		bool here = json_object_get_boolean(json_object_object_get(rec, "present")), stalled, fine;
		const char *hint = NULL;
		long long at, due = 0;

		if (frozen(id)) {
			if (e)
				json_object_object_del(book, id);
			continue;
		}
		h = watch_view_of(id);
		stalled = here && jstr(h, "stalled");
		fine = here && !jstr(h, "reason");
		if (!e && !stalled) {
			json_object_put(h);
			continue;
		}
		if (!e) {
			if (!book)
				book = json_object_new_object();
			json_object_object_add(book, id, e = json_object_new_object());
		}
		open = json_object_object_get(e, "open");
		if (here)
			mark(e, "gone_ms", false, now);
		else if ((due = gone_due(e, now, div)))
			hint = "gone";
		at = mark(e, "stall_ms", stalled, now);
		if (stalled) {
			due = at + GAVEUP_HOLD_MS / div;
			hint = hint_of(h);
		}
		if (hint && !open) {
			if (now >= due) {
				opened(id, e, hint, strcmp(hint, "gone") ? jstr(h, "reason") : NULL, now);
				open = json_object_object_get(e, "open");
			} else if (!next || due < next) {
				next = due;
			}
		}
		at = mark(e, "ok_ms", fine, now);
		if (fine) {
			due = at + GAVEUP_CLEAR_MS / div;
			if (now >= due) {
				/* taken down on purpose meanwhile: closed without a word */
				if (open && connected(rec))
					say(id, "back");
				json_object_object_del(book, id);
			} else if (!next || due < next) {
				next = due;
			}
		}
		json_object_put(h);
	}
	/* gone before the service restarted: no record of it, only the book's word */
	if (book) {
		json_object_object_foreach(book, gid, ge) {
			long long due;

			if (mm_registry_find(&registry, gid) || json_object_object_get(ge, "open") || frozen(gid) || !(due = gone_due(ge, now, div)))
				continue;
			if (now >= due)
				opened(gid, ge, "gone", NULL, now);
			else if (!next || due < next)
				next = due;
		}
	}
	book_keep();
	uloop_timeout_cancel(&timer);
	if (next) {
		timer.cb = gaveup_timer_cb;
		uloop_timeout_set(&timer, (int)(next - now) + 1);
	}
}

/* health.gave_up of the device: {hint, reason?, for_s, ran: [step names]}, or NULL */
json_object *gaveup_view(const char *id)
{
	json_object *e, *open, *ran, *o, *names;
	size_t i;

	book_load();
	e = book ? json_object_object_get(book, id) : NULL;
	open = json_object_object_get(e, "open");
	ran = json_object_object_get(e, "ran");

	if (!open)
		return NULL;
	o = json_object_new_object();
	names = json_object_new_array();
	json_object_object_add(o, "hint", json_object_get(json_object_object_get(open, "hint")));
	if (json_object_object_get(open, "reason"))
		json_object_object_add(o, "reason", json_object_get(json_object_object_get(open, "reason")));
	json_object_object_add(o, "for_s", json_object_new_int64((now_mono_ms() - num(open, "since_ms")) / 1000));
	for (i = 0; ran && i < json_object_array_length(ran); i++) {
		const char *n = mm_recovery_level_name(json_object_get_int(json_object_array_get_idx(ran, i)));

		if (n)
			json_object_array_add(names, json_object_new_string(n));
	}
	json_object_object_add(o, "ran", names);
	return o;
}

void gaveup_stop(void)
{
	uloop_timeout_cancel(&timer);
	json_object_put(book);	/* the file stays for the next start */
	book = NULL;
	free(kept);
	kept = NULL;
	loaded = false;
}
