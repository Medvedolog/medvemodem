/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The SIM slot of a modem the engine holds (r30; the owner, 2026-11-29: «важное по сути устранение нерабочего выбора
 * слотов в нативном режиме»). ModemManager's slot switch (mgr_sim.c) serves the modems it holds; this one serves the
 * rest, by the vendor AT command its profile names (simslot.h). Rules (docs/HANDOFF-SIM-SLOTS-ESIM.md §2-3):
 *   - reading is the read command alone, on the operator's look (the page asks, `sim_slots`), never a switch;
 *   - a switch only on the operator's confirmed button (`sim_slot`), through the engine's AT port and its lease;
 *   - the answer is checked: an ERROR is the firmware's refusal, said as such, never taken for success; the new slot is
 *     read back (up to SLOT_TRIES times, SLOT_STEP_MS apart) before it is called done;
 *   - after a confirmed switch only this modem's session is redialled; no switch back, no second try by itself;
 *   - a re-attached modem (another USB generation) drops the old answers.
 * Owns: the slot readings per device (generation, active slot, state, the last error) and the watch after a SIM change
 * (below); nothing goes to the flash. One module for the SIM's slots and what follows a change of them or of an eSIM profile.
 */
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

#include <libubox/ulog.h>

#include "daemon.h"
#include "mmgr.h"
#include "atport.h"
#include "simslot.h"
#include "simwatch.h"

#define SLOT_STEP_MS 3000	/* between the read-backs after a switch */
#define SLOT_TRIES 4		/* read-backs, so 12 s in all (a field report: the Foxconn answers within a second, at most 12) */
#define SLOT_FRESH_MS 60000	/* a reading younger than this is answered from the cache */
#define SLOT_CMD_MS 5000	/* one command */

static json_object *slots;	/* device_id -> {generation, at, via, active, state, error, want, tries} */
static struct uloop_timeout slot_timer;

static json_object *profile_slots(json_object *srv)
{
	return json_object_object_get(json_object_object_get(srv, "profile"), "sim_slots");
}

/* the dialect a modem's profile names, or NULL: none, unknown, or a modem ModemManager holds (its own switch) */
static const char *slot_via(json_object *srv)
{
	const char *via = jstr(profile_slots(srv), "via");

	return via && mm_slot_known(via) ? via : NULL;
}

static json_object *slot_entry(const char *id, long long gen)
{
	json_object *e;

	if (!slots)
		slots = json_object_new_object();
	e = json_object_object_get(slots, id);
	if (!e || json_object_get_int64(json_object_object_get(e, "generation")) != gen) {
		e = json_object_new_object();
		json_object_object_add(e, "generation", json_object_new_int64(gen));
		json_object_object_add(e, "state", json_object_new_string("unknown"));
		json_object_object_add(slots, id, e);
	}
	return e;
}

static void set_state(json_object *e, const char *state, const char *error)
{
	json_object_object_add(e, "state", json_object_new_string(state));
	json_object_object_add(e, "at", json_object_new_int64(now_mono_ms()));
	if (error)
		json_object_object_add(e, "error", json_object_new_string(error));
	else
		json_object_object_del(e, "error");
}

