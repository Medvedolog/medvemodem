/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Recovery controller (spec 22.1) and automatic recovery watch
 * (spec 22.1.4, 22.1.5, 23).
 * Extracted from medvemodemd.c (core split stage 5).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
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
#include "atport.h"
#include "cfgplan.h"
#include "classify.h"
#include "history.h"
#include "lease.h"
#include "mm_paths.h"
#include "netcfg.h"
#include "profile.h"
#include "recovery.h"
#include "registry.h"
#include "roles.h"
#include "sysfs.h"
#include "ucistore.h"
#include "watch.h"
#include "daemon.h"
#include "core_config.h"
#include "core_at.h"
#include "core_mm.h"
#include "core_session.h"
#include "core_recovery.h"

#define MM_RESTART_QUIET_MS 180000

enum { DEVICE_ID, __DEVICE_MAX };

json_object *watches;

/* ---- recovery controller (spec 22.1) ---- */

/*
 * One recovery at a time on the router: a ladder step on one modem never runs
 * beside another's (22.1.9), and never beside a bring-up, a configuration
 * change, an eSIM operation or an AT job of the same modem (22.1.7). The
 * policy (what may run, loop protection) is recovery.c; this executes a step
 * through the modem's owner or sysfs and then verifies that the modem came
 * back usable (22.1.11), not merely that it re-enumerated.
 */
#define MM_REC_TICK_MS 1000
#define MM_REC_DEADLINE_MS 120000
#define MM_REC_SETTLE_MS 5000
#define MM_REC_CMD_MS 30000
static const struct mm_recovery_cfg rec_cfg = MM_RECOVERY_DEFAULTS;
json_object *rec_states;		/* device_id -> recovery state */
enum rec_phase { REC_CMD, REC_SECOND, REC_VERIFY };
static struct {
	bool active, deferred, proc_running, mm_owned, automatic, web;
	enum rec_phase phase;
	int level, cmd, ncmds, ports0;
	long long gen0;
	char device_id[160], reason[40], usb[64], mm_index[16], iface[32], port[PATH_MAX];
	char at_path[160];	/* L4 without ModemManager: the modem's own reset over the engine's AT port */
	const char *cmds[2];
	long long started, deadline, verify_from, last_nudge;
	unsigned long passes0;
	struct ubus_context *ctx;
	struct ubus_request_data req;
	json_object *steps, *unbound;
	char waiting[96];	/* what verification still waits for, for the page */
	struct uloop_process proc;
	struct uloop_timeout timer, kill;
} rj;

bool rec_busy(const char *id)
{
	return rj.active && id && !strcmp(rj.device_id, id);
}

/* the recovery of `id` has run its steps and verifies: what it waits for may need the engine's dial */
bool rec_awaits_session(const char *id)
{
	/* the session step's alone: a reset's verify waits for the modem's return, and the dial is not what it waits for (the
	 * r54 audit) */
	return rec_busy(id) && rj.level == MM_REC_SESSION && rj.phase == REC_VERIFY && !rj.proc_running;
}

json_object *rec_state(const char *id)
{
	json_object *s = NULL;

	if (!rec_states)
		rec_states = json_object_new_object();
	if (!json_object_object_get_ex(rec_states, id, &s)) {
		s = json_object_new_object();
		json_object_object_add(rec_states, id, s);
	}
	return s;
}

/* who carries out the ladder's steps: the control owner, or "web" for a HiLink no ModemManager holds (its reboot
 * goes through its own web, r117) */
const char *rec_owner(json_object *rec, json_object *srv)
{
	const char *owner = jstr(json_object_object_get(srv, "owner"), "control");

	if ((!owner || (strcmp(owner, "modemmanager") && strcmp(owner, "qmodem"))) && rec && (web_huawei(rec, srv) || web_zte(rec, srv)))
		return "web";	/* a ZTE goform web reconnects and reboots too (2026-11-03) */
	if ((!owner || (strcmp(owner, "modemmanager") && strcmp(owner, "qmodem"))) && rec && (web_mark(rec, srv) || web_uz(rec, srv)))
		return "web-reboot";	/* an MF150-4's or a UZ801's web reboots it, neither has a reconnect (2026-10-30) */
	return owner;
}

json_object *recovery_view_of(const char *id, json_object *profile, const char *owner)
{
	json_object *s = rec_states ? json_object_object_get(rec_states, id) : NULL, *v, *levels, *c;
	size_t i;

	v = mm_recovery_view(s, profile, owner, rec_busy(id) ? rj.level : -1, rec_busy(id) ? rj.reason : NULL,
			     now_mono_ms(), (long long)time(NULL), &rec_cfg);
	/* every level with why not, and whether the watch may start it by itself (the page's ladder) */
	levels = mm_recovery_levels(profile, owner, false);
	for (i = 0; i < json_object_array_length(levels); i++)
		json_object_object_add(json_object_array_get_idx(levels, i), "automatic",
				       json_object_new_boolean(!mm_recovery_support(profile, owner, (int)i, true)));
	json_object_object_add(v, "levels", levels);
	/* the page follows a running step: what was done, for how long, what it still waits for */
	if (rec_busy(id)) {
		json_object *p = json_object_new_object();
		json_object_object_add(p, "steps", json_object_get(rj.steps));
		json_object_object_add(p, "elapsed_s", json_object_new_int64((now_mono_ms() - rj.started) / 1000));
		json_object_object_add(p, "limit_s", json_object_new_int64((rj.deadline - rj.started) / 1000));
		if (*rj.waiting)
			json_object_object_add(p, "waiting", json_object_new_string(rj.waiting));
		json_object_object_add(v, "progress", p);
	}
	if (s && json_object_object_get(s, "last_steps"))
		json_object_object_add(v, "last_steps", json_object_get(json_object_object_get(s, "last_steps")));
	if ((c = recstage_view(id)))
		json_object_object_add(v, "check", c);
	return v;
}

static void rec_log(const char *step, const char *detail)
{
	json_object *s = json_object_new_object();

	json_object_object_add(s, "step", json_object_new_string(step));
	if (detail && *detail)
		json_object_object_add(s, "detail", json_object_new_string(detail));
	json_object_object_add(s, "ms", json_object_new_int64(now_mono_ms() - rj.started));
	json_object_array_add(rj.steps, s);
}

static void rec_event(const char *event, const char *detail)
{
	json_object *e = json_object_new_object();

	json_object_object_add(e, "event", json_object_new_string(event));
	json_object_object_add(e, "device_id", json_object_new_string(rj.device_id));
	json_object_object_add(e, "level", json_object_new_string(mm_recovery_level_name(rj.level)));
	json_object_object_add(e, "reason", json_object_new_string(rj.reason));
	if (detail)
		json_object_object_add(e, "detail", json_object_new_string(detail));
	broadcast("medvemodem.recovery", e);
	json_object_put(e);
}

static int ports_of(json_object *rec)
{
	json_object *p = json_object_object_get(rec, "ports");
	int n = 0;

	json_object_object_foreach(p, k, v) {
		(void)k;
		if (json_object_is_type(v, json_type_array))
			n += (int)json_object_array_length(v);
	}
	return n;
}

/* «disabled» is a modem ModemManager holds and nobody has asked to connect yet: after a power cycle it stays so
 * until a bring-up enables it (field 2026-10-17, an E171 without an interface: the step read «not usable») */
bool mm_state_usable(const char *s)
{
	static const char *const ok[] = { "disabled", "enabled", "searching", "registered", "connecting", "connected",
					  "disconnecting", NULL };
	int i;

	for (i = 0; s && ok[i]; i++)
		if (!strcmp(s, ok[i]))
			return true;
	return false;
}


bool rec_running(void)
{
	return rj.active;
}

/* the look after an operator's restart escalates to a USB reset with automatic rights only (the r52 audit) */

bool rec_after_usb_reset(json_object *rec)
{
	const char *result = "";
	char why[200] = "";
	enum rec_outcome out;

	/* the operator turned automatic recovery off (core.auto_recovery 0): the look after their restart starts no reset of
	 * its own either, it tells them to replug (the r53 audit) */
	if (!auto_recovery)
		return false;

	snprintf(rec_source, sizeof(rec_source), "after-restart");
	out = rec_start(rec, MM_REC_USB_RESET, "no_session_after_restart", true, &result, why, sizeof(why));
	rec_source[0] = '\0';
	return out == REC_STARTED || out == REC_DONE;
}

