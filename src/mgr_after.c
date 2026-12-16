/* SPDX-License-Identifier: GPL-3.0-only */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <libubox/ulog.h>
#include <libubox/uloop.h>
#include <libubox/utils.h>

#include "atport.h"
#include "daemon.h"
#include "history.h"
#include "recovery.h"

/*
 * After an operator's restart (the owner, 2026-12-13; a neighbour's restart waits for the modem to leave and return,
 * turns its radio on when it came back with AT+CFUN 0 or 4, resets the USB port when it does not come back, and says
 * «reboot the router» last). The restart itself verifies the return (rec_check); this
 * looks at what follows: the radio of a modem the engine dials over AT (the FM350's restart left AT alive and the radio
 * off, F28), the session within 3 min, else one USB reset, else a word. One look per modem; a frozen modem is left.
 */
#ifndef AFTER_RADIO_MS
#define AFTER_RADIO_MS 30000
#endif
#ifndef AFTER_SESSION_MS
#define AFTER_SESSION_MS 180000
#endif
#define AFTER_SLOTS 4
/* one look per modem (the r52 audit: a single shared look let B's refusal or restart take over A's timer, and a running
 * AT+CFUN child of A report into B's log) */
struct after_chk {
	bool on, radio_done, escalated;
	int level;
	long long t0;
	char id[160];
	struct uloop_timeout timer;
	struct uloop_process radio;
};
static struct after_chk after[AFTER_SLOTS];

static void after_say(const char *id, const char *what, const char *detail)
{
	ULOG_WARN("after the restart of %s: %s\n", id, detail);
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "reset-check", what);
	history_dirty = true;
}

static struct after_chk *after_of(const char *id)
{
	for (size_t i = 0; i < AFTER_SLOTS; i++)
		if (after[i].on && !strcmp(after[i].id, id))
			return &after[i];
	return NULL;
}

static void after_stop(struct after_chk *a)
{
	a->on = false;
	uloop_timeout_cancel(&a->timer);
	if (a->radio.pending) {
		pid_t pid = a->radio.pid;

		/* reaped here: the AT port is free once this returns (a freeze, a new restart; the r54 audit) */
		kill(-pid, SIGKILL);
		kill(pid, SIGKILL);
		uloop_process_delete(&a->radio);
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
			;
	}
}

static void after_radio_exited(struct uloop_process *p, int ret)
{
	struct after_chk *a = container_of(p, struct after_chk, radio);

	if (WIFEXITED(ret) && WEXITSTATUS(ret) == 10 && a->on)
		after_say(a->id, "radio-on", "it came back with its radio off (AT+CFUN 0 or 4): turned on with AT+CFUN=1");
}

static void after_radio(struct after_chk *a, const char *port)
{
	pid_t pid;
	int fd;

	if (a->radio.pending)
		return;
	if ((pid = fork()) != 0) {
		if (pid > 0) {
			setpgid(pid, pid);	/* in the parent too: a kill of the group before the child ran its own is not lost */
			a->radio.pid = pid;
			a->radio.cb = after_radio_exited;
			uloop_process_add(&a->radio);
		}
		return;
	}
	setpgid(0, 0);
	if ((fd = open("/dev/null", O_RDWR)) >= 0) {
		dup2(fd, 0);
		dup2(fd, 1);
		dup2(fd, 2);
	}
	for (fd = 3; fd < 1024; fd++)
		close(fd);
	{
		char err[200] = "";
		const char *q = "AT+CFUN?", *on = "AT+CFUN=1", *ans, *v;
		json_object *r = mm_at_exchange(port, &q, 1, 5000, 0, err, sizeof(err));

		ans = r ? jstr(json_object_object_get(r, "responses"), q) : NULL;
		v = ans ? strstr(ans, "+CFUN:") : NULL;
		if (!v)
			_exit(0);
		v += 6;
		while (*v == ' ')
			v++;
		if (*v != '0' && *v != '4')
			_exit(0);
		r = mm_at_exchange(port, &on, 1, 15000, 0, err, sizeof(err));
		ans = r ? jstr(json_object_object_get(r, "responses"), on) : NULL;
		_exit(ans && strstr(ans, "OK") ? 10 : 1);
	}
}

/* an AT job of the engine on this modem: the look's own AT exchange waits for it */
static bool after_at_busy(const char *id)
{
	for (size_t i = 0; i < MM_AT_JOBS; i++)
		if (at_jobs[i].active && !strcmp(at_jobs[i].device_id, id))
			return true;
	return false;
}

