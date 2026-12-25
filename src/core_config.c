/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Configuration transactions (spec 17), UCI reload hook supervision,
 * ledger queries, and QModem global auto-probe synchronization.
 * Extracted from medvemodemd.c (core split stage 3).
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <libubox/ulog.h>

#include "daemon.h"
#include "core_config.h"
#include "cfgplan.h"
#include "netcfg.h"
#include "ucistore.h"

#define MM_RELOAD_TIMEOUT_MS 30000

struct mm_cfgtxn cfg;
static struct uloop_process reload_proc;
static struct uloop_timeout reload_kill;
static bool reload_running, reload_killed, reload_deferred;
static struct ubus_context *reload_ctx;
static struct ubus_request_data reload_req;
static json_object *reload_reply;	/* the answer held until the reload ends */

static struct {
	bool active;
	char device_id[160];
	struct ubus_context *ctx;
	struct ubus_request_data req;
} pending_release;

static int reply_config(struct ubus_context *ctx, struct ubus_request_data *req, json_object *r);
static void release_after_qmodem(int status);

bool reload_is_running(void)
{
	return reload_running;
}

bool pending_release_active(void)
{
	return pending_release.active;
}

bool pending_release_for(const char *id)
{
	return pending_release.active && id && !strcmp(pending_release.device_id, id);
}

const char *mm_engine_savedir(void)
{
	return cfg.savedir;
}

const char *ledger_backend(const char *id)
{
	json_object *led = json_object_object_get(json_object_object_get(cfg.ledger, "devices"), id), *b = NULL;

	return json_object_object_get_ex(led, "backend", &b) ? json_object_get_string(b) : NULL;
}

/* the modem's interface by the ledger, or NULL */
const char *ledger_interface(const char *id)
{
	json_object *led = json_object_object_get(json_object_object_get(cfg.ledger, "devices"), id), *v = NULL;

	return json_object_object_get_ex(led, "interface", &v) ? json_object_get_string(v) : NULL;
}

/* {device_id: ledger} (borrowed, may be NULL): mgr_orphans.c checks which interfaces belong to an absent modem */
json_object *ledger_devices(void)
{
	return json_object_object_get(cfg.ledger, "devices");
}

void core_config_recover(void)
{
	if (cfg.recovered) {
		json_object *pk = NULL;
		ULOG_WARN("configuration transaction %s was interrupted: %s\n",
			  json_object_get_string(json_object_object_get(cfg.recovered, "txn")), status_of(cfg.recovered));
		json_object_object_get_ex(cfg.recovered, "packages", &pk);
		reload_start(pk);
	}
}

void core_config_stop(void)
{
	if (reload_running && reload_proc.pid > 0)
		kill(-reload_proc.pid, SIGKILL);
	uloop_timeout_cancel(&reload_kill);
	json_object_put(reload_reply);
	reload_reply = NULL;
	mm_cfgtxn_free(&cfg);
}

static json_object *qmodem_global(void *arg, json_object *current, json_object *ledgers)
{
	json_object *g = json_object_new_object(), *d = json_object_new_object(), *opts = json_object_new_array(), *o;

	(void)arg; (void)current; (void)ledgers;
	o = json_object_new_object();
	json_object_object_add(o, "package", json_object_new_string("qmodem"));
	json_object_object_add(o, "section", json_object_new_string("main"));
	json_object_object_add(o, "option", json_object_new_string("block_auto_probe"));
	json_object_object_add(o, "value", json_object_new_string("1"));
	json_object_array_add(opts, o);
	json_object_object_add(d, "options", opts);
	json_object_object_add(d, "sections", json_object_new_object());
	json_object_object_add(d, "list_items", json_object_new_array());
	json_object_object_add(d, "backend", json_object_new_string("qmodem-global"));
	json_object_object_add(g, "action", json_object_new_string("configure"));
	json_object_object_add(g, "reason", json_object_new_string("QModem gets only the modems it is handed"));
	json_object_object_add(g, "desired", d);
	return g;
}

