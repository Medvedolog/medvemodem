// SPDX-License-Identifier: GPL-3.0-only
/*
 * The TTL of what comes in through a modem (the owner, 2026-12-06, an EP06-E on MTS: the router reached everything,
 * the LAN nothing; a ping through wwan2 came back with ttl=1). An operator against tethering may set TTL 1 on the
 * packets it sends down: the router takes them (its own), a forwarded one dies at the router (TTL 1 is not
 * forwarded). Said as a diagnosis on the modem's card and in the bot; the cure, raising the TTL of what comes in,
 * is the operator's choice per modem (config device / option ttl_in, ttl-fix's «<dev> in»), off by default.
 *
 * How: a ping out through the modem's device (`ping -c 2 -W 3 -I <dev> <target>`), one at a time, each modem
 * with a session every TTLIN_EVERY_MS and soon after a new one; the TTL of its answer read from ping's words. The
 * router's own packets are left out of the raise (fib daddr type local), so the probe sees what the operator sent.
 * RAM only; the first low answer of a session goes to the modem's journal (ttl-in-low, the TTL) and the system log.
 */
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

#include <libubox/ulog.h>
#include <libubox/uloop.h>

#include "daemon.h"
#include "history.h"

#define TTLIN_EVERY_MS (10 * 60 * 1000)
#define TTLIN_SETTLE_MS 15000	/* after a new session: its routes and the reach check first */
#define TTLIN_KILL_MS 12000
#define TTLIN_TARGET "77.88.8.8"	/* an anycast DNS answering under the operators' whitelists */

static json_object *seen;	/* device_id -> {ttl, at, since, next, told} */
static struct uloop_process proc;
static struct uloop_timeout kill_timer;
static bool running;
static char proc_id[192], out[PATH_MAX];

static void killed(struct uloop_timeout *t)
{
	(void)t;
	if (running)
		kill(-proc.pid, SIGKILL);
}

/* «ttl=N» of ping's first answer (BusyBox and iputils alike), -1 without one */
static int answer_ttl(const char *path)
{
	char line[256];
	FILE *f = fopen(path, "r");
	int ttl = -1;

	while (f && ttl < 0 && fgets(line, sizeof(line), f)) {
		const char *p = strstr(line, "ttl=");
		char *end;
		long n;

		if (!p)
			continue;
		n = strtol(p + 4, &end, 10);
		if (end != p + 4 && n >= 0 && n <= 255)
			ttl = (int)n;
	}
	if (f)
		fclose(f);
	return ttl;
}

static void done(struct uloop_process *p, int ret)
{
	json_object *e = seen ? json_object_object_get(seen, proc_id) : NULL;
	int ttl = answer_ttl(out);

	(void)p;
	(void)ret;
	running = false;
	uloop_timeout_cancel(&kill_timer);
	unlink(out);
	if (!e || ttl < 0 || frozen(proc_id))	/* frozen meanwhile: its answer is not read */
		return;
	json_object_object_add(e, "ttl", json_object_new_int(ttl));
	json_object_object_add(e, "at", json_object_new_int64((long long)time(NULL)));
	if (ttl <= 1 && !json_object_get_boolean(json_object_object_get(e, "told"))) {
		char detail[8];

		snprintf(detail, sizeof(detail), "%d", ttl);
		json_object_object_add(e, "told", json_object_new_boolean(1));
		mm_history_add(&history, proc_id, (long long)time(NULL), now_mono_ms(), "ttl-in-low", detail);
		history_dirty = true;
		ULOG_WARN("ttl: the operator sends TTL %d down %s: the router is online, the LAN is not\n", ttl, proc_id);
	}
}

static void start(const char *id, const char *dev)
{
	const char *prog = getenv("MEDVEMODEM_PING");
	pid_t pid;

	snprintf(out, sizeof(out), "%s/ttlin.out", run_dir);
	mkdir(run_dir, 0755);
	pid = fork();
	if (pid == 0) {
		int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

		setpgid(0, 0);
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
		if (prog && *prog)
			execl(prog, prog, "-c", "2", "-W", "3", "-I", dev, TTLIN_TARGET, (char *)NULL);
		else
			execlp("ping", "ping", "-c", "2", "-W", "3", "-I", dev, TTLIN_TARGET, (char *)NULL);
		_exit(127);
	}
	if (pid < 0)
		return;
	running = true;
	snprintf(proc_id, sizeof(proc_id), "%s", id);
	proc.pid = pid;
	proc.cb = done;
	uloop_process_add(&proc);
	kill_timer.cb = killed;
	uloop_timeout_set(&kill_timer, TTLIN_KILL_MS);
}

void ttlin_tick(void)
{
	long long now = now_mono_ms();
	json_object *keep = json_object_new_object();
	const char *pick = NULL, *pick_dev = NULL;

	if (!seen)
		seen = json_object_new_object();
	if (uplinks) {
		json_object_object_foreach(uplinks, id, st) {
			const char *dev = jstr(st, "dev"), *since = jstr(st, "since") ? jstr(st, "since") : "";
			json_object *e = json_object_object_get(seen, id);

			/* a frozen modem: no probe through it either (the external audit of fb354160, FR-01) */
			if (!strncmp(id, "dev:", 4) || !dev || !*dev || frozen(id))
				continue;
			/* a new session: its own probe, its own word in the journal */
			if (!e || !jstr(e, "since") || strcmp(jstr(e, "since"), since)) {
				e = json_object_new_object();
				json_object_object_add(e, "since", json_object_new_string(since));
				json_object_object_add(e, "next", json_object_new_int64(now + (getenv("MEDVEMODEM_PING") ? 200 : TTLIN_SETTLE_MS)));
			} else
				json_object_get(e);
			json_object_object_add(keep, id, e);
			if (!pick && !running && now >= json_object_get_int64(json_object_object_get(e, "next"))) {
				pick = id;
				pick_dev = dev;
			}
		}
	}
	/* frozen while its probe runs: the probe stops now, its answer is not read */
	if (running && frozen(proc_id) && proc.pid > 0)
		kill(proc.pid, SIGKILL);
	/* a modem gone or without a session forgets its word; the one on the wire keeps its entry for the answer */
	if (running && !json_object_object_get(keep, proc_id) && json_object_object_get(seen, proc_id))
		json_object_object_add(keep, proc_id, json_object_get(json_object_object_get(seen, proc_id)));
	json_object_put(seen);
	seen = keep;
	if (pick) {
		json_object_object_add(json_object_object_get(seen, pick), "next", json_object_new_int64(now + TTLIN_EVERY_MS));
		start(pick, pick_dev);
	}
}

json_object *ttlin_of(const char *id)
{
	json_object *e = seen ? json_object_object_get(seen, id) : NULL, *o;
	int ttl;

	if (!e || !json_object_object_get(e, "ttl"))
		return NULL;
	ttl = json_object_get_int(json_object_object_get(e, "ttl"));
	o = json_object_new_object();
	json_object_object_add(o, "value", json_object_new_int(ttl));
	json_object_object_add(o, "at", json_object_new_int64(json_object_get_int64(json_object_object_get(e, "at"))));
	if (ttl <= 1)
		json_object_object_add(o, "low", json_object_new_boolean(1));
	return o;
}

void ttlin_stop(void)
{
	uloop_timeout_cancel(&kill_timer);
	if (running) {
		uloop_process_delete(&proc);
		kill(-proc.pid, SIGTERM);
		running = false;
	}
	json_object_put(seen);
	seen = NULL;
}
