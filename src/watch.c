#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "watch.h"

/*
 * Device state: {"reason", "since", "tried": [levels], "running", "last_end", "stalled"?}
 * for the current episode; an episode ends when its finding clears or another
 * reason takes over.
 */

static json_object *get(json_object *o, const char *key)
{
	json_object *v = NULL;
	return o && json_object_object_get_ex(o, key, &v) ? v : NULL;
}

static const char *str(json_object *o, const char *key)
{
	json_object *v = get(o, key);
	return v && json_object_is_type(v, json_type_string) ? json_object_get_string(v) : NULL;
}

static bool is(const char *a, const char *b)
{
	return a && b && !strcmp(a, b);
}

static long long num(json_object *o, const char *key)
{
	json_object *v = get(o, key);
	return v ? json_object_get_int64(v) : 0;
}

struct finding {
	const char *reason, *evidence, *blocked;
	int ladder[4], n;
	int threshold;
};

static bool registered(json_object *mm)
{
	const char *r = str(mm, "registration"), *s = str(mm, "state");

	return is(r, "home") || is(r, "roaming") || is(s, "registered") || is(s, "connecting") || is(s, "connected");
}

/* only 2G radio access: data there is all but dead, it is a radio failure, not a carrier limit */
static bool only_2g(json_object *mm)
{
	json_object *t = get(mm, "access_tech");
	size_t i, n = t && json_object_is_type(t, json_type_array) ? json_object_array_length(t) : 0;

	for (i = 0; i < n; i++) {
		const char *v = json_object_get_string(json_object_array_get_idx(t, i));
		if (!is(v, "gsm") && !is(v, "gprs") && !is(v, "edge") && !is(v, "gsm-compact"))
			return false;
	}
	return n > 0;
}

/*
 * A connected session with an address whose own check confirms no answer
 * (R4): not "limited" (a whitelist), not unconfirmed (hysteresis), and not
 * while every probed uplink fails at once (R5: the targets or the upstream are
 * dead, not this modem).
 */
static bool no_internet(json_object *srv, json_object *mm, json_object *sess, const struct mm_watch_cfg *cfg,
			struct finding *f, char *buf, size_t size)
{
	json_object *up = get(srv, "uplink"), *reach = get(up, "reach");
	const char *role = str(up, "role");

	if (!is(str(sess, "state"), "connected") || !reach || get(reach, "pending") ||
	    json_object_get_boolean(get(reach, "ok")) || json_object_get_boolean(get(reach, "limited")) ||
	    (!is(role, "no_internet") && !is(role, "backup_not_ready")))
		return false;
	if (json_object_get_boolean(get(srv, "uplinks_all_failing")))
		return false;
	f->evidence = buf;
	/* the stick's own web says no SIM or no network: a reset brings neither (the owner's SIM-less E3372-325 and
	 * M150-4, 2026-11-04: «Восстановление … проверка интернета не прошла» over and over) */
	if (str(reach, "error") && !strncmp(str(reach, "error"), MM_WEB_OFFLINE_PREFIX, strlen(MM_WEB_OFFLINE_PREFIX))) {
		snprintf(buf, size, "%s", str(reach, "error"));
		f->reason = "sim";
		f->blocked = "the modem's own web reports no SIM or no network, not reset";
		return true;
	}
	f->threshold = cfg->internet_ms;
	f->ladder[f->n++] = 1;
	if (only_2g(mm)) {
		snprintf(buf, size, "no answer through %s on 2G", str(reach, "device") ? str(reach, "device") : "the modem");
		f->reason = "no_data_2g";
		f->ladder[f->n++] = 3;
		f->ladder[f->n++] = 4;
		return true;
	}
	snprintf(buf, size, "no answer through %s (%s)", str(reach, "device") ? str(reach, "device") : "the modem",
		 str(reach, "error") ? str(reach, "error") : "no answer");
	f->reason = "no_internet";
	/* the driver says its transmit queue hangs (NETDEV WATCHDOG): a reconnect leaves the data path as dead, so the
	 * USB device is reset first, the reconnect after it (bench 2026-10-20: an FM350 over RNDIS, reconnected every
	 * 2-3 minutes for hours; Mag's DW5821e over MBIM 2026-11-03: the reconnect lost 2.5 min, the reset cured it) */
	if (get(srv, "tx_stall")) {
		int i;

		snprintf(buf, size, "no answer through %s; the driver's transmit queue hangs (NETDEV WATCHDOG, %d in 10 min)",
			 str(reach, "device") ? str(reach, "device") : "the modem", (int)num(get(srv, "tx_stall"), "events"));
		for (i = f->n; i > 0; i--)
			f->ladder[i] = f->ladder[i - 1];
		f->ladder[0] = 6;
		f->n++;
	}
	return true;
}