/* QModem's own auto-probe stays off while any modem is handed to it */
void qmodem_global_sync(void)
{
	json_object *devs = json_object_object_get(cfg.ledger, "devices"), *r;
	bool any = false, have = devs && json_object_object_get(devs, "@qmodem");

	if (devs) {
		json_object_object_foreach(devs, id, led)
			if (id[0] != '@' && jstr(led, "backend") && !strcmp(jstr(led, "backend"), "qmodem"))
				any = true;
	}
	if (any == have)
		return;
	r = mm_cfgtxn_run(&cfg, "@qmodem", any ? qmodem_global : NULL, NULL, false, now_mono_ms());
	ULOG_INFO("QModem auto-probe %s: %s\n", any ? "switched off" : "restored", status_of(r));
	json_object_put(r);
}

/* ---- configuration transactions (spec 17) ---- */

static void reload_done(const char *result)
{
	json_object *e;

	reload_running = false;
	uloop_timeout_cancel(&reload_kill);
	ULOG_INFO("configuration reload: %s\n", result);
	if (job_in_reload())
		job_after_reload();
	if (!reload_reply)
		return;
	json_object_object_add(reload_reply, "reload", json_object_new_string(result));
	e = json_object_new_object();
	json_object_object_foreach(reload_reply, k, v)
		if (!strcmp(k, "device_id") || !strcmp(k, "txn") || !strcmp(k, "status") || !strcmp(k, "packages") ||
		    !strcmp(k, "reload"))
			json_object_object_add(e, k, json_object_get(v));
	broadcast("medvemodem.config", e);
	json_object_put(e);
	if (reload_deferred) {
		reply_config(reload_ctx, &reload_req, reload_reply);
		ubus_complete_deferred_request(reload_ctx, &reload_req, UBUS_STATUS_OK);
		reload_deferred = false;
	}
	json_object_put(reload_reply);
	reload_reply = NULL;
}

static void reload_exited(struct uloop_process *p, int ret)
{
	char why[64];

	(void)p;
	if (reload_killed)
		snprintf(why, sizeof(why), "timeout");
	else if (WIFEXITED(ret) && WEXITSTATUS(ret) == 0)
		snprintf(why, sizeof(why), "ok");
	else if (WIFEXITED(ret))
		snprintf(why, sizeof(why), "failed (exit %d)", WEXITSTATUS(ret));
	else
		snprintf(why, sizeof(why), "failed (signal %d)", WTERMSIG(ret));
	reload_done(why);
}

static void reload_timeout(struct uloop_timeout *t)
{
	(void)t;
	if (reload_running && reload_proc.pid > 0) {
		reload_killed = true;
		kill(-reload_proc.pid, SIGKILL);
	}
}

/* Run the reload hook for the committed packages; false when there is none to run. */
bool reload_start(json_object *packages)
{
	const char *argv[8];
	size_t i, n = 0;
	pid_t pid;

	if (!strcmp(reload_hook, "none") || !packages || !json_object_array_length(packages))
		return false;
	argv[n++] = reload_hook;
	for (i = 0; i < json_object_array_length(packages) && n < 7; i++)
		argv[n++] = json_object_get_string(json_object_array_get_idx(packages, i));
	argv[n] = NULL;
	pid = fork();
	if (pid < 0) {
		ULOG_ERR("cannot start the reload hook: %s\n", strerror(errno));
		return false;
	}
	if (pid == 0) {
		int fd = open("/dev/null", O_RDWR);
		setpgid(0, 0);
		if (fd >= 0) {
			dup2(fd, 0);
			if (fd > 2)
				close(fd);
		}
		/* not the engine's ubus socket or other descriptors into `network reload` (audit 2026-10-20) */
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		execv(reload_hook, (char *const *)argv);
		_exit(127);
	}
	reload_proc.pid = pid;
	reload_proc.cb = reload_exited;
	uloop_process_add(&reload_proc);
	reload_running = true;
	reload_killed = false;
	reload_kill.cb = reload_timeout;
	uloop_timeout_set(&reload_kill, MM_RELOAD_TIMEOUT_MS);
	return true;
}

json_object *desire(void *arg, json_object *current, json_object *ledgers)
{
	return mm_netcfg_desired(json_object_object_get(arg, "rec"), current, ledgers, json_object_object_get(arg, "env"));
}

/* what the generator needs to know about this router */
bool auto_connecting;