/* what the page shows: the slots by the profile's labels, the active one, the state and its age */
static json_object *slot_view(json_object *rec, json_object *srv, const char *why)
{
	const char *id = jstr(rec, "device_id"), *via = slot_via(srv);
	long long gen = json_object_get_int64(json_object_object_get(rec, "generation"));
	json_object *o = json_object_new_object(), *list = json_object_new_array(), *labels, *e;
	int i, active;

	e = slots ? json_object_object_get(slots, id) : NULL;
	if (e && json_object_get_int64(json_object_object_get(e, "generation")) != gen)
		e = NULL;
	active = e ? json_object_get_int(json_object_object_get(e, "active")) : 0;
	labels = json_object_object_get(profile_slots(srv), "labels");
	json_object_object_add(o, "device_id", json_object_new_string(id));
	json_object_object_add(o, "via", json_object_new_string(via ? via : "none"));
	for (i = 1; via && i <= 2; i++) {
		json_object *s = json_object_new_object();
		/* a profile without labels (the FM350's): «SIM1», «SIM2». json-c's array access on a non-array is an assertion,
		 * a NULL dereference where it is built without them: the owner's engine died by SIGSEGV on every look of the
		 * FM350's page in r30-r31 (2026-11-30) */
		const char *label = json_object_is_type(labels, json_type_array) && (size_t)i <= json_object_array_length(labels) ?
				    json_object_get_string(json_object_array_get_idx(labels, i - 1)) : NULL;
		char def[8];

		snprintf(def, sizeof(def), "SIM%d", i);
		json_object_object_add(s, "id", json_object_new_int(i));
		json_object_object_add(s, "label", json_object_new_string(label && *label ? label : def));
		json_object_object_add(s, "active", json_object_new_boolean(active == i));
		json_object_array_add(list, s);
	}
	json_object_object_add(o, "slots", list);
	json_object_object_add(o, "active", json_object_new_int(active));
	json_object_object_add(o, "state", json_object_new_string(e && jstr(e, "state") ? jstr(e, "state") : "unknown"));
	if (e && jstr(e, "error"))
		json_object_object_add(o, "error", json_object_new_string(jstr(e, "error")));
	if (e && json_object_object_get(e, "at"))
		json_object_object_add(o, "age_ms", json_object_new_int64(now_mono_ms() -
									  json_object_get_int64(json_object_object_get(e, "at"))));
	if (e && json_object_object_get(e, "want"))
		json_object_object_add(o, "want", json_object_get(json_object_object_get(e, "want")));
	json_object_object_add(o, "switchable", json_object_new_boolean(via && !why));
	if (why)
		json_object_object_add(o, "why", json_object_new_string(why));
	return o;
}

/* the slot the vendor's AT last read as active on this attachment of the modem, or 0 (the eSIM reads it: r57) */
int simslot_active(const char *id, long long gen)
{
	json_object *e = slots && id ? json_object_object_get(slots, id) : NULL;

	if (!e || json_object_get_int64(json_object_object_get(e, "generation")) != gen)
		return 0;
	return json_object_get_int(json_object_object_get(e, "active"));
}

/* the reason a switch or a read cannot go to this modem now, or NULL (and the engine's AT port in *node) */
static const char *slot_blocked(json_object *rec, json_object *srv, const char **node)
{
	const char *id = jstr(rec, "device_id"), *why = NULL;

	*node = NULL;
	if (!slot_via(srv))
		return "this modem's profile names no SIM slot command";
	if (frozen(id))
		return "the modem is frozen by the operator";
	if (rec_busy(id) || bringup_busy(id))
		return "a recovery or a connection of this modem is running";
	if (!(*node = engine_at_port(srv, &why)))
		return why ? why : "no AT port of the engine for this modem";
	return NULL;
}

static int slot_read(struct ubus_context *ctx, struct ubus_request_data *req, json_object *rec, json_object *srv,
		     const char *node, const char *op)
{
	const char *via = slot_via(srv);
	json_object *cmds = json_object_new_array(), *x = json_object_new_object();

	json_object_array_add(cmds, json_object_new_string(mm_slot_read_cmd(via)));
	json_object_object_add(x, "op", json_object_new_string(op));
	json_object_object_add(x, "via", json_object_new_string(via));
	return at_begin(ctx, req, rec, AT_SLOT, node, cmds, NULL, SLOT_CMD_MS, x);
}

