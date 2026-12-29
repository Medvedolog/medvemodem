/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Data sessions (spec 16, 19), bring-up jobs, netifd event tracking,
 * connect/freeze/forget/priority handlers, and native AT dial (spec 19.4).
 * Extracted from medvemodemd.c (core split stage 4).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <net/if.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <json-c/json.h>
#include <libubox/blobmsg_json.h>
#include <libubox/ulog.h>
#include <libubox/uloop.h>
#include <libubus.h>

#include "at.h"
#include "cfgplan.h"
#include "cfgtxn.h"
#include "classify.h"
#include "dial.h"
#include "dial_at.h"
#include "failover.h"
#include "history.h"
#include "lease.h"
#include "mm_paths.h"
#include "netcfg.h"
#include "profile.h"
#include "registry.h"
#include "roles.h"
#include "session.h"
#include "ucistore.h"
#include "daemon.h"
#include "core_config.h"
#include "core_at.h"
#include "core_mm.h"
#include "core_session.h"

#define MM_JOB_TICK_MS 2000
#define MM_RELEASE_MM_MS 30000

const char *proto_dir = NETIFD_PROTO_DIR;
int budget_override_ms;		/* -B, for tests */
json_object *sessions;		/* device_id -> session state */
static struct ubus_event_handler netifd_events;
static json_object *netifd_pending;	/* interfaces with an event to look at */
static struct uloop_timeout netifd_timer;
enum job_phase { JOB_RELOAD, JOB_RELEASE_MM, JOB_ADOPT, JOB_QSECTION, JOB_IFUP, JOB_WAIT, JOB_QRELEASE };
static struct {
	bool active, deferred, inhibit, qmodem, adopted, aliased;
	bool helper;	/* a QModem helper this job started has not answered yet */
	char qsection[64];
	char device_id[160], iface[32], proto[24], txn[24];
	long long generation, started, deadline;
	enum job_phase phase;
	struct ubus_context *ctx;
	struct ubus_request_data req;
	json_object *steps, *last;
} job;
static struct uloop_timeout job_timer;

static void job_prepare_backend(void);
static void job_adopted(int status);
static void job_aliased(int status);

bool bringup_busy(const char *id)
{
	return (job.active && !strcmp(job.device_id, id)) || pending_release_for(id);
}
bool job_is_active(void)
{
	return job.active;
}
bool job_in_reload(void)
{
	return job.active && job.phase == JOB_RELOAD;
}
const char *bringup_qmodem_section(void)
{
	return job.active && job.qmodem && job.qsection[0] ? job.qsection : NULL;
}
bool job_for(const char *id)
{
	return job.active && id && !strcmp(job.device_id, id);
}
bool job_qmodem_for(const char *id)
{
	return job.active && job.qmodem && id && !strcmp(job.device_id, id);
}

/* ---- data sessions (spec 16, 19) ---- */

void ubus_json_cb(struct ubus_request *req, int type, struct blob_attr *msg)
{
	json_object **out = req->priv;
	char *text;

	(void)type;
	if (!msg || *out)
		return;
	text = blobmsg_format_json(msg, true);
	if (text) {
		*out = json_tokener_parse(text);
		free(text);
	}
}

/* call a netifd interface object; NULL when netifd has no such interface */
/*
 * Audit M07: these calls are synchronous on the engine's own ubus context (2 s each). A netifd that stops answering
 * would stack them, interface after interface, and hold the event loop (timers, pages). After a timeout the engine
 * stops asking for NETIFD_SLOW_MS: a status is answered from the last one netifd gave for that interface, an
 * action (up, down) fails at once and is tried again later by its own timer.
 */
#define NETIFD_SLOW_MS 30000
static long long netifd_slow_until = -1;
static json_object *netifd_last;		/* interface -> its last status */

json_object *netifd_call(const char *iface, const char *method)
{
	struct ubus_context *ctx = &conn.ctx;
	struct blob_buf args = { 0 };
	json_object *out = NULL;
	bool status = !strcmp(method, "status");
	long long now = now_mono_ms();
	char path[64];
	uint32_t id;
	int rc;

	if (!ubus_up)
		return NULL;
	if (netifd_slow_until >= 0 && now < netifd_slow_until) {
		json_object *last = status && netifd_last ? json_object_object_get(netifd_last, iface) : NULL;

		return last ? deep_copy_or_null(last) : NULL;
	}
	snprintf(path, sizeof(path), "network.interface.%s", iface);
	if (ubus_lookup_id(ctx, path, &id))
		return NULL;
	blob_buf_init(&args, 0);
	rc = ubus_invoke(ctx, id, method, args.head, ubus_json_cb, &out, 2000);
	blob_buf_free(&args);
	if (rc == UBUS_STATUS_TIMEOUT) {
		if (netifd_slow_until < 0 || now >= netifd_slow_until)
			ULOG_WARN("netifd did not answer %s %s in 2 s: not asked for %d s\n", iface, method, NETIFD_SLOW_MS / 1000);
		netifd_slow_until = now_mono_ms() + NETIFD_SLOW_MS;
		json_object_put(out);
		return NULL;
	}
	if (rc && !out)
		return NULL;
	if (status && out) {
		if (!netifd_last)
			netifd_last = json_object_new_object();
		/* a bounded book: the interfaces this engine looks at, cleared when it grows past them */
		if (json_object_object_length(netifd_last) >= 64 && !json_object_object_get(netifd_last, iface)) {
			json_object_put(netifd_last);
			netifd_last = json_object_new_object();
		}
		json_object_object_add(netifd_last, iface, deep_copy_or_null(out));
	}
	return out ? out : json_object_new_object();
}

json_object *assess(const char *iface)
{
	json_object *main = netifd_call(iface, "status"), *children = json_object_new_object(), *a;
	/* v6: QModem's IPv6 twin; _dns: the network's DNS mgr_mbimdns.c added (r34.1) */
	static const char *const suffix[] = { "_4", "_6", "v6", "_dns" };
	char child[48];
	size_t i;

	for (i = 0; i < 4; i++) {
		json_object *st;
		snprintf(child, sizeof(child), "%s%s", iface, suffix[i]);
		if ((st = netifd_call(child, "status")))
			json_object_object_add(children, child, st);
	}
	a = mm_session_assess(main, children);
	json_object_put(main);
	json_object_put(children);
	return a;
}

const char *jstr(json_object *o, const char *key)
{
	json_object *v = NULL;
	return o && json_object_object_get_ex(o, key, &v) && json_object_is_type(v, json_type_string) ?
		json_object_get_string(v) : NULL;
}

/* record and broadcast a session state change of a device */
void session_set(const char *id, const char *state, const char *iface, const char *proto,
			const char *reason, json_object *assessment)
{
	json_object *old = json_object_object_get(sessions, id), *s = json_object_new_object();
	const char *prev = jstr(old, "state");
	bool changed = !prev || strcmp(prev, state);

	json_object_object_add(s, "state", json_object_new_string(state));
	if (iface)
		json_object_object_add(s, "interface", json_object_new_string(iface));
	if (proto)
		json_object_object_add(s, "proto", json_object_new_string(proto));
	json_object_object_add(s, "since", changed || !json_object_object_get(old, "since") ?
			       json_object_new_int64((long long)time(NULL)) : json_object_get(json_object_object_get(old, "since")));
	if (reason)
		json_object_object_add(s, "reason", json_object_new_string(reason));
	if (assessment)
		json_object_object_add(s, "netifd", json_object_get(assessment));
	/* netifd's uptime is read only when something changes: keep the moment the interface came up and
	 * serve the uptime from it (it read 0 forever: the reading taken at the connect) */
	if (assessment && json_object_object_get(assessment, "uptime"))
		json_object_object_add(s, "up_at", json_object_new_int64((long long)time(NULL) -
				       json_object_get_int64(json_object_object_get(assessment, "uptime"))));
	else if (!changed && json_object_object_get(old, "up_at"))
		json_object_object_add(s, "up_at", json_object_get(json_object_object_get(old, "up_at")));
	/* its network inside the LAN: looked at when it comes up (mgr_clash.c) */
	if (!strcmp(state, "connected")) {
		json_object *c = changed && assessment ? clash_check(id, assessment) :
				 json_object_get(json_object_object_get(old, "clash"));

		if (c)
			json_object_object_add(s, "clash", c);
	}
	json_object_object_add(sessions, id, s);
	if (!changed)
		return;
	ULOG_INFO("session %s: %s%s%s\n", id, state, reason ? ": " : "", reason ? reason : "");
	if (!strcmp(state, "connected") || !strcmp(state, "disconnected") || !strcmp(state, "failed"))
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(),
			       !strcmp(state, "connected") ? "session-up" : !strcmp(state, "failed") ? "session-failed" : "session-down",
			       iface);
	history_dirty = true;
	{
		json_object *e = json_object_new_object();
		json_object_object_add(e, "device_id", json_object_new_string(id));
		json_object_object_add(e, "state", json_object_new_string(state));
		if (iface)
			json_object_object_add(e, "interface", json_object_new_string(iface));
		if (reason)
			json_object_object_add(e, "reason", json_object_new_string(reason));
		broadcast("medvemodem.session", e);
		json_object_put(e);
	}
	watch_sync();	/* a session going down may be a finding */
}

static void job_log(const char *step, const char *detail)
{
	json_object *e = json_object_new_object();

	json_object_object_add(e, "ms", json_object_new_int64(now_mono_ms() - job.started));
	json_object_object_add(e, "step", json_object_new_string(step));
	if (detail)
		json_object_object_add(e, "detail", json_object_new_string(detail));
	json_object_array_add(job.steps, e);
}

static void job_finish(const char *result, const char *reason)
{
	json_object *o = json_object_new_object();
	const char *id = job.device_id;

	uloop_timeout_cancel(&job_timer);
	job_log(result, reason);
	/* a failed bring-up takes back what it handed to QModem */
	if (!strcmp(result, "failed") && job.qmodem && job.adopted && job.qsection[0]) {
		char script[300];
		const char *argv[] = { script, "remove", job.qsection, NULL };

		qmodem_scan_script(script, sizeof(script));
		job_log(hook_run(argv, NULL) ? "qmodem-remove" : "qmodem-remove-skipped", job.qsection);
	}
	/* a failed bring-up keeps the configuration it wrote and takes its interface down through
	 * netifd's ubus object: a rollback (and the next try's commit) each cost a `network reload`,
	 * which also reloads wireless (hostapd, wpa_supplicant) on every attempt (field 2026-10-12).
	 * The operator's release takes the configuration back. */
	if (!strcmp(result, "failed") && job.iface[0] && !job.qmodem) {
		json_object *r = netifd_call(job.iface, "down");

		job_log("ifdown", r ? (job.txn[0] ? "configuration kept" : NULL) : "netifd did not answer");
		json_object_put(r);
	}
	session_set(id, !strcmp(result, "connected") ? "connected" : !strcmp(result, "failed") ? "failed" : "idle",
		    job.iface[0] ? job.iface : NULL, job.proto[0] ? job.proto : NULL, reason, job.last);
	json_object_object_add(o, "device_id", json_object_new_string(id));
	json_object_object_add(o, "result", json_object_new_string(result));
	if (reason)
		json_object_object_add(o, "reason", json_object_new_string(reason));
	if (job.iface[0])
		json_object_object_add(o, "interface", json_object_new_string(job.iface));
	if (job.proto[0])
		json_object_object_add(o, "proto", json_object_new_string(job.proto));
	if (job.txn[0])
		json_object_object_add(o, "txn", json_object_new_string(job.txn));
	json_object_object_add(o, "netifd", json_object_get(job.last));
	json_object_object_add(o, "steps", json_object_get(job.steps));
	json_object_object_add(o, "elapsed_ms", json_object_new_int64(now_mono_ms() - job.started));
	if (job.deferred) {
		reply_json(job.ctx, &job.req, NULL, o);
		ubus_complete_deferred_request(job.ctx, &job.req, UBUS_STATUS_OK);
	}
	broadcast("medvemodem.bringup", o);
	json_object_put(o);
	json_object_put(job.steps);
	json_object_put(job.last);
	memset(&job, 0, sizeof(job));
}

