// SPDX-License-Identifier: GPL-3.0-only
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chanhist.h"

static const char *jstr(json_object *o, const char *k)
{
	json_object *v;

	return o && json_object_object_get_ex(o, k, &v) && json_object_is_type(v, json_type_string)
		? json_object_get_string(v) : NULL;
}

static long long jll(json_object *o, const char *k)
{
	json_object *v;

	return o && json_object_object_get_ex(o, k, &v) ? json_object_get_int64(v) : 0;
}

static bool jbool(json_object *o, const char *k)
{
	json_object *v;

	return o && json_object_object_get_ex(o, k, &v) && json_object_get_boolean(v);
}

static json_object *ensure_arr(json_object *o, const char *k)
{
	json_object *a = NULL;

	if (!json_object_object_get_ex(o, k, &a) || !json_object_is_type(a, json_type_array)) {
		a = json_object_new_array();
		json_object_object_add(o, k, a);
	}
	return a;
}

static json_object *ensure_obj(json_object *o, const char *k)
{
	json_object *c = NULL;

	if (!json_object_object_get_ex(o, k, &c) || !json_object_is_type(c, json_type_object)) {
		c = json_object_new_object();
		json_object_object_add(o, k, c);
	}
	return c;
}

static void set_str(json_object *o, const char *k, const char *v)
{
	if (v && *v)
		json_object_object_add(o, k, json_object_new_string(v));
}

static long long overlap_s(long long a0, long long a1, long long b0, long long b1)
{
	long long s = a0 > b0 ? a0 : b0;
	long long e = a1 < b1 ? a1 : b1;

	return e > s ? e - s : 0;
}

/* What this run of the service recorded is tagged with its number: a clock set later (NTP, no RTC) moves it alone. */
static void run_tag(json_object *book, json_object *o, const char *k)
{
	json_object_object_add(o, k, json_object_new_int64(jll(json_object_object_get(book, "state"), "run")));
}

static bool of_run(json_object *book, json_object *o, const char *k)
{
	long long run = jll(json_object_object_get(book, "state"), "run");

	return run > 0 && jll(o, k) == run;
}

static void event_add(json_object *book, json_object *events, json_object *e)
{
	run_tag(book, e, "run");
	json_object_array_add(events, e);
}

static json_object *service_gap(long long from, long long to)
{
	json_object *e = json_object_new_object();

	json_object_object_add(e, "kind", json_object_new_string("service"));
	json_object_object_add(e, "t", json_object_new_int64(from));
	json_object_object_add(e, "end", json_object_new_int64(to));
	json_object_object_add(e, "duration_s", json_object_new_int64(to - from));
	return e;
}

static void close_event(json_object *e, long long end_s, bool recovered)
{
	long long t = jll(e, "t"), end = end_s >= t ? end_s : t;

	json_object_object_add(e, "end", json_object_new_int64(end));
	json_object_object_add(e, "duration_s", json_object_new_int64(end - t));
	json_object_object_add(e, "recovered", json_object_new_boolean(recovered));
}

/* Find the most recent open (no "end" field) event matching kind (and optional dev/action). */
static json_object *find_open_event(json_object *events, const char *kind, const char *dev, const char *action)
{
	size_t n = json_object_array_length(events);

	for (size_t i = n; i > 0; i--) {
		json_object *e = json_object_array_get_idx(events, i - 1);
		const char *ek = jstr(e, "kind");

		if (!ek || strcmp(ek, kind))
			continue;
		if (jll(e, "end") > 0)
			continue;
		if (dev) {
			const char *ed = jstr(e, "dev");
			if (!ed || strcmp(ed, dev))
				continue;
		}
		if (action) {
			const char *ea = jstr(e, "action");
			if (!ea || strcmp(ea, action))
				continue;
		}
		return e;
	}
	return NULL;
}

/* Close all open channel/outage/backup intervals at cut_s (used when a service-offline gap is detected). */
static void close_open_at(json_object *book, long long cut_s)
{
	json_object *events = ensure_arr(book, "events");
	json_object *backup = ensure_arr(book, "backup");
	json_object *st = ensure_obj(book, "state");
	json_object *chans = ensure_obj(book, "channels");
	size_t n = json_object_array_length(events);

	for (size_t i = 0; i < n; i++) {
		json_object *e = json_object_array_get_idx(events, i);
		const char *k = jstr(e, "kind");
		long long t = jll(e, "t");

		if (!k || jll(e, "end") > 0)
			continue;
		if (!strcmp(k, "channel") || !strcmp(k, "outage")) {
			long long end = cut_s >= t ? cut_s : t;

			json_object_object_add(e, "end", json_object_new_int64(end));
			json_object_object_add(e, "duration_s", json_object_new_int64(end - t));
		}
	}
	n = json_object_array_length(backup);
	for (size_t i = 0; i < n; i++) {
		json_object *b = json_object_array_get_idx(backup, i);
		long long t = jll(b, "t");

		if (jll(b, "end") <= 0)
			json_object_object_add(b, "end", json_object_new_int64(cut_s >= t ? cut_s : t));
	}
	json_object_object_add(st, "all_down", json_object_new_boolean(false));
	json_object_object_add(st, "on_backup", json_object_new_boolean(false));
	json_object_object_foreach(chans, dev, c) {
		(void)dev;
		if (!jstr(c, "state"))
			continue;
		/* it was being checked until the service stopped: its own mark on flash may be older */
		if (jll(c, "last_seen") < cut_s)
			json_object_object_add(c, "last_seen", json_object_new_int64(cut_s));
		json_object_object_del(c, "state");
	}
}

