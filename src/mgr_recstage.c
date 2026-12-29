/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The staged look at a modem after a recovery step or its return to USB (recstage.c; the owner's plan, 2026-12-25): where
 * a comeback stops and how long each stage takes. It asks the modem nothing: the served record, the last AT reading and
 * the internet check the engine makes anyway. The end goes to the modem's journal and, for a step, to the channel
 * history; a new step or return starts it over, a frozen modem is not looked at.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <libubox/ulog.h>
#include <libubox/uloop.h>

#include "daemon.h"
#include "history.h"
#include "recovery.h"
#include "recstage.h"

#define RECSTAGE_STEP_MS 3000
#define RECSTAGE_LIMIT_MS (10 * 60 * 1000LL)

static json_object *looks;	/* device_id -> recstage.c's state, the last one kept for the page */
static struct uloop_timeout timer;

static bool running(json_object *st)
{
	return st && !strcmp(jstr(st, "state") ? jstr(st, "state") : "", "running");
}

static void ended(const char *id, json_object *st)
{
	const char *kind = jstr(st, "kind"), *state = jstr(st, "state");
	int level = mm_recovery_level_parse(kind);
	json_object *stages = json_object_object_get(st, "stages"), *net = json_object_object_get(stages, "internet");
	char line[160], words[200], name[64];
	const char *label = daemon_modem_label(id, name, sizeof(name));

	mm_recstage_line(st, line, sizeof(line));
	ULOG_INFO("%s after %s: %s\n", id, kind, line);
	/* a reconnect that worked is said by its own events */
	if (level < 0 || level >= MM_REC_SOFT_RESET || strcmp(state, "ok")) {
		snprintf(words, sizeof(words), "%s %s", kind, line);
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "return-check", words);
		history_dirty = true;
	}
	if (level >= MM_REC_SESSION)
		chanhist_recovery(id, label ? label : "", kind, state, jstr(st, "at"),
				  net ? (int)((json_object_get_int64(net) + 500) / 1000) : -1);
}

static void tick(struct uloop_timeout *t)
{
	int div = budget_override_ms ? 60 : 1;	/* -B: a minute is a second */
	bool again = false;

	(void)t;
	if (!looks)
		return;
	json_object_object_foreach(looks, id, st) {
		json_object *rec = mm_registry_find(&registry, id), *srv;
		long long now = now_mono_ms();

		if (!running(st))
			continue;
		if (frozen(id)) {
			json_object_object_del(looks, id);
			continue;
		}
		if (rec && json_object_get_boolean(json_object_object_get(rec, "present")))
			srv = served(rec);
		else if (!strcmp(jstr(st, "kind"), "return")) {	/* pulled out: its next return is another look */
			json_object_object_del(looks, id);
			continue;
		} else
			srv = json_object_new_object();
		if (mm_recstage_step(st, srv, metrics_cached(id, now - json_object_get_int64(json_object_object_get(st, "since"))),
				     now, RECSTAGE_LIMIT_MS / div))
			ended(id, st);
		else
			again = true;
		json_object_put(srv);
	}
	if (again)
		uloop_timeout_set(&timer, RECSTAGE_STEP_MS / (div > 1 ? 10 : 1));
}

static void begin(const char *id, json_object *st)
{
	json_object *was;

	if (!looks)
		looks = json_object_new_object();
	/* the next step of the ladder over a look not finished: the one before it did not bring the modem back */
	was = json_object_object_get(looks, id);
	if (running(was) && strcmp(jstr(was, "kind"), "return")) {
		json_object_object_add(was, "state", json_object_new_string("stopped"));
		ended(id, was);
	}
	json_object_object_add(looks, id, st);
	timer.cb = tick;
	uloop_timeout_set(&timer, RECSTAGE_STEP_MS / (budget_override_ms ? 10 : 1));
}

/* a step started; srv: the modem as it was */
void recstage_started(const char *id, int level, json_object *srv)
{
	json_object *mm = json_object_object_get(srv, "modemmanager"), *sess = json_object_object_get(srv, "session");

	if (level < MM_REC_SESSION || frozen(id))
		return;
	begin(id, mm_recstage_new(mm_recovery_level_name(level), now_mono_ms(), level >= MM_REC_SOFT_RESET ? jstr(mm, "object") : NULL,
				  json_object_get_int64(json_object_object_get(sess, "since"))));
}

void recstage_finished(const char *id)
{
	json_object *st = looks ? json_object_object_get(looks, id) : NULL;

	if (running(st))
		mm_recstage_settled(st);
}

/* back on USB: part of the step that runs or has just run, or a return of its own */
void recstage_returned(const char *id)
{
	json_object *st = looks ? json_object_object_get(looks, id) : NULL;

	if (frozen(id) || (running(st) && strcmp(jstr(st, "kind"), "return")))
		return;
	st = mm_recstage_new("return", now_mono_ms(), NULL, 0);
	mm_recstage_settled(st);
	begin(id, st);
}

/* recovery.check of the device (new object), or NULL */
json_object *recstage_view(const char *id)
{
	json_object *st = looks ? json_object_object_get(looks, id) : NULL;

	return st && !frozen(id) ? mm_recstage_view(st, now_mono_ms()) : NULL;
}

void recstage_stop(void)
{
	uloop_timeout_cancel(&timer);
	json_object_put(looks);
	looks = NULL;
}