/* every step re-checks the attachment generation (spec 4.1) */
static bool job_device_ok(void)
{
	json_object *rec = mm_registry_find(&registry, job.device_id), *g = NULL;

	return rec && json_object_get_boolean(json_object_object_get(rec, "present")) &&
	       json_object_object_get_ex(rec, "generation", &g) && json_object_get_int64(g) == job.generation;
}

static void job_step(void)
{
	long long now = now_mono_ms();
	const char *state;
	char proto_buf[32];

	if (!job.active)
		return;
	if (!job_device_ok()) {
		job_finish("aborted", "the modem was removed or re-attached during bring-up");
		return;
	}
	if (job.phase == JOB_RELOAD || job.phase == JOB_QRELEASE)
		return;	/* job_after_reload, bringup_after_qmodem continue (the helper has its own limit) */
	if (job.phase == JOB_RELEASE_MM) {
		if (!mm_devices || !json_object_object_get(mm_devices, job.device_id)) {
			job_log("modemmanager-released", NULL);
			job_prepare_backend();
		} else if (now >= job.deadline) {
			job_finish("failed", "ModemManager did not let go of the modem (inhibition did not take effect)");
		} else {
			/* a full ModemManager read every 3 s, not back to back every second (audit 2026-10-20) */
			mm_schedule(0);
			uloop_timeout_set(&job_timer, 3000);
		}
		return;
	}
	if (job.phase == JOB_ADOPT) {
		json_object *rec = mm_registry_find(&registry, job.device_id);
		const char *qsec = qmodem_section_of(rec), *att = jstr(rec, "attachment_id");

		if (qsec) {
			job.phase = JOB_QSECTION;
			uloop_timeout_set(&job_timer, 0);
		} else {
			const char *argv[] = { NULL, "add", att ? att + 4 : "", "usb", "0", NULL };
			char script[300];

			qmodem_scan_script(script, sizeof(script));
			argv[0] = script;
			if (hook_run(argv, job_adopted)) {
				job.helper = true;
				job_log("qmodem-add", att ? att + 4 : NULL);
			} else if (now >= job.deadline) {
				/* bounded (audit 2026-10-20): a helper that never frees up ends the bring-up */
				job_finish("failed", "QModem's helper never became free");
				return;
			} else {
				uloop_timeout_set(&job_timer, 1000);	/* the helper is busy: try again */
			}
		}
		return;
	}
	if (job.phase == JOB_QSECTION) {
		json_object *rec = mm_registry_find(&registry, job.device_id);
		const char *qsec = qmodem_section_of(rec);

		if (qsec) {
			json_object *qs = qmodem_section_obj(qsec);
			const char *alias = jstr(qs, "alias");

			snprintf(job.qsection, sizeof(job.qsection), "%s", qsec);
			if (!job.aliased && job.iface[0] && strcmp(job.iface, qsec) && (!alias || strcmp(alias, job.iface))) {
				/* QModem's interface under our name (mm<N>, the owner 2026-10-16): its alias, and its dial
				 * started again under it; the interfaces left under the old name go with the stale sync */
				const char *argv[] = { reload_hook, "qmodem-alias", qsec, job.iface, NULL };

				if (!strcmp(reload_hook, "none") || hook_run(argv, job_aliased)) {
					job.helper = true;
					job_log("qmodem-alias", job.iface);
					if (!strcmp(reload_hook, "none"))
						job_aliased(0);
				} else if (now >= job.deadline) {
					/* bounded (audit 2026-10-20): a helper that never frees up ends the bring-up */
					job_finish("failed", "QModem's helper never became free");
					return;
				} else {
					uloop_timeout_set(&job_timer, 1000);	/* the helper is busy: try again */
				}
				return;
			}
			if (!job.iface[0])
				snprintf(job.iface, sizeof(job.iface), "%s", alias && *alias && strcmp(alias, "-") ? alias : qsec);
			job_log("qmodem-section", qsec);
			/* QModem dials and creates its interface itself: only watch */
			job.phase = JOB_WAIT;
			job.deadline = now + (budget_override_ms > 0 ? budget_override_ms : mm_session_budget_ms("qmodem"));
			session_set(job.device_id, "connecting", job.iface, job.proto, NULL, NULL);
			uloop_timeout_set(&job_timer, 0);
		} else if (now >= job.deadline) {
			job_finish("failed", "QModem did not take the modem (no modem-device section appeared)");
		} else {
			uloop_timeout_set(&job_timer, 1000);
		}
		return;
	}
	json_object_put(job.last);
	job.last = assess(job.iface);
	state = jstr(job.last, "state");
	if (!strcmp(state, "connected")) {
		job_finish("connected", NULL);
		return;
	}
	if (job.phase == JOB_IFUP) {
		json_object *r;
		if (!strcmp(state, "missing")) {
			if (now >= job.deadline)
				job_finish("failed", "netifd did not create the interface");
			else
				uloop_timeout_set(&job_timer, 500);
			return;
		}
		r = netifd_call(job.iface, "up");
		job_log("ifup", r ? NULL : "netifd did not answer");
		json_object_put(r);
		job.phase = JOB_WAIT;
		session_set(job.device_id, "connecting", job.iface, job.proto, NULL, job.last);
	} else if (!job.qmodem && !strcmp(state, "down") && json_object_array_length(json_object_object_get(job.last, "errors")) &&
		   json_object_object_get(job.last, "autostart") &&
		   !json_object_get_boolean(json_object_object_get(job.last, "autostart"))) {
		/* the protocol handler gave up (proto_block_restart): netifd will not try again by itself,
		 * so the rest of the budget is only waiting (field 2026-10-12: MM_CONNECT_FAILED, then 53 s) */
		char why[160];

		snprintf(why, sizeof(why), "the protocol handler gave up; netifd: %s",
			 json_object_get_string(json_object_array_get_idx(json_object_object_get(job.last, "errors"), 0)));
		job_finish("failed", why);
		return;
	} else if (!job.qmodem && (!strcmp(state, "unavailable") ||
				   json_object_array_length(json_object_object_get(job.last, "errors"))) &&
		   iface_proto_unknown(job.iface, proto_buf, sizeof(proto_buf))) {
		char why[160];

		snprintf(why, sizeof(why), "netifd has no protocol handler %s (installed after the network started): "
			 "restart the router", proto_buf);
		proto_unknown_say(job.device_id, job.iface);
		job_finish("failed", why);
		return;
	} else if (now >= job.deadline) {
		char why[160];
		json_object *errs = json_object_object_get(job.last, "errors");
		snprintf(why, sizeof(why), "no address and default route within %d s%s%s",
			 ((budget_override_ms > 0 ? budget_override_ms : mm_session_budget_ms(job.proto)) + 999) / 1000,
			 errs && json_object_array_length(errs) ? "; netifd: " : "",
			 errs && json_object_array_length(errs) ? json_object_get_string(json_object_array_get_idx(errs, 0)) : "");
		job_finish("failed", why);
		return;
	}
	uloop_timeout_set(&job_timer, MM_JOB_TICK_MS);
}

static void job_fired(struct uloop_timeout *t)
{
	(void)t;
	job_step();
}

/* after ModemManager let go (or was never involved): QModem adopts, or netifd */
static void job_prepare_backend(void)
{
	if (job.qmodem) {
		job.phase = JOB_ADOPT;
		job.deadline = now_mono_ms() + 90000;	/* QModem retries a slow modem up to 5 x 8 s */
	} else {
		job.phase = JOB_IFUP;
		job.deadline = now_mono_ms() + (budget_override_ms > 0 ? budget_override_ms : mm_session_budget_ms(job.proto));
	}
	uloop_timeout_set(&job_timer, 0);
}

/*
 * Is a helper's answer this job's? The modem it was started for may be gone and its job ended while QModem was still at
 * it; the job running now is then another modem's (r4: its bring-up was moved to QModem's steps and stood there 90 s).
 */
static bool job_helper_answered(void)
{
	bool mine = job.active && job.helper;

	job.helper = false;
	if (!mine)
		ULOG_INFO("QModem's helper answered after the bring-up it was started for had ended\n");
	return mine;
}

static void job_aliased(int status)
{
	char d[32];

	if (!job_helper_answered())
		return;
	snprintf(d, sizeof(d), "exit %d", status);
	job_log("qmodem-alias-done", d);
	job.aliased = true;	/* the alias is set: the next look at the section only watches */
	uloop_timeout_set(&job_timer, 0);
}