/* the first finding that holds, most fundamental first */
static bool find(json_object *srv, const struct mm_watch_cfg *cfg, struct finding *f, char *buf, size_t size)
{
	static const char *const structural[] = { "incomplete", "unbound", "wrong-mode", "locked", "firmware",
						  "service-mode", "modeswitch-rule", NULL };
	json_object *mm = get(srv, "modemmanager"), *sess = get(srv, "session"), *owner = get(srv, "owner");
	const char *conf = str(get(srv, "configuration"), "state"), *mstate = str(mm, "state");
	int i;

	memset(f, 0, sizeof(*f));
	if (!json_object_get_boolean(get(srv, "present")))
		return false;
	/* the USB port does not feed the modem: every reset only makes it worse (R11) */
	if (get(srv, "usb_power")) {
		snprintf(buf, size, "the kernel reports USB power trouble: %s", str(get(srv, "usb_power"), "last") ?
			 str(get(srv, "usb_power"), "last") : "");
		f->reason = "usb_power";
		f->evidence = buf;
		f->blocked = "USB power trouble is reported, not reset";
		return true;
	}
	for (i = 0; conf && structural[i]; i++)
		if (is(conf, structural[i])) {
			snprintf(buf, size, "configuration is %s", conf);
			f->reason = "configuration";
			f->evidence = buf;
			f->blocked = "a configuration finding is reported, not reset (spec 23)";
			return true;
		}
	/* the modem itself says no SIM (AT+CPIN? on a modem ModemManager does not run, srv.sim_absent): a reset brings none.
	 * The ladder of a stuck session reset such a modem down to its USB (the owner's T77W968 on its empty eSIM slot,
	 * 2026-11-28: «SIM in illegal state», then an automatic recovery) */
	if (json_object_get_boolean(get(srv, "sim_absent"))) {
		f->reason = "sim";
		f->evidence = "the modem reports no SIM card";
		f->blocked = "no SIM card in the modem: a reset brings none, not reset";
		return true;
	}
	if (str(owner, "conflict")) {
		f->reason = "owner_conflict";
		f->evidence = str(owner, "conflict");
		f->ladder[f->n++] = 2;
		f->threshold = cfg->conflict_ms;
		return true;
	}
	if (is(mstate, "failed")) {
		const char *why = str(mm, "failed_reason");

		snprintf(buf, size, "ModemManager state failed%s%s", why ? ": " : "", why ? why : "");
		f->evidence = buf;
		/* ModemManager could not read what the modem is (its QMI did not answer the capabilities): a hung control
		 * channel, the modem's own reset by symptom, then the USB (another modem manager resets on it, 2026-12-09) */
		if (why && !strcmp(why, "unknown-capabilities")) {
			f->reason = "control_hung";
			f->ladder[f->n++] = 4;
			f->ladder[f->n++] = 6;
			f->threshold = cfg->failed_ms;
			return true;
		}
		if (why && strstr(why, "sim")) {
			f->reason = "sim";
			f->blocked = "a SIM problem is reported, not reset";
			return true;
		}
		f->reason = "modem_firmware_hang";
		f->ladder[f->n++] = 2;
		f->ladder[f->n++] = 4;
		f->ladder[f->n++] = 6;
		f->threshold = cfg->failed_ms;
		return true;
	}
	/* ModemManager found its control port answering neither QMI nor MBIM (the owner's DW5821e, 2026-12-09: the AT
	 * answered, qmicli's CID allocation timed out): the module is hung; no report, rebind or port power of ours cured
	 * it, a cold power cycle does; its own reset over AT may */
	if (!mm && str(srv, "mm_control_silent")) {
		snprintf(buf, size, "ModemManager: the control port %s does not answer (no QMI/MBIM, or no QMI client left)",
			 *str(srv, "mm_control_silent") ? str(srv, "mm_control_silent") : "of the modem");
		f->reason = "control_hung";
		f->evidence = buf;
		/* the modem may still answer AT: its own reset over AT, once (the owner, 2026-12-09: «хотя бы по АТ»); then the
		 * USB reset, also where there is no AT port (Sol's audit, 2026-12-10: it gave up after the soft reset); after
		 * both the power cut is said */
		f->ladder[f->n++] = 4;
		f->ladder[f->n++] = 6;
		f->threshold = 0;
		return true;
	}
	/* ModemManager runs and should hold the modem but has no object for it (gave up probing a booting modem) */
	if (!mm && json_object_get_boolean(get(srv, "mm_expected"))) {
		f->reason = "mm_not_holding";
		f->evidence = "ModemManager runs but holds no modem object for it";
		/* the port reports and ModemManager's own restart are spent: another report is no step. The USB reset, then
		 * the module's own reset over AT (a tester's T99W175 on an AX3000, 2026-12-25) */
		if (json_object_get_boolean(get(srv, "mm_spent"))) {
			f->ladder[f->n++] = 6;
			f->ladder[f->n++] = 4;
		} else {
			f->ladder[f->n++] = 2;
			f->ladder[f->n++] = 6;
		}
		f->threshold = cfg->failed_ms * 3 / 2;
		return true;
	}
	/* netifd has no handler for the interface's protocol (its package was removed):
	 * no reset brings the session back, the operator installs the package */
	if (sess && json_object_get_boolean(get(sess, "managed")) && str(sess, "proto_missing")) {
		snprintf(buf, size, "netifd has no handler for proto %s (its package is not installed)", str(sess, "proto_missing"));
		f->reason = "proto_missing";
		f->evidence = buf;
		f->blocked = "the protocol package is missing: installing it is the fix, not a reset";
		return true;
	}
	/* another interface of this modem holds its one connection (a gone modem's of the same port that the engine may not
	 * take down: frozen, or not the engine's): every connect of ours fails, and a reset only hands the modem to it again
	 * (a tester's EP06-E, 2026-12-08: the T99W175's mm1 connected it, mm0 failed, and the session restart, the reset and
	 * the reboot ran in a loop, cutting the connection mm1 had) */
	if (sess && json_object_get_boolean(get(sess, "managed")) && str(sess, "twin") &&
	    (is(str(sess, "state"), "failed") || is(str(sess, "state"), "down") || is(str(sess, "state"), "disconnected"))) {
		snprintf(buf, size, "interface %s of the same modem holds its connection", str(sess, "twin"));
		f->reason = "iface_twin";
		f->evidence = buf;
		f->blocked = "another interface of this modem holds its connection: taking it down is the fix, not a reset";
		return true;
	}
	/* netifd gave the interface up: its protocol handler found no device (a uqmi hung on the control port after a SIM
	 * error; the owner's T77 as a backup channel, 2026-12-12: «NO_DEVICE» for 12 h, the session «idle», no finding).
	 * The session restart stops the hung helper (stale_helpers_stop) and sets the interface up again */
	if (sess && json_object_get_boolean(get(sess, "managed")) && str(sess, "interface") &&
	    is(str(get(sess, "netifd"), "state"), "unavailable") &&
	    json_object_get_boolean(get(get(sess, "netifd"), "autostart")) && !is(str(sess, "state"), "connected")) {
		json_object *errs = get(get(sess, "netifd"), "errors");
		size_t k;

		for (k = 0; errs && json_object_is_type(errs, json_type_array) && k < json_object_array_length(errs); k++)
			if (is(json_object_get_string(json_object_array_get_idx(errs, k)), "NO_DEVICE"))
				break;
		if (errs && json_object_is_type(errs, json_type_array) && k < json_object_array_length(errs)) {
			snprintf(buf, size, "netifd found no device for %s (NO_DEVICE)", str(sess, "interface"));
			f->reason = "session_stuck";
			f->evidence = buf;
			f->ladder[f->n++] = 1;
			f->ladder[f->n++] = 4;
			f->ladder[f->n++] = 6;
			f->threshold = cfg->session_ms;
			return true;
		}
	}
	/* a session the engine runs (its configuration owns the interface), not one taken down on purpose */
	if (sess && json_object_get_boolean(get(sess, "managed")) && str(sess, "interface") &&
	    (is(str(sess, "state"), "failed") || is(str(sess, "state"), "down") || is(str(sess, "state"), "disconnected")) &&
	    !(get(get(sess, "netifd"), "autostart") && !json_object_get_boolean(get(get(sess, "netifd"), "autostart"))) &&
	    ((!mm && !json_object_get_boolean(get(srv, "mm_expected"))) || registered(mm) || is(mstate, "disabled"))) {	/* proto modemmanager enables it again */
		/* ModemManager still says connected with the session down: a bearer it failed to disconnect, and every new
		 * connect hits it (a field report). One session restart, then the modem's reset - no radio cycle */
		if (is(mstate, "connected")) {
			snprintf(buf, size, "ModemManager holds a connected bearer while the session on %s is %s", str(sess, "interface"),
				 str(sess, "state"));
			f->reason = "mm_bearer_stuck";
			f->evidence = buf;
			f->ladder[f->n++] = 1;
			f->ladder[f->n++] = 4;
			f->ladder[f->n++] = 6;
			f->threshold = cfg->session_ms;
			return true;
		}
		snprintf(buf, size, "session on %s is %s", str(sess, "interface"), str(sess, "state"));
		f->reason = "session_stuck";
		f->evidence = buf;
		f->ladder[f->n++] = 1;
		f->ladder[f->n++] = 3;
		f->ladder[f->n++] = 4;
		f->ladder[f->n++] = 6;
		f->threshold = cfg->session_ms;
		return true;
	}
	/* r33: a USSD on LTE just cost the registration (its fallback to 3G refused): one re-registration soon, not after
	 * the search threshold (the owner's T99, 2026-11-30: «searching» for good after the bot's USSD); then the modem's
	 * own reboot: on r35 it stayed «emergency-only» on the refused 3G cell through the radio off/on and a USB
	 * reconnect that did not cut its power (2026-12-02) */
	if (get(srv, "ussd_fallback") && !registered(mm) && !is(str(mm, "power_state"), "low")) {
		snprintf(buf, size, "ModemManager %s, not registered since a USSD on LTE %llds ago", mstate ? mstate : "unknown",
			 (long long)num(get(srv, "ussd_fallback"), "since_s"));
		f->reason = "ussd_cs_fallback";
		f->evidence = buf;
		f->ladder[f->n++] = 3;
		f->ladder[f->n++] = 4;
		f->threshold = cfg->registration_ms / 2;
		return true;
	}
	/* the network says no: one re-registration, then a hint, never a module reset (R36) */
	if (is(str(mm, "registration"), "denied") && !is(str(mm, "power_state"), "low")) {
		snprintf(buf, size, "the network denied registration (state %s)", mstate ? mstate : "unknown");
		f->reason = "registration_denied";
		f->evidence = buf;
		f->ladder[f->n++] = 3;
		f->threshold = cfg->registration_ms;
		return true;
	}
	if ((is(mstate, "enabled") || is(mstate, "searching")) && !is(str(mm, "power_state"), "low") && !registered(mm)) {
		snprintf(buf, size, "ModemManager %s, not registered", mstate);
		f->reason = "registration_stuck";
		f->evidence = buf;
		f->ladder[f->n++] = 3;
		f->ladder[f->n++] = 4;
		/* a scan on a weak signal outlasts a short threshold; a reset restarts it (R7) */
		f->threshold = is(mstate, "searching") && cfg->search_ms > cfg->registration_ms ? cfg->search_ms :
			       cfg->registration_ms;
		return true;
	}
	return no_internet(srv, mm, sess, cfg, f, buf, size);
}