void mm_chanhist_init(json_object *book, long long now_s)
{
	json_object *events, *st;
	long long last_seen, started;

	if (!book || now_s <= 0)
		return;
	json_object_object_add(book, "version", json_object_new_int(1));
	events = ensure_arr(book, "events");
	ensure_arr(book, "backup");
	ensure_obj(book, "channels");
	st = ensure_obj(book, "state");

	last_seen = jll(book, "last_seen");
	json_object_object_add(st, "run", json_object_new_int64(jll(st, "run") + 1));
	json_object_object_add(st, "run_start", json_object_new_int64(now_s));
	json_object_object_add(st, "prev_seen", json_object_new_int64(last_seen));
	json_object_object_del(st, "clock_ms");		/* the monotonic clock of another boot */

	started = jll(book, "started_at");
	if (started <= 0) {
		json_object_object_add(book, "started_at", json_object_new_int64(now_s));
		run_tag(book, book, "started_run");
	}
	if (last_seen > 0) {
		/* Always close open outage/channel/backup intervals at last_seen on restart, also when the clock is behind it
		 * (a boot before NTP) */
		close_open_at(book, last_seen);
		if (now_s - last_seen >= MM_CHANHIST_GAP_MIN_S)
			event_add(book, events, service_gap(last_seen, now_s));
	}
	json_object_object_add(book, "last_seen", json_object_new_int64(now_s));
}

static void shift(json_object *o, const char *k, long long by)
{
	if (jll(o, k) > 0)
		json_object_object_add(o, k, json_object_new_int64(jll(o, k) + by));
}

/*
 * A router without an RTC boots with the time of its last write and gets the right one from NTP minutes later: an
 * outage open over that step lasted the whole time the router was off. The wall clock is held against the monotonic
 * one; on a step everything this run recorded moves with it and the time before the run becomes the service gap.
 */
bool mm_chanhist_clock(json_object *book, long long now_s, long long mono_ms)
{
	json_object *st, *v, *events, *kept, *backup, *chans;
	long long off = now_s * 1000 - mono_ms, was, by, prev, start;
	size_t n;

	if (!book || now_s <= 0)
		return false;
	st = ensure_obj(book, "state");
	if (!json_object_object_get_ex(st, "clock_ms", &v)) {
		json_object_object_add(st, "clock_ms", json_object_new_int64(off));
		return false;
	}
	was = json_object_get_int64(v);
	if (off == was)
		return false;
	json_object_object_add(st, "clock_ms", json_object_new_int64(off));
	by = (off - was) / 1000;
	if (by < MM_CHANHIST_STEP_S && by > -MM_CHANHIST_STEP_S)
		return false;	/* the second's fraction, a slow correction */

	shift(st, "run_start", by);
	start = jll(st, "run_start");
	prev = jll(st, "prev_seen");
	events = ensure_arr(book, "events");
	kept = json_object_new_array();
	n = json_object_array_length(events);
	for (size_t i = 0; i < n; i++)
		if (!of_run(book, json_object_array_get_idx(events, i), "run"))
			json_object_array_add(kept, json_object_get(json_object_array_get_idx(events, i)));
	if (prev > 0 && start - prev >= MM_CHANHIST_GAP_MIN_S)
		event_add(book, kept, service_gap(prev, start));
	for (size_t i = 0; i < n; i++) {
		json_object *e = json_object_array_get_idx(events, i);
		const char *k = jstr(e, "kind");

		if (!of_run(book, e, "run") || (k && !strcmp(k, "service")))
			continue;	/* this run's gap was written anew above */
		shift(e, "t", by);
		shift(e, "end", by);
		json_object_array_add(kept, json_object_get(e));
	}
	json_object_object_add(book, "events", kept);
	backup = ensure_arr(book, "backup");
	n = json_object_array_length(backup);
	for (size_t i = 0; i < n; i++) {
		json_object *b = json_object_array_get_idx(backup, i);

		if (of_run(book, b, "run")) {
			shift(b, "t", by);
			shift(b, "end", by);
		}
	}
	chans = ensure_obj(book, "channels");
	json_object_object_foreach(chans, dev, c) {
		(void)dev;
		if (of_run(book, c, "first_run"))
			shift(c, "first_seen", by);
		if (of_run(book, c, "seen_run"))
			shift(c, "last_seen", by);
	}
	if (of_run(book, st, "wlmode_run"))
		shift(st, "wlmode_since", by);
	if (of_run(book, book, "started_run"))
		shift(book, "started_at", by);
	json_object_object_add(book, "last_seen", json_object_new_int64(now_s));
	return true;
}