static void job_adopted(int status)
{
	char d[32];

	if (!job_helper_answered())
		return;
	snprintf(d, sizeof(d), "exit %d", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
	job_log("qmodem-add-done", d);
	job.adopted = true;
	job.phase = JOB_QSECTION;
	uloop_timeout_set(&job_timer, 0);
}

void job_after_reload(void)
{
	job_log("reloaded", NULL);
	inhibits_sync();
	if (job.inhibit && mm_devices && json_object_object_get(mm_devices, job.device_id)) {
		/* ModemManager has the modem: wait until the inhibition makes it let go */
		job.phase = JOB_RELEASE_MM;
		job.deadline = now_mono_ms() + MM_RELEASE_MM_MS;
		job_log("inhibit-modemmanager", NULL);
		mm_schedule(0);
		uloop_timeout_set(&job_timer, 1000);
		return;
	}
	job_prepare_backend();
}

/* netifd events: wake the job, or refresh the state of a managed interface */
static void netifd_event(struct ubus_context *ctx, struct ubus_event_handler *ev, const char *type, struct blob_attr *msg)
{
	char *text = blobmsg_format_json(msg, true);
	json_object *o = text ? json_tokener_parse(text) : NULL;
	const char *iface = jstr(o, "interface");

	(void)ctx; (void)ev; (void)type;
	free(text);
	if (iface && json_object_array_length(netifd_pending) < 32) {
		char base[32];
		size_t n = strlen(iface);
		snprintf(base, sizeof(base), "%s", iface);
		if (n > 2 && n < sizeof(base) && ((base[n - 2] == '_' && (base[n - 1] == '4' || base[n - 1] == '6')) ||
						  (base[n - 2] == 'v' && base[n - 1] == '6')))
			base[n - 2] = '\0';
		else if (n > 4 && n < sizeof(base) && !strcmp(base + n - 4, "_dns"))	/* r34.1: mgr_mbimdns.c's part */
			base[n - 4] = '\0';
		json_object_array_add(netifd_pending, json_object_new_string(base));
		/* out of the event callback before calling netifd back */
		uloop_timeout_set(&netifd_timer, 0);
	}
	json_object_put(o);
}

/* device whose managed interface this is, or NULL */
static const char *device_of_interface(const char *iface)
{
	json_object *devs = json_object_object_get(cfg.ledger, "devices");

	if (devs) {
		json_object_object_foreach(devs, id, led)
			if (jstr(led, "interface") && !strcmp(jstr(led, "interface"), iface))
				return id;
	}
	return NULL;
}

static void refresh_interface(const char *iface)
{
	const char *id = device_of_interface(iface), *state, *prev;
	json_object *a, *led;

	if (!id)
		return;
	led = mm_cfgtxn_ledger(&cfg, id);
	a = assess(iface);
	state = jstr(a, "state");
	prev = jstr(json_object_object_get(sessions, id), "state");
	if (!strcmp(state, "connected"))
		session_set(id, "connected", iface, mm_netcfg_ledger_proto(led), NULL, a);
	else if (prev && !strcmp(prev, "connected"))
		session_set(id, "disconnected", iface, mm_netcfg_ledger_proto(led), "netifd reports the interface down", a);
	else if (!prev)
		session_set(id, !strcmp(state, "connecting") ? "connecting" : "idle", iface, mm_netcfg_ledger_proto(led), NULL, a);
	json_object_put(a);
	json_object_put(led);
}

static void netifd_fired(struct uloop_timeout *t)
{
	json_object *list = netifd_pending;
	size_t i;

	(void)t;
	netifd_pending = json_object_new_array();
	for (i = 0; i < json_object_array_length(list); i++) {
		const char *iface = json_object_get_string(json_object_array_get_idx(list, i));
		size_t j;
		bool dup = false;

		for (j = 0; j < i; j++)
			dup = dup || !strcmp(iface, json_object_get_string(json_object_array_get_idx(list, j)));
		if (dup)
			continue;
		if (job.active && !strcmp(iface, job.iface)) {
			if (job.phase != JOB_RELOAD)
				job_step();
		} else {
			refresh_interface(iface);
		}
	}
	json_object_put(list);
}

/* look at every managed interface once, when ubus is up */
static void sessions_initial(void)
{
	json_object *devs = json_object_object_get(cfg.ledger, "devices");

	if (!devs)
		return;
	json_object_object_foreach(devs, id, led) {
		(void)id;
		if (jstr(led, "interface"))
			json_object_array_add(netifd_pending, json_object_new_string(jstr(led, "interface")));
	}
	uloop_timeout_set(&netifd_timer, 0);
}

enum { BU_ID, BU_WAIT, __BU_MAX };
const struct blobmsg_policy bringup_policy[2] = {
	[BU_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[BU_WAIT] = { .name = "wait", .type = BLOBMSG_TYPE_BOOL },
};

/* a bring-up's first steps (configuration, reload); false with result and reason in o when it cannot start */
static bool bringup_txn(json_object *rec, json_object *o);

static void bringup_after_qmodem(int status)
{
	json_object *rec, *o, *r;
	const char *choice, *preferred;
	bool auto_mm;
	char d[32];

	if (!job_helper_answered())
		return;
	snprintf(d, sizeof(d), "exit %d", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
	job_log(job.qsection[0] ? "qmodem-remove-done" : "qmodem-release-no-section", d);
	qmodem_global_sync();
	rec = mm_registry_find(&registry, job.device_id);
	if (!rec || !job_device_ok()) {
		job_finish("aborted", "the modem was removed or re-attached during bring-up");
		return;
	}
	if (qmodem_section_of(rec)) {
		job_finish("failed", "QModem kept its section for this modem");
		return;
	}
	mm_history_add(&history, job.device_id, (long long)time(NULL), now_mono_ms(), "qmodem-release",
		       job.qsection[0] ? job.qsection : "no modem-device section existed; clearing failed handoff");
	history_dirty = true;
	choice = jstr(decision_of(job.device_id), "backend");
	preferred = jstr(json_object_object_get(rec, "profile"), "prefer_owner");
	auto_mm = choice && !strcmp(choice, "auto") && preferred && !strcmp(preferred, "modemmanager");
	if ((choice && !strcmp(choice, "modemmanager")) || auto_mm) {
		/* explicit MM and MM-first auto both clear our ledger/inhibition,
		 * then wait for ModemManager to rediscover and take the modem. */
		r = mm_cfgtxn_run(&cfg, job.device_id, NULL, NULL, false, now_mono_ms());
		job_log("released", status_of(r));
		json_object_put(r);
		mm_return_wait(job.device_id, job.generation);
		inhibits_sync();
		mm_schedule(0);
		job_finish("released", "QModem handoff cleared; waiting for ModemManager to take the modem");
		return;
	}
	o = json_object_new_object();
	if (!bringup_txn(rec, o))
		job_finish("failed", jstr(o, "reason") ? jstr(o, "reason") : "the configuration was refused");
	json_object_put(o);
}

bool bringup_go(json_object *rec, json_object *o)
{
	char sec[64];

	if (frozen(jstr(rec, "device_id"))) {
		json_object_object_add(o, "result", json_object_new_string("refused"));
		json_object_object_add(o, "reason", json_object_new_string("the modem is frozen by the operator"));
		return false;
	}
	if (qmodem_leaving(rec, sec, sizeof(sec))) {
		char script[300];
		const char *argv[] = { script, "remove", sec, NULL };
		json_object *g = NULL;
		bool have_section = sec[0] != '\0';

		if (have_section) {
			qmodem_scan_script(script, sizeof(script));
			if (!hook_run(argv, bringup_after_qmodem)) {
				json_object_object_add(o, "result", json_object_new_string("busy"));
				json_object_object_add(o, "reason", json_object_new_string("QModem's helper is busy; try again"));
				return false;
			}
		}
		memset(&job, 0, sizeof(job));
		job.active = true;
		job.started = now_mono_ms();
		job.steps = json_object_new_array();
		job.phase = JOB_QRELEASE;
		job.helper = true;
		snprintf(job.device_id, sizeof(job.device_id), "%s", jstr(rec, "device_id"));
		snprintf(job.qsection, sizeof(job.qsection), "%s", sec);
		json_object_object_get_ex(rec, "generation", &g);
		job.generation = json_object_get_int64(g);
		job_log(have_section ? "qmodem-remove" : "qmodem-remove-skipped",
			have_section ? sec : "QModem never created a modem-device section");
		ULOG_INFO("%s: the operator chose %s; %s\n", job.device_id,
			  jstr(decision_of(job.device_id), "backend"),
			  have_section ? "QModem lets go of its section first" :
			  "clearing a failed QModem handoff with no section to release");
		session_set(job.device_id, "configuring", NULL, NULL, NULL, NULL);
		/* No QModem section was ever created: clear our stale selection/lease
		 * immediately instead of waiting for a helper that has nothing to remove. */
		if (!have_section)
			bringup_after_qmodem(0);
		return true;
	}
	return bringup_txn(rec, o);
}

/*
 * OpenWrt's own uqmi or umbim left hanging on this modem's control port (the owner's DW5821e, r50 2026-12-09: a «uqmi
 * --uim-get-sim-state» of the old interface held cdc-wdm0 after its proto changed; no session, ModemManager locked out,
 * only a reboot or a kill by hand freed it). Stopped when the engine sets the modem's interface up again: only those two
 * programs, only with this modem's port after -d, only alive 20 s and more (a live call ends in a few seconds). Never
 * another program, never a frozen modem.
 */
void stale_helpers_stop(const char *id)
{
	json_object *rec = registry.devices ? json_object_object_get(registry.devices, id) : NULL;
	json_object *ctl = json_object_object_get(json_object_object_get(rec, "ports"), "control");
	double up = 0;
	long hz = sysconf(_SC_CLK_TCK);
	/* the tests shorten the 20 s */
	double age = getenv("MEDVEMODEM_STALE_HELPER_S") ? atof(getenv("MEDVEMODEM_STALE_HELPER_S")) : 20;
	FILE *f;
	DIR *d;
	struct dirent *de;

	if (!ctl || !json_object_array_length(ctl) || frozen(id) || hz <= 0 || !(f = fopen("/proc/uptime", "r")))
		return;
	if (fscanf(f, "%lf", &up) != 1)
		up = 0;
	fclose(f);
	if (up <= 0 || !(d = opendir("/proc")))
		return;
	while ((de = readdir(d))) {
		char path[64], comm[32] = "", cmd[512], stat[1024], *rp;
		size_t n, cn, i, k;
		unsigned long long start = 0;
		pid_t pid = (pid_t)atol(de->d_name);

		if (pid <= 1)
			continue;
		snprintf(path, sizeof(path), "/proc/%d/comm", (int)pid);
		if (!(f = fopen(path, "r")))
			continue;
		if (!fgets(comm, sizeof(comm), f))
			comm[0] = '\0';
		fclose(f);
		comm[strcspn(comm, "\n")] = '\0';
		if (strcmp(comm, "uqmi") && strcmp(comm, "umbim"))
			continue;
		snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
		if (!(f = fopen(path, "r")))
			continue;
		cn = fread(cmd, 1, sizeof(cmd) - 1, f);
		fclose(f);
		cmd[cn] = '\0';
		snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
		if (!(f = fopen(path, "r")))
			continue;
		n = fread(stat, 1, sizeof(stat) - 1, f);
		fclose(f);
		stat[n] = '\0';
		/* field 22, starttime, counted after the «(comm)» that may hold spaces */
		if ((rp = strrchr(stat, ')'))) {
			for (k = 0, i = 0; rp[i] && k < 20; i++)
				if (rp[i] == ' ')
					k++;
			start = strtoull(rp + i, NULL, 10);
		}
		if (!start || up - (double)start / (double)hz < age)
			continue;
		/* the argv: «-d» then this modem's port */
		for (i = 0; i + 1 < cn; i += strlen(cmd + i) + 1) {
			const char *arg = cmd + i, *next = cmd + i + strlen(cmd + i) + 1;

			if (next >= cmd + cn || (strcmp(arg, "-d") && strcmp(arg, "--device")))
				continue;
			for (k = 0; k < json_object_array_length(ctl); k++) {
				const char *node = json_object_get_string(json_object_array_get_idx(ctl, k)), *b = node ? strrchr(node, '/') : NULL;
				const char *nb = strrchr(next, '/');

				if (node && !strcmp(nb ? nb + 1 : next, b ? b + 1 : node)) {
					char what[96];

					ULOG_WARN("%s: %s (pid %d) hung on %s for %.0f s: stopped before its interface is set up again\n",
						  id, comm, (int)pid, next, up - (double)start / (double)hz);
					snprintf(what, sizeof(what), "%s (pid %d) on %s", comm, (int)pid, next);
					mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "helper-stopped", what);
					history_dirty = true;
					kill(pid, SIGTERM);
					break;
				}
			}
			break;
		}
	}
	closedir(d);
}

/* the transaction and the job after it; a job already running (QModem let go first) goes on */
static bool bringup_txn(json_object *rec, json_object *o)
{
	json_object *r, *arg, *gen = NULL, *g = NULL, *pk = NULL;
	const char *st;

	arg = desire_arg(rec);
	r = mm_cfgtxn_run(&cfg, jstr(rec, "device_id"), desire, arg, false, now_mono_ms());
	json_object_put(arg);
	config_note(r, "bringup");
	st = status_of(r);
	if (!strcmp(st, "committed") || !strcmp(st, "unchanged"))
		stale_helpers_stop(jstr(rec, "device_id"));
	if (strcmp(st, "committed") && strcmp(st, "unchanged")) {
		json_object_object_add(o, "result", json_object_new_string(!strcmp(st, "refused") ? "refused" : "failed"));
		json_object_object_add(o, "reason", json_object_get(json_object_object_get(r, json_object_object_get(r, "reason") ? "reason" : "error")));
		json_object_object_add(o, "config", config_served(r));
		json_object_put(r);
		return false;
	}
	if (!job.active) {
		memset(&job, 0, sizeof(job));
		job.active = true;
		job.started = now_mono_ms();
		job.steps = json_object_new_array();
	}
	job.qsection[0] = '\0';
	snprintf(job.device_id, sizeof(job.device_id), "%s", jstr(rec, "device_id"));
	json_object_object_get_ex(rec, "generation", &g);
	job.generation = json_object_get_int64(g);
	json_object_object_get_ex(r, "generator", &gen);
	snprintf(job.iface, sizeof(job.iface), "%s", jstr(gen, "interface") ? jstr(gen, "interface") : "");
	snprintf(job.proto, sizeof(job.proto), "%s", jstr(gen, "proto") ? jstr(gen, "proto") : "");
	job.inhibit = json_object_get_boolean(json_object_object_get(gen, "inhibit_mm"));
	job.qmodem = jstr(gen, "backend") && !strcmp(jstr(gen, "backend"), "qmodem");
	if (job.qmodem)
		qmodem_global_sync();
	job_log("configured", st);
	json_object_object_get_ex(r, "packages", &pk);
	if (!strcmp(st, "committed")) {
		snprintf(job.txn, sizeof(job.txn), "%s", jstr(r, "txn") ? jstr(r, "txn") : "");
		if (reload_start(pk))
			job.phase = JOB_RELOAD;	/* reload_done continues, bounded by the reload timeout */
		else {
			job_after_reload();
		}
	} else {
		job_after_reload();
	}
	json_object_put(r);
	session_set(job.device_id, "configuring", job.iface, job.proto, NULL, NULL);
	return true;
}

int m_bringup(struct ubus_context *ctx, struct ubus_object *obj,
		     struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__BU_MAX];
	json_object *rec, *o, *idv = NULL;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(bringup_policy, __BU_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[BU_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	rec = mm_registry_find(&registry, blobmsg_get_string(tb[BU_ID]));
	if (!rec)
		return UBUS_STATUS_NOT_FOUND;
	json_object_object_get_ex(rec, "device_id", &idv);
	o = json_object_new_object();
	json_object_object_add(o, "device_id", json_object_get(idv));
	if (esim_reserved(json_object_get_string(idv))) {
		json_object_object_add(o, "result", json_object_new_string("busy"));
		json_object_object_add(o, "reason", json_object_new_string("an eSIM operation holds this modem"));
		goto reply;
	}
	if (rec_busy(json_object_get_string(idv))) {
		json_object_object_add(o, "result", json_object_new_string("busy"));
		json_object_object_add(o, "reason", json_object_new_string("a recovery is running on this modem"));
		goto reply;
	}
	if (job.active || reload_is_running() || pending_release_active()) {
		json_object_object_add(o, "result", json_object_new_string("busy"));
		json_object_object_add(o, "reason", json_object_new_string(job.active ? "another bring-up is running"
										   : "a configuration change is being applied"));
		goto reply;
	}
	if (!json_object_get_boolean(json_object_object_get(rec, "present"))) {
		json_object_object_add(o, "result", json_object_new_string("refused"));
		json_object_object_add(o, "reason", json_object_new_string("the modem is not attached"));
		goto reply;
	}
	if (!bringup_go(rec, o))
		goto reply;
	if (tb[BU_WAIT] && blobmsg_get_bool(tb[BU_WAIT])) {
		job.ctx = ctx;
		ubus_defer_request(ctx, req, &job.req);
		job.deferred = true;
		json_object_put(o);
		return UBUS_STATUS_OK;
	}
	json_object_object_add(o, "result", json_object_new_string("started"));
	json_object_object_add(o, "interface", json_object_new_string(job.iface));
	json_object_object_add(o, "proto", json_object_new_string(job.proto));
reply:
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/*
 * The operator's «Отключить / Подключить» (audit 2026-10-13: LuCI called network.interface
 * up/down itself, so the engine's journal never said who took the link down). netifd keeps
 * autostart off after a down, and the engine leaves such an interface alone (watch.c).
 */
bool netifd_do(const char *iface, const char *method);
json_object *deactivated;	/* device id -> {by, who, at}: taken down by the operator */
json_object *iface_retries;	/* device id -> {step, next}: netifd gave up, the engine tries again */

/*
 * The engine's own retry and the recovery's session restart met (the owner's T99, 2026-12-23: up again at 12:48:11, the
 * restart took it down at 12:48:12, mid-connect): while netifd is setting up what the retry raised, a minute at most, the
 * watch waits.
 */
#define IFACE_RAISE_MS 60000
static json_object *iface_raised;	/* device id -> monotonic ms */

void iface_raise(const char *id, const char *iface)
{
	if (!iface_raised)
		iface_raised = json_object_new_object();
	json_object_object_add(iface_raised, id, json_object_new_int64(now_mono_ms()));
	netifd_do(iface, "up");
}

bool iface_raising(const char *id, const char *iface)
{
	json_object *at = iface_raised ? json_object_object_get(iface_raised, id) : NULL, *st;
	bool pending;

	if (!at || !iface || now_mono_ms() - json_object_get_int64(at) > IFACE_RAISE_MS || !(st = netifd_call(iface, "status")))
		return false;
	pending = json_object_get_boolean(json_object_object_get(st, "pending"));
	json_object_put(st);
	return pending;
}

/* the radio went off and on: a given-up interface is tried now, not at its next step minutes later (the same T99: the
 * radio step «succeeded» at 12:51:21, nobody raised mm9, and the modem was reset at 12:52:22) */
void iface_retry_soon(const char *id)
{
	json_object *rs = iface_retries ? json_object_object_get(iface_retries, id) : NULL;

	if (rs)
		json_object_object_add(rs, "next", json_object_new_int64(now_mono_ms()));
}
/* device id -> {since, at, mono}: the network refused the modem's registration, and no registration came since */
json_object *reg_denied;

/*
 * A state file written whole (the r55 audit): the temporary file is created with its own mode, never the umask's, and
 * not through a link planted at its name; the write, the close and the rename are each checked. False, errno kept,
 * when one failed: the file on disk is the old one, and the caller keeps the state in RAM marked unsaved and writes it
 * again (state_saves_retry). A freeze or a down «saved» into nothing came back undone after an engine restart.
 */
bool state_file_put(const char *dir, const char *name, json_object *o, mode_t mode)
{
	char path[PATH_MAX], tmp[PATH_MAX + 8];
	const char *text = json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN);
	size_t len = strlen(text), off = 0;
	int fd, err;

	if (snprintf(path, sizeof(path), "%s/%s", dir, name) >= (int)sizeof(path)) {
		errno = ENAMETOOLONG;
		return false;
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	mkdir(dir, 0755);
	if ((fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, mode)) < 0)
		return false;
	if (fchmod(fd, mode))		/* a temporary file left by an older engine kept its mode */
		goto fail;
	while (off < len) {
		ssize_t w = write(fd, text + off, len - off);

		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			goto fail;
		off += (size_t)w;
	}
	if (fsync(fd))
		goto fail;
	err = close(fd);
	fd = -1;
	if (err || rename(tmp, path))
		goto fail;
	return true;
fail:
	err = errno;
	if (fd >= 0)
		close(fd);
	unlink(tmp);
	errno = err;
	return false;
}

/* the files a failed write left unsaved, written again every 10 s until they stand */
static bool deactivated_unsaved, frozen_unsaved, gone_down_unsaved;
static void state_saves_retry(struct uloop_timeout *t);
static struct uloop_timeout state_saves_timer = { .cb = state_saves_retry };

static void state_unsaved(bool *flag, const char *what)
{
	if (!*flag)
		ULOG_ERR("%s could not be saved (%s): kept until the engine restarts, written again every 10 s\n", what,
			 strerror(errno));
	*flag = true;
	uloop_timeout_set(&state_saves_timer, 10000);
}

/* the operator's downs outlive an engine restart (bench 2026-10-16: an automatic down read as
 * «Деактивирован пользователем» because the engine only guessed after a restart) */
bool deactivated_save(void)
{
	if (!state_file_put(state_dir, "deactivated.json", deactivated, 0644)) {
		state_unsaved(&deactivated_unsaved, "the operator's interface downs");
		return false;
	}
	deactivated_unsaved = false;
	return true;
}

void deactivated_load(void)
{
	char path[PATH_MAX];
	json_object *o;

	snprintf(path, sizeof(path), "%s/deactivated.json", state_dir);
	o = json_object_from_file(path);
	if (o && json_object_is_type(o, json_type_object)) {
		json_object_put(deactivated);
		deactivated = o;
	} else {
		json_object_put(o);
	}
}

/*
 * A router-mode modem's interface names its kernel network device (eth1, usb0), and the kernel gives that name to the
 * next stick that comes up: netifd brings the absent modem's interface up on the other modem's device (the owner's r23
 * bench: the E3372 moved behind a hub came up as eth1 again; its old port's mm13 and its new mm14 both took it, one
 * address twice). A modem that leaves takes its interface down with it (netifd's own down, no reload): netifd starts it
 * again only when told; the engine does, when that modem is back with that interface. run_dir/gone-down.json:
 * device id -> interface, kept across an engine restart, not a reboot (netifd starts every interface then).
 */
static json_object *gone_down;

static void gone_down_save(void)
{
	if (!state_file_put(run_dir, "gone-down.json", gone_down, 0644))
		state_unsaved(&gone_down_unsaved, "the interfaces taken down with their modems");
	else
		gone_down_unsaved = false;
}

/* the interface of id when it is one the engine wrote on a plain network device name (no sysfs path, no /dev node) */
static char *netdev_iface_of(const char *id, char *out, size_t size)
{
	json_object *led = mm_cfgtxn_ledger(&cfg, id), *f = NULL;
	const char *iface = jstr(led, "interface"), *dev;
	char key[128];

	*out = '\0';
	if (iface) {
		snprintf(key, sizeof(key), "network.%s", iface);
		f = json_object_object_get(json_object_object_get(json_object_object_get(led, "sections"), key), "fields");
	}
	dev = jstr(f, "device");
	if (iface && dev && *dev && !strchr(dev, '/') && !strchr(dev, ':'))
		snprintf(out, size, "%s", iface);
	json_object_put(led);
	return *out ? out : NULL;
}

static void gone_down_load(void)
{
	char path[PATH_MAX];

	if (gone_down)
		return;
	snprintf(path, sizeof(path), "%s/gone-down.json", run_dir);
	gone_down = json_object_from_file(path);
	if (!gone_down || !json_object_is_type(gone_down, json_type_object)) {
		json_object_put(gone_down);
		gone_down = json_object_new_object();
	}
}

void gone_down_event(const char *id, const char *event)
{
	char iface[64];

	if (!strcmp(event, "reattached"))
		recstage_returned(id);
	if (strcmp(event, "removed") || frozen(id) || !netdev_iface_of(id, iface, sizeof(iface)))
		return;
	gone_down_load();
	if (netifd_do(iface, "down")) {
		ULOG_INFO("interface %s of %s down with its modem: its device name goes to the next stick\n", iface, id);
		json_object_object_add(gone_down, id, json_object_new_string(iface));
		gone_down_save();
	}
}

/*
 * A modem only its port named is in another port now: its interface goes along, as its name and settings do (the owner's
 * OPIZ3, 2026-12-29: a hub moved to another USB bus; the FM350 and the DW5821e kept their names and got new interfaces, so
 * the order of the channels was lost and the FM350 was 2.5 min without a session). mm_netcfg_repair names the new port in it.
 */
void iface_moved(const char *from, const char *to)
{
	json_object *off = deactivated ? json_object_object_get(deactivated, from) : NULL;
	const char *pin = core_uci() ? jstr(core_uci(), "pin") : NULL;
	int rc = mm_cfgtxn_move(&cfg, from, to);
	json_object *rec = registry.devices ? json_object_object_get(registry.devices, to) : NULL;

	/* the bot's open notices of the old port go on under the new one (the owner, 2026-12-29) */
	if (rec)
		json_object_object_add(rec, "moved_from", json_object_new_string(from));
	if (pin && !strcmp(pin, from)) {	/* the pinned channel is the modem, not the port it was in */
		json_object *ops = json_object_new_array(), *op = json_object_new_object();
		char err[160];

		json_object_object_add(op, "op", json_object_new_string("set"));
		json_object_object_add(op, "package", json_object_new_string("medvemodem"));
		json_object_object_add(op, "section", json_object_new_string("core"));
		json_object_object_add(op, "option", json_object_new_string("pin"));
		json_object_object_add(op, "value", json_object_new_string(to));
		json_object_array_add(ops, op);
		if (mm_uci_apply(conf_dir, cfg.savedir, ops, err, sizeof(err)))
			ULOG_ERR("the pin of %s could not follow its modem: %s\n", from, err);
		else
			ULOG_INFO("the pin followed its modem to %s\n", to);
		json_object_put(ops);
	}
	if (rc < 0)
		ULOG_ERR("the interface of %s could not follow its modem to %s\n", from, to);
	if (rc <= 0)
		return;
	ULOG_INFO("the interface of %s followed its modem to %s\n", from, to);
	if (off) {	/* taken down by the operator: it stays down in the new port */
		json_object_object_add(deactivated, to, json_object_get(off));
		json_object_object_del(deactivated, from);
		if (!deactivated_save())
			ULOG_WARN("the operator's interface downs are not saved yet\n");
	}
}

static bool net_of(json_object *rec, const char *dev)
{
	json_object *nets = json_object_object_get(json_object_object_get(rec, "ports"), "net");

	for (size_t i = 0; json_object_is_type(nets, json_type_array) && i < json_object_array_length(nets); i++)
		if (!strcmp(json_object_get_string(json_object_array_get_idx(nets, i)), dev))
			return true;
	return false;
}

/*
 * An interface netifd left up on a network device that is not its modem's any more. The kernel gives a name to the next
 * modem that comes up: the owner's X55 dropped off USB, its mm9 stayed up on wwan0, the DW5821e came up as wwan0 and the
 * X55 as wwan1. The engine took the DW5821e's traffic for the X55's, showed two main channels and never dialled the X55
 * (OPIZ3, 2026-12-29). Such a session is lost; its own interface alone is started again, at most once in 30 s.
 */
static void netdev_taken_sync(void)
{
	static json_object *tried;	/* device id -> the monotonic ms of the last restart */
	json_object *lost = json_object_new_array();
	long long now = now_mono_ms();
	size_t i;

	if (sessions && registry.devices) {
		json_object_object_foreach(sessions, sid, s) {
			const char *dev = jstr(json_object_object_get(s, "netifd"), "l3_device"), *holder = NULL;
			json_object *rec = json_object_object_get(registry.devices, sid);

			if (!dev || !jstr(s, "state") || strcmp(jstr(s, "state"), "connected") || frozen(sid) || rec_busy(sid) ||
			    /* the engine's own dial watches its netdev itself (native_netdev_*) */
			    (jstr(s, "proto") && !strcmp(jstr(s, "proto"), "medvemodem")) ||
			    (job.active && !strcmp(job.device_id, sid)) || net_of(rec, dev))
				continue;
			json_object_object_foreach(registry.devices, oid, other)
				if (strcmp(oid, sid) && json_object_get_boolean(json_object_object_get(other, "present")) && net_of(other, dev))
					holder = oid;
			/* nobody's: a device the kernel has (a VLAN, a QMAP link) may be the modem's all the same */
			if (!holder && (!json_object_get_boolean(json_object_object_get(rec, "present")) || if_nametoindex(dev) ||
					!json_object_array_length(json_object_object_get(json_object_object_get(rec, "ports"), "net"))))
				continue;
			json_object_array_add(lost, json_object_new_string(sid));
			ULOG_WARN("session %s: its interface is up on %s, which is %s%s now\n", sid, dev, holder ? "the device of " : "gone",
				  holder ? holder : "");
		}
	}
	for (i = 0; i < json_object_array_length(lost); i++) {
		const char *id = json_object_get_string(json_object_array_get_idx(lost, i));
		json_object *led = mm_cfgtxn_ledger(&cfg, id), *at = tried ? json_object_object_get(tried, id) : NULL;
		const char *iface = jstr(led, "interface");

		session_set(id, "disconnected", iface, mm_netcfg_ledger_proto(led), "its network device is not this modem's any more", NULL);
		if (iface && !(deactivated && json_object_object_get(deactivated, id)) &&
		    (!at || now - json_object_get_int64(at) > 30000)) {
			if (!tried)
				tried = json_object_new_object();
			json_object_object_add(tried, id, json_object_new_int64(now));
			if (netifd_do(iface, "down") && netifd_do(iface, "up"))
				ULOG_INFO("interface %s of %s started again on its own device\n", iface, id);
		}
		json_object_put(led);
	}
	json_object_put(lost);
}

/*
 * After the names and interfaces followed their modems: an interface taken down with its modem goes up again once a
 * present modem has it (back in its port, or in another one, its interface following it by its key), unless the
 * operator took that modem down or froze it; an entry whose interface no ledger names any more (released) goes.
 */
void gone_down_sync(void)
{
	json_object *drop, *devs = json_object_object_get(cfg.ledger, "devices");
	size_t i;

	netdev_taken_sync();
	gone_down_load();
	if (!json_object_object_length(gone_down))
		return;
	drop = json_object_new_array();
	json_object_object_foreach(gone_down, gid, gv) {
		const char *want = json_object_get_string(gv), *holder = NULL;
		char iface[64];

		json_object_object_foreach(devs, lid, led) {
			(void)led;
			if (netdev_iface_of(lid, iface, sizeof(iface)) && !strcmp(iface, want)) {
				holder = lid;
				break;
			}
		}
		if (!holder) {
			json_object_array_add(drop, json_object_new_string(gid));
			continue;
		}
		if (!registry.devices || !json_object_get_boolean(json_object_object_get(json_object_object_get(registry.devices, holder), "present")))
			continue;
		if (!frozen(holder) && !(deactivated && json_object_object_get(deactivated, holder)) && netifd_do(want, "up"))
			ULOG_INFO("interface %s of %s up again: its modem is back\n", want, holder);
		json_object_array_add(drop, json_object_new_string(gid));
	}
	for (i = 0; i < json_object_array_length(drop); i++)
		json_object_object_del(gone_down, json_object_get_string(json_object_array_get_idx(drop, i)));
	if (json_object_array_length(drop))
		gone_down_save();
	json_object_put(drop);
}

/*
 * «Заморозить» (the owner, 2026-10-19): no service touches the modem on USB until the operator lets it go.
 * The engine starts nothing on it (bring-up, auto-connect, recovery, AT, driver binding, ModemManager's
 * port reports), its interface goes down, and a running ModemManager is inhibited for it. QModem's own
 * polling is QModem's: a modem QModem has is reported as such, never edited here. Kept across restarts.
 */

/* the last AT/QModem reading of a modem, if it is fresh and of its current attachment (borrowed; the cell-lock guard) */
json_object *metrics_cached(const char *id, long long max_age_ms)
{
	json_object *c = metrics_cache ? json_object_object_get(metrics_cache, id) : NULL, *rec = mm_registry_find(&registry, id);

	if (!c || !rec || json_object_get_int64(json_object_object_get(c, "generation")) !=
			  json_object_get_int64(json_object_object_get(rec, "generation")) ||
	    now_mono_ms() - json_object_get_int64(json_object_object_get(c, "at")) > max_age_ms)
		return NULL;
	return json_object_object_get(c, "metrics");
}

bool frozen(const char *id)
{
	return frozen_map && id && json_object_object_get(frozen_map, id);
}

bool frozen_save(void)
{
	if (!state_file_put(state_dir, "frozen.json", frozen_map, 0644)) {
		state_unsaved(&frozen_unsaved, "the frozen modems");
		return false;
	}
	frozen_unsaved = false;
	return true;
}

static void state_saves_retry(struct uloop_timeout *t)
{
	(void)t;
	if (deactivated_unsaved && deactivated_save())
		ULOG_INFO("the operator's interface downs are saved now\n");
	if (frozen_unsaved && frozen_save())
		ULOG_INFO("the frozen modems are saved now\n");
	if (gone_down_unsaved)
		gone_down_save();
}

void frozen_load(void)
{
	char path[PATH_MAX];
	json_object *o;

	snprintf(path, sizeof(path), "%s/frozen.json", state_dir);
	o = json_object_from_file(path);
	if (o && json_object_is_type(o, json_type_object)) {
		json_object_put(frozen_map);
		frozen_map = o;
	} else {
		json_object_put(o);
	}
}

enum { CN_ID, CN_UP, CN_WHO, __CN_MAX };
const struct blobmsg_policy connect_policy[3] = {
	[CN_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[CN_UP] = { .name = "up", .type = BLOBMSG_TYPE_BOOL },
	[CN_WHO] = { .name = "who", .type = BLOBMSG_TYPE_STRING },
};

int m_connect(struct ubus_context *ctx, struct ubus_object *obj,
		     struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__CN_MAX];
	json_object *rec, *o, *conn = NULL;
	const char *id, *iface, *who;
	char detail[96];
	bool up;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(connect_policy, __CN_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[CN_ID] || !tb[CN_UP])
		return UBUS_STATUS_INVALID_ARGUMENT;
	rec = mm_registry_find(&registry, blobmsg_get_string(tb[CN_ID]));
	if (!rec)
		return UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	up = blobmsg_get_bool(tb[CN_UP]);
	who = tb[CN_WHO] ? blobmsg_get_string(tb[CN_WHO]) : "ubus";
	o = json_object_new_object();
	json_object_object_add(o, "device_id", json_object_new_string(id));
	if (esim_reserved(id) || rec_busy(id) || job.active || reload_is_running() || pending_release_active()) {
		json_object_object_add(o, "result", json_object_new_string("busy"));
		json_object_object_add(o, "reason", json_object_new_string(esim_reserved(id) ? "an eSIM operation holds this modem" :
						   rec_busy(id) ? "a recovery is running on this modem" :
						   job.active ? "a bring-up is running" : "a configuration change is being applied"));
		goto reply;
	}
	if (up && frozen(id)) {
		json_object_object_add(o, "result", json_object_new_string("refused"));
		json_object_object_add(o, "reason", json_object_new_string("the modem is frozen by the operator"));
		goto reply;
	}
	conn = connection_of(id, rec);
	iface = jstr(conn, "interface");
	if (!iface) {
		json_object_object_add(o, "result", json_object_new_string("refused"));
		json_object_object_add(o, "reason", json_object_new_string("the modem has no network interface yet"));
		goto reply;
	}
	json_object_object_add(o, "interface", json_object_new_string(iface));
	if (!netifd_do(iface, up ? "up" : "down")) {
		json_object_object_add(o, "result", json_object_new_string("failed"));
		json_object_object_add(o, "reason", json_object_new_string("netifd did not take the request"));
		goto reply;
	}
	/* «Деактивирован пользователем» on the card until «Активировать» (the owner, 2026-10-16) */
	if (!deactivated)
		deactivated = json_object_new_object();
	if (up) {
		json_object_object_del(deactivated, id);
	} else {
		json_object *d = json_object_new_object();
		json_object_object_add(d, "by", json_object_new_string("operator"));
		json_object_object_add(d, "who", json_object_new_string(who));
		json_object_object_add(d, "at", json_object_new_int64((long long)time(NULL)));
		/* the model it was said of: another one in the same port is not deactivated */
		if (jstr(mm_registry_find(&registry, id), "vidpid"))
			json_object_object_add(d, "vidpid", json_object_new_string(jstr(mm_registry_find(&registry, id), "vidpid")));
		json_object_object_add(deactivated, id, d);
	}
	/* done for now, and said so when it does not outlive a restart yet (the r55 audit) */
	if (!deactivated_save())
		json_object_object_add(o, "saved", json_object_new_boolean(false));
	snprintf(detail, sizeof(detail), "%s by the operator (%.40s)", iface, who);
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), up ? "interface-up" : "interface-down", detail);
	history_dirty = true;
	ULOG_INFO("interface %s %s by the operator (%s) for %s\n", iface, up ? "up" : "down", who, id);
	json_object_object_add(o, "result", json_object_new_string("done"));
reply:
	json_object_put(conn);
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

enum { FZ_ID, FZ_ON, FZ_WHO, __FZ_MAX };
const struct blobmsg_policy freeze_policy[3] = {
	[FZ_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[FZ_ON] = { .name = "on", .type = BLOBMSG_TYPE_BOOL },
	[FZ_WHO] = { .name = "who", .type = BLOBMSG_TYPE_STRING },
};

/* «Заморозить» / «Разморозить»: see frozen_map */
int m_freeze(struct ubus_context *ctx, struct ubus_object *obj,
		    struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__FZ_MAX];
	json_object *rec, *o, *conn = NULL, *d;
	const char *id, *iface, *who, *qsec;
	char detail[96];
	bool on, was_down;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(freeze_policy, __FZ_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[FZ_ID] || !tb[FZ_ON])
		return UBUS_STATUS_INVALID_ARGUMENT;
	rec = mm_registry_find(&registry, blobmsg_get_string(tb[FZ_ID]));
	if (!rec)
		return UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	on = blobmsg_get_bool(tb[FZ_ON]);
	who = tb[FZ_WHO] ? blobmsg_get_string(tb[FZ_WHO]) : "ubus";
	o = json_object_new_object();
	json_object_object_add(o, "device_id", json_object_new_string(id));
	if (on == frozen(id)) {
		json_object_object_add(o, "result", json_object_new_string("unchanged"));
		json_object_object_add(o, "frozen", json_object_new_boolean(on));
		goto reply;
	}
	if (esim_reserved(id) || rec_busy(id) || bringup_busy(id)) {	/* a QModem release in flight too (the r54 audit) */
		json_object_object_add(o, "result", json_object_new_string("busy"));
		json_object_object_add(o, "reason", json_object_new_string(esim_reserved(id) ? "an eSIM operation holds this modem" :
						   rec_busy(id) ? "a recovery is running on this modem" : "a bring-up is running on this modem"));
		goto reply;
	}
	conn = connection_of(id, rec);
	iface = jstr(conn, "interface");
	if (!frozen_map)
		frozen_map = json_object_new_object();
	if (on) {
		was_down = deactivated && json_object_object_get(deactivated, id);
		if (iface && !was_down && !netifd_do(iface, "down"))
			json_object_object_add(o, "interface_warning", json_object_new_string("netifd did not take the interface down"));
		d = json_object_new_object();
		json_object_object_add(d, "who", json_object_new_string(who));
		json_object_object_add(d, "at", json_object_new_int64((long long)time(NULL)));
		json_object_object_add(d, "was_down", json_object_new_boolean(was_down));
		/* QModem's dial of it off too, remembered to be put back (the owner, 2026-10-19) */
		if ((qsec = qmodem_section_of(rec)) && strcmp(reload_hook, "none")) {
			json_object *qs = qmodem_section_obj(qsec);
			const char *argv[] = { reload_hook, "qmodem-dial", qsec, "0", NULL };

			json_object_object_add(d, "qmodem_section", json_object_new_string(qsec));
			json_object_object_add(d, "qmodem_dial", json_object_new_string(jstr(qs, "enable_dial") ? jstr(qs, "enable_dial") : "1"));
			if (!hook_run(argv, NULL))
				json_object_object_add(o, "qmodem_warning", json_object_new_string("QModem's helper is busy; its dial was not stopped"));
		}
		json_object_object_add(frozen_map, id, d);
		after_forget(id);	/* the look after a restart and its AT+CFUN child stop now (the r54 audit) */
	} else {
		json_object *was = json_object_object_get(frozen_map, id);
		const char *qd = jstr(was, "qmodem_dial"), *qsw = jstr(was, "qmodem_section");

		was_down = json_object_get_boolean(json_object_object_get(was, "was_down"));
		if (qsw && qd && !strcmp(qd, "1") && strcmp(reload_hook, "none")) {
			char sec[64];
			const char *argv[] = { reload_hook, "qmodem-dial", sec, "1", NULL };

			snprintf(sec, sizeof(sec), "%s", qsw);
			if (!hook_run(argv, NULL))
				json_object_object_add(o, "qmodem_warning", json_object_new_string("QModem's helper is busy; its dial was not started again"));
		}
		json_object_object_del(frozen_map, id);
		/* the interface comes back as it was before the freeze; a deactivated one stays down */
		if (iface && !was_down && !(deactivated && json_object_object_get(deactivated, id)) && !netifd_do(iface, "up"))
			json_object_object_add(o, "interface_warning", json_object_new_string("netifd did not bring the interface up"));
	}
	if (!frozen_save())
		json_object_object_add(o, "saved", json_object_new_boolean(false));
	{
		/* thawed: an inhibition still running gives the ports back when it ends (inhibit_exited); a parked one, or
		 * none, does not — they are reported here for a modem ModemManager is to have */
		bool held = inhibited(id);
		const char *b = ledger_backend(id);

		if (!on && frozen_withdrawn)
			json_object_object_del(frozen_withdrawn, id);
		/* frozen: ModemManager let go of it, its ports out of its event cache (inhibits_sync) */
		inhibits_sync();
		if (!on && !held && !(b && (!strcmp(b, "native") || !strcmp(b, "qmodem"))))
			mm_report_ports(id);
	}
	frozen_list_sync();
	if (iface)
		json_object_object_add(o, "interface", json_object_new_string(iface));
	/* QModem's own services are not ours to stop: the page says so */
	if ((qsec = qmodem_section_of(rec)))
		json_object_object_add(o, "qmodem_section", json_object_new_string(qsec));
	snprintf(detail, sizeof(detail), "by the operator (%.40s)", who);
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), on ? "frozen" : "unfrozen", detail);
	history_dirty = true;
	ULOG_WARN("%s %s by the operator (%s)\n", id, on ? "frozen" : "unfrozen", who);
	json_object_object_add(o, "result", json_object_new_string("done"));
	json_object_object_add(o, "frozen", json_object_new_boolean(on));
reply:
	json_object_put(conn);
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/*
 * «Забыть сохранённый для этого порта модем» (the owner, 2026-11-23, r19 bench: an EP06 put in a dongle's place took the
 * dongle's freeze of r12, which knew no maker; another modem manager resets a profile in such a case). What the engine keeps of
 * the modem known by this port and of those parked from it (parked:vid:…@port, parked:key:…@port) goes: the pause, the
 * interface (released, as «config release»), the name and settings (modem, device and eSIM sections). The modem in the
 * port starts afresh on the next pass. Only on the operator's confirm; never by itself.
 */
enum { FG_ID, FG_CONFIRM, FG_CARD, __FG_MAX };
const struct blobmsg_policy forget_policy[3] = {
	/* «Убрать из списка» from a page of r54 (drop_card since) */
	[FG_CARD] = { .name = "card", .type = BLOBMSG_TYPE_BOOL },
	[FG_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[FG_CONFIRM] = { .name = "confirm", .type = BLOBMSG_TYPE_BOOL },
};

int m_forget(struct ubus_context *ctx, struct ubus_object *obj,
		    struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__FG_MAX];
	json_object *o = json_object_new_object(), *ids = json_object_new_array(), *released = json_object_new_array();
	json_object *img, *ops, *cur, *checked, *apply, *packages = json_object_new_array();
	const char *id, *busy = NULL, *failed = NULL;
	char err[160], detail[96];
	int unfrozen = 0, sections = 0, rc;
	size_t i;

	(void)obj; (void)method;
	blobmsg_parse(forget_policy, __FG_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[FG_ID] || !tb[FG_CONFIRM] || !blobmsg_get_bool(tb[FG_CONFIRM])) {
		json_object_put(o);
		json_object_put(ids);
		json_object_put(released);
		json_object_put(packages);
		return UBUS_STATUS_INVALID_ARGUMENT;
	}
	id = blobmsg_get_string(tb[FG_ID]);
	json_object_object_add(o, "device_id", json_object_new_string(id));
	/* a page of r54 asks for the card this way; its own method, drop_card, since (see there) */
	if (tb[FG_CARD] && blobmsg_get_bool(tb[FG_CARD])) {
		card_drop(id, o);
		goto reply;
	}
	if (reload_is_running() || job.active || pending_release_active())
		busy = "another configuration change is being applied";
	else if (rec_busy(id))
		busy = "a recovery is running on this modem";
	else if (esim_reserved(id))
		busy = "an eSIM operation holds this modem";
	/* the ids of this port: its own, and those parked from it */
	json_object_array_add(ids, json_object_new_string(id));
	json_object_object_foreach(json_object_object_get(cfg.ledger, "devices"), lid, lv) {
		(void)lv;
		if (strcmp(lid, id) && mm_identity_of_port(lid, id))
			json_object_array_add(ids, json_object_new_string(lid));
	}
	if (frozen_map) {
		json_object_object_foreach(frozen_map, fid, fv) {
			bool seen = false;

			(void)fv;
			for (i = 0; i < json_object_array_length(ids); i++)
				seen = seen || !strcmp(json_object_get_string(json_object_array_get_idx(ids, i)), fid);
			if (!seen && mm_identity_of_port(fid, id))
				json_object_array_add(ids, json_object_new_string(fid));
		}
	}
	/* QModem lets go of its own modem by its own release first («Освободить»): not taken from under it here */
	for (i = 0; !busy && i < json_object_array_length(ids); i++) {
		const char *b = ledger_backend(json_object_get_string(json_object_array_get_idx(ids, i)));

		if (b && !strcmp(b, "qmodem"))
			busy = "QModem drives this modem: release it from QModem first";
	}
	if (busy) {
		json_object_object_add(o, "result", json_object_new_string("refused"));
		json_object_object_add(o, "reason", json_object_new_string(busy));
		goto reply;
	}
	for (i = 0; i < json_object_array_length(ids); i++) {
		const char *lid = json_object_get_string(json_object_array_get_idx(ids, i));
		json_object *led = mm_cfgtxn_ledger(&cfg, lid);

		if (led) {
			json_object *r = mm_cfgtxn_run(&cfg, lid, NULL, NULL, false, now_mono_ms()), *pk = json_object_object_get(r, "packages");
			const char *st = status_of(r);

			ULOG_WARN("forget %s: interface of %s released: %s\n", id, lid, st);
			config_note(r, "release");
			json_object_put(led);
			/* a release that did not go through stops here: nothing more is forgotten than was released (Gemini's
			 * review after r20: a failed release was counted, and the pause and the names went anyway) */
			if (strcmp(st, "committed") && strcmp(st, "unchanged")) {
				failed = "the interface could not be released";
				json_object_object_add(o, "release_error", json_object_new_string(st));
				json_object_put(r);
				break;
			}
			json_object_array_add(released, json_object_new_string(lid));
			/* the packages the releases wrote, netifd told once below (it kept the removed interface up before) */
			for (size_t q = 0; json_object_is_type(pk, json_type_array) && q < json_object_array_length(pk); q++) {
				const char *name = json_object_get_string(json_object_array_get_idx(pk, q));
				bool have = false;

				for (size_t w = 0; w < json_object_array_length(packages); w++)
					have = have || !strcmp(json_object_get_string(json_object_array_get_idx(packages, w)), name);
				if (!have)
					json_object_array_add(packages, json_object_new_string(name));
			}
			json_object_put(r);
		}
		if (failed)
			break;
		if (frozen_map && json_object_object_get(frozen_map, lid)) {
			json_object_object_del(frozen_map, lid);
			if (frozen_withdrawn)
				json_object_object_del(frozen_withdrawn, lid);
			unfrozen++;
		}
	}
	qmodem_global_sync();
	inhibits_sync();
	if (json_object_array_length(packages))
		reload_start(packages);
	if (unfrozen) {
		frozen_save();
		inhibits_sync();
		frozen_list_sync();
		if (!inhibited(id))
			mm_report_ports(id);
	}
	if (failed) {
		json_object_object_add(o, "result", json_object_new_string("failed"));
		json_object_object_add(o, "reason", json_object_new_string(failed));
		json_object_object_add(o, "released", json_object_get(released));
		goto reply;
	}
	/* the model ModemManager named for it goes too: forgotten means started afresh (audit r39) */
	if (known_models && json_object_object_get(known_models, id)) {
		json_object_object_del(known_models, id);
		known_dirty = true;
		known_save();
	}
	img = json_object_get(medvemodem_uci());
	ops = mm_identity_forget(img, id);
	if (json_object_array_length(ops)) {
		cur = json_object_new_object();
		json_object_object_add(cur, "medvemodem", json_object_get(img));
		checked = mm_cfg_check(cur, ops);
		apply = json_object_object_get(checked, "apply");
		if (apply && json_object_array_length(apply)) {
			if (mm_uci_apply(conf_dir, cfg.savedir, apply, err, sizeof(err)))
				json_object_object_add(o, "settings_error", json_object_new_string(err));
			else
				sections = (int)json_object_array_length(apply);
		}
		json_object_put(checked);
		json_object_put(cur);
	}
	json_object_put(ops);
	json_object_put(img);
	/* an absent modem's card goes too: forgotten, it stayed in the list «disconnected from USB» until the engine
	 * restarted (the owner's bench, r41: a gone modem forgotten twice still counted among the modems) */
	for (i = 0; i < json_object_array_length(ids); i++)
		if (mm_registry_drop_absent(&registry, json_object_get_string(json_object_array_get_idx(ids, i))))
			json_object_object_add(o, "card_removed", json_object_new_boolean(1));
	for (i = 0; i < json_object_array_length(ids); i++)
		chanhist_forget(json_object_get_string(json_object_array_get_idx(ids, i)));
	for (i = 0; i < json_object_array_length(ids); i++)
		radio_forget(json_object_get_string(json_object_array_get_idx(ids, i)));
	snprintf(detail, sizeof(detail), "by the operator: %d interface(s), %d pause(s), %d section(s)",
		 (int)json_object_array_length(released), unfrozen, sections);
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "forgotten", detail);
	history_dirty = true;
	ULOG_WARN("%s: what was kept of the modem of this port forgotten (%s)\n", id, detail);
	/* the names and settings not deleted: said as such, they would follow the port again on the next pass */
	json_object_object_add(o, "result", json_object_new_string(json_object_object_get(o, "settings_error") ? "partial" : "done"));
	json_object_object_add(o, "released", json_object_get(released));
	json_object_object_add(o, "unfrozen", json_object_new_int(unfrozen));
	json_object_object_add(o, "sections", json_object_new_int(sections));
	schedule_pass(true);
reply:
	json_object_put(ids);
	json_object_put(released);
	json_object_put(packages);
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/*
 * «Приоритет модемов» (owner's request, bench 2026-10-15): the order the operator gives, first = main.
 * Each modem's interface gets the route metric 100, 110, 120... in that order and netifd reloads; the
 * lowest metric carries the traffic and failover (spec 20.8) moves from there. A modem without an
 * interface yet keeps its place in the numbering and gets its metric with its interface later.
 */
/* «Сделать основным»'s move of the live routes: the route helper watched by uloop, the ubus reply deferred until it
 * ends or its time is up (the r55 audit: a blocking waitpid held every ubus call and timer of the engine while `ip` ran) */
enum { PR_ORDER, PR_SET, PR_WHO, __PR_MAX };
const struct blobmsg_policy priority_policy[3] = {
	[PR_ORDER] = { .name = "order", .type = BLOBMSG_TYPE_ARRAY },
	/* {"<device_id>" or "iface:<name>": metric}: the metric typed in the channels table (the owner, 2026-10-30:
	 * «разреши метрику прямо в нашей дашборд таблице править у всех») instead of the order's place */
	[PR_SET] = { .name = "set", .type = BLOBMSG_TYPE_TABLE },
	[PR_WHO] = { .name = "who", .type = BLOBMSG_TYPE_STRING },	/* an app names itself for the journal */
};


/* the metric of the order's n-th place (1-based): 100, 110, 120... A tunnel's own default route (WireGuard, AmneziaWG
 * over a modem, metric 1-99) stays above the uplinks (the base is 100, not 10, for that;
 * the owner 2026-10-23: a VPN over the modem under the operator's whitelists) */
#define PRIORITY_METRIC(n) (90 + 10 * (n))

/* a wired uplink already holds this metric */
static bool wired_metric(json_object *wired, int metric)
{
	for (size_t i = 0; i < json_object_array_length(wired); i++)
		if (json_object_get_int(json_object_object_get(json_object_array_get_idx(wired, i), "metric")) == metric)
			return true;
	return false;
}

/* network.<iface>.metric to the value, against the one there now; false when it is so already */
static bool metric_op(json_object *img, const char *iface, int metric, json_object *ops)
{
	json_object *sec = json_object_object_get(json_object_object_get(img, "network"), iface), *op;
	char m[16];

	snprintf(m, sizeof(m), "%d", metric);
	if (!sec || (jstr(sec, "metric") && !strcmp(jstr(sec, "metric"), m)))
		return false;	/* already so: nothing to write */
	op = json_object_new_object();
	json_object_object_add(op, "op", json_object_new_string("set"));
	json_object_object_add(op, "package", json_object_new_string("network"));
	json_object_object_add(op, "section", json_object_new_string(iface));
	json_object_object_add(op, "option", json_object_new_string("metric"));
	json_object_object_add(op, "value", json_object_new_string(m));
	/* the value there now: an op without one expects no metric, so every order after the first was
	 * skipped as changed-since (bench r33, the owner 2026-10-16: moving a modem down did nothing) */
	json_object_object_add(op, "expect", json_object_get(json_object_object_get(sec, "metric")));
	json_object_array_add(ops, op);
	return true;
}

int m_priority(struct ubus_context *ctx, struct ubus_object *obj,
		      struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	static const char *const pkgs[] = { "network", NULL };
	struct blob_attr *tb[__PR_MAX], *cur;
	json_object *o, *img = NULL, *ops, *items, *checked = NULL, *apply, *wired = NULL, *live_moved = NULL;
	char err[160], live_top0[IFNAMSIZ + 1] = "";
	size_t rem;
	int n = 0, slot = 0, rc;
	bool with_wired = false;

	(void)obj; (void)method;
	blobmsg_parse(priority_policy, __PR_MAX, tb, blob_data(msg), blob_len(msg));
	if (tb[PR_WHO] && !*blobmsg_get_string(tb[PR_WHO]))
		tb[PR_WHO] = NULL;	/* an empty name is none */
	if (!tb[PR_ORDER])
		return UBUS_STATUS_INVALID_ARGUMENT;
	o = json_object_new_object();
	ops = json_object_new_array();
	items = json_object_new_array();
	if (job.active || reload_is_running() || pending_release_active() || priority_live_busy()) {
		json_object_object_add(o, "result", json_object_new_string("busy"));
		json_object_object_add(o, "reason", json_object_new_string(priority_live_busy() ? "the routes of the last order are being moved" :
										 "a configuration change is being applied"));
		goto reply;
	}
	if (!(img = mm_uci_read(conf_dir, pkgs, err, sizeof(err)))) {
		json_object_object_add(o, "result", json_object_new_string("failed"));
		json_object_object_add(o, "reason", json_object_new_string(err));
		goto reply;
	}
	/* the router's own uplinks (a wired WAN) take a place in the order as "iface:<name>" (field request
	 * 2026-10-23: the wire first, the modems its backup); an order of modems alone leaves each of them where its
	 * metric puts it: the modems' numbers step over it (a WAN put second stays second after «Сделать основным») */
	wired = wired_now(json_object_object_get(img, "network"));
	blobmsg_for_each_attr(cur, tb[PR_ORDER], rem)
		if (blobmsg_type(cur) == BLOBMSG_TYPE_STRING && !strncmp(blobmsg_get_string(cur), "iface:", 6))
			with_wired = true;
	blobmsg_for_each_attr(cur, tb[PR_ORDER], rem) {
		json_object *rec = NULL, *conn = NULL, *it, *w = NULL;
		const char *iface, *name = blobmsg_type(cur) == BLOBMSG_TYPE_STRING ? blobmsg_get_string(cur) : "";
		int typed = 0, metric;
		struct blob_attr *sv;
		size_t srem;

		if (tb[PR_SET])
			blobmsg_for_each_attr(sv, tb[PR_SET], srem)
				if (blobmsg_type(sv) == BLOBMSG_TYPE_INT32 && !strcmp(blobmsg_name(sv), name) &&
				    (int)blobmsg_get_u32(sv) >= 0 && (int)blobmsg_get_u32(sv) <= 9999)
					typed = (int)blobmsg_get_u32(sv) + 1;	/* +1: a typed 0 is a value too */

		if (blobmsg_type(cur) != BLOBMSG_TYPE_STRING || n >= 32)
			continue;
		n++;
		slot++;
		if (!strncmp(name, "iface:", 6)) {
			for (size_t i = 0; i < json_object_array_length(wired); i++)
				if (!strcmp(jstr(json_object_array_get_idx(wired, i), "interface"), name + 6))
					w = json_object_array_get_idx(wired, i);
			if (!w)
				continue;
			iface = name + 6;
		} else {
			if (!(rec = mm_registry_find(&registry, name)))
				continue;
			conn = connection_of(jstr(rec, "device_id"), rec);
			iface = jstr(conn, "interface");
		}
		while (!with_wired && !typed && wired_metric(wired, PRIORITY_METRIC(slot)))
			slot++;
		it = json_object_new_object();
		if (w)
			json_object_object_add(it, "interface_id", json_object_new_string(name));
		else
			json_object_object_add(it, "device_id", json_object_new_string(jstr(rec, "device_id")));
		json_object_object_add(it, "priority", json_object_new_int(n));
		metric = typed ? typed - 1 : PRIORITY_METRIC(slot);
		if (iface && json_object_object_get(json_object_object_get(img, "network"), iface)) {
			json_object_object_add(it, "interface", json_object_new_string(iface));
			json_object_object_add(it, "metric", json_object_new_int(metric));
			if (metric_op(img, iface, metric, ops)) {
				/* a frozen modem is touched by no one, its interface's metric and route included (r48 audit:
				 * the bot's ⬆️⬇️ moved it); the whole order is refused, nothing half applied */
				if (rec && frozen(jstr(rec, "device_id"))) {
					json_object_object_add(o, "result", json_object_new_string("refused"));
					json_object_object_add(o, "reason", json_object_new_string("the modem is frozen by the operator"));
					json_object_object_add(o, "device_id", json_object_new_string(jstr(rec, "device_id")));
					json_object_put(it);
					json_object_put(conn);
					goto reply;
				}
				json_object_object_add(it, "changed", json_object_new_boolean(1));
			}
			/* its IPv6 twin (wan6) in the same place */
			for (size_t i = 0; w && i < json_object_array_length(json_object_object_get(w, "twins")); i++)
				metric_op(img, json_object_get_string(json_object_array_get_idx(json_object_object_get(w, "twins"), i)), metric, ops);
		}
		json_object_array_add(items, it);
		json_object_put(conn);
	}
	checked = mm_cfg_check(img, ops);
	apply = json_object_object_get(checked, "apply");
	if (apply && json_object_array_length(apply)) {
		size_t i;

		if (mm_uci_apply(conf_dir, cfg.savedir, apply, err, sizeof(err))) {
			json_object_object_add(o, "result", json_object_new_string("failed"));
			json_object_object_add(o, "reason", json_object_new_string(err));
			goto reply;
		}
		for (i = 0; i < json_object_array_length(apply); i++)
			mm_cfg_simulate(img, json_object_array_get_idx(apply, i));
	}
	/* no network reload: netifd restarts an interface whose metric changed, and every connected modem hung up and
	 * dialled again on each «Сделать основным» (bench 2026-10-20, 15:03 and 15:08). The configuration keeps the
	 * order for the next ifup; the live routes move now — every one against the kernel's metric, not only where
	 * the configuration changed (bench 2026-10-22: a press after a failed move found UCI right and moved nothing) */
	{
		json_object *pk = json_object_new_array();

		for (size_t i = 0; i < json_object_array_length(items); i++) {
			json_object *it = json_object_array_get_idx(items, i), *st = NULL;
			const char *dev = jstr(it, "device_id") ?
					  session_dev(sessions ? json_object_object_get(sessions, jstr(it, "device_id")) : NULL) : NULL;

			/* a wired uplink's device is netifd's word */
			if (!jstr(it, "device_id") && jstr(it, "interface") && (st = netifd_call(jstr(it, "interface"), "status")))
				dev = jstr(st, "l3_device");
			/* a frozen modem's live route is not moved either (the audit of r49) */
			if (json_object_object_get(it, "metric") && dev && !(jstr(it, "device_id") && frozen(jstr(it, "device_id")))) {
				json_object *m = json_object_new_object();

				json_object_object_add(m, "dev", json_object_new_string(dev));
				json_object_object_add(m, "metric", json_object_get(json_object_object_get(it, "metric")));
				json_object_array_add(pk, m);
			}
			json_object_put(st);
		}
		char top0[IFNAMSIZ + 1] = "", *r4 = slurp(PROC_NET_ROUTE);
		json_object *routes = mm_failover_routes(r4 ? r4 : "");

		free(r4);
		if (mm_failover_top(routes, NULL))
			snprintf(top0, sizeof(top0), "%s", mm_failover_top(routes, NULL));
		json_object_put(routes);
		live_moved = pk;
		snprintf(live_top0, sizeof(live_top0), "%s", top0);
	}
	metrics_note(json_object_object_get(img, "network"));
	for (size_t i = 0; i < json_object_array_length(items); i++) {
		json_object *it = json_object_array_get_idx(items, i);
		char detail[96];

		if (!jstr(it, "device_id"))
			continue;	/* a wired uplink: no modem's history */
		snprintf(detail, sizeof(detail), "priority %d%s%.20s%s%.24s%s", json_object_get_int(json_object_object_get(it, "priority")),
			 jstr(it, "interface") ? ", metric of " : "", jstr(it, "interface") ? jstr(it, "interface") : "",
			 tb[PR_WHO] ? " (" : "", tb[PR_WHO] ? blobmsg_get_string(tb[PR_WHO]) : "", tb[PR_WHO] ? ")" : "");
		mm_history_add(&history, jstr(it, "device_id"), (long long)time(NULL), now_mono_ms(), "priority", detail);
	}
	history_dirty = true;
	ULOG_INFO("modem priority set by the operator: %d uplink(s), %d metric(s) changed\n", n,
		  apply ? (int)json_object_array_length(apply) : 0);
	json_object_object_add(o, "result", json_object_new_string("done"));
	json_object_object_add(o, "changed", json_object_new_int(apply ? (int)json_object_array_length(apply) : 0));
reply:
	json_object_object_add(o, "items", items);
	json_object_put(checked);
	json_object_put(img);
	json_object_put(ops);
	json_object_put(wired);
	if (live_moved) {
		/* the reply waits for the live routes; the order itself stands (the configuration is written) */
		priority_live_start(ctx, req, o, live_moved, live_top0);
		json_object_put(live_moved);
		return 0;
	}
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/* ---- native AT dial (spec 19.4): asked by netifd proto medvemodem ---- */

enum { DL_ID, DL_APN, DL_PDPTYPE, DL_IFACE, __DL_MAX };
const struct blobmsg_policy dial_policy[4] = {
	[DL_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[DL_APN] = { .name = "apn", .type = BLOBMSG_TYPE_STRING },
	[DL_PDPTYPE] = { .name = "pdptype", .type = BLOBMSG_TYPE_STRING },
	[DL_IFACE] = { .name = "interface", .type = BLOBMSG_TYPE_STRING },
};

/*
 * The APN login of the dial: options auth, username and password of the netifd interface that asked (proto
 * medvemodem, this modem's device_id), read here from /etc/config/network, so the password never travels on a command
 * line (ubus call arguments show in ps). false with err when the login is unusable.
 */
static bool dial_login(json_object *job, const char *iface, const char *id, char *err, size_t err_size)
{
	static const char *const npk[] = { "network", NULL };
	json_object *all, *sec;
	bool ok = true;

	err[0] = '\0';
	if (!iface || !uci_plain_name(iface) || !(all = mm_uci_read(conf_dir, npk, err, err_size))) {
		err[0] = '\0';
		return true;
	}
	sec = json_object_object_get(json_object_object_get(all, "network"), iface);
	if (sec && jstr(sec, "proto") && !strcmp(jstr(sec, "proto"), "medvemodem") &&
	    jstr(sec, "device_id") && !strcmp(jstr(sec, "device_id"), id))
		ok = mm_dial_job_auth(job, jstr(sec, "auth"), jstr(sec, "username"), jstr(sec, "password"), err, err_size);
	json_object_put(all);
	return ok;
}

/* the tty of one USB interface of the modem (a dial recipe's data port), or NULL */
static const char *tty_of_interface(json_object *srv, int number)
{
	json_object *cands = json_object_object_get(json_object_object_get(srv, "port_roles"), "candidates");
	size_t i;

	for (i = 0; cands && i < json_object_array_length(cands); i++) {
		json_object *c = json_object_array_get_idx(cands, i);

		if (jstr(c, "kind") && !strcmp(jstr(c, "kind"), "tty") && jstr(c, "number") &&
		    strtol(jstr(c, "number"), NULL, 16) == number)	/* bInterfaceNumber is hex in sysfs */
			return jstr(c, "node");
	}
	return NULL;
}

int m_dial(struct ubus_context *ctx, struct ubus_object *obj,
		  struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__DL_MAX];
	json_object *rec, *srv, *recipe, *cmds, *x, *t;
	const char *node, *why, *apn, *pdp, *id;
	bool hangup = !strcmp(method, "hangup");
	char err[160];
	int rc, timeout = 30000;

	(void)obj;
	blobmsg_parse(dial_policy, __DL_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[DL_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = present_record(tb[DL_ID])))
		return mm_registry_find(&registry, blobmsg_get_string(tb[DL_ID])) ?
			at_refuse(ctx, req, blobmsg_get_string(tb[DL_ID]), "device not present", NULL) : UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	srv = served(rec);
	recipe = json_object_object_get(json_object_object_get(srv, "profile"), "dial");
	if (!recipe) {
		json_object_put(srv);
		return at_refuse(ctx, req, id, "this modem's profile has no AT dial recipe", NULL);
	}
	node = engine_at_port(srv, &why);
	if (!node) {
		rc = at_refuse(ctx, req, id, why, NULL);
		json_object_put(srv);
		return rc;
	}
	apn = tb[DL_APN] ? blobmsg_get_string(tb[DL_APN]) : "";
	pdp = mm_dial_pdp(tb[DL_PDPTYPE] ? blobmsg_get_string(tb[DL_PDPTYPE]) : NULL);
	if (!pdp) {
		json_object_put(srv);
		return at_refuse(ctx, req, id, "pdptype must be ipv4, ipv6 or ipv4v6", NULL);
	}
	if (json_object_object_get_ex(recipe, "timeout_ms", &t))
		timeout = json_object_get_int(t);
	if (!hangup && jstr(recipe, "flow") && !strcmp(jstr(recipe, "flow"), "3gpp")) {
		/* the 3GPP dialogue (HANDOFF 171): one worker step; a recovery's request for a new session is used once */
		bool cold = dial_cold && json_object_object_get(dial_cold, id);

		x = mm_dial_job(recipe, apn, pdp, cold, dial_plmn ? jstr(dial_plmn, id) : NULL, timeout - 3000, err, sizeof(err));
		if (x && !dial_login(x, tb[DL_IFACE] ? blobmsg_get_string(tb[DL_IFACE]) : NULL, id, err, sizeof(err))) {
			json_object_put(x);
			x = NULL;
		}
		if (!x) {
			json_object_put(srv);
			return at_refuse(ctx, req, id, err, NULL);
		}
		if (json_object_object_get(recipe, "data_port")) {
			/* XMM over NCM: the session's data is bound to a port of its own, never the AT port */
			int n = json_object_get_int(json_object_object_get(json_object_object_get(recipe, "data_port"), "interface"));
			const char *data = tty_of_interface(srv, n);

			if (!data || !strcmp(data, node)) {
				snprintf(err, sizeof(err), "the data port of this modem (USB interface %d) %s", n,
					 data ? "is its AT port" : "is not there");
				json_object_put(x);
				json_object_put(srv);
				return at_refuse(ctx, req, id, err, NULL);
			}
			{
				/* the worker opens it as it opens the AT port: in the device directory */
				const char *base = strrchr(data, '/');
				char path[160];

				snprintf(path, sizeof(path), "%s/%s", dev_dir, base ? base + 1 : data);
				json_object_object_add(x, "data_node", json_object_new_string(path));
			}
		}
		if (cold)
			json_object_object_del(dial_cold, id);
		if ((t = radio_dial_restore(id, rec)))
			json_object_object_add(x, "gtact", t);
		json_object_object_add(x, "recipe", json_object_get(recipe));
		cmds = json_object_new_array();
		json_object_array_add(cmds, json_object_new_string("3gpp dialogue"));
		rc = at_begin(ctx, req, rec, AT_DIAL, node, cmds, NULL, timeout, x);
		json_object_put(srv);
		return rc;
	}
	cmds = mm_dial_commands(recipe, hangup ? "hangup" : "dial", apn, pdp, err, sizeof(err));
	if (!cmds) {
		json_object_put(srv);
		return at_refuse(ctx, req, id, err, NULL);
	}
	x = json_object_new_object();
	json_object_object_add(x, "recipe", json_object_get(recipe));
	json_object_object_add(x, "apn", json_object_new_string(apn));
	json_object_object_add(x, "pdp", json_object_new_string(pdp));
	rc = at_begin(ctx, req, rec, hangup ? AT_HANGUP : AT_DIAL, node, cmds, NULL, timeout, x);
	json_object_put(srv);
	return rc;
}


void core_session_init(void)
{
	sessions = json_object_new_object();
	netifd_pending = json_object_new_array();
	netifd_timer.cb = netifd_fired;
	job_timer.cb = job_fired;
}

void core_session_connect(struct ubus_context *ctx)
{
	netifd_events.cb = netifd_event;
	if (ubus_register_event_handler(ctx, &netifd_events, "network.interface"))
		ULOG_WARN("cannot listen to netifd events; session state follows requests only\n");
	sessions_initial();
}

void core_session_stop(void)
{
	json_object_put(job.steps);
	job.steps = NULL;
	json_object_put(job.last);
	job.last = NULL;
	json_object_put(sessions);
	sessions = NULL;
	json_object_put(netifd_pending);
	netifd_pending = NULL;
	json_object_put(deactivated);
	deactivated = NULL;
	json_object_put(iface_retries);
	iface_retries = NULL;
	json_object_put(iface_raised);
	iface_raised = NULL;
	json_object_put(reg_denied);
	reg_denied = NULL;
}