#define MM_WATCH_MEMO_MS 900000LL	/* how long the levels tried for «no internet» outlive a clear */
#define MM_WATCH_MEMO_MM_MS 3600000LL	/* «ModemManager holds no modem»: its reports take 8 min and more after a reset of
					 * ours, and a forgotten reset would be done again for ever */

/* the findings a step of their own ladder clears for a while: «no internet» (a reconnect restarts the check) and
 * «ModemManager holds no modem» (the control step reports the ports again, MM probes them and the finding waits; the
 * owner's DW5821e in MBIM, 2026-12-09: the control step every 2.4 min for 13 hours, each «succeeded», never the USB
 * reset, never a word that it does not help) */
static bool memorised(const char *reason)
{
	return is(reason, "no_internet") || is(reason, "mm_not_holding") || is(reason, "control_hung");
}

static bool tried(json_object *state, int level)
{
	json_object *t = get(state, "tried");
	size_t i;

	for (i = 0; t && i < json_object_array_length(t); i++)
		if (json_object_get_int(json_object_array_get_idx(t, i)) == level)
			return true;
	return false;
}

static void reset(json_object *state)
{
	static const char *const keys[] = { "reason", "since", "tried", "running", "last_end", "stalled", "evidence",
					    "blocked", "last_start", "ladder", "own_attach_seen", "again_at", "again_refused", NULL };
	int i;

	for (i = 0; keys[i]; i++)
		json_object_object_del(state, keys[i]);
}