void mm_chanhist_stop(json_object *book, long long now_s)
{
	if (!book || now_s <= 0)
		return;
	json_object_object_add(book, "last_seen", json_object_new_int64(now_s));
	mm_chanhist_prune(book, now_s, MM_CHANHIST_MAX_BYTES);
}

bool mm_chanhist_touch(json_object *book, long long now_s)
{
	json_object *chans, *events;
	bool changed = false;

	if (!book || now_s <= 0)
		return false;
	json_object_object_add(book, "last_seen", json_object_new_int64(now_s));
	/* a channel no longer checked (its modem taken out) ends where it was last seen: it stayed «up» or «down» for good */
	chans = ensure_obj(book, "channels");
	events = ensure_arr(book, "events");
	json_object_object_foreach(chans, dev, c) {
		json_object *open;

		if (!jstr(c, "state") || now_s - jll(c, "last_seen") <= MM_CHANHIST_GONE_S)
			continue;
		if ((open = find_open_event(events, "channel", dev, NULL)))
			close_event(open, jll(c, "last_seen"), false);
		json_object_object_del(c, "state");
		changed = true;
	}
	return changed;
}

bool mm_chanhist_forget(json_object *book, const char *id)
{
	json_object *chans, *events;
	bool changed = false;

	if (!book || !id || !*id)
		return false;
	chans = ensure_obj(book, "channels");
	events = ensure_arr(book, "events");
	for (size_t i = 0; i < json_object_array_length(events);) {
		json_object *e = json_object_array_get_idx(events, i), *c = NULL;
		const char *k = jstr(e, "kind"), *eid = jstr(e, "id"), *dev = jstr(e, "dev");

		if (dev)
			json_object_object_get_ex(chans, dev, &c);
		/* a drop noted as the modem went has no id: the channel's own says whose it was */
		if (!eid)
			eid = jstr(c, "id");
		if (k && (!strcmp(k, "channel") || !strcmp(k, "recovery")) && eid && !strcmp(eid, id)) {
			json_object_array_del_idx(events, i, 1);
			changed = true;
		} else {
			i++;
		}
	}
	json_object_object_foreach(chans, name, c) {
		if (jstr(c, "id") && !strcmp(jstr(c, "id"), id)) {
			json_object_object_del(chans, name);
			changed = true;
		}
	}
	return changed;
}

/* A channel's name as the journal knows it: its own, or, when that is only the network device, what its newest event with a
 * real name called it (the owner's r69 bench, 2026-12-22: a phone taken off was «usb1» in its history). NULL: none known */
static const char *known_name(json_object *book, json_object *c, const char *dev)
{
	json_object *events = json_object_object_get(book, "events");
	const char *n = jstr(c, "name");

	if (n && *n && strcmp(n, dev))
		return n;
	for (size_t i = json_object_is_type(events, json_type_array) ? json_object_array_length(events) : 0; i > 0; i--) {
		json_object *e = json_object_array_get_idx(events, i - 1);

		if (!jstr(e, "dev") || strcmp(jstr(e, "dev"), dev))
			continue;
		if (jstr(e, "id") && jstr(c, "id") && strcmp(jstr(e, "id"), jstr(c, "id")))
			continue;	/* another modem had the device then */
		n = jstr(e, "name");
		if (n && *n && strcmp(n, dev))
			return n;
	}
	return NULL;
}