enum { SS_ID, SS_REFRESH, __SS_MAX };
const struct blobmsg_policy sim_slots_policy[__SS_MAX] = {
	[SS_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[SS_REFRESH] = { .name = "refresh", .type = BLOBMSG_TYPE_BOOL },
};

/* `sim_slots {id, refresh}`: the slots of a modem the engine holds; a fresh reading from the cache, else one read */
int m_sim_slots(struct ubus_context *ctx, struct ubus_object *obj, struct ubus_request_data *req,
		const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__SS_MAX];
	json_object *rec, *srv, *o, *e;
	const char *id, *node, *why;
	long long gen;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(sim_slots_policy, __SS_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[SS_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = present_record(tb[SS_ID])))
		return UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	gen = json_object_get_int64(json_object_object_get(rec, "generation"));
	srv = served(rec);
	why = slot_blocked(rec, srv, &node);
	e = slots ? json_object_object_get(slots, id) : NULL;
	if (e && json_object_get_int64(json_object_object_get(e, "generation")) != gen)
		e = NULL;
	if (!why && !at_running(id, AT_SLOT) &&
	    (!e || (tb[SS_REFRESH] && blobmsg_get_bool(tb[SS_REFRESH])) ||
	     (strcmp(jstr(e, "state") ? jstr(e, "state") : "", "switching") &&
	      now_mono_ms() - json_object_get_int64(json_object_object_get(e, "at")) > SLOT_FRESH_MS))) {
		rc = slot_read(ctx, req, rec, srv, node, "read");
		json_object_put(srv);
		return rc;
	}
	o = slot_view(rec, srv, why);
	json_object_put(srv);
	/* reply_json copies: the view is ours to free (the external audit of r33, #2: leaked on every cached answer) */
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/* the switch, from `sim_slot` when ModemManager does not hold the modem (mgr_sim.c) */
int simslot_switch(struct ubus_context *ctx, struct ubus_request_data *req, json_object *rec, int slot)
{
	const char *id = jstr(rec, "device_id"), *node, *why, *via;
	long long gen = json_object_get_int64(json_object_object_get(rec, "generation"));
	json_object *srv = served(rec), *cmds, *x, *e;
	char set[40], wait[24];
	int rc;

	why = slot_blocked(rec, srv, &node);
	via = slot_via(srv);
	if (why) {
		json_object_put(srv);
		return at_refuse(ctx, req, id, why, NULL);
	}
	if (!mm_slot_set_cmd(via, slot, set, sizeof(set))) {
		json_object_put(srv);
		return at_refuse(ctx, req, id, "this modem has no such SIM slot", NULL);
	}
	e = slots ? json_object_object_get(slots, id) : NULL;
	if (e && json_object_get_int64(json_object_object_get(e, "generation")) == gen &&
	    json_object_get_int(json_object_object_get(e, "active")) == slot &&
	    !strcmp(jstr(e, "state") ? jstr(e, "state") : "", "ok")) {
		json_object_put(srv);
		return at_refuse(ctx, req, id, "this slot is in use already", NULL);
	}
	if (at_running(id, AT_SLOT)) {
		json_object_put(srv);
		return at_refuse(ctx, req, id, "a SIM slot operation of this modem is running", NULL);
	}
	cmds = json_object_new_array();
	json_object_array_add(cmds, json_object_new_string(set));
	snprintf(wait, sizeof(wait), "%s%d", MM_AT_WAIT, SLOT_STEP_MS);
	json_object_array_add(cmds, json_object_new_string(wait));
	json_object_array_add(cmds, json_object_new_string(mm_slot_read_cmd(via)));
	x = json_object_new_object();
	json_object_object_add(x, "op", json_object_new_string("switch"));
	json_object_object_add(x, "via", json_object_new_string(via));
	json_object_object_add(x, "set", json_object_new_string(set));
	json_object_object_add(x, "want", json_object_new_int(slot));
	rc = at_begin(ctx, req, rec, AT_SLOT, node, cmds, NULL, SLOT_CMD_MS, x);
	if (at_running(id, AT_SLOT)) {
		e = slot_entry(id, gen);
		json_object_object_add(e, "want", json_object_new_int(slot));
		json_object_object_add(e, "tries", json_object_new_int(0));
		set_state(e, "switching", NULL);
		ULOG_INFO("sim %s: switching to slot %d by %s\n", id, slot, set);
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "sim-slot", "switching");
		history_dirty = true;
	}
	json_object_put(srv);
	return rc;
}

static void slot_done(json_object *rec, json_object *e, const char *id, int active)
{
	json_object_object_add(e, "active", json_object_new_int(active));
	json_object_object_del(e, "want");
	json_object_object_del(e, "tries");
	set_state(e, "ok", NULL);
	ULOG_INFO("sim %s: slot %d is active; the modem's session is redialled\n", id, active);
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "sim-slot", "done");
	history_dirty = true;
	/* the other SIM: its reading goes, the next tick reads it; only this modem's session dials again */
	daemon_sim_reread(id);
	session_redial(rec);
	simwatch_begin(id, "slot", NULL, NULL);	/* r33: how the modem comes back on it */
}

