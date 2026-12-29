/* SPDX-License-Identifier: GPL-3.0-only */
#include <stdio.h>
#include <string.h>

#include "recstage.h"

static const char *const names[MM_STAGES] = { "port", "sim", "network", "ip", "internet" };

static json_object *get(json_object *o, const char *k)
{
	json_object *v = NULL;

	return o && json_object_object_get_ex(o, k, &v) ? v : NULL;
}

static const char *str(json_object *o, const char *k)
{
	json_object *v = get(o, k);

	return v && json_object_is_type(v, json_type_string) ? json_object_get_string(v) : NULL;
}

static long long num(json_object *o, const char *k)
{
	return json_object_get_int64(get(o, k));
}

static bool is(const char *v, const char *a)
{
	return v && !strcmp(v, a);
}

const char *mm_recstage_name(int stage)
{
	return stage >= 0 && stage < MM_STAGES ? names[stage] : NULL;
}

json_object *mm_recstage_new(const char *kind, long long now_ms, const char *object, long long session_since)
{
	json_object *st = json_object_new_object();

	json_object_object_add(st, "kind", json_object_new_string(kind));
	json_object_object_add(st, "since", json_object_new_int64(now_ms));
	json_object_object_add(st, "stages", json_object_new_object());
	json_object_object_add(st, "state", json_object_new_string("running"));
	if (object)
		json_object_object_add(st, "object0", json_object_new_string(object));
	json_object_object_add(st, "session0", json_object_new_int64(session_since));
	return st;
}

void mm_recstage_settled(json_object *st)
{
	json_object_object_add(st, "settled", json_object_new_boolean(1));
}

static bool registered(const char *v)
{
	return is(v, "home") || is(v, "roaming") || is(v, "sms-only");
}

/* the highest stage the readings show, -1 for none; note: why the SIM is not ready, where the modem says it */
static int reached(json_object *st, json_object *srv, json_object *at, long long now_ms, const char **note)
{
	json_object *mm = get(srv, "modemmanager"), *sess = get(srv, "session"), *reg = get(at, "registration");
	json_object *reach = get(get(srv, "uplink"), "reach");
	const char *ms = str(mm, "state"), *why = str(mm, "failed_reason"), *cpin = str(at, "sim");
	bool settled = json_object_get_boolean(get(st, "settled"));

	*note = NULL;
	if (!json_object_get_boolean(get(srv, "present")))
		return -1;
	/* during a reset the record still shows the modem of before it */
	if (!settled) {
		if (mm && str(st, "object0") && is(str(mm, "object"), str(st, "object0")))
			mm = NULL;
		if (sess && num(st, "session0") && num(sess, "since") == num(st, "session0"))
			sess = NULL;
		ms = mm ? ms : NULL;
		why = mm ? why : NULL;
	}
	if (sess && is(str(sess, "state"), "connected")) {
		/* a check asked before the return speaks of the old connection */
		if (reach && num(reach, "age_s") * 1000 <= now_ms - num(st, "since") && !get(reach, "pending") &&
		    (is(str(reach, "level"), "ok") || is(str(reach, "level"), "limited")))
			return MM_STAGE_INTERNET;
		return MM_STAGE_IP;
	}
	if (registered(str(mm, "registration")) || registered(str(reg, "ps")) || registered(str(reg, "eps")) ||
	    registered(str(reg, "nr")))
		return MM_STAGE_NETWORK;
	if (is(ms, "failed")) {
		if (why && !strcmp(why, "sim-missing"))
			*note = "absent";
		return MM_STAGE_PORT;
	}
	if (is(ms, "locked") || (cpin && (strstr(cpin, "PIN") || strstr(cpin, "PUK")))) {
		*note = "locked";
		return MM_STAGE_PORT;
	}
	if (cpin && strstr(cpin, "NOT INSERTED")) {
		*note = "absent";
		return MM_STAGE_PORT;
	}
	/* a busy SIM (+CME ERROR: 14) gives no word at all: it is waited for */
	if (is(cpin, "READY") || (ms && strcmp(ms, "unknown") && strcmp(ms, "initializing")))
		return MM_STAGE_SIM;
	return MM_STAGE_PORT;
}

static bool finish(json_object *st, const char *state, long long now_ms)
{
	json_object_object_add(st, "state", json_object_new_string(state));
	json_object_object_add(st, "ended", json_object_new_int64(now_ms));
	return true;
}

bool mm_recstage_step(json_object *st, json_object *srv, json_object *at, long long now_ms, long long limit_ms)
{
	json_object *stages = get(st, "stages"), *sess = get(srv, "session"), *auto_up = get(get(sess, "netifd"), "autostart");
	const char *note;
	int n = reached(st, srv, at, now_ms, &note), i;

	if (strcmp(str(st, "state"), "running"))
		return true;
	if (n < 0) {	/* off the bus (again): nothing of what was reached holds */
		json_object_object_add(st, "stages", stages = json_object_new_object());
	}
	/* a later stage says the earlier ones are passed: a stick with its own web tells nothing of its SIM */
	for (i = 0; i <= n; i++)
		if (!get(stages, names[i]))
			json_object_object_add(stages, names[i], json_object_new_int64(now_ms - num(st, "since")));
	json_object_object_del(st, "note");
	if (note)
		json_object_object_add(st, "note", json_object_new_string(note));
	for (i = 0; i < MM_STAGES && get(stages, names[i]); i++)
		;
	if (i == MM_STAGES) {
		json_object_object_del(st, "at");
		return finish(st, "ok", now_ms);
	}
	json_object_object_add(st, "at", json_object_new_string(names[i]));
	if (now_ms - num(st, "since") < limit_ms)
		return false;
	/* nobody asked this modem for a connection: it came back as far as it is used */
	if (i >= MM_STAGE_IP && n < MM_STAGE_IP && (!json_object_get_boolean(get(sess, "managed")) ||
						   (auto_up && !json_object_get_boolean(auto_up))))
		return finish(st, "unused", now_ms);
	return finish(st, "stopped", now_ms);
}

json_object *mm_recstage_view(json_object *st, long long now_ms)
{
	json_object *o = json_object_new_object(), *sec = json_object_new_object();
	static const char *const same[] = { "kind", "state", "at", "note" };
	size_t i;

	for (i = 0; i < sizeof(same) / sizeof(same[0]); i++)
		if (get(st, same[i]))
			json_object_object_add(o, same[i], json_object_get(get(st, same[i])));
	for (i = 0; i < MM_STAGES; i++)
		if (get(get(st, "stages"), names[i]))
			json_object_object_add(sec, names[i], json_object_new_int64((num(get(st, "stages"), names[i]) + 500) / 1000));
	json_object_object_add(o, "stages", sec);
	json_object_object_add(o, "for_s", json_object_new_int64((now_ms - num(st, "since")) / 1000));
	return o;
}

void mm_recstage_line(json_object *st, char *out, size_t size)
{
	const char *at = str(st, "at"), *note = str(st, "note");
	size_t n, i;

	snprintf(out, size, "%s%s%s%s%s", str(st, "state"), is(str(st, "state"), "stopped") && at ? ":" : "",
		 is(str(st, "state"), "stopped") && at ? at : "", is(str(st, "state"), "stopped") && note ? ":" : "",
		 is(str(st, "state"), "stopped") && note ? note : "");
	for (i = 0; i < MM_STAGES; i++)
		if (get(get(st, "stages"), names[i]) && (n = strlen(out)) < size)
			snprintf(out + n, size - n, " %s=%lld", names[i], (num(get(st, "stages"), names[i]) + 500) / 1000);
}