static void rec_finish(const char *result, const char *detail)
{
	json_object *o = json_object_new_object(), *state = rec_state(rj.device_id);
	char line[96];

	uloop_timeout_cancel(&rj.timer);
	uloop_timeout_cancel(&rj.kill);
	if (rj.proc_running && rj.proc.pid > 0) {
		kill(-rj.proc.pid, SIGKILL);
		uloop_process_delete(&rj.proc);
	}
	recstage_finished(rj.device_id);
	rec_log(result, detail);
	mm_recovery_record(state, rj.level, rj.reason, result, detail, now_mono_ms(), (long long)time(NULL), &rec_cfg);
	snprintf(line, sizeof(line), "%s %s", mm_recovery_level_name(rj.level), result);
	mm_history_add(&history, rj.device_id, (long long)time(NULL), now_mono_ms(), "recovery-end", line);
	history_dirty = true;
	ULOG_INFO("recovery %s of %s (%s): %s%s%s\n", mm_recovery_level_name(rj.level), rj.device_id, rj.reason, result,
		  detail ? ": " : "", detail ? detail : "");
	json_object_object_add(o, "device_id", json_object_new_string(rj.device_id));
	json_object_object_add(o, "level", json_object_new_string(mm_recovery_level_name(rj.level)));
	json_object_object_add(o, "reason", json_object_new_string(rj.reason));
	json_object_object_add(o, "result", json_object_new_string(result));
	if (detail)
		json_object_object_add(o, "detail", json_object_new_string(detail));
	json_object_object_add(o, "steps", json_object_get(rj.steps));
	json_object_object_add(o, "elapsed_ms", json_object_new_int64(now_mono_ms() - rj.started));
	/* how the last one went, for the page after the fact */
	{
		json_object *ls = json_object_new_object();
		json_object_object_add(ls, "level", json_object_new_string(mm_recovery_level_name(rj.level)));
		json_object_object_add(ls, "result", json_object_new_string(result));
		if (detail)
			json_object_object_add(ls, "detail", json_object_new_string(detail));
		json_object_object_add(ls, "at", json_object_new_int64((long long)time(NULL)));
		json_object_object_add(ls, "elapsed_s", json_object_new_int64((now_mono_ms() - rj.started) / 1000));
		json_object_object_add(ls, "steps", json_object_get(rj.steps));
		json_object_object_add(state, "last_steps", ls);
	}
	if (rj.deferred) {
		reply_json(rj.ctx, &rj.req, NULL, o);
		ubus_complete_deferred_request(rj.ctx, &rj.req, UBUS_STATUS_OK);
	}
	rec_event(!strcmp(result, "succeeded") ? "recovery_succeeded" : "recovery_failed", detail);
	/* the operator's restart: what comes after it is looked at (the escalated USB reset is that look's own) */
	if (!rj.automatic && !rj.web && (rj.level == MM_REC_SOFT_RESET || rj.level == MM_REC_USB_RESET || rj.level == MM_REC_POWER))
		after_restart_done(rj.device_id, rj.level, !strcmp(result, "succeeded"), detail);
	/* a step «succeeded» when the session is back, not the internet (HANDOFF 200 item 10): the first reachability
	 * answer after it says which (reach_done) */
	if (!strcmp(result, "succeeded"))
		json_object_object_add(uplink_state(rj.device_id), "after_recovery", json_object_new_int64(now_mono_ms()));
	if (!strcmp(result, "succeeded") && rj.level == MM_REC_RADIO)
		iface_retry_soon(rj.device_id);
	json_object_put(o);
	json_object_put(rj.steps);
	json_object_put(rj.unbound);
	if (rj.automatic && watches && json_object_object_get(watches, rj.device_id))
		mm_watch_finished(json_object_object_get(watches, rj.device_id), now_mono_ms());
	memset(&rj, 0, sizeof(rj));
	watch_sync();
}

/* one sysfs attribute write; false with the reason in err */
bool sysfs_put(const char *path, const char *value, char *err, size_t size)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC), e = errno;
	ssize_t n;

	if (fd < 0) {
		snprintf(err, size, "%s: %s", path, strerror(e));
		errno = e;
		return false;
	}
	n = write(fd, value, strlen(value));
	e = errno;
	if (n < 0)
		snprintf(err, size, "%s: %s", path, strerror(e));
	close(fd);
	errno = e;	/* callers tell EEXIST from a real failure */
	return n >= 0;
}

/* L5 first half: unbind every bound interface of the modem, remembering where it was */
static bool rec_bind(char *err, size_t size);

static bool rec_unbind(json_object *rec, char *err, size_t size)
{
	json_object *ifs = json_object_object_get(rec, "interfaces");
	size_t i;

	rj.unbound = json_object_new_array();
	for (i = 0; ifs && i < json_object_array_length(ifs); i++) {
		const char *sys = jstr(json_object_array_get_idx(ifs, i), "sysfs");
		char link[PATH_MAX], drv[PATH_MAX], path[PATH_MAX + 16];
		json_object *u;

		if (!sys || strchr(sys, '/'))
			continue;
		snprintf(link, sizeof(link), "%s/%s/driver", SYS_USB, sys);
		if (!realpath(link, drv))
			continue;	/* not bound: nothing to give back */
		snprintf(path, sizeof(path), "%s/unbind", drv);
		if (!sysfs_put(path, sys, err, size)) {
			/* never a half-taken composition: the interfaces let go so far go back to their drivers (audit of r135) */
			char back[160] = "";

			if (json_object_array_length(rj.unbound) && !rec_bind(back, sizeof(back)))
				snprintf(err + strlen(err), size - strlen(err), "; and the interfaces let go before did not all come back (%s)", back);
			return false;
		}
		u = json_object_new_object();
		json_object_object_add(u, "interface", json_object_new_string(sys));
		json_object_object_add(u, "driver", json_object_new_string(drv));
		json_object_array_add(rj.unbound, u);
	}
	if (!json_object_array_length(rj.unbound)) {
		snprintf(err, size, "no interface of this modem has a driver bound");
		return false;
	}
	return true;
}

static bool rec_bind(char *err, size_t size)
{
	size_t i;
	bool ok = true;

	for (i = 0; rj.unbound && i < json_object_array_length(rj.unbound); i++) {
		json_object *u = json_object_array_get_idx(rj.unbound, i);
		char path[PATH_MAX + 16];

		snprintf(path, sizeof(path), "%s/bind", jstr(u, "driver"));
		ok = sysfs_put(path, jstr(u, "interface"), err, size) && ok;	/* bind them all, report the first failure */
	}
	return ok;
}

/* the hub port off ("1") or on ("0"); its USB 3 companion (peer) with it */
static bool port_put(const char *port, const char *value, char *err, size_t size)
{
	char path[2 * PATH_MAX + 16], peer[PATH_MAX];
	ssize_t n;

	snprintf(path, sizeof(path), "%s/peer", port);
	n = readlink(path, peer, sizeof(peer) - 1);
	if (n > 0 && *value == '1') {
		peer[n] = 0;
		snprintf(path, sizeof(path), "%s/%s/disable", port, peer);
		sysfs_put(path, value, NULL, 0);
	}
	snprintf(path, sizeof(path), "%s/disable", port);
	if (!sysfs_put(path, value, err, size))
		return false;
	if (n > 0 && *value == '0') {
		peer[n] = 0;
		snprintf(path, sizeof(path), "%s/%s/disable", port, peer);
		sysfs_put(path, value, NULL, 0);
	}
	return true;
}

/* run_dir/port-off names the port a power step switched off until it is on again: an engine that dies in between
 * (field 2026-10-30, a segfault 6 s into a HiLink's power cycle) left the modem dark until someone replugged it;
 * the next engine switches it back on at start */
static void port_off_path(char *out, size_t size)
{
	snprintf(out, size, "%s/port-off", run_dir);
}

static bool rec_port(const char *value, char *err, size_t size)
{
	char mark[PATH_MAX];
	FILE *f;

	port_off_path(mark, sizeof(mark));
	if (*value == '1') {
		mkdir(run_dir, 0755);
		if ((f = fopen(mark, "w"))) {
			fprintf(f, "%s\n", rj.port);
			fclose(f);
		}
		if (!port_put(rj.port, value, err, size)) {
			unlink(mark);
			return false;
		}
		return true;
	}
	if (!port_put(rj.port, value, err, size))
		return false;
	unlink(mark);
	return true;
}

void port_off_restore(void)
{
	char mark[PATH_MAX], port[PATH_MAX], err[128] = "";
	FILE *f;

	port_off_path(mark, sizeof(mark));
	if (!(f = fopen(mark, "r")))
		return;
	if (!fgets(port, sizeof(port), f))
		*port = '\0';
	fclose(f);
	port[strcspn(port, "\n")] = '\0';
	/* only a port under the USB tree, as rec_start found it */
	if (strncmp(port, SYS_USB "/", strlen(SYS_USB "/")) || strstr(port, "..")) {
		unlink(mark);
		return;
	}
	if (port_put(port, "0", err, sizeof(err)))
		ULOG_WARN("USB port %s was left switched off by the previous engine; switched on again\n", port);
	else
		ULOG_ERR("USB port %s was left switched off by the previous engine and cannot be switched on: %s\n", port, err);
	unlink(mark);
}

static bool rec_authorize(const char *value, char *err, size_t size)
{
	char path[PATH_MAX];

	snprintf(path, sizeof(path), "%s/%s/authorized", SYS_USB, rj.usb);
	return sysfs_put(path, value, err, size);
}

json_object *netifd_status(const char *iface)
{
	return netifd_call(iface, "status");
}