bool mm_chanhist_channel(json_object *book, long long now_s, const char *dev, const char *id,
			 const char *name, const char *state, const char *reason, const char *detail)
{
	json_object *chans, *c, *events, *open;
	const char *prev_state, *label;
	char kept[128];
	bool renamed;

	if (!book || !dev || !*dev || !state || !*state || now_s <= 0)
		return false;
	if (strcmp(state, "ok") && strcmp(state, "limited") && strcmp(state, "down"))
		return false;
	chans = ensure_obj(book, "channels");
	events = ensure_arr(book, "events");
	c = ensure_obj(chans, dev);

	/* no name but the device's: the one known stays, unless another modem has the device now */
	label = name && *name && strcmp(name, dev) ? name : NULL;
	if (!label && !(id && *id && jstr(c, "id") && strcmp(id, jstr(c, "id"))))
		label = known_name(book, c, dev);
	snprintf(kept, sizeof(kept), "%s", label ? label : dev);	/* set_str below frees what label points to */
	label = kept;
	renamed = !jstr(c, "name") || strcmp(jstr(c, "name"), label);
	if (renamed)
		set_str(c, "name", label);
	if (id && *id) {
		const char *old = jstr(c, "id");

		/* another modem on this device: the drops noted without an id stay the last one's (an outside audit, 2026-12-23) */
		for (size_t i = 0; old && strcmp(old, id) && i < json_object_array_length(events); i++) {
			json_object *e = json_object_array_get_idx(events, i);

			if (!jstr(e, "id") && jstr(e, "kind") && !strcmp(jstr(e, "kind"), "channel") && jstr(e, "dev") && !strcmp(jstr(e, "dev"), dev))
				set_str(e, "id", old);
		}
		/* the same name and state: a change to be saved all the same (an outside audit, 2026-12-24) */
		if (!old || strcmp(old, id))
			renamed = true;
		set_str(c, "id", id);
	}
	if (jll(c, "first_seen") <= 0) {
		json_object_object_add(c, "first_seen", json_object_new_int64(now_s));
		run_tag(book, c, "first_run");
	}
	json_object_object_add(c, "last_seen", json_object_new_int64(now_s));
	run_tag(book, c, "seen_run");
	json_object_object_add(book, "last_seen", json_object_new_int64(now_s));

	prev_state = jstr(c, "state");
	if (prev_state && !strcmp(prev_state, state))
		return renamed;	/* deduplicate identical consecutive state */

	json_object_object_add(c, "state", json_object_new_string(state));
	open = find_open_event(events, "channel", dev, NULL);

	if (!strcmp(state, "ok")) {
		if (open) {
			close_event(open, now_s, true);
			set_str(open, "name", label);
		}
		return true;
	}

	/* Transitioning into "down" or "limited": close any different open episode first */
	if (open) {
		const char *os = jstr(open, "state");
		if (os && !strcmp(os, state))
			return true;	/* already open in this state */
		close_event(open, now_s, false);
	}

	json_object *e = json_object_new_object();
	json_object_object_add(e, "kind", json_object_new_string("channel"));
	json_object_object_add(e, "t", json_object_new_int64(now_s));
	json_object_object_add(e, "dev", json_object_new_string(dev));
	if (id && *id)
		json_object_object_add(e, "id", json_object_new_string(id));
	json_object_object_add(e, "name", json_object_new_string(label));
	json_object_object_add(e, "state", json_object_new_string(state));
	set_str(e, "reason", reason);
	set_str(e, "detail", detail);
	json_object_object_add(e, "recovered", json_object_new_boolean(false));
	event_add(book, events, e);
	return true;
}

bool mm_chanhist_outage(json_object *book, long long now_s, bool all_down,
			const char *last_dev, const char *last_name,
			const char *rec_dev, const char *rec_name)
{
	json_object *st, *events, *open;
	bool was_down;

	if (!book || now_s <= 0)
		return false;
	st = ensure_obj(book, "state");
	events = ensure_arr(book, "events");
	json_object_object_add(book, "last_seen", json_object_new_int64(now_s));

	was_down = jbool(st, "all_down");
	if (was_down == all_down)
		return false;	/* deduplicate */

	json_object_object_add(st, "all_down", json_object_new_boolean(all_down));
	open = find_open_event(events, "outage", NULL, NULL);

	if (all_down) {
		if (open)
			return false;
		json_object *e = json_object_new_object();
		json_object_object_add(e, "kind", json_object_new_string("outage"));
		json_object_object_add(e, "t", json_object_new_int64(now_s));
		set_str(e, "last_dev", last_dev);
		set_str(e, "last_name", (last_name && *last_name) ? last_name : last_dev);
		json_object_object_add(e, "recovered", json_object_new_boolean(false));
		event_add(book, events, e);
	} else if (open) {
		close_event(open, now_s, true);
		set_str(open, "recovered_dev", rec_dev);
		set_str(open, "recovered_name", (rec_name && *rec_name) ? rec_name : rec_dev);
	}
	return true;
}

bool mm_chanhist_switch(json_object *book, long long now_s,
			const char *from_dev, const char *from_name,
			const char *to_dev, const char *to_name,
			const char *reason, const char *detail)
{
	json_object *st, *events;
	size_t n;

	if (!book || !from_dev || !to_dev || !*from_dev || !*to_dev || !strcmp(from_dev, to_dev) || now_s <= 0)
		return false;
	st = ensure_obj(book, "state");
	events = ensure_arr(book, "events");
	json_object_object_add(book, "last_seen", json_object_new_int64(now_s));

	/* Deduplicate identical switch (e.g. IPv4 + IPv6 or repeat turn with same target) */
	n = json_object_array_length(events);
	for (size_t i = n; i > 0; i--) {
		json_object *e = json_object_array_get_idx(events, i - 1);
		const char *k = jstr(e, "kind");

		if (!k || strcmp(k, "switch"))
			continue;
		const char *ef = jstr(e, "from_dev"), *et = jstr(e, "to_dev"), *er = jstr(e, "reason");
		long long etime = jll(e, "t");

		if (ef && et && !strcmp(ef, from_dev) && !strcmp(et, to_dev) &&
		    ((!er && !reason) || (er && reason && !strcmp(er, reason))) &&
		    now_s - etime <= 60)
			return false;
		break;
	}

	json_object *e = json_object_new_object();
	json_object_object_add(e, "kind", json_object_new_string("switch"));
	json_object_object_add(e, "t", json_object_new_int64(now_s));
	json_object_object_add(e, "from_dev", json_object_new_string(from_dev));
	json_object_object_add(e, "from_name", json_object_new_string((from_name && *from_name) ? from_name : from_dev));
	json_object_object_add(e, "to_dev", json_object_new_string(to_dev));
	json_object_object_add(e, "to_name", json_object_new_string((to_name && *to_name) ? to_name : to_dev));
	json_object_object_add(e, "reason", json_object_new_string((reason && *reason) ? reason : "no_answer"));
	set_str(e, "detail", detail);
	event_add(book, events, e);

	set_str(st, "primary_dev", to_dev);
	set_str(st, "primary_name", (to_name && *to_name) ? to_name : to_dev);
	return true;
}