/* a wired uplink is up now (netifd): a modem's new interface goes behind it (the owner's R3S, 2026-10-25) */
static bool wired_up_now(void)
{
	json_object *w = wired_now(NULL);
	bool up = false;

	for (size_t i = 0; !up && i < json_object_array_length(w); i++) {
		json_object *st = netifd_call(jstr(json_object_array_get_idx(w, i), "interface"), "status");

		up = json_object_get_boolean(json_object_object_get(st, "up"));
		json_object_put(st);
	}
	json_object_put(w);
	return up;
}	/* the bring-up in hand is auto_connect_sync's (a backup metric) */

json_object *desire_arg(json_object *rec)
{
	static const char *const protos[] = { "modemmanager", "qmi", "mbim", "ncm", "dhcp", "medvemodem", NULL };
	json_object *a = json_object_new_object(), *env = json_object_new_object(), *list = json_object_new_array();
	char path[300];
	int i;

	for (i = 0; protos[i]; i++) {
		snprintf(path, sizeof(path), "%s/%s.sh", proto_dir, protos[i]);
		/* dhcp is built into netifd */
		if (!strcmp(protos[i], "dhcp") || access(path, F_OK) == 0)
			json_object_array_add(list, json_object_new_string(protos[i]));
	}
	json_object_object_add(env, "modemmanager", json_object_new_string(mm_backend));
	json_object_object_add(env, "mm_installed", json_object_new_boolean(mm_installed()));
	json_object_object_add(env, "protos", list);
	json_object_object_add(env, "qmodem", json_object_new_boolean(qmodem_installed()));
	if (auto_connecting)
		json_object_object_add(env, "auto_connect", json_object_new_boolean(1));
	if (wired_up_now())
		json_object_object_add(env, "wired_up", json_object_new_boolean(1));
	/* the highest metric of the wired uplinks: a modem's backup metric goes behind it (the owner's R3S, 2026-10-30:
	 * a WAN at metric 100 and a new E171 at the fixed backup 100 — the modem took the default route) */
	{
		json_object *w = wired_now(NULL);
		int top = -1;

		for (size_t i = 0; i < json_object_array_length(w); i++) {
			json_object *m = json_object_object_get(json_object_array_get_idx(w, i), "metric");

			if (m && json_object_get_int(m) > top)
				top = json_object_get_int(m);
		}
		json_object_put(w);
		if (top >= 0)
			json_object_object_add(env, "wired_metric", json_object_new_int(top));
	}
	/* an interface set up by hand the operator handed over just now (mgr_foreign.c): rewritten as with option adopt */
	if (foreign_adopt(jstr(rec, "device_id")))
		json_object_object_add(env, "adopt", json_object_new_string(foreign_adopt(jstr(rec, "device_id"))));
	json_object_object_add(a, "rec", served(rec));
	json_object_object_add(a, "env", env);
	return a;
}

const char *status_of(json_object *r)
{
	json_object *v = NULL;
	return json_object_object_get_ex(r, "status", &v) ? json_object_get_string(v) : "";
}

/* Answer now, or after the reload of what was committed. */
/* a configuration change in the device's history: the page's journal shows what the engine wrote */
void config_note(json_object *r, const char *what)
{
	const char *st = status_of(r), *id = jstr(r, "device_id");
	char detail[128];

	if (!id || (strcmp(st, "committed") && strcmp(st, "rolled-back")))
		return;
	snprintf(detail, sizeof(detail), "%s %s %s", what, st,
		 jstr(json_object_object_get(r, "generator"), "interface") ? jstr(json_object_object_get(r, "generator"), "interface") : "");
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "config", detail);
	history_dirty = true;
}

/* a configuration answer as served: a copy without the SIM PIN the interface carries (option pincode) */
json_object *config_served(json_object *r)
{
	json_object *c = NULL;

	if (!r || json_object_deep_copy(r, &c, NULL)) {
		json_object_put(c);
		c = json_object_new_object();
		json_object_object_add(c, "status", json_object_new_string("failed"));
		json_object_object_add(c, "error", json_object_new_string("out of memory"));
		return c;
	}
	mm_netcfg_hide_pin(c);
	return c;
}

static int reply_config(struct ubus_context *ctx, struct ubus_request_data *req, json_object *r)
{
	json_object *c = config_served(r);
	int rc = reply_json(ctx, req, NULL, c);

	json_object_put(c);
	return rc;
}