/*
 * Mark a proto modemmanager interface available again, as OpenWrt's ModemManager-monitor does
 * (proto_set_available: network.interface notify_proto, action 11). The proto marks it unavailable when a setup finds
 * no modem (ModemManager not running yet at boot: «Device not managed by ModemManager»), and only the monitor marks it
 * available, by the modem's physdev. A modem ModemManager 1.24 gave no physdev (a ZTE MF100 on a Nokia, 2026-11-05:
 * «No 'sysfspath' for object …») stays unavailable for good, and netifd ignores every up: «available»: false, NO_DEVICE.
 */
bool netifd_set_available(const char *iface)
{
	struct ubus_context *ctx = &conn.ctx;
	struct blob_buf args = { 0 };
	uint32_t id;
	int rc;

	if (!ubus_up || ubus_lookup_id(ctx, "network.interface", &id))
		return false;
	blob_buf_init(&args, 0);
	blobmsg_add_string(&args, "interface", iface);
	blobmsg_add_u32(&args, "action", 11);
	blobmsg_add_u8(&args, "available", 1);
	rc = ubus_invoke(ctx, id, "notify_proto", args.head, NULL, NULL, 2000);
	blob_buf_free(&args);
	return rc == 0;
}

/* ubus network add_dynamic: an interface netifd keeps until it is removed (r34.1, mgr_mbimdns.c) */
bool netifd_add_dynamic(json_object *config)
{
	struct ubus_context *ctx = &conn.ctx;
	struct blob_buf args = { 0 };
	uint32_t id;
	int rc;

	if (!ubus_up || !config || ubus_lookup_id(ctx, "network", &id))
		return false;
	blob_buf_init(&args, 0);
	if (!blobmsg_add_object(&args, config)) {
		blob_buf_free(&args);
		return false;
	}
	rc = ubus_invoke(ctx, id, "add_dynamic", args.head, NULL, NULL, 2000);
	blob_buf_free(&args);
	return rc == 0;
}

/* a netifd interface method whose answer does not matter, only that netifd took it */
bool netifd_do(const char *iface, const char *method)
{
	json_object *r = netifd_call(iface, method);

	json_object_put(r);
	return r != NULL;
}

static void rec_verify_start(void)
{
	int settle = budget_override_ms ? 300 : MM_REC_SETTLE_MS;

	rj.phase = REC_VERIFY;
	rj.verify_from = now_mono_ms() + settle;
	rec_log("verifying", NULL);
	schedule_pass(false);
	if (strcmp(mm_backend, "disabled"))
		mm_schedule(settle);
	uloop_timeout_set(&rj.timer, settle);
}

static void rec_proc_spawn(void);

static void rec_proc_exited(struct uloop_process *p, int ret)
{
	char detail[96];

	(void)p;
	uloop_timeout_cancel(&rj.kill);
	rj.proc_running = false;
	if (rj.at_path[0])
		snprintf(detail, sizeof(detail), "%s on %s: exit %d", rj.cmds[rj.cmd], strrchr(rj.at_path, '/') + 1,
			 WIFEXITED(ret) ? WEXITSTATUS(ret) : -1);
	else
		snprintf(detail, sizeof(detail), "mmcli -m %s %s: exit %d", rj.mm_index, rj.cmds[rj.cmd],
			 WIFEXITED(ret) ? WEXITSTATUS(ret) : -1);
	rec_log("owner-command", detail);
	if (!WIFEXITED(ret) || WEXITSTATUS(ret)) {
		rec_finish("failed", detail);
		return;
	}
	if (++rj.cmd < rj.ncmds)
		rec_proc_spawn();
	else
		rec_verify_start();
}

static void rec_proc_timeout(struct uloop_timeout *t)
{
	(void)t;
	if (rj.proc_running && rj.proc.pid > 0)
		kill(-rj.proc.pid, SIGKILL);
}

/* ModemManager carries out L3 and L4 for the modem it owns: `mmcli -m N <verb>` */
static void rec_proc_spawn(void)
{
	const char *argv[] = { mmcli_path, "-m", rj.mm_index, rj.cmds[rj.cmd], NULL };
	pid_t pid = fork();
	int fd;

	if (pid < 0) {
		rec_finish("failed", "cannot start mmcli");
		return;
	}
	if (pid == 0) {
		setpgid(0, 0);
		fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			dup2(fd, 2);
			if (fd > 2)
				close(fd);
		}
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		if (rj.at_path[0]) {
			/* the reset over AT: no answer is waited for (the modem drops its ports as it resets); a port that does
			 * not open or an ERROR is a failure */
			char err[200] = "";
			const char *cmd = rj.cmds[rj.cmd], *at = "AT";
			json_object *r = mm_at_exchange(rj.at_path, &at, 1, 3000, 0, err, sizeof(err));
			const char *ans = r ? jstr(json_object_object_get(r, "responses"), at) : NULL;

			/* the AT must answer first (as another modem manager asks): a dead port resets nothing */
			if (!ans || !strstr(ans, "OK"))
				_exit(3);
			err[0] = '\0';
			r = mm_at_exchange(rj.at_path, &cmd, 1, 5000, 0, err, sizeof(err));
			ans = r ? jstr(json_object_object_get(r, "responses"), cmd) : NULL;
			_exit(!strncmp(err, "cannot open", 11) || !strncmp(err, "write to", 8) ? 1 : ans && strstr(ans, "ERROR") ? 2 : 0);
		}
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	rj.proc_running = true;
	rj.proc.pid = pid;
	rj.proc.cb = rec_proc_exited;
	uloop_process_add(&rj.proc);
	rj.kill.cb = rec_proc_timeout;
	uloop_timeout_set(&rj.kill, MM_REC_CMD_MS);
}

/* did the modem come back usable? NULL when yes, else what is still missing */
static const char *rec_check(void)
{
	json_object *rec = mm_registry_find(&registry, rj.device_id), *mm = NULL, *a;
	const char *st;

	if (rj.level == MM_REC_SESSION) {
		a = assess(rj.iface);
		st = jstr(a, "state");
		st = st && !strcmp(st, "connected") ? NULL : "the session is not connected again";
		json_object_put(a);
		return st;
	}
	if (registry.passes == rj.passes0)
		return "no discovery pass since the action";
	if (!rec || !json_object_get_boolean(json_object_object_get(rec, "present")))
		return "the modem is not attached";
	if (rj.level == MM_REC_OBSERVE || rj.level == MM_REC_CONTROL) {
		if (strcmp(mm_backend, "available"))
			return NULL;
		return mm_last_done > rj.started ? NULL : "ModemManager has not been read again";
	}
	/* R25: back means it left the bus and returned, not merely still there; a usb-reset (deauthorize, authorize)
	 * may keep the device on the bus and only drop its drivers, which then counts */
	/* the modem's own reset over AT (its control channel hung) counts only when it rebooted: a modem that ignored
	 * AT+CFUN=1,1 failed it (the audit of r49: an instant «succeeded» reset the failures and the ladder looped) */
	if ((rj.level == MM_REC_USB_RESET || rj.level == MM_REC_POWER || (rj.level == MM_REC_SOFT_RESET && rj.at_path[0])) &&
	    strcmp(usb_left, rj.device_id) &&
	    (rj.level != MM_REC_USB_RESET || strcmp(usb_unbound, rj.device_id)) &&
	    json_object_get_int64(json_object_object_get(rec, "generation")) <= rj.gen0)
		return "the modem has not left the USB bus and come back";
	if (ports_of(rec) < rj.ports0)
		return "not all ports of the modem are back";
	if (!rj.mm_owned)
		return NULL;
	if (mm_last_done <= rj.verify_from)
		return "ModemManager has not been read since the modem settled";
	if (!mm_devices || !json_object_object_get_ex(mm_devices, rj.device_id, &mm))
		return "ModemManager has not taken the modem back";
	if (json_object_get_boolean(json_object_object_get(mm, "stale")) ||
	    json_object_get_int64(json_object_object_get(mm, "polled_at")) <= rj.verify_from)
		return "ModemManager has not read this modem since it settled";
	if (!mm_state_usable(jstr(mm, "state")))
		return "ModemManager has the modem but it is not usable yet";
	return NULL;
}