bool mm_chanhist_recovery(json_object *book, long long now_s, const char *id, const char *name, const char *level,
			  const char *state, const char *at, int internet_s)
{
	json_object *e;

	if (!book || !id || !*id || !level || !state || now_s <= 0)
		return false;
	e = json_object_new_object();
	json_object_object_add(e, "kind", json_object_new_string("recovery"));
	json_object_object_add(e, "t", json_object_new_int64(now_s));
	json_object_object_add(e, "id", json_object_new_string(id));
	/* the pages put it under its channel */
	json_object_object_foreach(ensure_obj(book, "channels"), dev, c) {
		if (jstr(c, "id") && !strcmp(jstr(c, "id"), id)) {
			json_object_object_add(e, "dev", json_object_new_string(dev));
			break;
		}
	}
	set_str(e, "name", name);
	json_object_object_add(e, "level", json_object_new_string(level));
	json_object_object_add(e, "state", json_object_new_string(state));
	if (strcmp(state, "ok"))
		set_str(e, "at", at);
	if (internet_s >= 0)
		json_object_object_add(e, "internet_s", json_object_new_int(internet_s));
	event_add(book, ensure_arr(book, "events"), e);
	return true;
}

/* {level, runs, ok, internet_s: the mean of those that helped} of one more step */
static void recovery_count(json_object *rows, json_object *e)
{
	const char *level = jstr(e, "level"), *state = jstr(e, "state");
	json_object *row = NULL;
	bool ok = state && !strcmp(state, "ok");
	long long good;

	if (!level || !state || !strcmp(state, "unused"))	/* a modem nobody connects is no failure and no success */
		return;
	for (size_t i = 0; i < json_object_array_length(rows) && !row; i++)
		if (!strcmp(jstr(json_object_array_get_idx(rows, i), "level"), level))
			row = json_object_array_get_idx(rows, i);
	if (!row) {
		row = json_object_new_object();
		json_object_object_add(row, "level", json_object_new_string(level));
		json_object_array_add(rows, row);
	}
	json_object_object_add(row, "runs", json_object_new_int64(jll(row, "runs") + 1));
	good = jll(row, "ok");
	if (ok)
		json_object_object_add(row, "internet_s", json_object_new_int64((jll(row, "internet_s") * good + jll(e, "internet_s") + (good + 1) / 2) / (good + 1)));
	json_object_object_add(row, "ok", json_object_new_int64(good + ok));
}

bool mm_chanhist_backup(json_object *book, long long now_s, bool on_backup)
{
	json_object *st, *backup;
	bool was;
	size_t n;

	if (!book || now_s <= 0)
		return false;
	st = ensure_obj(book, "state");
	backup = ensure_arr(book, "backup");
	was = jbool(st, "on_backup");
	if (was == on_backup)
		return false;
	json_object_object_add(st, "on_backup", json_object_new_boolean(on_backup));
	n = json_object_array_length(backup);
	if (on_backup) {
		if (n > 0 && jll(json_object_array_get_idx(backup, n - 1), "end") <= 0)
			return false;
		json_object *b = json_object_new_object();
		json_object_object_add(b, "t", json_object_new_int64(now_s));
		event_add(book, backup, b);
	} else if (n > 0) {
		json_object *b = json_object_array_get_idx(backup, n - 1);
		if (jll(b, "end") <= 0) {
			long long t = jll(b, "t");
			json_object_object_add(b, "end", json_object_new_int64(now_s >= t ? now_s : t));
		}
	}
	return true;
}