static void slot_failed(json_object *e, const char *id, const char *why)
{
	json_object_object_del(e, "tries");
	set_state(e, "failed", why);
	ULOG_WARN("sim %s: the slot switch failed: %s\n", id, why);
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "sim-slot", "failed");
	history_dirty = true;
}

/* the read-backs after a switch: the engine's own reads, with no caller */
static void slot_tick(struct uloop_timeout *t)
{
	bool again = false;

	(void)t;
	if (!slots)
		return;
	json_object_object_foreach(slots, id, e) {
		json_object *rec, *srv;
		const char *node;

		if (strcmp(jstr(e, "state") ? jstr(e, "state") : "", "switching") || at_running(id, AT_SLOT))
			continue;
		rec = mm_registry_find(&registry, id);
		if (!rec || !json_object_get_boolean(json_object_object_get(rec, "present")) ||
		    json_object_get_int64(json_object_object_get(rec, "generation")) !=
		    json_object_get_int64(json_object_object_get(e, "generation")))
			continue;
		srv = served(rec);
		if (slot_blocked(rec, srv, &node) || slot_read(NULL, NULL, rec, srv, node, "verify") != UBUS_STATUS_OK) {
			/* the port is busy this time: the try counts, so a modem that never answers ends failed */
			int tries = json_object_get_int(json_object_object_get(e, "tries")) + 1;

			json_object_object_add(e, "tries", json_object_new_int(tries));
			if (tries >= SLOT_TRIES)
				slot_failed(e, id, "the modem did not confirm the new slot");
			else
				again = true;
		}
		json_object_put(srv);
	}
	if (again)
		uloop_timeout_set(&slot_timer, SLOT_STEP_MS);
}

/* an AT_SLOT job ended (the core's at_exited): the reading and the switch's outcome into the cache and the reply */
void simslot_at_exited(struct at_job *j, json_object *responses, const char *error, json_object *reply)
{
	const char *op = jstr(j->results, "op") ? jstr(j->results, "op") : "read", *via = jstr(j->results, "via");
	const char *read = jstr(responses, mm_slot_read_cmd(via)), *set = jstr(j->results, "set");
	json_object *rec = mm_registry_find(&registry, j->device_id), *e, *srv;
	int active = mm_slot_parse(via, read), want = json_object_get_int(json_object_object_get(j->results, "want"));

	if (!rec || json_object_get_int64(json_object_object_get(rec, "generation")) != j->generation) {
		/* re-attached (a modem that left USB after the switch): its next look reads the slot afresh */
		ULOG_INFO("sim %s: the slot answer is dropped, the modem was re-attached\n", j->device_id);
		return;
	}
	e = slot_entry(j->device_id, j->generation);
	if (!strcmp(op, "switch")) {
		const char *answer = set ? jstr(responses, set) : NULL;

		if (mm_slot_refused(answer)) {
			slot_failed(e, j->device_id, "the modem's firmware refused the switch (ERROR)");
		} else if (!answer) {
			slot_failed(e, j->device_id, error ? error : "no answer to the switch");
		} else if (active == want) {
			slot_done(rec, e, j->device_id, active);
		} else {
			/* not yet: read back SLOT_TRIES times before it is called failed */
			json_object_object_add(e, "tries", json_object_new_int(1));
			uloop_timeout_set(&slot_timer, SLOT_STEP_MS);
		}
	} else if (!strcmp(op, "verify")) {
		int tries = json_object_get_int(json_object_object_get(e, "tries")) + 1;

		if (strcmp(jstr(e, "state") ? jstr(e, "state") : "", "switching"))
			;
		else if (active > 0 && active == json_object_get_int(json_object_object_get(e, "want")))
			slot_done(rec, e, j->device_id, active);
		else if (tries >= SLOT_TRIES)
			slot_failed(e, j->device_id, active > 0 ? "the modem stayed on the other slot" :
				    "the modem did not confirm the new slot");
		else {
			json_object_object_add(e, "tries", json_object_new_int(tries));
			uloop_timeout_set(&slot_timer, SLOT_STEP_MS);
		}
	} else if (active > 0) {
		json_object_object_add(e, "active", json_object_new_int(active));
		set_state(e, "ok", NULL);
	} else {
		json_object_object_del(e, "active");
		set_state(e, "unknown", active < 0 ? "the modem answered ERROR to the slot query" :
			  error ? error : "the answer did not name the slot");
	}
	srv = served(rec);
	{
		json_object *v = slot_view(rec, srv, NULL);

		json_object_object_foreach(v, k, val)
			json_object_object_add(reply, k, json_object_get(val));
		json_object_put(v);
	}
	json_object_put(srv);
}