static void rec_tick(struct uloop_timeout *t)
{
	char err[200] = "";
	const char *missing;
	long long now = now_mono_ms();

	(void)t;
	if (!rj.active)
		return;
	if (rj.phase == REC_SECOND) {
		/* a session's interface up only once ModemManager has finished taking the old one down: up while it still
		 * disconnects, the proto's register answers «WrongState: Operation not allowed while modem is connected», the
		 * connect fails and ModemManager disables the modem (a tester's ZTE MF100 on OpenWrt 24.10, 2026-11-14: up 5 s
		 * after down, the modem left disabled, the interface down for good). 30 s at most, then up anyway */
		if (rj.level == MM_REC_SESSION && rj.mm_owned && now - rj.started < 30000) {
			json_object *mmd = mm_devices ? json_object_object_get(mm_devices, rj.device_id) : NULL;
			const char *ms = jstr(mmd, "state");

			/* still «connected»: ModemManager starts the disconnect a few seconds after netifd's down (6 s on the
			 * MF100), or never when its bearer is what is stuck (mm_bearer_stuck): 10 s for that, then up */
			if (ms && (!strcmp(ms, "disconnecting") || !strcmp(ms, "connecting") ||
				   (!strcmp(ms, "connected") && now - rj.started < (budget_override_ms ? 0 : 10000)))) {
				uloop_timeout_set(&rj.timer, 1000);
				return;
			}
		}
		/* the second half of a two-step action, a moment after the first */
		bool ok = rj.level == MM_REC_REBIND ? rec_bind(err, sizeof(err)) :
			  rj.level == MM_REC_USB_RESET ? rec_authorize("1", err, sizeof(err)) :
			  rj.level == MM_REC_POWER ? rec_port("0", err, sizeof(err)) :
			  netifd_do(rj.iface, "up");
		rec_log(rj.level == MM_REC_REBIND ? "bound" : rj.level == MM_REC_USB_RESET ? "authorized" :
			rj.level == MM_REC_POWER ? "port-enabled" : "interface-up", ok ? NULL : err);
		if (!ok) {
			rec_finish("failed", err[0] ? err : "netifd did not take the interface up");
			return;
		}
		/* the kernel chose the configuration anew, before this write returned */
		if (rj.level == MM_REC_USB_RESET && usbconf_back(rj.device_id))
			rec_log("usb-configuration-back", NULL);
		rec_verify_start();
		return;
	}
	if (rj.phase != REC_VERIFY)
		return;
	missing = rec_check();
	snprintf(rj.waiting, sizeof(rj.waiting), "%s", missing ? missing : "");
	if (!missing) {
		rec_finish("succeeded", NULL);
		return;
	}
	if (now >= rj.deadline) {
		rec_finish("failed", missing);
		return;
	}
	/* uevents normally drive the passes; look anyway in case they were lost */
	if (now - rj.last_nudge >= 3000) {
		rj.last_nudge = now;
		if (rj.level != MM_REC_SESSION)
			schedule_pass(true);
		if (rj.mm_owned || rj.level == MM_REC_OBSERVE || rj.level == MM_REC_CONTROL)
			mm_schedule(0);
	}
	uloop_timeout_set(&rj.timer, MM_REC_TICK_MS);
}

/* 22.1.6: what the modem looked like before a disruptive step */
static json_object *rec_snapshot(json_object *srv)
{
	static const char *const keep[] = { "device_id", "attachment_id", "generation", "vidpid", "profile", "owner",
					    "ports", "modemmanager", "session", "stability", NULL };
	json_object *o = json_object_new_object();
	int i;

	for (i = 0; keep[i]; i++)
		json_object_object_add(o, keep[i], json_object_get(json_object_object_get(srv, keep[i])));
	json_object_object_add(o, "events", mm_history_events(&history, jstr(srv, "device_id"), 20));
	json_object_object_add(o, "t", json_object_new_int64((long long)time(NULL)));
	return o;
}