static void after_tick(struct uloop_timeout *t)
{
	struct after_chk *a = container_of(t, struct after_chk, timer);
	json_object *rec = mm_registry_find(&registry, a->id), *srv;
	long long now = now_mono_ms(), age = (now - a->t0) * (budget_override_ms ? 60 : 1);	/* -B: a minute is a second */
	const char *st;

	if (!a->on)
		return;
	if (frozen(a->id)) {
		after_stop(a);
		return;
	}
	if (!rec || !json_object_get_boolean(json_object_object_get(rec, "present"))) {
		if (age >= AFTER_SESSION_MS) {
			after_say(a->id, "not-back", "the modem is not back on USB: replug it or reboot the router");
			after_stop(a);
			return;
		}
		uloop_timeout_set(&a->timer, 5000);
		return;
	}
	srv = served(rec);
	st = jstr(json_object_object_get(srv, "session"), "state");
	if (st && !strcmp(st, "connected")) {
		after_say(a->id, "connected", "connected again");
		json_object_put(srv);
		after_stop(a);
		return;
	}
	/* the radio of a modem dialled over the engine's AT port (ModemManager enables its own modems) */
	if (!a->radio_done && age >= AFTER_RADIO_MS && !rec_running() && !after_at_busy(a->id)) {
		const char *why = NULL, *port = strcmp(jstr(json_object_object_get(srv, "owner"), "control") ?
						   jstr(json_object_object_get(srv, "owner"), "control") : "", "modemmanager") ?
					     engine_at_port(srv, &why) : NULL;

		a->radio_done = true;
		if (port)
			after_radio(a, port);
	}
	if (age >= AFTER_SESSION_MS && !a->escalated && a->level != MM_REC_USB_RESET) {
		if (rec_running() || a->radio.pending) {
			json_object_put(srv);
			uloop_timeout_set(&a->timer, 5000);
			return;
		}
		a->escalated = true;
		/* the next step is not the one the operator chose: it runs only where it would run by itself (the profile
		 * declares it for this modem, the automatic budget allows it); else the operator is told to replug (the r52
		 * audit: a silent profile got a USB reset nobody asked for) */
		if (rec_after_usb_reset(rec)) {
			after_say(a->id, "usb-reset", "no session 3 min after the restart: a USB reset");
			a->level = MM_REC_USB_RESET;
			a->t0 = now;
			a->radio_done = false;
		} else {
			after_say(a->id, "stalled", "no session 3 min after the restart, and the USB reset did not run: replug the modem");
			json_object_put(srv);
			after_stop(a);
			return;
		}
	} else if (age >= AFTER_SESSION_MS) {
		after_say(a->id, "stalled", "still no session after the restart: replug the modem or reboot the router");
		json_object_put(srv);
		after_stop(a);
		return;
	}
	json_object_put(srv);
	uloop_timeout_set(&a->timer, 5000);
}

static void after_start(const char *id, int level)
{
	struct after_chk *a = after_of(id);

	if (a)
		after_stop(a);	/* its AT child of the first window ends before the second starts */
	for (size_t i = 0; !a && i < AFTER_SLOTS; i++)
		if (!after[i].on && !after[i].radio.pending)
			a = &after[i];
	if (!a) {
		ULOG_WARN("after the restart of %s: %d other modems are being looked at, this one is not\n", id, AFTER_SLOTS);
		return;
	}
	snprintf(a->id, sizeof(a->id), "%s", id);
	a->level = level;
	a->t0 = now_mono_ms();
	a->radio_done = a->escalated = false;
	a->on = true;
	a->timer.cb = after_tick;
	uloop_timeout_set(&a->timer, 5000);
}

/* the end of an operator's restart (rec_finish): a success is looked after, a modem that did not come back is told */
void after_restart_done(const char *id, int level, bool succeeded, const char *detail)
{
	if (succeeded) {
		/* a new restart of the operator's starts a new window: the first one's three minutes do not escalate the
		 * second (the r53 audit: a restart 170 s after the first got a USB reset 10 s later) */
		after_start(id, level);
	} else if (detail && (strstr(detail, "has not left the USB bus") || strstr(detail, "not attached"))) {
		after_say(id, "not-back", "the modem did not come back: replug it or reboot the router");
	}
}

/* the service stops: an AT+CFUN child would hold the modem's AT port past this engine (the r53 audit) */
void after_stop_all(void)
{
	for (size_t i = 0; i < AFTER_SLOTS; i++)
		after_stop(&after[i]);
}

/* a freeze: the look and its AT child end now, not at the next tick */
void after_forget(const char *id)
{
	struct after_chk *a = after_of(id);

	if (a)
		after_stop(a);
}