bool mm_chanhist_wlmode(json_object *book, long long now_s, bool on,
			const char *reason, const char *signals, const char *server)
{
	json_object *st, *events, *open;
	bool was;

	if (!book || now_s <= 0)
		return false;
	st = ensure_obj(book, "state");
	events = ensure_arr(book, "events");
	json_object_object_add(book, "last_seen", json_object_new_int64(now_s));

	was = jbool(st, "wlmode_on");
	if (was == on)
		return false;	/* deduplicate */

	json_object_object_add(st, "wlmode_on", json_object_new_boolean(on));
	open = find_open_event(events, "wlmode", NULL, "on");

	if (on) {
		json_object_object_add(st, "wlmode_since", json_object_new_int64(now_s));
		run_tag(book, st, "wlmode_run");
		json_object *e = json_object_new_object();
		json_object_object_add(e, "kind", json_object_new_string("wlmode"));
		json_object_object_add(e, "action", json_object_new_string("on"));
		json_object_object_add(e, "t", json_object_new_int64(now_s));
		set_str(e, "reason", (reason && *reason) ? reason : "auto_limited");
		set_str(e, "signals", signals);
		set_str(e, "server", server);
		event_add(book, events, e);
	} else {
		long long since = jll(st, "wlmode_since");
		long long dur = (since > 0 && now_s >= since) ? (now_s - since) : 0;

		if (open) {
			long long t = jll(open, "t");
			dur = now_s >= t ? now_s - t : dur;
			json_object_object_add(open, "end", json_object_new_int64(now_s));
			json_object_object_add(open, "duration_s", json_object_new_int64(dur));
		}
		json_object_object_add(st, "wlmode_since", json_object_new_int64(0));
		json_object *e = json_object_new_object();
		json_object_object_add(e, "kind", json_object_new_string("wlmode"));
		json_object_object_add(e, "action", json_object_new_string("off"));
		json_object_object_add(e, "t", json_object_new_int64(now_s));
		json_object_object_add(e, "duration_s", json_object_new_int64(dur));
		set_str(e, "reason", (reason && *reason) ? reason : "carrier_ok");
		set_str(e, "signals", signals);
		set_str(e, "server", server);
		event_add(book, events, e);
	}
	return true;
}

/* an interval that has not ended */
static bool event_open(json_object *e)
{
	const char *k = jstr(e, "kind"), *a = jstr(e, "action");

	return k && jll(e, "end") <= 0 && (!strcmp(k, "channel") || !strcmp(k, "outage") || (!strcmp(k, "wlmode") && a && !strcmp(a, "on")));
}

/* the n oldest events, the closed ones first */
static void drop_oldest(json_object *events, size_t n)
{
	size_t i = 0;

	while (n && i < json_object_array_length(events)) {
		if (event_open(json_object_array_get_idx(events, i))) {
			i++;
			continue;
		}
		json_object_array_del_idx(events, i, 1);
		n--;
	}
	if (n)
		json_object_array_del_idx(events, 0, n < json_object_array_length(events) ? n : json_object_array_length(events));
}

void mm_chanhist_prune(json_object *book, long long now_s, size_t max_bytes)
{
	json_object *events, *backup;
	long long cutoff;

	if (!book || now_s <= 0)
		return;
	cutoff = now_s - MM_CHANHIST_KEEP_S;
	events = ensure_arr(book, "events");
	backup = ensure_arr(book, "backup");

	/* expired events; one still open stays and does not keep the closed ones after it (audit of r70) */
	for (size_t i = 0; i < json_object_array_length(events);) {
		json_object *e = json_object_array_get_idx(events, i);
		long long end = jll(e, "end");

		if (event_open(e) || (end > 0 ? end : jll(e, "t")) >= cutoff)
			i++;
		else
			json_object_array_del_idx(events, i, 1);
	}
	while (json_object_array_length(backup) > 0) {
		json_object *b = json_object_array_get_idx(backup, 0);
		long long end = jll(b, "end");

		if (end <= 0 || end >= cutoff)
			break;
		json_object_array_del_idx(backup, 0, 1);
	}
	if (json_object_array_length(events) > MM_CHANHIST_MAX_EVENTS)
		drop_oldest(events, json_object_array_length(events) - MM_CHANHIST_MAX_EVENTS);
	while (json_object_array_length(backup) > MM_CHANHIST_MAX_EVENTS)
		json_object_array_del_idx(backup, 0, 1);

	/* a channel not seen for the whole time kept (its modem gone) */
	json_object_object_foreach(ensure_obj(book, "channels"), dev, c) {
		if (!jstr(c, "state") && jll(c, "last_seen") > 0 && jll(c, "last_seen") < cutoff)
			json_object_object_del(json_object_object_get(book, "channels"), dev);
	}

	/* Enforce byte budget (default ~1 MB) */
	if (max_bytes > 0) {
		for (int guard = 0; guard < 64; guard++) {
			const char *s = json_object_to_json_string_ext(book, JSON_C_TO_STRING_PLAIN);
			size_t len = s ? strlen(s) : 0;

			if (len <= max_bytes)
				break;
			size_t ne = json_object_array_length(events);
			size_t nb = json_object_array_length(backup);

			if (ne == 0 && nb == 0)
				break;
			if (ne > 0) {
				size_t drop = ne / 10;
				if (drop < 1)
					drop = 1;
				drop_oldest(events, drop);
			}
			if (nb > 0 && nb >= ne) {
				size_t drop = nb / 10;
				if (drop < 1)
					drop = 1;
				json_object_array_del_idx(backup, 0, drop);
			}
		}
	}
}

static long long period_span_s(const char *period, const char **canon)
{
	if (period && (!strcmp(period, "week") || !strcmp(period, "7d"))) {
		*canon = "week";
		return 7LL * 86400;
	}
	if (period && (!strcmp(period, "month") || !strcmp(period, "30d"))) {
		*canon = "month";
		return 30LL * 86400;
	}
	*canon = "day";
	return 86400LL;
}