enum { RC_ID, RC_LEVEL, RC_REASON, RC_WAIT, RC_SOURCE, __RC_MAX };
/* rec_source: who asked for the attempt being started: "luci", "cli", "radio" (logged; declared above) */
const struct blobmsg_policy recover_policy[5] = {
	[RC_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[RC_LEVEL] = { .name = "level", .type = BLOBMSG_TYPE_STRING },
	[RC_REASON] = { .name = "reason", .type = BLOBMSG_TYPE_STRING },
	[RC_WAIT] = { .name = "wait", .type = BLOBMSG_TYPE_BOOL },
	[RC_SOURCE] = { .name = "source", .type = BLOBMSG_TYPE_STRING },
};

static int rec_refuse(struct ubus_context *ctx, struct ubus_request_data *req, const char *id, const char *level,
		      const char *result, const char *why, json_object *srv)
{
	json_object *o = json_object_new_object();
	int rc;

	json_object_object_add(o, "device_id", json_object_new_string(id));
	if (level)
		json_object_object_add(o, "level", json_object_new_string(level));
	json_object_object_add(o, "result", json_object_new_string(result));
	json_object_object_add(o, "reason", json_object_new_string(why));
	if (srv)
		json_object_object_add(o, "levels", mm_recovery_levels(json_object_object_get(srv, "profile"),
			rec_owner(mm_registry_find(&registry, id), srv), false));
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/* the findings of a modem ModemManager gets nothing from: its AT may still answer, and its resets leave the bus */
static bool silent_to_mm(const char *reason)
{
	return reason && (!strcmp(reason, "control_hung") || !strcmp(reason, "mm_not_holding"));
}

/*
 * Start a recovery of a present modem (operator or watch). REC_STARTED: it
 * runs; REC_DONE: it finished at once (failed, recorded); REC_NOT: it did not
 * start, *result is busy, retry or refused and buf says why.
 */
char rec_source[16];

enum rec_outcome rec_start(json_object *rec, int level, const char *reason, bool automatic,
				  const char **result, char *buf, size_t size)
{
	json_object *srv, *mm, *sess, *st;
	const char *id = jstr(rec, "device_id"), *owner, *why, *web_why = NULL, *against = NULL;
	char line[96];
	int i;

	/* 22.1.7: nothing else may be working on this modem */
	why = rj.active ? "another recovery is running" :
	      (job_is_active() || reload_is_running() || pending_release_active()) ? "a bring-up or configuration change is running" :
	      esim_reserved(id) ? "an eSIM operation holds this modem" : frozen(id) ? "the modem is frozen by the operator" : NULL;
	for (i = 0; !why && i < MM_AT_JOBS; i++) {
		struct at_job *j = &at_jobs[i];

		if (!j->active || strcmp(j->device_id, id))
			continue;
		/* a USB reconnect or a power cut is what frees a hung port: its jobs are stopped, never waited for (the
		 * owner's bench, 2026-11-30: a hung T77 refused «usb-reset» on every press, «an AT job is running», the jobs
		 * being the page's reads on that very port). The reset takes the port away from them anyway */
		if (level == MM_REC_USB_RESET || level == MM_REC_POWER)
			continue;	/* stopped once the reset is sure to run (below) */
		/* the modem's own reset over AT stops the background reads on its port too, never an operator's console;
		 * whether it is over AT is known below (a reset through ModemManager still waits for the jobs) */
		if (level == MM_REC_SOFT_RESET && j->kind != AT_CONSOLE)
			continue;
		why = "an AT job is running on this modem";
	}
	if (why) {
		*result = "busy";
		snprintf(buf, size, "%s", why);
		return REC_NOT;
	}

	/* never decide on a stale ModemManager view (bench 2026-10-02): read it, then ask again */
	if (!strcmp(mm_backend, "available") && (mm_last_done < 0 || now_mono_ms() - mm_last_done > MM_FRESH_MS)) {
		mm_schedule(0);
		*result = "retry";
		snprintf(buf, size, "reading ModemManager again; ask once more in a few seconds");
		return REC_NOT;
	}
	srv = served(rec);
	owner = jstr(json_object_object_get(srv, "owner"), "control");
	{
		json_object *profile = json_object_object_get(srv, "profile"), *own = NULL;
		const char *gate_owner = rec_owner(rec, srv), *refused;

		/* the kernel says the USB network driver's transmit queue hangs: re-authorizing the USB device is the
		 * driver's cure whatever owns the modem and whatever its profile declares (bench 2026-10-20: an FM350 of
		 * QModem's, NETDEV WATCHDOG every 2-3 minutes; QModem finds the modem again after it re-enumerates).
		 * The loop protection (caps, cooldown, a flapping USB link) still applies. */
		if (level == MM_REC_USB_RESET && !strcmp(reason, "no_internet") && json_object_object_get(srv, "tx_stall")) {
			json_object *r = json_object_new_object();

			own = json_object_new_object();
			json_object_object_add(own, "id", json_object_new_string("usb-network-driver-hang"));
			json_object_object_add(own, "status", json_object_new_string("matched"));
			json_object_object_add(r, "usb_reauthorize", json_object_new_boolean(1));
			json_object_object_add(r, "status", json_object_new_string("bench-validated"));
			json_object_object_add(own, "recovery", r);
			profile = own;
			gate_owner = NULL;
		}
		/* a hung control channel (QMI/MBIM silent, no QMI client left, MM's «unknown capabilities») gets the modem's
		 * own reset by the symptom, whatever its profile declares, as another modem manager does (the owner,
		 * 2026-12-09: «это не косметика а важный момент»); not where the reset is no cure (a profile's at_reset
		 * false: an FM350's radio stays dead, a Huawei leaves its composition). Loop protection still applies */
		else if (level == MM_REC_SOFT_RESET && silent_to_mm(reason)) {
			json_object *pr = json_object_object_get(profile, "recovery"), *ar = pr ? json_object_object_get(pr, "at_reset") : NULL;

			if (!ar || json_object_get_boolean(ar)) {
				json_object *r = json_object_new_object();

				own = json_object_new_object();
				json_object_object_add(own, "id", json_object_new_string("control-channel-hang"));
				json_object_object_add(own, "status", json_object_new_string("matched"));
				json_object_object_add(r, "soft_reset", json_object_new_boolean(1));
				json_object_object_add(r, "status", json_object_new_string("bench-validated"));
				json_object_object_add(own, "recovery", r);
				profile = own;
			}
		}
		refused = mm_recovery_gate(rec_state(id), profile, gate_owner, json_object_object_get(srv, "stability"), level,
					   automatic, now_mono_ms(), &rec_cfg, buf, size);
		if (!refused && !automatic)
			against = mm_recovery_against(profile, gate_owner, level);
		json_object_put(own);
		if (refused) {
			*result = "refused";
			json_object_put(srv);
			return REC_NOT;
		}
	}

	memset(&rj, 0, sizeof(rj));
	snprintf(rj.device_id, sizeof(rj.device_id), "%s", id);
	snprintf(rj.reason, sizeof(rj.reason), "%s", reason);
	if (against)
		ULOG_WARN("recovery %s of %s by the operator, against the profile: %s\n", mm_recovery_level_name(level), id, against);
	rj.level = level;
	load_inc_recovery();
	mm = json_object_object_get(srv, "modemmanager");
	rj.mm_owned = owner && !strcmp(owner, "modemmanager") && mm;
	/* a modem's own web: its reboot (L4), a HiLink's reconnect of the mobile session (L3; an MF150-4's web has none) */
	rj.web = (level == MM_REC_SOFT_RESET || (level == MM_REC_RADIO && (web_huawei(rec, srv) || web_zte(rec, srv)))) && !rj.mm_owned &&
		 !strncmp(rec_owner(rec, srv) ? rec_owner(rec, srv) : "", "web", 3);
	/* a modem ModemManager does not hold (its control channel hung, the owner's DW5821e 2026-12-09) is reset by
	 * itself over AT when the engine knows its AT port */
	/* by itself only for that hang, or for a modem ModemManager never takes (its USB reset did not help, r71):
	 * a stuck session or registration of a modem the engine drives is not reset over AT
	 * by the watch (the audit of r49), the operator's button may */
	if (level == MM_REC_SOFT_RESET && !rj.mm_owned && !rj.web &&
	    (!automatic || silent_to_mm(reason))) {
		const char *aw = NULL, *node = engine_at_port(srv, &aw), *base = node ? strrchr(node, '/') : NULL;

		if (node)
			snprintf(rj.at_path, sizeof(rj.at_path), "%s/%s", dev_dir, base ? base + 1 : node);
	}
	if (level == MM_REC_SOFT_RESET) {
		/* the audit of r49: the reset over AT never talks over another program or into a port that moved to
		 * another modem; a reset through ModemManager waits for the engine's own AT jobs as before */
		const char *b = strrchr(rj.at_path, '/');
		char who[96];
		static char held[160];
		json_object *ab = mm_absent ? json_object_object_get(mm_absent, id) : NULL;

		if (!rj.at_path[0]) {
			for (i = 0; !why && i < MM_AT_JOBS; i++)
				if (at_jobs[i].active && !strcmp(at_jobs[i].device_id, id))
					why = "an AT job is running on this modem";
		} else if (!node_still_owned(b ? b + 1 : rj.at_path, jstr(rec, "attachment_id"))) {
			schedule_pass(true);
			why = "port is not on this device any more";
		} else if (ab && json_object_get_boolean(json_object_object_get(ab, "probing"))) {
			why = "ModemManager is probing the modem";
		} else if (tty_holder(b ? b + 1 : rj.at_path, who, sizeof(who))) {
			snprintf(held, sizeof(held), "the port is held by another program: %s", who);
			why = held;
		}
		if (why) {
			*result = "busy";
			snprintf(buf, size, "%s", why);
			json_object_put(srv);
			memset(&rj, 0, sizeof(rj));
			return REC_NOT;
		}
	}
	if (mm)
		snprintf(rj.mm_index, sizeof(rj.mm_index), "%lld", (long long)json_object_get_int64(json_object_object_get(mm, "index")));
	if (jstr(rec, "attachment_id") && !strncmp(jstr(rec, "attachment_id"), "usb:", 4))
		snprintf(rj.usb, sizeof(rj.usb), "%s", jstr(rec, "attachment_id") + 4);
	sess = json_object_object_get(srv, "session");

	/* per-level preconditions the policy cannot see */
	why = NULL;
	if (level == MM_REC_SESSION) {
		json_object *mine = sessions ? json_object_object_get(sessions, id) : NULL, *probe;

		if (!mine || !jstr(mine, "interface"))
			why = jstr(sess, "source") && !strcmp(jstr(sess, "source"), "modemmanager")
				? "the session was not set up by MedveModem; restart it where it was configured"
				: "MedveModem manages no session for this modem";
		else if (!(probe = netifd_call(jstr(mine, "interface"), "status")))
			why = "netifd does not know the session's interface";
		else {
			json_object_put(probe);
			snprintf(rj.iface, sizeof(rj.iface), "%s", jstr(mine, "interface"));
		}
	} else if ((level == MM_REC_RADIO || level == MM_REC_SOFT_RESET) && !rj.mm_owned && !rj.web && !rj.at_path[0]) {
		why = level == MM_REC_SOFT_RESET ? "ModemManager does not own this modem and no AT port of it is known" :
						   "ModemManager does not own this modem";
	} else if ((level == MM_REC_REBIND || level == MM_REC_USB_RESET || level == MM_REC_POWER) && !rj.usb[0]) {
		why = "not a USB modem";
	} else if (level == MM_REC_POWER && !usb_port_dir(rj.usb, rj.port, sizeof(rj.port))) {
		why = "the USB port of this modem cannot be switched off";
	} else if (level == MM_REC_USB_RESET || level == MM_REC_POWER) {
		/* 22.1.9: a device with other modems below it is a hub, not this modem */
		json_object *devs = registry.devices;
		char prefix[80];

		snprintf(prefix, sizeof(prefix), "usb:%s.", rj.usb);
		json_object_object_foreach(devs, oid, other) {
			if (strcmp(oid, id) && jstr(other, "attachment_id") && !strncmp(jstr(other, "attachment_id"), prefix, strlen(prefix)) &&
			    json_object_get_boolean(json_object_object_get(other, "present")))
				why = "another modem hangs below this USB device; resetting it would take that one down too";
		}
	}
	if (why) {
		*result = "refused";
		snprintf(buf, size, "%s", why);
		json_object_put(srv);
		memset(&rj, 0, sizeof(rj));
		return REC_NOT;
	}

	if (level == MM_REC_USB_RESET || level == MM_REC_POWER || rj.at_path[0]) {
		for (int k = 0; k < MM_AT_JOBS; k++) {
			struct at_job *j = &at_jobs[k];

			if (!j->active || strcmp(j->device_id, id) || j->proc.pid <= 0 || j->killed)
				continue;
			ULOG_INFO("%s: the AT job on %s is stopped for the %s\n", id, j->node,
				  level == MM_REC_POWER ? "power cut" : level == MM_REC_SOFT_RESET ? "modem's reset over AT" : "USB reconnect");
			j->killed = true;
			snprintf(j->why, sizeof(j->why), "stopped: the modem is being reset");
			kill(-j->proc.pid, at_kill_signal());
			uloop_timeout_set(&j->kill, AT_STUCK_GRACE_MS);
		}
	}
	rj.active = true;
	rj.started = now_mono_ms();
	/* a reset modem boots, re-enumerates and is probed again: give those levels longer */
	rj.deadline = rj.started + (budget_override_ms ? budget_override_ms :
				    level >= MM_REC_SOFT_RESET ? MM_REC_DEADLINE_MS * 3 / 2 : MM_REC_DEADLINE_MS);
	rj.last_nudge = rj.started;
	rj.passes0 = registry.passes;
	rj.ports0 = ports_of(rec);
	rj.gen0 = json_object_get_int64(json_object_object_get(rec, "generation"));
	usb_left[0] = 0;
	usb_unbound[0] = 0;
	rj.steps = json_object_new_array();
	rj.timer.cb = rec_tick;
	/* who asked, in the log and the history: the web interface, the CLI, or the watch by itself */
	snprintf(line, sizeof(line), "%s %s %s", mm_recovery_level_name(level), reason,
		 automatic ? "automatic" : *rec_source ? rec_source : "operator");
	mm_history_add(&history, id, (long long)time(NULL), rj.started, "recovery-start", line);
	history_dirty = true;
	rec_log("started", line);
	rec_event("recovery_started", NULL);
	recstage_started(id, level, srv);
	ULOG_WARN("recovery %s of %s requested (%s, %s)\n", mm_recovery_level_name(level), id, reason,
		    automatic ? "automatic" : *rec_source ? rec_source : "operator");

	if (level >= MM_REC_DISRUPTIVE) {
		json_object *gone;

		st = rec_state(id);
		json_object_object_add(st, "last_snapshot", rec_snapshot(srv));
		rec_log("snapshot", NULL);
		/* 22.1.7: leases of the old mapping end before the modem goes away */
		gone = mm_lease_invalidate(&leases, id, -1);
		leases_revoked(gone, "recovery");
		json_object_put(gone);
		if (metrics_cache)
			json_object_object_del(metrics_cache, id);
		if (radio_cache)
			json_object_object_del(radio_cache, id);
		rec_log("owner-quiesced", NULL);
	}
	/* a HiLink: its web is asked to reboot, then the modem is waited for as after any reset */
	if (rj.web && !web_act(rec, srv, level == MM_REC_RADIO ? "reconnect" : "reboot", NULL, NULL, NULL, &web_why))
		rj.web = false;
	json_object_put(srv);

	switch (level) {
	case MM_REC_OBSERVE:
		schedule_pass(true);
		rec_verify_start();
		break;
	case MM_REC_SESSION:
		/* a native dial keeps the session across down/up (a metric change): this one must be new */
		if (!dial_cold)
			dial_cold = json_object_new_object();
		json_object_object_add(dial_cold, id, json_object_new_boolean(1));
		if (!netifd_do(rj.iface, "down")) {
			rec_finish("failed", "netifd did not take the interface down");
			break;
		}
		rec_log("interface-down", rj.iface);
		/* a uqmi/umbim hung on the port keeps the new session from starting (the owner's T77, 2026-12-12) */
		stale_helpers_stop(id);
		rj.phase = REC_SECOND;
		uloop_timeout_set(&rj.timer, 1000);
		break;
	case MM_REC_CONTROL: {
		json_object *gone = mm_lease_invalidate(&leases, id, -1);

		leases_revoked(gone, "recovery");
		rec_log("leases-released", NULL);
		json_object_put(gone);
		if (probes)
			json_object_object_del(probes, id);
		if (metrics_cache)
			json_object_object_del(metrics_cache, id);
		if (radio_cache)
			json_object_object_del(radio_cache, id);
		inhibits_sync();
		rec_log("control-remapped", NULL);
		/* QModem drives it (bench 2026-10-20, FM350): its section names another modem's port — written now, not
		 * in a minute — or QModem's dial is started again (qmodem_network had no instance and nobody dialled) */
		{
			/* a copy: qmodem_port_sync() below may re-read the QModem image this name points into */
			char sec_buf[64];
			const char *sec = qmodem_section_of(rec);

			if (sec) {
				snprintf(sec_buf, sizeof(sec_buf), "%s", sec);
				sec = sec_buf;
			}
			if (sec && uci_plain_name(sec) && qmodem_installed() && strcmp(reload_hook, "none")) {
				if (qmodem_foreign_port(rec, sec)) {
					qmodem_port_retry_now();
					rec_log("qmodem-port", sec);
				} else {
					const char *argv[] = { reload_hook, "qmodem-dial", sec, NULL };

					rec_log("qmodem-dial", hook_run(argv, qmodem_port_exited) ? sec : "the reload hook is busy");
				}
			}
		}
		if (mm_should_hold(id, rec)) {
			/* MM gave up on the modem: tell it about the ports again (the way the hotplug scripts do) */
			mm_report_ports(id);
			rec_log("ports-reported", NULL);
			mm_followups = 2;
		}
		rec_verify_start();
		break;
	}
	case MM_REC_RADIO:
	case MM_REC_SOFT_RESET:
		if (level == MM_REC_SOFT_RESET)
			usbconf_keep(id, rec);
		if (!rj.mm_owned && rj.at_path[0]) {
			rj.ncmds = 1;
			rj.cmds[0] = "AT+CFUN=1,1";
			rj.phase = REC_CMD;
			rec_proc_spawn();
			break;
		}
		if (!rj.mm_owned) {
			if (!rj.web) {
				rec_finish("failed", web_why ? web_why : level == MM_REC_RADIO ? "the modem's web did not take the reconnect" :
										 "the modem's web did not take the reboot");
				break;
			}
			rec_log(level == MM_REC_RADIO ? "web-reconnect-asked" : "web-reboot-asked", NULL);
			rec_verify_start();
			break;
		}
		rj.ncmds = level == MM_REC_RADIO ? 2 : 1;
		rj.cmds[0] = level == MM_REC_RADIO ? "--disable" : "--reset";
		rj.cmds[1] = "--enable";
		rj.phase = REC_CMD;
		rec_proc_spawn();
		break;
	case MM_REC_REBIND:
		/* never while ModemManager is still probing it: a rebind then can end in -71 and a device left unconfigured
		 * until a power cycle (field notes, 2026-11-02) */
		/* the holders are looked at now, not only the kick's last look: after its five minutes that look stops
		 * marking a probe, and a holder may have come since (audit of r135, 2026-11-02) */
		if ((mm_absent && json_object_get_boolean(json_object_object_get(json_object_object_get(mm_absent, rj.device_id), "probing"))) ||
		    mm_probing(rec)) {
			rec_finish("failed", "ModemManager is still probing the modem: no USB rebind during its probe");
			break;
		}
		if (!rec_unbind(rec, buf, size)) {
			rec_finish("failed", buf);
			break;
		}
		rec_log("unbound", NULL);
		rj.phase = REC_SECOND;
		uloop_timeout_set(&rj.timer, 1000);
		break;
	case MM_REC_POWER:
		usbconf_keep(id, rec);
		if (!rec_port("1", buf, size)) {
			rec_finish("failed", buf);
			break;
		}
		rec_log("port-disabled", rj.usb);
		load_inc_power_cycle();
		rj.phase = REC_SECOND;
		uloop_timeout_set(&rj.timer, budget_override_ms ? 300 : 6000);
		break;
	case MM_REC_USB_RESET:
		usbconf_keep(id, rec);
		if (!rec_authorize("0", buf, size)) {
			rec_finish("failed", buf);
			break;
		}
		rec_log("deauthorized", rj.usb);
		load_inc_usb_reset();
		rj.phase = REC_SECOND;
		uloop_timeout_set(&rj.timer, 2000);
		break;
	default:
		rec_finish("failed", "no executor for this level");
		break;
	}
	rj.automatic = automatic;
	return rj.active ? REC_STARTED : REC_DONE;
}

int m_recover(struct ubus_context *ctx, struct ubus_object *obj,
		     struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__RC_MAX];
	json_object *rec, *srv;
	const char *id, *reason, *result = NULL;
	char buf[200];
	enum rec_outcome out;
	int level, rc;

	(void)obj; (void)method;
	blobmsg_parse(recover_policy, __RC_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[RC_ID] || !tb[RC_LEVEL])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = present_record(tb[RC_ID])))
		return mm_registry_find(&registry, blobmsg_get_string(tb[RC_ID])) ?
			rec_refuse(ctx, req, blobmsg_get_string(tb[RC_ID]), NULL, "refused", "the modem is not attached", NULL)
			: UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	level = mm_recovery_level_parse(blobmsg_get_string(tb[RC_LEVEL]));
	if (level < 0)
		return rec_refuse(ctx, req, id, NULL, "refused", "unknown recovery level", NULL);
	reason = tb[RC_REASON] ? blobmsg_get_string(tb[RC_REASON]) : "user_requested";
	if (!mm_recovery_reason_valid(reason))
		return rec_refuse(ctx, req, id, mm_recovery_level_name(level), "refused", "unknown recovery reason", NULL);
	snprintf(rec_source, sizeof(rec_source), "%s", tb[RC_SOURCE] && strspn(blobmsg_get_string(tb[RC_SOURCE]),
		 "abcdefghijklmnopqrstuvwxyz") == strlen(blobmsg_get_string(tb[RC_SOURCE])) ? blobmsg_get_string(tb[RC_SOURCE]) : "");
	out = rec_start(rec, level, reason, false, &result, buf, sizeof(buf));
	rec_source[0] = '\0';
	if (out == REC_NOT) {
		srv = !strcmp(result, "refused") ? served(rec) : NULL;
		rc = rec_refuse(ctx, req, id, mm_recovery_level_name(level), result, buf, srv);
		json_object_put(srv);
		return rc;
	}
	if (out == REC_DONE)
		return rec_refuse(ctx, req, id, mm_recovery_level_name(level), "failed",
				  json_object_get_string(json_object_object_get(
					  json_object_object_get(rec_state(id), "last_failure"), "detail")), NULL);
	if (tb[RC_WAIT] && !blobmsg_get_bool(tb[RC_WAIT]))
		return rec_refuse(ctx, req, id, mm_recovery_level_name(level), "started", "running", NULL);
	rj.ctx = ctx;
	ubus_defer_request(ctx, req, &rj.req);
	rj.deferred = true;
	return UBUS_STATUS_OK;
}