/* the resets of the modem and its USB a ladder that ran out tries once more, the strongest first; none for a refused
 * registration, a SIM problem or an operator's restriction. How many, and into out when given */
static int resets(const struct finding *f, json_object *out)
{
	static const int levels[] = { 6, 4 };
	int i, n = 0;
	size_t k;

	for (k = 0; k < sizeof(levels) / sizeof(levels[0]); k++)
		for (i = 0; i < f->n; i++)
			if (f->ladder[i] == levels[k]) {
				n++;
				if (out)
					json_object_array_add(out, json_object_new_int(levels[k]));
			}
	return n;
}

json_object *mm_watch_step(json_object *srv, json_object *state, long long now_ms, int busy,
			   const struct mm_watch_cfg *cfg)
{
	json_object *o = json_object_new_object(), *fo, *ladder, *cand;
	struct finding f;
	char buf[192];
	long long since, due, next = -1;
	int i;

	if (!find(srv, cfg, &f, buf, sizeof(buf))) {
		if (str(state, "reason"))
			json_object_object_add(state, "cleared", json_object_new_string(str(state, "reason")));
		/* «no internet» clears whenever a reconnect makes the check start over, not because traffic came back
		 * (bench 2026-10-20: a UFI with no service and an FM350 with a hung data path got a session reconnect every
		 * 2-3 min for an hour, each «succeeded»): the levels tried are remembered a while and the ladder climbs */
		if (memorised(str(state, "reason")) && get(state, "tried")) {
			json_object_object_add(state, "memo_reason", json_object_new_string(str(state, "reason")));
			json_object_object_add(state, "memo_tried", json_object_get(get(state, "tried")));
			json_object_object_add(state, "memo_at", json_object_new_int64(now_ms));
		}
		reset(state);
		json_object_object_add(o, "finding", NULL);
		json_object_object_add(o, "next_ms", json_object_new_int64(-1));
		return o;
	}
	if (!is(str(state, "reason"), f.reason)) {
		reset(state);
		json_object_object_del(state, "cleared");
		json_object_object_add(state, "reason", json_object_new_string(f.reason));
		json_object_object_add(state, "since", json_object_new_int64(now_ms));
		if (memorised(f.reason) && is(str(state, "memo_reason"), f.reason) && get(state, "memo_tried") &&
		    now_ms - num(state, "memo_at") < (is(f.reason, "mm_not_holding") ? MM_WATCH_MEMO_MM_MS : MM_WATCH_MEMO_MS)) {
			json_object *t = json_object_new_array(), *m = get(state, "memo_tried");
			size_t k;

			for (k = 0; k < json_object_array_length(m); k++)
				json_object_array_add(t, json_object_get(json_object_array_get_idx(m, k)));
			json_object_object_add(state, "tried", t);
		} else {
			json_object_object_add(state, "tried", json_object_new_array());
		}
		json_object_object_del(state, "memo_tried");
		json_object_object_del(state, "memo_at");
		json_object_object_del(state, "memo_reason");
	}
	json_object_object_add(state, "evidence", json_object_new_string(f.evidence ? f.evidence : ""));
	since = num(state, "since");

	fo = json_object_new_object();
	ladder = json_object_new_array();
	json_object_object_add(fo, "reason", json_object_new_string(f.reason));
	json_object_object_add(fo, "evidence", json_object_new_string(f.evidence ? f.evidence : ""));
	json_object_object_add(fo, "since_ms", json_object_new_int64(since));
	for (i = 0; i < f.n; i++)
		json_object_array_add(ladder, json_object_new_int(f.ladder[i]));
	json_object_object_add(fo, "ladder", ladder);
	/* the ladder of this finding for the view: the card's «Исправить» takes its next level (none when blocked), never
	 * its own order of the modem's levels (Gemini's review after r20: a SIM problem has no ladder, a refused
	 * registration only the re-register) */
	if (f.blocked)
		json_object_object_del(state, "ladder");
	else
		json_object_object_add(state, "ladder", json_object_get(ladder));
	if (f.blocked)
		json_object_object_add(fo, "blocked", json_object_new_string(f.blocked));
	json_object_object_add(o, "finding", fo);

	cand = json_object_new_array();
	if (!f.blocked && !busy && !json_object_get_boolean(get(state, "running"))) {
		due = since + f.threshold;
		if (get(state, "last_end") && num(state, "last_end") + cfg->grace_ms > due)
			due = num(state, "last_end") + cfg->grace_ms;
		if (now_ms >= due) {
			for (i = 0; i < f.n; i++)
				if (!tried(state, f.ladder[i]))
					json_object_array_add(cand, json_object_new_int(f.ladder[i]));
			if (!json_object_array_length(cand))
				json_object_object_add(state, "stalled", json_object_new_string(
					is(f.reason, "no_internet") && strstr(f.evidence ? f.evidence : "", "NETDEV WATCHDOG") ?
					"the data path hangs in the USB network driver after a reconnect and a USB reset: check USB autosuspend, the cable and the hub's power (an FM350 over USB has RNDIS compositions only)" :
					is(f.reason, "no_internet") ?
					"carrier restriction: the session has an address but no traffic after a reconnect" :
					is(f.reason, "control_hung") ?
					"the modem's control channel is hung: unplug the modem or power the router off for 15-20 s" :
					is(f.reason, "mm_not_holding") ?
					"ModemManager does not take the modem after a port report and a USB reset: see its log (logread -e ModemManager); a modem in MBIM may come up in its QMI composition" :
					is(f.reason, "registration_denied") ?
					"registration denied: the SIM is barred or not allowed here, or the firmware blocks this country's networks" :
					"every level of the ladder was tried; manual recovery required"));
			/* out of steps: the strongest reset once more after a while (recovery.c caps them per day) */
			if (!json_object_array_length(cand) && resets(&f, NULL)) {
				long long at = num(state, "again_at"), end = num(state, "last_end");

				if (get(state, "again_refused"))
					at = now_ms + cfg->again_ms;
				else if (!at)
					at = (end > since ? end : since) + cfg->again_ms;
				json_object_object_del(state, "again_refused");
				json_object_object_add(state, "again_at", json_object_new_int64(at));
				if (now_ms >= at)
					resets(&f, cand);
				else
					next = at;
			}
		} else {
			next = due;
		}
	}
	json_object_object_add(o, "candidates", cand);
	json_object_object_add(o, "next_ms", json_object_new_int64(next));
	return o;
}