void simslot_mgr_start(void)
{
	slot_timer.cb = slot_tick;
}

void simslot_mgr_stop(void)
{
	uloop_timeout_cancel(&slot_timer);
	json_object_put(slots);
	slots = NULL;
}

/* ---- what follows a SIM change (r33) ---- */
/*
 * After a SIM change (an eSIM profile, a SIM slot) the engine watches the modem for SIMWATCH_MS and tells how it came back
 * (r33; the owner, 2026-11-30: «переключение профиля происходит без оповещения всплывающего, модем впадает в 2г если
 * профиль мертв но не понятно в какой он сети и вообще»). It only reads: the served record and the AT reading the engine
 * keeps; it never switches back (the switch is the operator's button only, docs/HANDOFF-SIM-SLOTS-ESIM.md §3).
 * Ends at once when the session is up, else at SIMWATCH_MS with what the modem does then; a re-attached modem keeps its
 * watch (a slot switch that re-enumerates), a modem gone ends it. The verdict goes to the journal («sim-watch»), to ubus
 * (medvemodem.simwatch: the bot) and to `sim_watch` (the page).
 * Owns: one watch per device (RAM).
 */

#ifndef SIMWATCH_MS
#define SIMWATCH_MS 180000
#endif
#define SIMWATCH_STEP_MS 5000

static json_object *watches;	/* device_id -> {kind, label, prev, since, at, done, verdict} */
static struct uloop_timeout watch_timer;

void simwatch_begin(const char *id, const char *kind, const char *label, const char *prev)
{
	json_object *w;

	if (!id)
		return;
	w = json_object_new_object();
	if (!watches)
		watches = json_object_new_object();
	json_object_object_add(w, "kind", json_object_new_string(kind ? kind : "sim"));
	if (label && *label)
		json_object_object_add(w, "label", json_object_new_string(label));
	if (prev && *prev)
		json_object_object_add(w, "prev", json_object_new_string(prev));
	json_object_object_add(w, "since", json_object_new_int64(now_mono_ms()));
	json_object_object_add(w, "started_at", json_object_new_int64((long long)time(NULL)));
	json_object_object_add(watches, id, w);
	/* the new SIM starts the proto's wait afresh: the old profile's failures had it at 5 min before the first dial of the
	 * new one (the external audit of r33, #8; medvemodem.sh, medvemodem_backoff) */
	if (ledger_interface(id) && !strchr(ledger_interface(id), '/')) {
		char path[PATH_MAX];

		snprintf(path, sizeof(path), "%s/proto-%s.fails", run_dir, ledger_interface(id));
		unlink(path);
	}
	ULOG_INFO("sim %s: watching the modem after the %s change\n", id, kind ? kind : "SIM");
	uloop_timeout_set(&watch_timer, SIMWATCH_STEP_MS);
}

static void watch_end(const char *id, json_object *w)
{
	json_object *v = json_object_object_get(w, "verdict"), *ev = json_object_new_object();
	char detail[64];

	json_object_object_add(w, "done", json_object_new_boolean(1));
	/* the SIM read again once the modem is back on it: read at the switch itself, the modem still gave the old profile's
	 * IMSI, and the card said «МегаФон в сети Билайн» until a replug (the owner's FM350, 2026-11-30) */
	if (!frozen(id))
		daemon_sim_reread(id);
	snprintf(detail, sizeof(detail), "%s%s%s", jstr(v, "state") ? jstr(v, "state") : "unknown", jstr(v, "tech") ? " " : "",
		 jstr(v, "tech") ? jstr(v, "tech") : "");
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "sim-watch", detail);
	history_dirty = true;
	ULOG_INFO("sim %s: after the %s change: %s\n", id, jstr(w, "kind"), detail);
	json_object_object_add(ev, "device_id", json_object_new_string(id));
	json_object_object_foreach(w, k, val)
		if (strcmp(k, "since") && strcmp(k, "verdict"))
			json_object_object_add(ev, k, json_object_get(val));
	if (v) {
		json_object_object_foreach(v, k2, val2)
			json_object_object_add(ev, k2, json_object_get(val2));
	}
	broadcast("medvemodem.simwatch", ev);
	json_object_put(ev);
}

