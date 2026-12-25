/* SPDX-License-Identifier: GPL-3.0-only */
#define _GNU_SOURCE
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <libubox/ulog.h>

#include "daemon.h"

/* ---- does the operator touch DNS (spec 25.9.20): the CLI's dns-check through each modem, one at a time ---- */

#define DNSCHK_EVERY_MS (6LL * 3600 * 1000)
static struct {
	bool active;
	char id[128], since[64], out[PATH_MAX];
	struct uloop_process proc;
	struct uloop_timeout kill;	/* bounded by its own timeouts; this is for a check that hangs anyway */
} dnschk;

static void dnschk_kill_fired(struct uloop_timeout *t)
{
	(void)t;
	if (dnschk.active && dnschk.proc.pid > 0) {
		ULOG_WARN("the DNS check of %s did not end in %d s: stopped\n", dnschk.id, CHILD_KILL_MS / 1000);
		kill(dnschk.proc.pid, SIGKILL);
	}
}
static long long dnschk_next_ms;	/* a failed start waits a minute */
/* modem id -> the monotonic ms of its last answered check: the 6 h count does not follow the wall clock
 * (a router without an RTC jumps at its NTP sync) nor the CLI's "at" */
static json_object *dnschk_mono;

/* off unless core.dns_check '1' (the owner, 2026-11-03: under the TSPU nearly every operator intercepts DNS, and the
 * warning on every modem only frightened people); the check by hand (the CLI's dns-check, LuCI's site check) stays */
static bool dnschk_enabled(void)
{
	json_object *c = core_uci();

	return c && jstr(c, "dns_check") && !strcmp(jstr(c, "dns_check"), "1");
}

static void dnschk_exited(struct uloop_process *p, int ret)
{
	json_object *r = json_object_from_file(dnschk.out), *st;

	(void)p; (void)ret;
	dnschk.active = false;
	uloop_timeout_cancel(&dnschk.kill);
	unlink(dnschk.out);
	st = uplinks ? json_object_object_get(uplinks, dnschk.id) : NULL;
	if (!r || !json_object_object_get(r, "intercept") || !st) {
		/* no answer (the CLI missing or failing): the next try in a minute */
		if (!r || !json_object_object_get(r, "intercept"))
			dnschk_next_ms = now_mono_ms() + 60000;
		json_object_put(r);
		return;
	}
	json_object_object_add(r, "since", json_object_new_string(dnschk.since));
	if (!dnschk_mono)
		dnschk_mono = json_object_new_object();
	json_object_object_add(dnschk_mono, dnschk.id, json_object_new_int64(now_mono_ms()));
	if (!strcmp(jstr(json_object_object_get(r, "intercept"), "state") ? jstr(json_object_object_get(r, "intercept"), "state") : "", "intercepted") ||
	    !strcmp(jstr(json_object_object_get(r, "nxdomain"), "state") ? jstr(json_object_object_get(r, "nxdomain"), "state") : "", "rewritten") ||
	    !strcmp(jstr(json_object_object_get(r, "blocked"), "state") ? jstr(json_object_object_get(r, "blocked"), "state") : "", "stub"))
		ULOG_NOTE("dns-check: %s: the operator answers DNS for others, gives stubs or rewrites NXDOMAIN\n", dnschk.id);
	json_object_object_add(st, "dns_check", r);
}

/* a modem whose session is up: checked once per session, again after 6 h */
void dnschk_turn(const char *id, json_object *st, json_object *sess, const char *dev)
{
	json_object *was = json_object_object_get(st, "dns_check"), *dns = json_object_object_get(json_object_object_get(sess, "netifd"), "dns");
	const char *since = jstr(st, "since") ? jstr(st, "since") : "", *cli = getenv("MEDVEMODEM_CLI");
	const char *server = dns && json_object_is_type(dns, json_type_array) && json_object_array_length(dns) ?
			     json_object_get_string(json_object_array_get_idx(dns, 0)) : NULL;
	const char *argv[6];
	long long now = now_mono_ms();
	int fd, n = 0;
	pid_t pid;

	if (dnschk.active || now < dnschk_next_ms || !dnschk_enabled())
		return;
	/* once per session and device (ModemManager's port may name it until netifd's arrives), again after 6 h */
	if (was && jstr(was, "since") && !strcmp(jstr(was, "since"), since) && jstr(was, "device") && !strcmp(jstr(was, "device"), dev) &&
	    json_object_object_get(dnschk_mono, id) && now - json_object_get_int64(json_object_object_get(dnschk_mono, id)) < DNSCHK_EVERY_MS)
		return;
	/* a check that answered does not hold the next one: the session's device may change at once
	 * (ModemManager's port until netifd's arrives) and is checked again then (CI 2026-10-16) */
	snprintf(dnschk.out, sizeof(dnschk.out), "%s/dns-check.json", run_dir);
	mkdir(run_dir, 0755);
	argv[n++] = cli && *cli ? cli : "/usr/sbin/medvemodem";
	argv[n++] = "dns-check";
	argv[n++] = dev;
	if (server && *server)
		argv[n++] = server;
	/*
	 * The path's own round trip (the reach check through this device): an answer far faster came from the router.
	 * An argument, not the environment: the installed CLI drops its caller's environment (review 2026-11-15: on a
	 * router the time never arrived, so a local resolver was never told from the operator's).
	 */
	json_object *reach = json_object_object_get(st, "reach");
	int path_ms = reach && json_object_get_boolean(json_object_object_get(reach, "ok")) &&
		      json_object_object_get(reach, "latency_ms") ? json_object_get_int(json_object_object_get(reach, "latency_ms")) : -1;
	char path_arg[32];

	if (path_ms >= 0) {
		snprintf(path_arg, sizeof(path_arg), "--path-ms=%d", path_ms);
		argv[n++] = path_arg;
	}
	argv[n] = NULL;
	pid = fork();
	if (pid == 0) {
		fd = open(dnschk.out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		if (fd < 0)
			_exit(127);
		dup2(fd, 1);
		fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 2);
		}
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		execv(argv[0], (char *const *)argv);
		_exit(127);
	}
	if (pid < 0) {
		dnschk_next_ms = now + 60000;
		return;
	}
	dnschk.active = true;
	snprintf(dnschk.id, sizeof(dnschk.id), "%s", id);
	snprintf(dnschk.since, sizeof(dnschk.since), "%s", since);
	dnschk.proc.pid = pid;
	dnschk.proc.cb = dnschk_exited;
	uloop_process_add(&dnschk.proc);
	dnschk.kill.cb = dnschk_kill_fired;
	uloop_timeout_set(&dnschk.kill, CHILD_KILL_MS);
}

void dnschk_stop(void)
{
	uloop_timeout_cancel(&dnschk.kill);
	if (dnschk.proc.pending && dnschk.proc.pid > 0) {
		kill(-dnschk.proc.pid, SIGKILL);
		kill(dnschk.proc.pid, SIGKILL);
		uloop_process_delete(&dnschk.proc);
	}
	dnschk.active = false;
	json_object_put(dnschk_mono);
	dnschk_mono = NULL;
}