/* the levels tried in their order, each once: a repeated reset is the last one again */
static void tried_last(json_object *t, int level)
{
	size_t i;

	for (i = 0; i < json_object_array_length(t); i++)
		if (json_object_get_int(json_object_array_get_idx(t, i)) == level)
			json_object_array_del_idx(t, i--, 1);
	json_object_array_add(t, json_object_new_int(level));
}

void mm_watch_tried(json_object *state, int level, long long now_ms)
{
	json_object *t = get(state, "tried");

	if (!t) {
		t = json_object_new_array();
		json_object_object_add(state, "tried", t);
	}
	tried_last(t, level);
	json_object_object_add(state, "running", json_object_new_boolean(1));
	json_object_object_add(state, "last_start", json_object_new_int64(now_ms));
	json_object_object_del(state, "own_attach_seen");
	json_object_object_del(state, "again_at");	/* the next one counts from this one's end */
	json_object_object_del(state, "again_refused");
}

/*
 * A new attachment of the modem (its generation grew): a level of this watch made it (a reset, a reboot: running, or
 * started or ended within own_ms) and the episode goes on with its levels tried; or it came back by itself (a hub drop,
 * a replug by hand), and that is a new episode: the levels tried, a stall and the memory of a cleared finding go
 * (Astra's r50 audit, 2026-12-13: a reconnect by hand left the modem stalled, the levels of before still counted).
 * Returns whether the attachment was the watch's own.
 */