static void watch_tick(struct uloop_timeout *t)
{
	bool again = false;

	(void)t;
	if (!watches)
		return;
	json_object_object_foreach(watches, id, w) {
		json_object *rec, *srv, *v;

		if (json_object_get_boolean(json_object_object_get(w, "done")))
			continue;
		rec = mm_registry_find(&registry, id);
		if (!rec || !json_object_get_boolean(json_object_object_get(rec, "present"))) {
			/* gone for now (a slot switch may re-enumerate it): the time runs on */
			if (now_mono_ms() - json_object_get_int64(json_object_object_get(w, "since")) >= SIMWATCH_MS)
				watch_end(id, w);
			else
				again = true;
			continue;
		}
		{
			/* a reading of before the change is not its outcome (the external audit of r33, #5): metrics no older
			 * than the watch, and a session up since before the change does not end it early (an eSIM switch with
			 * no redial kept «connected» of the old profile for a while); at the end it stands as it is */
			long long age = now_mono_ms() - json_object_get_int64(json_object_object_get(w, "since"));
			json_object *sess;
			bool old_session;

			srv = served(rec);
			sess = json_object_object_get(srv, "session");
			old_session = json_object_get_int64(json_object_object_get(sess, "since")) <
				      json_object_get_int64(json_object_object_get(w, "started_at"));
			v = mm_simwatch_verdict(srv, metrics_cached(id, age > 1000 ? age : 1000));
			json_object_put(srv);
			json_object_object_add(w, "verdict", v);
			json_object_object_add(w, "at", json_object_new_int64(now_mono_ms()));
			if ((!strcmp(jstr(v, "state"), "online") && !old_session) || age >= SIMWATCH_MS)
				watch_end(id, w);
			else
				again = true;
		}
	}
	if (again)
		uloop_timeout_set(&watch_timer, SIMWATCH_STEP_MS);
}

enum { SW_ID, __SW_MAX };
const struct blobmsg_policy sim_watch_policy[__SW_MAX] = {
	[SW_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
};

/* `sim_watch {id}`: the watch after the last SIM change of the modem, or {} when there was none */
int m_sim_watch(struct ubus_context *ctx, struct ubus_object *obj, struct ubus_request_data *req,
		const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__SW_MAX];
	json_object *o = json_object_new_object(), *w;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(sim_watch_policy, __SW_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[SW_ID]) {
		json_object_put(o);
		return UBUS_STATUS_INVALID_ARGUMENT;
	}
	json_object_object_add(o, "device_id", json_object_new_string(blobmsg_get_string(tb[SW_ID])));
	if (watches && (w = json_object_object_get(watches, blobmsg_get_string(tb[SW_ID])))) {
		json_object_object_foreach(w, k, val)
			if (strcmp(k, "since") && strcmp(k, "at") && strcmp(k, "verdict"))
				json_object_object_add(o, k, json_object_get(val));
		/* the verdict's fields beside the watch's own: state, tech, operator */
		if (json_object_object_get(w, "verdict")) {
			json_object_object_foreach(json_object_object_get(w, "verdict"), k2, val2)
				json_object_object_add(o, k2, json_object_get(val2));
		}
		json_object_object_add(o, "age_ms", json_object_new_int64(now_mono_ms() -
									  json_object_get_int64(json_object_object_get(w, "since"))));
	}
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

void simwatch_mgr_start(void)
{
	watch_timer.cb = watch_tick;
}

void simwatch_mgr_stop(void)
{
	uloop_timeout_cancel(&watch_timer);
	json_object_put(watches);
	watches = NULL;
}