static int finish(struct ubus_context *ctx, struct ubus_request_data *req, json_object *r)
{
	json_object *ops = NULL, *packages = NULL;
	int rc;

	json_object_object_get_ex(r, "ops", &ops);
	json_object_object_get_ex(r, "packages", &packages);
	if (strcmp(status_of(r), "planned")) {
		qmodem_global_sync();
		inhibits_sync();
	}
	if ((!strcmp(status_of(r), "committed") || !strcmp(status_of(r), "rolled-back")) &&
	    ops && json_object_array_length(ops) && reload_start(packages)) {
		reload_reply = r;
		reload_ctx = ctx;
		ubus_defer_request(ctx, req, &reload_req);
		reload_deferred = true;
		return UBUS_STATUS_OK;
	}
	if (!strcmp(status_of(r), "committed") || !strcmp(status_of(r), "rolled-back"))
		json_object_object_add(r, "reload", json_object_new_string(strcmp(reload_hook, "none") ? "not needed" : "disabled"));
	rc = reply_config(ctx, req, r);
	json_object_put(r);
	return rc;
}

enum { CFG_ID, CFG_RELEASE, __CFG_MAX };
const struct blobmsg_policy config_policy[] = {
	[CFG_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[CFG_RELEASE] = { .name = "release", .type = BLOBMSG_TYPE_BOOL },
};

/* the device_id behind an id or attachment; a device only the ledger knows keeps its id */
static const char *config_device(struct blob_attr **tb, json_object **rec)
{
	json_object *idv = NULL;
	const char *id = blobmsg_get_string(tb[CFG_ID]);

	*rec = mm_registry_find(&registry, id);
	if (*rec && json_object_object_get_ex(*rec, "device_id", &idv))
		return json_object_get_string(idv);
	return id;
}

static int config_call(struct ubus_context *ctx, struct ubus_request_data *req, struct blob_attr *msg,
		       const char *what)
{
	struct blob_attr *tb[__CFG_MAX];
	json_object *rec, *r, *led;
	const char *id;
	bool release;

	blobmsg_parse(config_policy, __CFG_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[CFG_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	id = config_device(tb, &rec);
	led = mm_cfgtxn_ledger(&cfg, id);
	json_object_put(led);
	if (!rec && !led)
		return UBUS_STATUS_NOT_FOUND;
	release = !strcmp(what, "release") || (tb[CFG_RELEASE] && blobmsg_get_bool(tb[CFG_RELEASE]));
	/* a frozen modem's configuration is touched by no one (r48 audit): a plan is shown, nothing applied or released */
	if (strcmp(what, "plan") && frozen(id)) {
		r = json_object_new_object();
		json_object_object_add(r, "device_id", json_object_new_string(id));
		json_object_object_add(r, "status", json_object_new_string("refused"));
		json_object_object_add(r, "reason", json_object_new_string("the modem is frozen by the operator"));
		return finish(ctx, req, r);
	}
	if (strcmp(what, "plan") && (reload_running || job_is_active() || pending_release.active)) {
		r = json_object_new_object();
		json_object_object_add(r, "device_id", json_object_new_string(id));
		json_object_object_add(r, "status", json_object_new_string("busy"));
		json_object_object_add(r, "reason", json_object_new_string("another configuration change is being applied"));
		return finish(ctx, req, r);
	}
	if (release && strcmp(what, "plan") && ledger_backend(id) && !strcmp(ledger_backend(id), "qmodem") &&
	    rec && qmodem_section_of(rec)) {
		/* QModem lets go first (its section, interface and dialer), then our ledger */
		char script[300], sec[64];
		const char *argv[] = { script, "remove", sec, NULL };

		qmodem_scan_script(script, sizeof(script));
		snprintf(sec, sizeof(sec), "%s", qmodem_section_of(rec));
		if (hook_run(argv, release_after_qmodem)) {
			pending_release.active = true;
			snprintf(pending_release.device_id, sizeof(pending_release.device_id), "%s", id);
			pending_release.ctx = ctx;
			ubus_defer_request(ctx, req, &pending_release.req);
			return UBUS_STATUS_OK;
		}
	}
	if (!strcmp(what, "rollback")) {
		r = mm_cfgtxn_rollback(&cfg, id, now_mono_ms());
	} else if (release) {
		r = mm_cfgtxn_run(&cfg, id, NULL, NULL, !strcmp(what, "plan"), now_mono_ms());
	} else if (!rec) {
		r = json_object_new_object();
		json_object_object_add(r, "device_id", json_object_new_string(id));
		json_object_object_add(r, "status", json_object_new_string("refused"));
		json_object_object_add(r, "reason", json_object_new_string("the modem is not known to the registry"));
	} else {
		json_object *arg = desire_arg(rec);
		r = mm_cfgtxn_run(&cfg, id, desire, arg, !strcmp(what, "plan"), now_mono_ms());
		json_object_put(arg);
	}
	if (strcmp(what, "plan")) {
		ULOG_WARN("config %s %s: %s\n", what, id, status_of(r));
		config_note(r, what);
		if (!strcmp(what, "apply") && !strcmp(status_of(r), "committed"))
			stale_helpers_stop(id);
	}
	return finish(ctx, req, r);
}

/*
 * The modem's own settings (config device, option id): options set or, with a NULL value, removed; the section made when
 * the modem has none (r34.1: mgr_radio.c keeps the network mode the operator chose there). True when written or nothing
 * to write.
 */
bool device_options_set(const char *id, const char *const *keys, const char *const *values, int n)
{
	json_object *img = json_object_get(medvemodem_uci()), *ops = json_object_new_array(), *cur, *checked, *apply;
	const char *sec = NULL;
	char made[24], err[160];
	unsigned long h = 5381;
	bool ok = true;
	int i;

	if (!id || !*id) {
		json_object_put(img);
		json_object_put(ops);
		return false;
	}
	if (img) {
		json_object_object_foreach(img, name, s)
			if (!sec && jstr(s, ".type") && !strcmp(jstr(s, ".type"), "device") && jstr(s, "id") && !strcmp(jstr(s, "id"), id))
				sec = name;
	}
	if (!sec) {
		const char *c;
		json_object *op;
		bool any = false;

		/* nothing to set on a modem without settings: no empty section (the second r36 audit) */
		for (i = 0; i < n; i++)
			any = any || values[i];
		if (!any) {
			json_object_put(img);
			json_object_put(ops);
			return true;
		}
		op = json_object_new_object();
		for (c = id; *c; c++)
			h = h * 33 + (unsigned char)*c;
		snprintf(made, sizeof(made), "dev_%08lx", h & 0xffffffffUL);
		sec = made;
		json_object_object_add(op, "op", json_object_new_string("add-section"));
		json_object_object_add(op, "package", json_object_new_string("medvemodem"));
		json_object_object_add(op, "section", json_object_new_string(sec));
		json_object_object_add(op, "type", json_object_new_string("device"));
		json_object_array_add(ops, op);
		op = json_object_new_object();
		json_object_object_add(op, "op", json_object_new_string("set"));
		json_object_object_add(op, "package", json_object_new_string("medvemodem"));
		json_object_object_add(op, "section", json_object_new_string(sec));
		json_object_object_add(op, "option", json_object_new_string("id"));
		json_object_object_add(op, "value", json_object_new_string(id));
		json_object_array_add(ops, op);
	}
	for (i = 0; i < n; i++) {
		json_object *op = json_object_new_object(), *s = img ? json_object_object_get(img, sec) : NULL;
		const char *was = jstr(s, keys[i]);

		if ((!values[i] && !was) || (values[i] && was && !strcmp(values[i], was))) {
			json_object_put(op);
			continue;
		}
		json_object_object_add(op, "op", json_object_new_string(values[i] ? "set" : "delete"));
		json_object_object_add(op, "package", json_object_new_string("medvemodem"));
		json_object_object_add(op, "section", json_object_new_string(sec));
		json_object_object_add(op, "option", json_object_new_string(keys[i]));
		if (values[i])
			json_object_object_add(op, "value", json_object_new_string(values[i]));
		/* the value read: the check refuses a change over anything else (the r36 audit: without it a second change
		 * of a kept mode was «changed-since» and skipped while the caller was told it was written) */
		if (s && json_object_object_get(s, keys[i]))
			json_object_object_add(op, "expect", json_object_get(json_object_object_get(s, keys[i])));
		json_object_array_add(ops, op);
	}
	if (json_object_array_length(ops)) {
		json_object *skipped;

		cur = json_object_new_object();
		json_object_object_add(cur, "medvemodem", img ? json_object_get(img) : json_object_new_object());
		checked = mm_cfg_check(cur, ops);
		apply = json_object_object_get(checked, "apply");
		skipped = json_object_object_get(checked, "skipped");
		if (skipped && json_object_array_length(skipped)) {
			ULOG_WARN("settings of %s not written: %s\n", id, json_object_to_json_string(skipped));
			ok = false;
		} else if (apply && json_object_array_length(apply) && mm_uci_apply(conf_dir, cfg.savedir, apply, err, sizeof(err))) {
			ULOG_WARN("settings of %s not written: %s\n", id, err);
			ok = false;
		}
		json_object_put(checked);
		json_object_put(cur);
	}
	json_object_put(ops);
	json_object_put(img);
	return ok;
}

/*
 * The modem's interface written again from its settings, as config_apply does (r34.1: mgr_radio.c after the operator's
 * network mode, which proto modemmanager reads from the interface): committed packages are told by the reload hook, which
 * restarts only what changed. The result's status: committed, unchanged, busy or the transaction's own. A new object.
 */
json_object *config_apply_device(const char *id)
{
	json_object *rec = mm_registry_find(&registry, id), *r, *arg, *ops = NULL, *packages = NULL;

	if (reload_running || job_is_active() || pending_release.active || !rec) {
		r = json_object_new_object();
		json_object_object_add(r, "device_id", json_object_new_string(id ? id : ""));
		json_object_object_add(r, "status", json_object_new_string(rec ? "busy" : "refused"));
		return r;
	}
	arg = desire_arg(rec);
	r = mm_cfgtxn_run(&cfg, id, desire, arg, false, now_mono_ms());
	json_object_put(arg);
	ULOG_WARN("config apply %s (its settings changed): %s\n", id, status_of(r));
	config_note(r, "apply");
	json_object_object_get_ex(r, "ops", &ops);
	json_object_object_get_ex(r, "packages", &packages);
	if (!strcmp(status_of(r), "committed") && ops && json_object_array_length(ops))
		reload_start(packages);
	qmodem_global_sync();
	inhibits_sync();
	return r;
}

static void release_after_qmodem(int status)
{
	json_object *r = mm_cfgtxn_run(&cfg, pending_release.device_id, NULL, NULL, false, now_mono_ms());
	char d[32];

	snprintf(d, sizeof(d), "exit %d", WIFEXITED(status) ? WEXITSTATUS(status) : -1);
	json_object_object_add(r, "qmodem_remove", json_object_new_string(d));
	ULOG_INFO("config release %s from QModem: %s\n", pending_release.device_id, status_of(r));
	qmodem_global_sync();
	inhibits_sync();
	reply_config(pending_release.ctx, &pending_release.req, r);
	ubus_complete_deferred_request(pending_release.ctx, &pending_release.req, UBUS_STATUS_OK);
	json_object_put(r);
	memset(&pending_release, 0, sizeof(pending_release));
}

/*
 * An interface whose modem is gone (mgr_orphans.c; the owner, 2026-11-20: «после всех перетыканий mm плодятся уже аж до
 * mm10»): the device's ledger released (id NULL: a section no ledger knows), then the section itself where it is left
 * with no proto: a release keeps the fields it never wrote, and the metric «Сделать основным» writes is one of them, so
 * the name stayed taken. whole: the operator's «Удалить», the section goes with every field. The packages committed are
 * reloaded as after any transaction (the hook tells netifd, never a restart). A new object.
 */
json_object *iface_drop(const char *id, const char *iface, bool whole)
{
	static const char *const npk[] = { "network", NULL };
	json_object *r, *all, *sec, *ops, *checked, *apply, *v = NULL;
	char err[160];

	if (reload_running || job_is_active() || pending_release.active) {
		r = json_object_new_object();
		json_object_object_add(r, "status", json_object_new_string("busy"));
		json_object_object_add(r, "reason", json_object_new_string("another configuration change is being applied"));
		return r;
	}
	if (id) {
		r = mm_cfgtxn_run(&cfg, id, NULL, NULL, false, now_mono_ms());
		if (strcmp(status_of(r), "committed") && strcmp(status_of(r), "unchanged"))
			return r;
	} else {
		r = json_object_new_object();
		json_object_object_add(r, "status", json_object_new_string("unchanged"));
	}
	if (!json_object_object_get_ex(r, "ops", &v) || !json_object_is_type(v, json_type_array))
		json_object_object_add(r, "ops", json_object_new_array());
	if (!json_object_object_get_ex(r, "packages", &v) || !json_object_is_type(v, json_type_array))
		json_object_object_add(r, "packages", json_object_new_array());
	if (iface && (all = mm_uci_read(conf_dir, npk, err, sizeof(err)))) {
		sec = json_object_object_get(json_object_object_get(all, "network"), iface);
		if (sec && jstr(sec, ".type") && !strcmp(jstr(sec, ".type"), "interface") && (whole || !jstr(sec, "proto"))) {
			json_object *op = json_object_new_object();

			json_object_object_add(op, "op", json_object_new_string("delete-section"));
			json_object_object_add(op, "package", json_object_new_string("network"));
			json_object_object_add(op, "section", json_object_new_string(iface));
			json_object_object_add(op, "expect", json_object_get(sec));
			ops = json_object_new_array();
			json_object_array_add(ops, op);
			checked = mm_cfg_check(all, ops);
			apply = json_object_object_get(checked, "apply");
			if (apply && json_object_array_length(apply)) {
				if (mm_uci_apply(conf_dir, cfg.savedir, apply, err, sizeof(err))) {
					json_object_object_add(r, "status", json_object_new_string("failed"));
					json_object_object_add(r, "error", json_object_new_string(err));
				} else {
					json_object *pk = json_object_object_get(r, "packages");
					bool has = false;

					json_object_array_add(json_object_object_get(r, "ops"), json_object_get(op));
					for (size_t i = 0; i < json_object_array_length(pk); i++)
						has = has || !strcmp(json_object_get_string(json_object_array_get_idx(pk, i)), "network");
					if (!has)
						json_object_array_add(pk, json_object_new_string("network"));
					json_object_object_add(r, "status", json_object_new_string("committed"));
				}
			}
			json_object_put(checked);
			json_object_put(ops);
		}
		json_object_put(all);
	}
	json_object_object_add(r, "interface", iface ? json_object_new_string(iface) : NULL);
	if (!strcmp(status_of(r), "committed")) {
		qmodem_global_sync();
		inhibits_sync();
		if (json_object_array_length(json_object_object_get(r, "ops")))
			reload_start(json_object_object_get(r, "packages"));
	}
	return r;
}

int m_config_plan(struct ubus_context *ctx, struct ubus_object *obj,
			 struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	(void)obj; (void)method;
	return config_call(ctx, req, msg, "plan");
}

int m_config_apply(struct ubus_context *ctx, struct ubus_object *obj,
			  struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	(void)obj; (void)method;
	return config_call(ctx, req, msg, "apply");
}

int m_config_release(struct ubus_context *ctx, struct ubus_object *obj,
			    struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	(void)obj; (void)method;
	return config_call(ctx, req, msg, "release");
}

int m_config_rollback(struct ubus_context *ctx, struct ubus_object *obj,
			     struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	(void)obj; (void)method;
	return config_call(ctx, req, msg, "rollback");
}

int m_config_state(struct ubus_context *ctx, struct ubus_object *obj,
			  struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__CFG_MAX];
	json_object *o = json_object_new_object(), *rec;
	const char *id = NULL;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(config_policy, __CFG_MAX, tb, blob_data(msg), blob_len(msg));
	if (tb[CFG_ID]) {
		id = config_device(tb, &rec);
		json_object_object_add(o, "device_id", json_object_new_string(id));
		json_object_object_add(o, "ledger", mm_cfgtxn_ledger(&cfg, id));
	} else {
		json_object_object_add(o, "devices", json_object_get(json_object_object_get(cfg.ledger, "devices")));
	}
	json_object_object_add(o, "transactions", mm_cfgtxn_log(&cfg, id));
	json_object_object_add(o, "recovered", json_object_get(cfg.recovered));
	json_object_object_add(o, "reload_running", json_object_new_boolean(reload_running));
	rc = reply_config(ctx, req, o);
	json_object_put(o);
	return rc;
}