bool mm_watch_new_attachment(json_object *state, long long now_ms, long long own_ms)
{
	static const char *const memo[] = { "memo_reason", "memo_tried", "memo_at", "cleared", NULL };
	int i;

	json_object *t = get(state, "tried") ? get(state, "tried") : get(state, "memo_tried");	/* kept through absence */
	int last = json_object_is_type(t, json_type_array) && json_object_array_length(t) ?
		   json_object_get_int(json_object_array_get_idx(t, json_object_array_length(t) - 1)) : -1;

	/* own only after a level that takes the modem off the bus (a modem reset, a rebind, a USB reset, the power), and
	 * one attachment per such level: a session restart's window no longer covers a drop of its own (the r52 audit) */
	if (last >= 4 /* L4 modem reset and up */ && !json_object_get_boolean(get(state, "own_attach_seen")) &&
	    (json_object_get_boolean(get(state, "running")) ||
	     (get(state, "last_start") && now_ms - num(state, "last_start") < own_ms) ||
	     (get(state, "last_end") && now_ms - num(state, "last_end") < own_ms))) {
		json_object_object_add(state, "own_attach_seen", json_object_new_boolean(1));
		return true;
	}
	reset(state);
	for (i = 0; memo[i]; i++)
		json_object_object_del(state, memo[i]);
	return false;
}