/* ---- automatic recovery (spec 22.1.4, 22.1.5, 23) ---- */

/*
 * After discovery passes, ModemManager reads, session changes and finished
 * recoveries the watch looks at every present modem (watch.c) and, when a
 * finding has held long enough, starts the lowest ladder level the gate
 * allows automatically: L0-L2 always; radio, modem reset and USB reset from a field-reported or bench-validated
 * profile, a driver rebind and the port's power only from a bench-validated one,
 * within the same loop protection as an operator request. One recovery at a
 * time on the router. A timer runs only while a finding waits for its
 * threshold. -A 0 (UCI core.auto_recovery 0) turns starting off; the health
 * view stays.
 */
int auto_recovery = 1;
int watch_override_ms;		/* -w: every threshold and grace, for tests */
/* watches: device_id -> watch state, declared above */
static struct uloop_timeout watch_timer;

static struct mm_watch_cfg watch_cfg(void)
{
	struct mm_watch_cfg c = MM_WATCH_DEFAULTS;

	if (watch_override_ms)
		c.session_ms = c.registration_ms = c.failed_ms = c.conflict_ms = c.grace_ms = c.internet_ms =
			c.search_ms = watch_override_ms;
	return c;
}

static json_object *watch_state(const char *id)
{
	json_object *st;

	if (!watches)
		watches = json_object_new_object();
	if (!(st = json_object_object_get(watches, id))) {
		st = json_object_new_object();
		json_object_object_add(watches, id, st);
	}
	return st;
}