static bool matches_filter(json_object *e, const char *filter)
{
	const char *k = jstr(e, "kind");

	if (!k)
		return false;
	if (!filter || !*filter || !strcmp(filter, "all"))
		return true;
	if (!strcmp(filter, "wl")) {
		if (!strcmp(k, "wlmode") || !strcmp(k, "outage"))
			return true;
		if (!strcmp(k, "channel")) {
			const char *s = jstr(e, "state");
			return s && (!strcmp(s, "limited") || !strcmp(s, "down"));
		}
		if (!strcmp(k, "switch")) {
			const char *r = jstr(e, "reason");
			return r && !strcmp(r, "limited");
		}
		return false;
	}
	return true;
}

json_object *mm_chanhist_view(json_object *book, const char *period, const char *filter,
			      int limit, long long now_s)
{
	const char *canon = "day", *flt = (filter && !strcmp(filter, "wl")) ? "wl" : "all";
	long long span = period_span_s(period, &canon);
	long long win_start = now_s > span ? now_s - span : 0;
	json_object *out = json_object_new_object();
	json_object *summary = json_object_new_object();
	json_object *ch_arr = json_object_new_array();
	json_object *ev_out = json_object_new_array();
	json_object *events = book ? json_object_object_get(book, "events") : NULL;
	json_object *backup = book ? json_object_object_get(book, "backup") : NULL;
	json_object *chans = book ? json_object_object_get(book, "channels") : NULL;
	long long started_at = book ? jll(book, "started_at") : 0;
	long long no_net_s = 0, no_net_cnt = 0, wl_s = 0, wl_cnt = 0, backup_s = 0, svc_down_s = 0;
	long long obs_start, observed_s, no_net_max = 0, svc_cnt = 0, sw_cnt = 0;
	json_object *recs = json_object_new_array();
	int total_matched = 0;

	if (limit <= 0)
		limit = 100;
	if (limit > 500)
		limit = 500;

	/* First pass: compute service_down_s, outage, wlmode summary over [win_start, now_s] */
	if (events && json_object_is_type(events, json_type_array)) {
		size_t n = json_object_array_length(events);

		for (size_t i = 0; i < n; i++) {
			json_object *e = json_object_array_get_idx(events, i);
			const char *k = jstr(e, "kind");
			long long t = jll(e, "t");
			long long end = jll(e, "end");

			if (!k)
				continue;
			if (!strcmp(k, "service")) {
				long long ov = overlap_s(t, end > 0 ? end : now_s, win_start, now_s);
				svc_down_s += ov;
				svc_cnt += ov > 0;
			} else if (!strcmp(k, "switch") || !strcmp(k, "recovery")) {
				if (t < win_start || t > now_s)
					continue;
				if (*k == 's')
					sw_cnt++;
				else
					recovery_count(recs, e);
			} else if (!strcmp(k, "outage")) {
				long long e1 = end > 0 ? end : now_s;
				long long ov = overlap_s(t, e1, win_start, now_s);
				if (ov > 0 || (t >= win_start && t <= now_s)) {
					no_net_s += ov;
					if (ov > no_net_max)
						no_net_max = ov;
					no_net_cnt++;
				}
			} else if (!strcmp(k, "wlmode")) {
				const char *act = jstr(e, "action");
				if (act && !strcmp(act, "on")) {
					long long e1 = end > 0 ? end : now_s;
					long long ov = overlap_s(t, e1, win_start, now_s);
					if (ov > 0 || (t >= win_start && t <= now_s)) {
						wl_s += ov;
						wl_cnt++;
					}
				}
			}
		}
	}

	/* Backup duration */
	if (backup && json_object_is_type(backup, json_type_array)) {
		size_t n = json_object_array_length(backup);

		for (size_t i = 0; i < n; i++) {
			json_object *b = json_object_array_get_idx(backup, i);
			long long t = jll(b, "t");
			long long end = jll(b, "end");

			backup_s += overlap_s(t, end > 0 ? end : now_s, win_start, now_s);
		}
	}

	obs_start = (started_at > 0 && started_at > win_start) ? started_at : win_start;
	observed_s = now_s > obs_start ? now_s - obs_start : 0;
	if (observed_s > svc_down_s)
		observed_s -= svc_down_s;
	else
		observed_s = 0;

	/* Per-channel stats */
	if (chans && json_object_is_type(chans, json_type_object)) {
		json_object_object_foreach(chans, dev, c) {
			long long ch_first = jll(c, "first_seen");
			long long ch_start = (ch_first > 0 && ch_first > win_start) ? ch_first : win_start;
			long long ch_seen = jll(c, "last_seen");
			/* a channel no longer checked counts up to where it was last seen */
			long long ch_end = ch_seen <= 0 || (jstr(c, "state") && now_s - ch_seen <= MM_CHANHIST_GONE_S) ? now_s : ch_seen;
			long long ch_svc = 0, ch_down = 0, ch_max = 0, ch_drops = 0, ch_obs, ch_up;
			double pct = 100.0;

			if (ch_end < win_start)
				continue;

			if (events && json_object_is_type(events, json_type_array)) {
				size_t n = json_object_array_length(events);

				for (size_t i = 0; i < n; i++) {
					json_object *e = json_object_array_get_idx(events, i);
					const char *k = jstr(e, "kind");
					long long t = jll(e, "t");
					long long end = jll(e, "end");
					long long e1 = end > 0 ? end : now_s;

					if (!k)
						continue;
					if (!strcmp(k, "service")) {
						ch_svc += overlap_s(t, e1, ch_start, ch_end);
					} else if (!strcmp(k, "channel")) {
						const char *ed = jstr(e, "dev");
						const char *es = jstr(e, "state");

						if (ed && !strcmp(ed, dev) && es && !strcmp(es, "down")) {
							long long ov = overlap_s(t, e1, ch_start, ch_end);
							if (ov > 0 || (t >= ch_start && t <= ch_end)) {
								ch_down += ov;
								if (ov > ch_max)
									ch_max = ov;
								ch_drops++;
							}
						}
					}
				}
			}
			ch_obs = ch_end > ch_start ? ch_end - ch_start : 0;
			if (ch_obs > ch_svc)
				ch_obs -= ch_svc;
			else
				ch_obs = 0;
			ch_up = ch_obs > ch_down ? ch_obs - ch_down : 0;
			if (ch_obs > 0)
				pct = (double)((ch_up * 1000LL + ch_obs / 2) / ch_obs) / 10.0;

			json_object *row = json_object_new_object();
			json_object_object_add(row, "dev", json_object_new_string(dev));
			if (jstr(c, "id"))
				json_object_object_add(row, "id", json_object_new_string(jstr(c, "id")));
			json_object_object_add(row, "name", json_object_new_string(known_name(book, c, dev) ? known_name(book, c, dev) : dev));
			json_object_object_add(row, "up_s", json_object_new_int64(ch_up));
			json_object_object_add(row, "observed_s", json_object_new_int64(ch_obs));
			json_object_object_add(row, "up_pct", json_object_new_double(pct));
			json_object_object_add(row, "drops", json_object_new_int64(ch_drops));
			json_object_object_add(row, "down_s", json_object_new_int64(ch_down));
			json_object_object_add(row, "longest_s", json_object_new_int64(ch_max));
			json_object_array_add(ch_arr, row);
		}
	}

	/* Collect matching events newest-first */
	if (events && json_object_is_type(events, json_type_array)) {
		size_t n = json_object_array_length(events);

		for (size_t i = n; i > 0; i--) {
			json_object *e = json_object_array_get_idx(events, i - 1);
			const char *k = jstr(e, "kind");
			long long t = jll(e, "t");
			long long end = jll(e, "end");
			bool is_interval = k && (!strcmp(k, "channel") || !strcmp(k, "outage") || !strcmp(k, "service") ||
						 (!strcmp(k, "wlmode") && jstr(e, "action") && !strcmp(jstr(e, "action"), "on")));
			long long e1 = end > 0 ? end : (is_interval ? now_s : t);

			if (!matches_filter(e, flt))
				continue;
			/* Include if event started in window or overlaps window */
			if (e1 < win_start || t > now_s)
				continue;
			total_matched++;
			if ((int)json_object_array_length(ev_out) >= limit)
				continue;

			json_object *cp = json_tokener_parse(json_object_to_json_string_ext(e, JSON_C_TO_STRING_PLAIN));
			if (!cp)
				continue;
			json_object_object_del(cp, "run");
			if (is_interval && end <= 0) {
				long long dur = now_s >= t ? now_s - t : 0;

				json_object_object_add(cp, "duration_s", json_object_new_int64(dur));
				json_object_object_add(cp, "ongoing", json_object_new_boolean(true));
			}
			json_object_array_add(ev_out, cp);
		}
	}

	json_object_object_add(summary, "observed_s", json_object_new_int64(observed_s));
	json_object_object_add(summary, "no_internet_s", json_object_new_int64(no_net_s));
	json_object_object_add(summary, "no_internet_count", json_object_new_int64(no_net_cnt));
	json_object_object_add(summary, "wlmode_s", json_object_new_int64(wl_s));
	json_object_object_add(summary, "wlmode_count", json_object_new_int64(wl_cnt));
	json_object_object_add(summary, "backup_s", json_object_new_int64(backup_s));
	json_object_object_add(summary, "service_down_s", json_object_new_int64(svc_down_s));
	json_object_object_add(summary, "no_internet_longest_s", json_object_new_int64(no_net_max));
	json_object_object_add(summary, "service_down_count", json_object_new_int64(svc_cnt));
	json_object_object_add(summary, "switches", json_object_new_int64(sw_cnt));
	json_object_object_add(summary, "recoveries", recs);
	json_object_object_add(summary, "channels", ch_arr);

	json_object_object_add(out, "period", json_object_new_string(canon));
	json_object_object_add(out, "from", json_object_new_int64(win_start));
	json_object_object_add(out, "to", json_object_new_int64(now_s));
	json_object_object_add(out, "filter", json_object_new_string(flt));
	json_object_object_add(out, "summary", summary);
	json_object_object_add(out, "events", ev_out);
	json_object_object_add(out, "total", json_object_new_int(total_matched));
	return out;
}