void mm_watch_finished(json_object *state, long long now_ms)
{
	json_object_object_add(state, "running", json_object_new_boolean(0));
	json_object_object_add(state, "last_end", json_object_new_int64(now_ms));
}

void mm_watch_skip(json_object *state, int level, const char *why)
{
	json_object *t = get(state, "tried");
	char line[256];

	if (!t) {
		t = json_object_new_array();
		json_object_object_add(state, "tried", t);
	}
	tried_last(t, level);
	if (str(state, "stalled"))	/* the repeated reset refused: asked again in as long */
		json_object_object_add(state, "again_refused", json_object_new_boolean(1));
	snprintf(line, sizeof(line), "L%d: %s", level, why ? why : "refused");
	json_object_object_add(state, "blocked", json_object_new_string(line));
}

json_object *mm_watch_view(json_object *state, long long now_ms)
{
	json_object *o = json_object_new_object();
	const char *st = !str(state, "reason") ? "ok" : json_object_get_boolean(get(state, "running")) ? "recovering" :
			 str(state, "stalled") ? "stalled" : "watching";

	json_object_object_add(o, "state", json_object_new_string(st));
	if (str(state, "reason")) {
		json_object_object_add(o, "reason", json_object_new_string(str(state, "reason")));
		json_object_object_add(o, "evidence", json_object_new_string(str(state, "evidence") ? str(state, "evidence") : ""));
		json_object_object_add(o, "for_s", json_object_new_int64((now_ms - num(state, "since")) / 1000));
		json_object_object_add(o, "tried", json_object_get(get(state, "tried")));
		/* the next level of this finding's ladder not tried yet: what a press of «Исправить» may run (no key: none) */
		if (!str(state, "stalled") && json_object_is_type(get(state, "ladder"), json_type_array)) {
			json_object *l = get(state, "ladder");
			size_t k;

			for (k = 0; k < json_object_array_length(l); k++) {
				int lv = json_object_get_int(json_object_array_get_idx(l, k));

				if (!tried(state, lv)) {
					json_object_object_add(o, "next_level", json_object_new_int(lv));
					break;
				}
			}
		}
	}
	if (str(state, "stalled"))
		json_object_object_add(o, "stalled", json_object_new_string(str(state, "stalled")));
	if (str(state, "blocked"))
		json_object_object_add(o, "blocked", json_object_new_string(str(state, "blocked")));
	return o;
}

void mm_kicks_reported(json_object *e, int kicks, long long now_ms)
{
	json_object_object_add(e, "kicks", json_object_new_int(kicks));
	json_object_object_add(e, "last", json_object_new_int64(now_ms));
	json_object_object_add(e, "last_report", json_object_new_int64(now_ms));
}

/* without this the finding went off with the last report, and the USB reset never came (a tester's T99W175, 2026-12-25) */
bool mm_kicks_spent(json_object *e, long long now_ms, long long wait_ms, long long step_ms, long long *next)
{
	long long at;

	if (get(e, "spent"))
		return false;
	if (!get(e, "asked")) {
		if (now_ms - num(e, "last_report") < wait_ms)
			return false;
		json_object_object_add(e, "asked", json_object_new_int64(now_ms));
	}
	at = num(e, "asked") + 2 * step_ms;
	if (now_ms >= at) {
		json_object_object_add(e, "spent", json_object_new_boolean(1));
		return true;
	}
	if (*next < 0 || at < *next)
		*next = at;
	return false;
}

void mm_kicks_mark(json_object *srv, json_object *absent, const char *id)
{
	json_object *e = absent && id ? get(absent, id) : NULL;

	if (e && get(e, "spent"))
		json_object_object_add(srv, "mm_spent", json_object_new_boolean(1));
}