/*
 * The interface a modem's session runs on, unusable as configured: no proto, or no device for a proto that needs one
 * (field 2026-11-19, T99 after the r10 native choice: network.mm0 kept its metric only; netifd said NO_DEVICE, and the
 * recovery restarted the session and reset the USB for hours, all of it useless and in the way of the bring-up that
 * writes the interface again). NULL when it is usable or not ours to judge.
 */
static const char *iface_unusable(const char *iface, json_object *rec)
{
	static char mismatch[96];
	const char *drv = jstr(json_object_object_get(json_object_object_get(rec, "port_roles"), "control"), "driver");
	static const char *const npk[] = { "network", NULL };
	json_object *all, *sec;
	const char *proto, *why = NULL;
	char err[200];

	if (!iface || !uci_plain_name(iface) || !(all = mm_uci_read(conf_dir, npk, err, sizeof(err))))
		return NULL;
	sec = json_object_object_get(json_object_object_get(all, "network"), iface);
	proto = sec ? jstr(sec, "proto") : NULL;
	if (sec && (!proto || !*proto))
		why = "no proto";
	else if (proto && (!strcmp(proto, "modemmanager") || !strcmp(proto, "qmi") || !strcmp(proto, "mbim")) &&
		 (!jstr(sec, "device") || !*jstr(sec, "device")))
		why = "no device";
	/* written for the other composition (the owner's DW5821e, r50 2026-12-09: switched to QMI on its card, mm7 kept
	 * proto mbim; netifd's umbim held cdc-wdm0 and spoke MBIM to a QMI port, no session and ModemManager locked out) */
	else if (proto && drv && ((!strcmp(proto, "mbim") && mm_is_qmi_driver(drv)) ||
				  (!strcmp(proto, "qmi") && !strcmp(drv, "cdc_mbim")))) {
		snprintf(mismatch, sizeof(mismatch), "proto %s, but the control port is %s", proto,
			 !strcmp(proto, "mbim") ? "QMI" : "MBIM");
		why = mismatch;
	}
	json_object_put(all);
	return why;
}

/*
 * The interface's protocol netifd does not know (a tester's Cudy WBR3000UAX on 25.12, 2026-12-07): netifd loads its
 * protocol handlers (the scripts in /lib/netifd/proto) only when it starts, so a ModemManager, uqmi or umbim installed after the
 * boot leaves proto modemmanager unknown until netifd starts again. netifd then runs the interface as proto none, takes
 * the modem's sysfs path for a network device («Cannot set device name … is longer than max size 15») and answers
 * NO_DEVICE to every up. Nothing on the modem helps (session, radio and reset ran in a loop): the router needs a
 * restart. Its configured proto in `buf` when netifd lists no handler of that name, else NULL.
 */
const char *iface_proto_unknown(const char *iface, char *buf, size_t size)
{
	static const char *const npk[] = { "network", NULL };
	struct ubus_context *ctx = &conn.ctx;
	struct blob_buf args = { 0 };
	json_object *all, *sec, *st, *handlers = NULL;
	const char *proto, *running;
	char err[200];
	uint32_t id;
	bool unknown = false;

	if (!iface || !ubus_up || !uci_plain_name(iface) || !(all = mm_uci_read(conf_dir, npk, err, sizeof(err))))
		return NULL;
	sec = json_object_object_get(json_object_object_get(all, "network"), iface);
	proto = sec ? jstr(sec, "proto") : NULL;
	if (!proto || !*proto || !strcmp(proto, "none") || !strcmp(proto, "qmodem")) {
		json_object_put(all);
		return NULL;
	}
	snprintf(buf, size, "%s", proto);
	json_object_put(all);
	/* netifd runs it as its configured proto: known (a status without one, after an ifdown, asks the handlers) */
	st = netifd_call(iface, "status");
	running = jstr(st, "proto");
	if (!st || (running && !strcmp(running, buf))) {
		json_object_put(st);
		return NULL;
	}
	json_object_put(st);
	if (!ubus_lookup_id(ctx, "network", &id)) {
		blob_buf_init(&args, 0);
		if (!ubus_invoke(ctx, id, "get_proto_handlers", args.head, ubus_json_cb, &handlers, 2000) && handlers &&
		    json_object_is_type(handlers, json_type_object) && json_object_object_length(handlers) > 0)
			unknown = !json_object_object_get(handlers, buf);
		blob_buf_free(&args);
		json_object_put(handlers);
	}
	return unknown ? buf : NULL;
}

/* said once a run per device: the journal (proto-unknown, the proto) and the system log */
json_object *proto_told;

bool proto_unknown_say(const char *id, const char *iface)
{
	char proto[32];

	if (!proto_told)
		proto_told = json_object_new_object();
	/* known again (netifd restarted by hand): the next unknown one is news again (the external audit of fb354160,
	 * STATE-01); a different protocol is news too */
	if (!iface_proto_unknown(iface, proto, sizeof(proto))) {
		json_object_object_del(proto_told, id);
		return false;
	}
	if (!jstr(proto_told, id) || strcmp(jstr(proto_told, id), proto)) {
		json_object_object_add(proto_told, id, json_object_new_string(proto));
		ULOG_WARN("interface %s of %s: netifd has no protocol handler %s (installed after the network started): "
			  "the router needs a restart\n", iface, id, proto);
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "proto-unknown", proto);
		history_dirty = true;
	}
	return true;
}

static json_object *iface_rebuilt;	/* device id -> monotonic ms of the last rebuild of its interface */

/*
 * An interface that cannot work as configured (no proto, or a modem proto without its device) is written again by a
 * bring-up, at most every IFACE_REBUILD_EVERY_MS: true when it was unusable (rebuilt now or lately), so the caller
 * neither recovers the modem nor brings the broken interface up again. Called by the watch (a stuck session) and by
 * the retry of an interface netifd gave up on (the owner's T99W175, r12 2026-11-20: 120 tries of «up again» on a
 * mm0 with no device, NO_DEVICE each time, while the watch never reached its rebuild).
 */
bool iface_rebuild_if_unusable(json_object *rec, const char *id, const char *iface, long long now)
{
	/* the port roles (the control port's driver) are the served view's, not the registry record's */
	json_object *srv = rec ? served(rec) : NULL;
	const char *bad = iface_unusable(iface, srv);
	json_object *last = iface_rebuilt ? json_object_object_get(iface_rebuilt, id) : NULL, *o;
	char what[96];
	bool ok;

	json_object_put(srv);
	if (!bad || !rec)
		return false;
	if (last && now - json_object_get_int64(last) <= IFACE_REBUILD_EVERY_MS)
		return true;
	if (!iface_rebuilt)
		iface_rebuilt = json_object_new_object();
	json_object_object_add(iface_rebuilt, id, json_object_new_int64(now));
	ULOG_WARN("%s: interface %s is unusable as configured (%s): written again, no recovery\n", id, iface, bad);
	/* what had written it, for the cause: the ledger's owner and the operator's backend choice */
	ULOG_WARN("%s: its ledger's backend %s, the operator's choice %s\n", id, ledger_backend(id) ? ledger_backend(id) : "-",
		  jstr(decision_of(id), "backend") ? jstr(decision_of(id), "backend") : "auto");
	snprintf(what, sizeof(what), "%s: %s", iface, bad);
	mm_history_add(&history, id, (long long)time(NULL), now, "iface-rebuild", what);
	history_dirty = true;
	o = json_object_new_object();
	ok = bringup_go(rec, o);
	if (!ok)
		ULOG_INFO("%s: the rebuild of %s: %s\n", id, iface, jstr(o, "reason") ? jstr(o, "reason") : "refused");
	json_object_put(o);
	return true;
}

/* an attachment this soon after a level of the watch started or ended is its own (a reset re-enumerates in seconds, a
 * reboot and ModemManager's probe take a minute or two) */
#define WATCH_OWN_ATTACH_MS (3 * 60 * 1000LL)

