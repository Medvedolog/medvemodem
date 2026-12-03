/* SPDX-License-Identifier: GPL-3.0-only */
#define _GNU_SOURCE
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
#include <libubox/uloop.h>

#include "daemon.h"
#include "history.h"
#include "mm_paths.h"

/*
 * The Foxconn FCC unlock without ModemManager (the owner, 2026-12-02: «надо сделать нативно fcc unlock тоже для
 * семейства»). A Foxconn-branded module (T77W968, T99W175, T99W373 …) may keep its radio off until it is sent Foxconn's
 * FCC authentication; ModemManager sends it from its hook (the button «FCC-разблокировка» links ours there). A modem the
 * engine runs natively (netifd's mbim or qmi) has no ModemManager: the engine sends it itself, with the same consent —
 * only while that button is on, never by itself.
 *
 * When: the modem's profile names the Foxconn unlock, the operator turned it on, neither ModemManager nor QModem holds
 * it (a native modem whose session never came up is «unresolved»: the locked radio is why), and
 * the engine's own AT reading (2 min at most) says its radio is off (CFUN 0 or 4). How: the hook in its «native» mode
 * (files/usr/libexec/medvemodem/fcc-unlock-foxconn: ModemManager's v2 hash first, then the plain authentication, then
 * the radio online), in a child, FCC_TRIES times an attachment FCC_AGAIN_MS apart. Said in the journal (kind fcc-native:
 * sent, not taken) and the system log; the modem's identity never.
 */

#define FCC_TRIES 3
#define FCC_AGAIN_MS 60000
#define FCC_KILL_MS 60000

static json_object *state;	/* device_id -> {gen, tries, last} */
static struct uloop_process proc;
static struct uloop_timeout kill_timer;
static char proc_id[192];

static void killed(struct uloop_timeout *t)
{
	(void)t;
	if (proc.pending)
		kill(proc.pid, SIGKILL);
}

static void done(struct uloop_process *p, int ret)
{
	int code = WIFEXITED(ret) ? WEXITSTATUS(ret) : 1;
	const char *what = code == 0 ? "sent" : "not taken";

	(void)p;
	uloop_timeout_cancel(&kill_timer);
	mm_history_add(&history, proc_id, (long long)time(NULL), now_mono_ms(), "fcc-native", what);
	history_dirty = true;
	ULOG_WARN("fcc unlock %s: without ModemManager: %s\n", proc_id, what);
}

/* the modem's first control port (cdc-wdmN), or NULL */
static const char *control_port(json_object *rec)
{
	json_object *c = json_object_object_get(json_object_object_get(rec, "ports"), "control");
	const char *p = json_object_is_type(c, json_type_array) && json_object_array_length(c) ?
			json_object_get_string(json_object_array_get_idx(c, 0)) : NULL;
	const char *base = p ? strrchr(p, '/') : NULL;

	base = base ? base + 1 : p;
	return base && (!strncmp(base, "cdc-wdm", 7) || !strncmp(base, "wdm", 3)) ? base : NULL;
}

static bool start(const char *id, const char *port)
{
	pid_t pid;

	snprintf(proc_id, sizeof(proc_id), "%s", id);
	pid = fork();
	if (pid < 0)
		return false;
	if (pid == 0) {
		int fd = open("/dev/null", O_RDWR), i;

		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			dup2(fd, 2);
		}
		for (i = 3; i < 1024; i++)
			close(i);
		execl(MM_FCC_UNLOCK_HOOK, MM_FCC_UNLOCK_HOOK, "native", port, (char *)NULL);
		_exit(127);
	}
	proc.pid = pid;
	proc.cb = done;
	uloop_process_add(&proc);
	kill_timer.cb = killed;
	uloop_timeout_set(&kill_timer, FCC_KILL_MS);
	ULOG_INFO("fcc unlock %s: radio off without ModemManager: Foxconn's authentication sent on %s\n", id, port);
	return true;
}

void fcc_native_tick(void)
{
	long long now = now_mono_ms();

	if (!registry.devices || proc.pending)
		return;
	if (!state)
		state = json_object_new_object();
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *srv, *fcc, *e, *m;
		const char *ctl, *radio, *port;
		long long gen = json_object_get_int64(json_object_object_get(rec, "generation"));
		int tries;

		if (!json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id) || rec_busy(id) ||
		    bringup_busy(id) || esim_reserved(id))
			continue;
		m = metrics_cached(id, 2 * 60 * 1000LL);
		radio = jstr(m, "radio");
		if (!radio || (strcmp(radio, "rf-off") && strcmp(radio, "minimum")))
			continue;
		srv = served(rec);
		fcc = json_object_object_get(srv, "fcc_unlock");
		ctl = jstr(json_object_object_get(srv, "owner"), "control");
		port = control_port(rec);
		if (!fcc || !json_object_get_boolean(json_object_object_get(fcc, "enabled")) ||
		    strcmp(jstr(fcc, "method") ? jstr(fcc, "method") : "", "foxconn-qmi") || !port ||
		    (ctl && (!strcmp(ctl, "modemmanager") || !strcmp(ctl, "qmodem"))) || json_object_object_get(srv, "modemmanager")) {
			json_object_put(srv);
			continue;
		}
		json_object_put(srv);
		e = json_object_object_get(state, id);
		if (!e || json_object_get_int64(json_object_object_get(e, "gen")) != gen) {
			e = json_object_new_object();
			json_object_object_add(e, "gen", json_object_new_int64(gen));
			json_object_object_add(state, id, e);
		}
		tries = json_object_get_int(json_object_object_get(e, "tries"));
		if (tries >= FCC_TRIES || (json_object_object_get(e, "last") &&
					   now - json_object_get_int64(json_object_object_get(e, "last")) < FCC_AGAIN_MS))
			continue;
		if (start(id, port)) {
			json_object_object_add(e, "tries", json_object_new_int(tries + 1));
			json_object_object_add(e, "last", json_object_new_int64(now));
			return;	/* one at a time */
		}
	}
}

void fcc_native_stop(void)
{
	uloop_timeout_cancel(&kill_timer);
	if (proc.pending) {
		kill(proc.pid, SIGKILL);
		waitpid(proc.pid, NULL, 0);
		uloop_process_delete(&proc);
	}
	json_object_put(state);
	state = NULL;
}
