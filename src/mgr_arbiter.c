/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The arbitration of «the whole internet» (the owner, 2026-12-08): after the plain reach check called a link ok, the
 * helper reach-arbiter (files/usr/libexec/medvemodem/reach-arbiter) asks through it for a verified certificate and for
 * a 204 as phones do, and mm_arbiter_verdict (arbiter.c) judges the lines. A tester's MTS SIM with no data was taken
 * for the whole internet beside a whitelisted MegaFon, and the traffic was steered to it. One run per link at a time,
 * 8 s at most; the helper's output is read once it is gone (a few lines, well within a pipe).
 */
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libubox/ulog.h>
#include <libubox/uloop.h>

#include "arbiter.h"
#include "daemon.h"

#define ARBITER_JOBS 4
#define ARBITER_KILL_MS 8000

struct arbiter_job {
	bool active, stale;
	char key[128], dev[IFNAMSIZ + 1], plain[80];
	int fd;
	struct uloop_process proc;
	struct uloop_timeout kill;
};
static struct arbiter_job jobs[ARBITER_JOBS];

bool arbiter_running(const char *key)
{
	for (int k = 0; k < ARBITER_JOBS; k++)
		if (jobs[k].active && !strcmp(jobs[k].key, key))
			return true;
	return false;
}

/* the session it asked about is over: its answer says nothing of the next one, even on the same device (the r71 audit) */
void arbiter_forget(const char *key)
{
	for (int k = 0; k < ARBITER_JOBS; k++)
		if (jobs[k].active && !strcmp(jobs[k].key, key))
			jobs[k].stale = true;
}

static void arbiter_kill_fired(struct uloop_timeout *t)
{
	struct arbiter_job *j = container_of(t, struct arbiter_job, kill);

	kill(-j->proc.pid, SIGKILL);	/* the helper and its curls */
}

static void arbiter_exited(struct uloop_process *p, int ret)
{
	struct arbiter_job *j = container_of(p, struct arbiter_job, proc);
	char out[2048], why[512], host[64];
	size_t have = 0;
	ssize_t n;
	const char *verdict;

	(void)ret;
	uloop_timeout_cancel(&j->kill);
	kill(-j->proc.pid, SIGKILL);	/* a curl left behind by a killed helper */
	while (have < sizeof(out) - 1 && (n = read(j->fd, out + have, sizeof(out) - 1 - have)) > 0)
		have += (size_t)n;
	out[have] = 0;
	close(j->fd);
	j->active = false;
	verdict = mm_arbiter_verdict(out, why, sizeof(why), host, sizeof(host));
	if (!strcmp(verdict, "unknown") && mm_arbiter_silent_on(out, j->plain))
		verdict = "silent";
	/* the world silent and a whitelisted site there: the operator's whitelist, no guess needed */
	if (!strcmp(verdict, "silent") && reach_whitelist_known() && mm_arbiter_listed(out, host, sizeof(host))) {
		verdict = "limited";
		snprintf(why, sizeof(why), "not the internet: only whitelisted sites answer (%s)", host);
	}
	if (strcmp(verdict, "internet"))
		ULOG_INFO("arbitration through %s: %s%s%s\n", j->dev, verdict, *why ? ": " : "", why);
	if (j->stale)
		return;
	reach_arbiter_done(j->key, j->dev, verdict, why, host);
}

void arbiter_probe(const char *key, const char *dev, const char *plain)
{
	int k, fds[2];
	pid_t pid;

	if (!key || !dev || !*dev || arbiter_running(key))
		return;
	for (k = 0; k < ARBITER_JOBS && jobs[k].active; k++)
		;
	if (k == ARBITER_JOBS || pipe(fds))
		return;
	fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		return;
	}
	if (pid == 0) {
		setpgid(0, 0);
		dup2(fds[1], 1);
		for (int fd = 3; fd < 1024; fd++)
			close(fd);
		int nul = open("/dev/null", O_RDWR);

		if (nul >= 0) {
			dup2(nul, 0);
			dup2(nul, 2);
			if (nul > 2)
				close(nul);	/* not left to the helper and its curls (r48 audit) */
		}
		execl(MM_ARBITER_HELPER, MM_ARBITER_HELPER, dev, (char *)NULL);
		_exit(127);
	}
	setpgid(pid, pid);
	close(fds[1]);
	fcntl(fds[0], F_SETFL, O_NONBLOCK);
	jobs[k].active = true;
	jobs[k].stale = false;
	jobs[k].fd = fds[0];
	snprintf(jobs[k].key, sizeof(jobs[k].key), "%s", key);
	snprintf(jobs[k].dev, sizeof(jobs[k].dev), "%s", dev);
	snprintf(jobs[k].plain, sizeof(jobs[k].plain), "%s", plain ? plain : "");
	jobs[k].proc.pid = pid;
	jobs[k].proc.cb = arbiter_exited;
	uloop_process_add(&jobs[k].proc);
	jobs[k].kill.cb = arbiter_kill_fired;
	uloop_timeout_set(&jobs[k].kill, ARBITER_KILL_MS);
}

void arbiter_mgr_stop(void)
{
	for (int k = 0; k < ARBITER_JOBS; k++)
		if (jobs[k].active) {
			uloop_process_delete(&jobs[k].proc);
			uloop_timeout_cancel(&jobs[k].kill);
			kill(-jobs[k].proc.pid, SIGKILL);
			close(jobs[k].fd);
			jobs[k].active = false;
		}
}