static void watch_run(struct uloop_timeout *t)
{
	struct mm_watch_cfg cfg = watch_cfg();
	long long now = now_mono_ms(), next = -1;

	(void)t;
	if (!registry.devices)
		return;
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *st, *srv, *step, *cand, *f;
		const char *reason;
		size_t i;

		if (!json_object_get_boolean(json_object_object_get(rec, "present"))) {
			json_object *w = watches ? json_object_object_get(watches, id) : NULL;
			const char *r = jstr(w, "reason"), *m = jstr(w, "memo_reason");

			/* a modem reset over AT for a hung control channel leaves the bus: the levels tried outlive its absence,
			 * so a channel the reset did not cure ends in «unplug it», not in the reset again (the audit of r49) */
			if (silent_to_mm(r) && json_object_object_get(w, "tried")) {
				json_object *k = json_object_new_object();

				json_object_object_add(k, "memo_reason", json_object_new_string(r));
				json_object_object_add(k, "memo_tried", json_object_get(json_object_object_get(w, "tried")));
				json_object_object_add(k, "memo_at", json_object_new_int64(now));
				/* what tells its return after the reset from a replug by hand */
				if (json_object_object_get(w, "gen"))
					json_object_object_add(k, "gen", json_object_get(json_object_object_get(w, "gen")));
				if (json_object_object_get(w, "last_start"))
					json_object_object_add(k, "last_start", json_object_get(json_object_object_get(w, "last_start")));
				json_object_object_add(watches, id, k);
			} else if (w && !(silent_to_mm(m) && !r)) {
				json_object_object_del(watches, id);
			}
			continue;
		}
		if (frozen(id))
			continue;	/* nothing is repaired on a frozen modem */
		st = watch_state(id);
		{
			/* a new attachment (re-plugged, a new USB configuration) starts the finding's wait over: the control step
			 * 4 s after the DW5821e came back in QMI cancelled ModemManager's first probe, the wait counted from
			 * before (the owner, 2026-12-09). The levels tried stay when a level of the watch made it; a modem that
			 * came back by itself starts a new episode (mm_watch_new_attachment) */
			long long gen = json_object_get_int64(json_object_object_get(rec, "generation"));
			json_object *g = json_object_object_get(st, "gen");

			if (g && json_object_get_int64(g) != gen) {
				if (!mm_watch_new_attachment(st, now, WATCH_OWN_ATTACH_MS))
					ULOG_INFO("watch %s: the modem came back by itself (attachment %lld): a new episode\n", id, gen);
				if (json_object_object_get(st, "since"))
					json_object_object_add(st, "since", json_object_new_int64(now));
			}
			json_object_object_add(st, "gen", json_object_new_int64(gen));
		}
		srv = served(rec);
		{
			/* the engine's last AT reading of this attachment (10 min at most): «+CPIN: NOT INSERTED» or CME 10 */
			const char *sim = jstr(metrics_cached(id, 10 * 60 * 1000LL), "sim");

			if (sim && strstr(sim, "NOT INSERTED"))
				json_object_object_add(srv, "sim_absent", json_object_new_boolean(1));
		}
		ussd_watch_mark(id, srv);
		step = mm_watch_step(srv, st, now, rec_busy(id), &cfg);
		json_object_put(srv);
		f = json_object_object_get(step, "finding");
		reason = jstr(f, "reason");
		cand = json_object_object_get(step, "candidates");
		size_t skipped = 0;

		if (auto_recovery && cand && json_object_array_length(cand) && mmr_quiet(now)) {
			/* ModemManager restarted by the operator: its modems are expected to be away a while */
			long long when = mmr_quiet_until(now);
			if (next < 0 || when < next)
				next = when;
			json_object_put(step);
			continue;
		}
		/* the engine's own retry is bringing the interface up right now: no session restart over it */
		if (auto_recovery && cand && json_object_array_length(cand) && reason &&
		    (!strcmp(reason, "session_stuck") || !strcmp(reason, "mm_bearer_stuck"))) {
			json_object *s2 = served(rec);
			bool raising = iface_raising(id, jstr(json_object_object_get(s2, "session"), "interface"));

			json_object_put(s2);
			if (raising) {
				if (next < 0 || now + 5000 < next)
					next = now + 5000;
				json_object_put(step);
				continue;
			}
		}
		/* a session that cannot come up because its interface is unusable as configured: written again (the
		 * bring-up's own transaction), not «recovered» (the owner, 2026-11-19: «надо уметь такое чинить автоматом») */
		if (auto_recovery && !rj.active && !job_is_active() && cand && json_object_array_length(cand) && reason &&
		    !strcmp(reason, "session_stuck") && !rec_busy(id)) {
			json_object *s2 = served(rec);
			const char *iface = jstr(json_object_object_get(s2, "session"), "interface");
			/* netifd does not know the interface's protocol: nothing on the modem helps, the router needs a restart */
			if (proto_unknown_say(id, iface) || iface_rebuild_if_unusable(rec, id, iface, now)) {
				json_object_put(s2);
				json_object_put(step);
				continue;
			}
			json_object_put(s2);
		}
		for (i = 0; auto_recovery && !rj.active && cand && i < json_object_array_length(cand); i++) {
			int level = json_object_get_int(json_object_array_get_idx(cand, i));
			const char *result = NULL;
			char why[200];
			enum rec_outcome out = rec_start(rec, level, reason, true, &result, why, sizeof(why));

			if (out == REC_STARTED || out == REC_DONE) {
				ULOG_INFO("automatic recovery of %s: %s for %s (%s)\n", id, mm_recovery_level_name(level), reason,
					  jstr(f, "evidence") ? jstr(f, "evidence") : "");
				mm_watch_tried(st, level, now);
				gaveup_ran(id, level);
				if (out == REC_DONE)
					mm_watch_finished(st, now);
				break;
			}
			if (!strcmp(result, "refused")) {
				mm_watch_skip(st, level, why);	/* not allowed automatically: the next level may be */
				skipped++;
				continue;
			}
			/* busy or a stale MM view: look again shortly */
			if (next < 0 || now + 5000 < next)
				next = now + 5000;
			break;
		}
		if (skipped && skipped == json_object_array_length(cand)) {
			/* nothing on the ladder may run automatically: say so now (stalled) */
			json_object *again;

			srv = served(rec);
			again = mm_watch_step(srv, st, now, rec_busy(id), &cfg);
			json_object_put(again);
			json_object_put(srv);
		}
		if (json_object_get_int64(json_object_object_get(step, "next_ms")) > 0 &&
		    (next < 0 || json_object_get_int64(json_object_object_get(step, "next_ms")) < next))
			next = json_object_get_int64(json_object_object_get(step, "next_ms"));
		json_object_put(step);
	}
	if (next >= 0) {
		watch_timer.cb = watch_run;
		uloop_timeout_set(&watch_timer, next > now ? (int)(next - now) : 0);
	}
	gaveup_pass();
}

/* something changed: look once the current event is handled (several in one loop pass coalesce) */
json_object *watch_view_of(const char *id)
{
	json_object *st = watches ? json_object_object_get(watches, id) : NULL;

	json_object *o = mm_watch_view(st, now_mono_ms()), *g = gaveup_view(id);

	if (g) {
		/* where the last step stopped (mgr_recstage.c): the owner's message names it */
		json_object *c = recstage_view(id);

		if (c && !strcmp(jstr(c, "state"), "stopped")) {
			json_object_object_add(g, "at", json_object_get(json_object_object_get(c, "at")));
			if (json_object_object_get(c, "note"))
				json_object_object_add(g, "note", json_object_get(json_object_object_get(c, "note")));
		}
		json_object_put(c);
		json_object_object_add(o, "gave_up", g);
	}
	return o;
}

void watch_sync(void)
{
	watch_timer.cb = watch_run;
	uloop_timeout_set(&watch_timer, 0);	/* right after this event; a pending threshold is re-derived */
}

/* a module's own moment to look (mgr_sms.c: the end of a USSD's window) */
void watch_poke(void)
{
	watch_sync();
}

int m_recovery(struct ubus_context *ctx, struct ubus_object *obj,
		      struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__DEVICE_MAX];
	json_object *rec, *st, *o;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(device_policy, __DEVICE_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[DEVICE_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = mm_registry_find(&registry, blobmsg_get_string(tb[DEVICE_ID]))))
		return UBUS_STATUS_NOT_FOUND;
	st = rec_states ? json_object_object_get(rec_states, jstr(rec, "device_id")) : NULL;
	o = json_object_new_object();
	json_object_object_add(o, "device_id", json_object_new_string(jstr(rec, "device_id")));
	json_object_object_add(o, "attempts", json_object_get(json_object_object_get(st, "attempts")));
	json_object_object_add(o, "last_snapshot", json_object_get(json_object_object_get(st, "last_snapshot")));
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}


bool rec_is_active(void)
{
	return rj.active;
}

bool rec_verifying_reset(const char *id)
{
	return rec_busy(id) && rj.phase == REC_VERIFY &&
	       (rj.level == MM_REC_SOFT_RESET || rj.level == MM_REC_REBIND ||
		rj.level == MM_REC_USB_RESET || rj.level == MM_REC_POWER);
}

void core_recovery_stop(void)
{
	uloop_timeout_cancel(&rj.timer);
	uloop_timeout_cancel(&watch_timer);
	gaveup_stop();
	recstage_stop();
	json_object_put(rec_states);
	rec_states = NULL;
	json_object_put(watches);
	watches = NULL;
	json_object_put(proto_told);
	proto_told = NULL;
}
