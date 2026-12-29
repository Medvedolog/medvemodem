/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * AT workers (spec 11.5, 11.6), metrics/cells/SIM polling, and
 * radio settings / probe handlers (spec 25.9.12).
 * Extracted from medvemodemd.c (core split stage 3).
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
#include <sys/prctl.h>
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
#include "dial.h"
#include "dial_at.h"
#include "history.h"
#include "lease.h"
#include "mm_paths.h"
#include "mmgr.h"
#include "profile.h"
#include "radio.h"
#include "recovery.h"
#include "registry.h"
#include "sighist.h"
#include "simid.h"
#include "sms.h"
#include "sms_at.h"
#include "sysfs.h"
#include "daemon.h"
#include "core_config.h"
#include "core_at.h"
#include "core_mm.h"

#define MM_AT_CONSOLE_MS 5000
#define MM_AT_METRICS_MS 3000
#define MM_AT_PROBE_MS 1500
#define MM_METRICS_MAX_AGE_MS 30000
#define MM_QMODEM_CTRL_MS 15000
#define MM_AT_SETTLE_MS 1000
#define CELLS_EVERY_MS 30000		/* at most one AT^DEBUG? per modem in this period */

enum { DEVICE_ID, __DEVICE_MAX };

struct at_job at_jobs[MM_AT_JOBS];
json_object *metrics_cache;	/* device_id -> {generation, at, port, metrics} */
json_object *radio_cache;	/* device_id -> {generation, at, via, radio} (spec 25.9.12) */
/* device_id -> {generation, at, cells}: the serving cells read over AT while ModemManager's cell info is off (r34) */
json_object *cells_cache;
json_object *probes;		/* device_id -> {generation, results: {node: verdict}} */
json_object *cut_nodes;		/* node -> when a worker on it was killed mid-command */
json_object *stuck_nodes;	/* node -> {pid, since}: a worker on it ignored SIGKILL (stuck in the kernel) */

static void at_close_out(struct at_job *j);

/* ---- AT workers (spec 11.5, 11.6) ---- */

static const char *purpose_of(enum at_kind k)
{
	return k == AT_CONSOLE ? "operator" : k == AT_METRICS || k == AT_CELLS || k == AT_DNS || k == AT_ADDR || k == AT_HEAT ? "metrics" : k == AT_DIAL || k == AT_HANGUP ? "session" :
	       k == AT_SMS ? "sms" : "diagnostics";
}

static void at_close_out(struct at_job *j)
{
	if (j->out.fd >= 0) {
		if (j->out.registered)
			uloop_fd_delete(&j->out);
		close(j->out.fd);
		j->out.fd = -1;
	}
}

static void at_drain(struct at_job *j)
{
	char chunk[4096];
	ssize_t n;

	while (j->out.fd >= 0 && (n = read(j->out.fd, chunk, sizeof(chunk))) > 0) {
		if (j->len + (size_t)n > 512 * 1024)
			continue;
		if (j->len + (size_t)n + 1 > j->cap) {
			size_t cap = j->cap ? j->cap * 2 : 16384;
			char *nb;
			while (cap < j->len + (size_t)n + 1)
				cap *= 2;
			nb = realloc(j->buf, cap);
			if (!nb)
				continue;
			j->buf = nb;
			j->cap = cap;
		}
		memcpy(j->buf + j->len, chunk, (size_t)n);
		j->len += (size_t)n;
		j->buf[j->len] = '\0';
	}
}

static void at_readable(struct uloop_fd *u, unsigned int events)
{
	struct at_job *j = container_of(u, struct at_job, out);

	(void)events;
	at_drain(j);
	if (u->eof || u->error)
		at_close_out(j);
}

static void at_exited(struct uloop_process *p, int ret);
static void at_stuck_fix(const char *id, const char *node, long long generation);

/*
 * A worker that ignores SIGKILL sleeps in the kernel (state D) on the port: an FM350's ttyUSB3 hung so for hours
 * (a field log: sms_tool in D on the AT port, the data link still up). Waiting for it held the
 * job's slot for ever, and «an AT job is running on this modem» then refused every AT job and every recovery of the
 * modem. 5 s after the kill the job is let go: answered, its slot free, the port marked stuck (no new worker hangs on
 * it too) until the stuck worker is gone or the modem re-attaches.
 */
/* tests: with the hang hook on, a signal the worker survives, as a worker in D survives SIGKILL */
int at_kill_signal(void)
{
#ifdef MM_TEST_HOOKS
	if (getenv("MEDVEMODEM_TEST_AT_HANG_S"))
		return SIGWINCH;
#endif
	return SIGKILL;
}
static void at_kill_fired(struct uloop_timeout *t)
{
	struct at_job *j = container_of(t, struct at_job, kill);
	json_object *e;

	if (j->proc.pid <= 0)
		return;
	if (!j->killed) {
		j->killed = true;
		snprintf(j->why, sizeof(j->why), "the port did not answer in time");
		kill(-j->proc.pid, at_kill_signal());
		uloop_timeout_set(&j->kill, AT_STUCK_GRACE_MS);
		return;
	}
	ULOG_ERR("%s: the AT worker (pid %d) on %s ignores SIGKILL: the port is stuck in the kernel; new AT jobs on it wait "
		 "until it is gone or the modem re-attaches\n", j->device_id, (int)j->proc.pid, j->node);
	if (j->node[0]) {
		e = json_object_new_object();
		json_object_object_add(e, "pid", json_object_new_int(j->proc.pid));
		json_object_object_add(e, "since", json_object_new_int64(now_mono_ms()));
		json_object_object_add(e, "device_id", json_object_new_string(j->device_id));
		json_object_object_add(e, "generation", json_object_new_int64(j->generation));
		json_object_object_add(stuck_nodes, j->node, e);
	}
	mm_history_add(&history, j->device_id, (long long)time(NULL), now_mono_ms(), "at-port-stuck", j->node);
	history_dirty = true;
	snprintf(j->why, sizeof(j->why), "the port is stuck in the kernel (its worker ignores SIGKILL)");
	{
		char id[sizeof(j->device_id)], node[sizeof(j->node)];
		long long gen = j->generation;

		snprintf(id, sizeof(id), "%s", j->device_id);
		snprintf(node, sizeof(node), "%s", j->node);
		uloop_process_delete(&j->proc);
		at_exited(&j->proc, -1);
		if (node[0])
			at_stuck_fix(id, node, gen);
	}
}

/* why a port takes no new worker now, or NULL: its last worker is stuck in the kernel and the modem was not re-attached */
static const char *at_stuck(const char *node, json_object *rec)
{
	json_object *e = node && stuck_nodes ? json_object_object_get(stuck_nodes, node) : NULL;
	char proc[64];

	if (!e)
		return NULL;
	snprintf(proc, sizeof(proc), "%s/%d", proc_dir, json_object_get_int(json_object_object_get(e, "pid")));
	/* the entry is by the node's name: another modem on this ttyUSB since is not the one that hung (r71) */
	if (access(proc, F_OK) || (rec && jstr(rec, "device_id") && jstr(e, "device_id") && strcmp(jstr(rec, "device_id"), jstr(e, "device_id"))) ||
	    (rec && json_object_get_int64(json_object_object_get(rec, "generation")) != json_object_get_int64(json_object_object_get(e, "generation")))) {
		ULOG_INFO("%s: the stuck AT worker is gone or the modem re-attached; the port takes jobs again\n", node);
		json_object_object_del(stuck_nodes, node);
		return NULL;
	}
	return "the AT port is stuck in the kernel (a worker on it ignores SIGKILL); MedveModem binds its interface again, then resets the modem";
}
static json_object *at_reply(struct at_job *j, const char *error);

/*
 * In the worker: `mmcli -m <index> <args>` per step (args split on \x1f),
 * {"responses": {"stepN": "ok" | "exit N"}, "complete": steps that succeeded}
 * (radio stage 2: ModemManager carries out the changes for a modem it holds).
 */
/*
 * A «qmi» step (the modem's stored mode preference, a ModemManager narrowed to one mode: mm_modes_narrowed): qmicli
 * through the proxy ModemManager itself uses (-p; --device-open-mbim on an MBIM function), then read back. The arguments
 * are the engine's own: a cdc-wdm name checked by mm_modes_narrowed and a preference built from a fixed list.
 */
/* qmicli with its arguments, no shell between (audit SEC-07): its exit status, its standard output into out */
static int qmicli_exec(const char *const *argv, char *out, size_t size)
{
	int fds[2], status = -1, fd;
	size_t len = 0;
	ssize_t got;
	pid_t pid;

	if (out && size)
		out[0] = '\0';
	if (pipe(fds))
		return -1;
	fcntl(fds[0], F_SETFD, FD_CLOEXEC);
	fcntl(fds[1], F_SETFD, FD_CLOEXEC);
	if ((pid = fork()) < 0) {
		close(fds[0]);
		close(fds[1]);
		return -1;
	}
	if (pid == 0) {
		fd = open("/dev/null", O_RDWR);
		dup2(fds[1], 1);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 2);
		}
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		execv(argv[0], (char *const *)argv);
		_exit(127);
	}
	close(fds[1]);
	for (;;) {
		char drain[256];
		bool room = out && len + 1 < size;

		/* what does not fit is read and dropped: a full pipe must not block qmicli */
		if ((got = read(fds[0], room ? out + len : drain, room ? size - 1 - len : sizeof(drain))) < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		if (room)
			len += (size_t)got;
	}
	if (out && size)
		out[len] = '\0';
	close(fds[0]);
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static bool qmi_pref_run(const char *wdm, bool mbim, const char *arg, char *err, size_t size)
{
	char dev[48], out[2048], want[96], *line, *save = NULL;
	const char *eq = strchr(arg, '=');
	const char *set[7], *get[7];
	bool seen = false, ok = true;
	int status, n = 0, m = 0;

	if (!wdm || strncmp(wdm, "cdc-wdm", 7) || strspn(wdm + 7, "0123456789") != strlen(wdm + 7) || !eq ||
	    strncmp(arg, "--nas-set-system-selection-preference=", 38) || strspn(eq + 1, "gsmutela5nr|") != strlen(eq + 1)) {
		snprintf(err, size, "qmi: no control port to write the mode preference through");
		return false;
	}
	snprintf(dev, sizeof(dev), "/dev/%s", wdm);
	set[n++] = qmicli_path;
	set[n++] = "-p";
	if (mbim)
		set[n++] = "--device-open-mbim";
	set[n++] = "-d";
	set[n++] = dev;
	set[n++] = arg;
	set[n] = NULL;
	status = qmicli_exec(set, NULL, 0);
	if (status != 0) {
		snprintf(err, size, "qmicli %s: exit %d", arg, status);
		return false;
	}
	/* read back: «Mode preference: 'umts, lte'» has every technology written */
	get[m++] = qmicli_path;
	get[m++] = "-p";
	if (mbim)
		get[m++] = "--device-open-mbim";
	get[m++] = "-d";
	get[m++] = dev;
	get[m++] = "--nas-get-system-selection-preference";
	get[m] = NULL;
	status = qmicli_exec(get, out, sizeof(out));
	snprintf(want, sizeof(want), "%s", eq + 1);
	for (line = strtok_r(out, "\n", &save); line; line = strtok_r(NULL, "\n", &save))
		if (strstr(line, "Mode preference:")) {
			seen = true;
			ok = mm_qmi_pref_matches(line, want);	/* exactly the set written (audit of r135) */
		}
	/* a read back that failed is no confirmation, whatever it printed */
	if (status != 0)
		ok = false;
	if (!seen || !ok) {
		snprintf(err, size, "qmicli: the modem did not keep the mode preference (%s)", seen ? "another one read back" : "nothing read back");
		return false;
	}
	return true;
}

/* ModemManager's report of the modem (mmcli -J -m N, modem.generic), in the AT worker; NULL when not readable */
static json_object *mm_generic(const char *index)
{
	const char *argv[] = { mmcli_path, "-J", "-m", index, NULL };
	char *buf = NULL;
	size_t len = 0, cap = 0;
	int p[2], status = -1, fd;
	pid_t pid;
	json_object *doc, *val = NULL;

	if (pipe(p))
		return NULL;
	pid = fork();
	if (pid == 0) {
		fd = open("/dev/null", O_RDWR);
		dup2(fd >= 0 ? fd : 0, 0);
		dup2(p[1], 1);
		dup2(fd >= 0 ? fd : 2, 2);
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		execvp(argv[0], (char *const *)argv);
		_exit(127);
	}
	close(p[1]);
	if (pid < 0) {
		close(p[0]);
		return NULL;
	}
	for (;;) {
		ssize_t got;

		if (len + 4096 + 1 > cap) {
			char *nb = cap < (1 << 20) ? realloc(buf, cap ? cap * 2 : 8192) : NULL;

			if (!nb)
				break;
			buf = nb;
			cap = cap ? cap * 2 : 8192;
		}
		got = read(p[0], buf + len, cap - len - 1);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		len += (size_t)got;
	}
	close(p[0]);
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	if (!buf)
		return NULL;
	buf[len] = '\0';
	doc = WIFEXITED(status) && WEXITSTATUS(status) == 0 ? json_tokener_parse(buf) : NULL;
	free(buf);
	val = json_object_get(json_object_object_get(json_object_object_get(doc, "modem"), "generic"));
	json_object_put(doc);
	return val;
}

static json_object *mm_bands_read(const char *index)
{
	json_object *g = mm_generic(index), *bands = json_object_get(json_object_object_get(g, "current-bands"));

	json_object_put(g);
	if (bands && !json_object_is_type(bands, json_type_array)) {
		json_object_put(bands);
		return NULL;
	}
	return bands;
}

/*
 * mmcli called a mode change failed: did the modem take the technologies and keep another order of them only? (the owner's
 * T99W175, 2026-12-23: ModemManager reads the modes back five times and fails the whole change when the preferred one
 * differs, mm-iface-modem.c.) The preferred technology the modem holds goes to pref. «any» is never failed for that.
 * before: the report read before the write. The technologies held already then prove nothing (the bus or the modem may have
 * failed), and another modem under this index now is not this one's answer (an outside audit, 2026-12-23).
 */
static bool mm_modes_taken(const char *index, const char *step, json_object *before, char *pref, size_t size)
{
	static const char *const words[] = { "2g", "3g", "4g", "5g" };
	const char *want = step + strlen("--set-allowed-modes="), *now, *p;
	size_t k, wl = strcspn(want, "\x1f"), al;
	json_object *g = mm_generic(index);
	const char *was = jstr(before, "current-modes"), *dev = jstr(before, "device");
	bool same = false;

	now = jstr(g, "current-modes") ? jstr(g, "current-modes") : "";
	if (!was || !dev || !jstr(g, "device") || strcmp(dev, jstr(g, "device")) ||
	    (strcspn(was, ";") == strcspn(now, ";") && !strncmp(was, now, strcspn(now, ";")))) {
		json_object_put(g);
		return false;
	}
	p = strstr(now, "preferred: ");
	if (!strncmp(now, "allowed: ", 9) && p) {
		al = (size_t)(p - now);
		same = true;
		for (k = 0; k < 4 && same; k++)
			same = !!memmem(want, wl, words[k], 2) == !!memmem(now, al, words[k], 2);
		snprintf(pref, size, "%.2s", p + 11);
		/* the one held is one of those asked: «none» with several is no order ModemManager would take back */
		same = same && strlen(pref) == 2 && pref[1] == 'g' && memmem(want, wl, pref, 2);
	}
	json_object_put(g);
	return same;
}

/*
 * A band list ModemManager took is read back (r34.1, a colleague's field report: written while the modem reconnected,
 * mmcli said yes and the modem stayed on its old bands without service). Every band the modem has now must be one of
 * those asked; fewer is fine (a band the modem cannot use is dropped). 1: taken, 0: not, -1: not readable.
 */
static int mm_bands_taken(const char *index, const char *step)
{
	const char *want = step + strlen("--set-current-bands=");
	json_object *now = mm_bands_read(index);
	size_t i, n = now ? json_object_array_length(now) : 0;
	int taken = n > 0 ? 1 : -1;	/* none listed (ModemManager mid-reconnect) is no reading, not a refusal (the r36 audit) */

	for (i = 0; i < n && taken == 1; i++) {
		const char *b = json_object_get_string(json_object_array_get_idx(now, i)), *p = want;
		size_t bl = b ? strlen(b) : 0;

		taken = 0;
		while (bl && (p = strstr(p, b))) {
			if ((p == want || p[-1] == '|') && (p[bl] == '|' || !p[bl])) {
				taken = 1;
				break;
			}
			p += bl;
		}
	}
	json_object_put(now);
	return taken;
}

static json_object *mm_steps_run(const char *index, const char *wdm, bool mbim, const char *const *steps, int n, char *err, size_t size)
{
	json_object *r = json_object_new_object(), *resp = json_object_new_object();
	int i, complete = 0;
	bool retried_bands = false;

	json_object_object_add(r, "responses", resp);
	for (i = 0; i < n; i++) {
		const char *argv[12];
		char copy[1024], *save = NULL, *w, key[16], held[8] = "";
		int k = 0, status = -1, fd;
		pid_t pid;
		json_object *before = !strncmp(steps[i], "--set-allowed-modes=", 20) ? mm_generic(index) : NULL;

		argv[k++] = mmcli_path;
		argv[k++] = "-m";
		argv[k++] = index;
		snprintf(copy, sizeof(copy), "%s", steps[i]);
		for (w = strtok_r(copy, "\x1f", &save); w && k < 11; w = strtok_r(NULL, "\x1f", &save))
			argv[k++] = w;
		argv[k] = NULL;
		snprintf(key, sizeof(key), "step%d", i);
		if (!strncmp(steps[i], "qmi\x1f", 4)) {
			if (qmi_pref_run(wdm, mbim, steps[i] + 4, err, size)) {
				json_object_object_add(resp, key, json_object_new_string("ok"));
				complete++;
				continue;
			}
			json_object_object_add(resp, key, json_object_new_string("exit 1"));
			break;
		}
		pid = fork();
		if (pid == 0) {
			fd = open("/dev/null", O_RDWR);
			if (fd >= 0) {
				dup2(fd, 0);
				dup2(fd, 1);
				dup2(fd, 2);
			}
			/* the AT worker's descriptors (its port, the result pipe) are not mmcli's (audit STAB-07) */
			for (fd = 3; fd < 1024; fd++)
				close(fd);
			execvp(argv[0], (char *const *)argv);
			_exit(127);
		}
		if (pid > 0)
			while (waitpid(pid, &status, 0) < 0 && errno == EINTR)	/* a signal must not leave a zombie (audit STAB-03) */
				;
		if (pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0 && !strncmp(steps[i], "--set-current-bands=", 20) &&
		    strcmp(steps[i], "--set-current-bands=any") && !mm_bands_taken(index, steps[i])) {
			/* taken by ModemManager, not by the modem: once more, then a failure the rollback answers */
			if (!retried_bands) {
				retried_bands = true;
				i--;
				continue;
			}
			json_object_object_add(resp, key, json_object_new_string("not taken"));
			if (!err[0])
				snprintf(err, size, "ModemManager took the bands, the modem kept others");
			break;
		}
		if (pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
			json_object_object_add(resp, key, json_object_new_string("ok"));
			complete++;
		} else if (pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 1 &&
			   !strncmp(steps[i], "--set-allowed-modes=", 20) && mm_modes_taken(index, steps[i], before, held, sizeof(held))) {
			json_object_object_add(resp, key, json_object_new_string("ok"));
			json_object_object_add(resp, "preferred_held", json_object_new_string(held));
			complete++;
		} else {
			char text[32];

			snprintf(text, sizeof(text), "exit %d", pid > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1);
			json_object_object_add(resp, key, json_object_new_string(text));
			if (!err[0])
				snprintf(err, size, "mmcli %s: %s", steps[i], text);
			json_object_put(before);
			break;	/* the next step may depend on this one */
		}
		json_object_put(before);
	}
	json_object_object_add(r, "complete", json_object_new_int(complete));
	return r;
}

/* Run the exchange in a child; the child keeps only its pipe. */
bool at_spawn(struct at_job *j)
{
	const char *list[16], *base = strrchr(j->node, '/');
	char path[160];
	int fds[2], n = 0, fd;
	pid_t pid;

	for (n = 0; n < 16 && n < (int)json_object_array_length(j->cmds); n++)
		list[n] = json_object_get_string(json_object_array_get_idx(j->cmds, n));
	snprintf(path, sizeof(path), "%s/%s", dev_dir, base ? base + 1 : j->node);
	{
		/* the last worker on this port was cut off: its late answer may still come */
		json_object *cut = json_object_object_get(cut_nodes, j->node);
		j->settle_ms = cut && now_mono_ms() - json_object_get_int64(cut) < 60000 ? MM_AT_SETTLE_MS : 0;
		json_object_object_del(cut_nodes, j->node);
	}
	if (pipe2(fds, O_CLOEXEC))
		return false;
	pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		return false;
	}
	if (pid == 0) {
		char err[256] = "";
		json_object *r;
		const char *text;
		size_t len, off = 0;

		setpgid(0, 0);
#ifdef MM_TEST_HOOKS
		/* tests: a worker that hangs past its kill, as one stuck in the kernel does */
		if (getenv("MEDVEMODEM_TEST_AT_HANG_S"))
			sleep((unsigned)atoi(getenv("MEDVEMODEM_TEST_AT_HANG_S")));
#endif
		/* a child stuck on a dead tty must not keep the ubus socket open */
		for (fd = 3; fd < 1024; fd++)
			if (fd != fds[1])
				close(fd);
		r = j->kind == AT_SMS ? mm_sms_at_run(path, j->results, j->settle_ms, err, sizeof(err)) :
		    j->kind == AT_DIAL && jstr(j->results, "flow") ? mm_dial_at_run(path, j->results, j->settle_ms, err, sizeof(err)) :
		    !j->node[0] && jstr(j->results, "mm_index") ? mm_steps_run(jstr(j->results, "mm_index"), jstr(j->results, "qmi_wdm"),
								   json_object_get_boolean(json_object_object_get(j->results, "qmi_mbim")), list, n, err, sizeof(err)) :
		    !j->node[0] ? qmodem_ctrl_run(jstr(j->results, "qmodem_section"), list, n, err, sizeof(err)) :
		    mm_at_exchange(path, list, n, j->timeout_ms, j->settle_ms, err, sizeof(err));
		if (!r)
			r = json_object_new_object();
		if (err[0])
			json_object_object_add(r, "error", json_object_new_string(err));
		text = json_object_to_json_string_ext(r, JSON_C_TO_STRING_PLAIN);
		len = strlen(text);
		while (off < len) {
			ssize_t w = write(fds[1], text + off, len - off);
			if (w < 0 && errno == EINTR)
				continue;	/* a signal is no reason to cut the answer (review 2026-11-15) */
			if (w <= 0)
				break;
			off += (size_t)w;
		}
		_exit(0);
	}
	close(fds[1]);
	fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
	j->len = 0;
	j->killed = false;
	j->out.fd = fds[0];
	j->out.cb = at_readable;
	uloop_fd_add(&j->out, ULOOP_READ);
	j->proc.pid = pid;
	j->proc.cb = at_exited;
	load_inc_at_job();
	uloop_process_add(&j->proc);
	j->kill.cb = at_kill_fired;
	uloop_timeout_set(&j->kill, n * j->timeout_ms + j->settle_ms + 2000);
	return true;
}

/* Lease the job's node; NULL when granted, else why (detail filled). */
const char *at_lease(struct at_job *j, char *detail, size_t size)
{
	json_object *rec = mm_registry_find(&registry, j->device_id), *srv, *roles = NULL, *req, *lease, *revoked = NULL;
	const char *why = NULL;

	detail[0] = '\0';
	if (!rec)
		return "device not present";
	if (frozen(j->device_id))
		return "the modem is frozen by the operator";
	if ((why = at_stuck(j->node, rec)))
		return why;
	if (!node_still_owned(j->node, json_object_get_string(json_object_object_get(rec, "attachment_id")))) {
		schedule_pass(true);
		return "port is not on this device any more";
	}
	{
		const char *b = strrchr(j->node, '/');
		char who[96];

		/* two readers on one tty get fragments of each other's answers (S15): never talk over another program */
		if (tty_holder(b ? b + 1 : j->node, who, sizeof(who))) {
			snprintf(detail, size, "%s", who);
			return "the port is held by another program";
		}
	}
	srv = served(rec);
	json_object_object_get_ex(srv, "port_roles", &roles);
	req = json_object_new_object();
	json_object_object_add(req, "device_id", json_object_new_string(j->device_id));
	json_object_object_add(req, "port", json_object_new_string(j->node));
	json_object_object_add(req, "holder", json_object_new_string(j->kind == AT_CONSOLE ? "medvemodemd-console" :
								     j->kind == AT_METRICS ? "medvemodemd-metrics" :
								     j->kind == AT_PROBE ? "medvemodemd-probe" :
								     j->kind == AT_SMS ? "medvemodemd-sms" :
								     j->kind == AT_RADIO ? "medvemodemd-radio" :
								     j->kind == AT_CELLS ? "medvemodemd-cells" :
								     j->kind == AT_SIM ? "medvemodemd-sim" :
								     j->kind == AT_SLOT ? "medvemodemd-simslot" :
								     j->kind == AT_DNS ? "medvemodemd-dns" :
								     j->kind == AT_ADDR ? "medvemodemd-addr" :
								     j->kind == AT_HEAT ? "medvemodemd-heat" : "medvemodemd-dial"));
	json_object_object_add(req, "purpose", json_object_new_string(j->kind == AT_SMS && jstr(j->results, "op") &&
								      !strcmp(jstr(j->results, "op"), "ussd") ? "ussd" : purpose_of(j->kind)));
	json_object_object_add(req, "mode", json_object_new_string("exclusive"));
	json_object_object_add(req, "ttl_ms", json_object_new_int((int)json_object_array_length(j->cmds) * j->timeout_ms + 5000));
	lease = mm_lease_acquire(&leases, req, roles, now_mono_ms(), &why, detail, size, &revoked);
	json_object_put(req);
	json_object_put(srv);
	leases_revoked(revoked, "preempted");
	json_object_put(revoked);
	if (!lease)
		return why;
	snprintf(j->lease_id, sizeof(j->lease_id), "%s", json_object_get_string(json_object_object_get(lease, "lease_id")));
	json_object_put(lease);
	lease_rearm();
	return NULL;
}

void at_release(struct at_job *j)
{
	if (j->lease_id[0]) {
		mm_lease_release(&leases, j->lease_id);
		j->lease_id[0] = '\0';
		lease_rearm();
	}
}

void at_finish(struct at_job *j, json_object *reply)
{
	at_release(j);
	json_object_object_add(reply, "elapsed_ms", json_object_new_int64(now_mono_ms() - j->started));
	if (j->deferred) {
		reply_json(j->ctx, &j->req, NULL, reply);
		ubus_complete_deferred_request(j->ctx, &j->req, UBUS_STATUS_OK);
	}
	json_object_put(reply);
	free(j->buf);
	json_object_put(j->cmds);
	json_object_put(j->queue);
	json_object_put(j->results);
	memset(j, 0, sizeof(*j));
	j->out.fd = -1;
}

static json_object *at_reply(struct at_job *j, const char *error)
{
	json_object *o = json_object_new_object();

	json_object_object_add(o, "device_id", json_object_new_string(j->device_id));
	if (j->node[0])
		json_object_object_add(o, "port", json_object_new_string(j->node));
	if (error)
		json_object_object_add(o, "error", json_object_new_string(error));
	return o;
}

static bool at_probe_next(struct at_job *j);

/* the FM350's carrier command and whether a modem is that kind (its radio dialect, profiles/generic/fibocom-fm350.json) */
#define FIBOCOM_OPERATOR "AT+GTCURCAR?"  /* Fibocom MTK carrier name, queried through QModem's serialized send_at */
#define FIBOCOM_CA "AT+GTCAINFO?"
#define FIBOCOM_CC "AT+GTCCINFO?"	/* the serving cells with their SINR: 3GPP's own commands have none */
static bool fibocom_mtk(json_object *srv)
{
	const char *d = jstr(json_object_object_get(srv, "radio_settings"), "dialect");

	return d && !strcmp(d, "fibocom-mtk");
}

/* the answer text of a QModem send_at step (its at_cfg.res), NULL when QModem's AT failed */
static const char *sim_send_at_res(json_object *responses, const char *key)
{
	json_object *cfg = json_object_object_get(json_object_object_get(responses, key), "at_cfg");

	return jstr(cfg, "status") && !strcmp(jstr(cfg, "status"), "1") ? jstr(cfg, "res") : NULL;
}

/*
 * +GTCURCAR: <id>,"<carrier>" (FM350). This is QModem-owned AT data,
 * never a second port opener. Reject multiline/control output; if absent,
 * keep the existing MCC/MNC fallback from cell_info. A MediaTek firmware without the network's name answers a
 * placeholder, «Generic» or «Unknown» (QModem fe1f01a5, 2026-11-02, falls back from it too): the network's code stays.
 */
static void fibocom_operator_from_at(json_object *metrics, const char *raw)
{
	const char *p, *q;
	char name[96];
	size_t n, i;

	if (!metrics || !raw || !(p = strstr(raw, "+GTCURCAR:")))
		return;
	p = strchr(p, '"');
	if (!p || !(q = strchr(++p, '"')))
		return;
	n = (size_t)(q - p);
	if (!n || n >= sizeof(name))
		return;
	for (i = 0; i < n; i++)
		if ((unsigned char)p[i] < 0x20 || (unsigned char)p[i] == 0x7f)
			return;
	memcpy(name, p, n);
	name[n] = '\0';
	for (p = name; *p == ' '; p++)
		;
	for (q = name + n; q > p && q[-1] == ' '; q--)
		;
	if (q == p || (q - p == 7 && !strncasecmp(p, "generic", 7)) || (q - p == 7 && !strncasecmp(p, "unknown", 7)))
		return;
	json_object_object_add(metrics, "operator", json_object_new_string(name));
}

/*
 * An FM350 after AT+GTACT (or its flight mode for a cell lock) keeps its address while the data path is dead:
 * a band change drops the PDP context (a live FM350: registered, the same
 * address, 0 of 3 pings; the interface's reconnect brings it back). Our own session is dialled again (L1:
 * down/up of our interface only); a session the engine does not run is left to whoever runs it.
 */

/*
 * A stuck AT port is mended, not left hung (the owner, 2026-11-08: «зависшее хуже чем сброшенное»): first the driver of
 * that one serial interface is let go and bound again (a field report: an FM350's interface 06 rebound by hand
 * answered again, the data link untouched), in a child of its own, since a write to unbind on a hung tty may itself
 * hang. A port stuck again on the same attachment after two rebinds gets the modem's USB reset, through the recovery
 * with its caps (5 min, 1 h). The rebinds: at most 2 per attachment, 5 min apart.
 */
#define AT_STUCK_REBINDS 2
#ifndef AT_STUCK_REBIND_GAP_MS
#define AT_STUCK_REBIND_GAP_MS (5 * 60 * 1000)
#endif
static json_object *stuck_fixes;	/* device_id -> {generation, rebinds, last} */
static struct uloop_process stuck_proc;
static char stuck_proc_node[64];

static void at_stuck_rebound(struct uloop_process *p, int ret)
{
	(void)p;
	if (WIFEXITED(ret) && WEXITSTATUS(ret) == 0) {
		ULOG_INFO("%s: the AT port's interface was bound again; the port takes jobs again\n", stuck_proc_node);
		json_object_object_del(stuck_nodes, stuck_proc_node);
	} else {
		ULOG_WARN("%s: binding the AT port's interface again failed (status %d)\n", stuck_proc_node, ret);
	}
	stuck_proc.pid = 0;
}

static void at_stuck_fix(const char *id, const char *node, long long generation)
{
	json_object *rec = mm_registry_find(&registry, id), *st;
	char tty[PATH_MAX], dev[PATH_MAX], drvl[PATH_MAX + 16], drv[PATH_MAX], why[200];
	const char *base = strrchr(node, '/'), *result = NULL;
	char *slash;
	long long now = now_mono_ms();
	int rebinds;
	pid_t pid;

	/* a recovery runs (the USB reset that stopped this very job, r33): it frees the port itself, no rebind beside it
	 * (the external audit of r33, #6) */
	if (!rec || frozen(id) || stuck_proc.pid > 0 || rec_busy(id))
		return;
	/* the same modem, still on USB in the attachment the jobs ran on, and the port still its own: a modem pulled out
	 * between the timeout and here may have left this ttyUSB to another device (a field report on an FM350, 2026-11-28:
	 * never touch a port that is not ours any more) */
	if (!json_object_get_boolean(json_object_object_get(rec, "present")) ||
	    json_object_get_int64(json_object_object_get(rec, "generation")) != generation ||
	    mm_registry_lookup_node(&registry, node) != rec) {
		ULOG_INFO("%s: the silent AT port %s is no longer this modem's: left alone\n", id, node);
		return;
	}
	if (!stuck_fixes)
		stuck_fixes = json_object_new_object();
	st = json_object_object_get(stuck_fixes, id);
	if (!st || json_object_get_int64(json_object_object_get(st, "generation")) != generation) {
		st = json_object_new_object();
		json_object_object_add(st, "generation", json_object_new_int64(generation));
		json_object_object_add(stuck_fixes, id, st);
	}
	rebinds = json_object_get_int(json_object_object_get(st, "rebinds"));
	if (rebinds >= AT_STUCK_REBINDS) {
		/* rebinding did not hold: the modem's USB reset (the recovery's caps apply) */
		if (rec_start(rec, MM_REC_USB_RESET, "control_port_unresponsive", false, &result, why, sizeof(why)) == REC_NOT)
			ULOG_WARN("%s: the AT port is stuck again and the USB reset did not start: %s\n", id, why);
		else
			ULOG_WARN("%s: the AT port is stuck again after %d rebinds: the modem's USB reset\n", id, rebinds);
		return;
	}
	if (json_object_object_get(st, "last") && now - json_object_get_int64(json_object_object_get(st, "last")) < AT_STUCK_REBIND_GAP_MS)
		return;
	/* the tty's USB interface: ttyUSBn -> its usb-serial port -> the interface; ttyACMn -> the interface */
	snprintf(tty, sizeof(tty), "%s/%s/device", SYS_TTY, base ? base + 1 : node);
	if (!realpath(tty, dev))
		return;
	if (!strncmp(strrchr(dev, '/') + 1, "tty", 3) && (slash = strrchr(dev, '/')))
		*slash = '\0';
	snprintf(drvl, sizeof(drvl), "%s/driver", dev);
	if (!strchr(strrchr(dev, '/') + 1, ':') || !realpath(drvl, drv))
		return;
	json_object_object_add(st, "rebinds", json_object_new_int(rebinds + 1));
	json_object_object_add(st, "last", json_object_new_int64(now));
	mm_history_add(&history, id, (long long)time(NULL), now, "at-port-rebind", strrchr(dev, '/') + 1);
	history_dirty = true;
	ULOG_WARN("%s: the AT port %s is stuck: its interface %s is unbound from %s and bound again (%d of %d)\n", id, node,
		  strrchr(dev, '/') + 1, strrchr(drv, '/') + 1, rebinds + 1, AT_STUCK_REBINDS);
	snprintf(stuck_proc_node, sizeof(stuck_proc_node), "%s", node);
	pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		char path[PATH_MAX + 16];
		const char *iface = strrchr(dev, '/') + 1;
		int fd, ok = 0;

		/* a child stuck in the kernel on unbind must not hold the engine's ubus socket and locks (review 2026-11-15) */
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		setsid();
		alarm(60);
		snprintf(path, sizeof(path), "%s/unbind", drv);
		if ((fd = open(path, O_WRONLY | O_CLOEXEC)) >= 0) {
			ok = write(fd, iface, strlen(iface)) == (ssize_t)strlen(iface);
			close(fd);
		}
		sleep(1);
		snprintf(path, sizeof(path), "%s/bind", drv);
		if ((fd = open(path, O_WRONLY | O_CLOEXEC)) >= 0) {
			ok = (write(fd, iface, strlen(iface)) == (ssize_t)strlen(iface)) && ok;
			close(fd);
		}
		_exit(ok ? 0 : 1);
	}
	stuck_proc.pid = pid;
	stuck_proc.cb = at_stuck_rebound;
	uloop_process_add(&stuck_proc);
}

static json_object *redial_due;		/* device id -> when first asked: after the radio job has let go of the modem */
#define REDIAL_TRY_MS 60000
static struct uloop_timeout redial_timer;

static void radio_redial_fired(struct uloop_timeout *t)
{
	json_object *due = redial_due;

	(void)t;
	redial_due = NULL;
	json_object_object_foreach(due, id, v) {
		json_object *rec = mm_registry_find(&registry, id);
		const char *result = NULL;
		char why[200];

		/* the attachment the change was made on, never a frozen modem: a retry must not take down a session that came
		 * back by itself or was frozen meanwhile (the r36 audit) */
		if (!rec || !json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id) ||
		    json_object_get_int64(json_object_object_get(rec, "generation")) != json_object_get_int64(json_object_object_get(v, "gen")))
			continue;
		snprintf(rec_source, sizeof(rec_source), "radio");
		if (rec_start(rec, MM_REC_SESSION, "session_stuck", false, &result, why, sizeof(why)) == REC_NOT) {
			long long first = json_object_get_int64(json_object_object_get(v, "first"));

			/* busy (another modem's recovery, this modem's AT reads after the change) is not a no: asked again for
			 * a minute (the owner's FM350 on r35, 2026-12-02: «4G only» lost its session, the one redial met a
			 * running recovery, the change was rolled back after 120 s without internet) */
			if (result && (!strcmp(result, "busy") || !strcmp(result, "retry")) && now_mono_ms() - first < REDIAL_TRY_MS) {
				if (!redial_due)
					redial_due = json_object_new_object();
				json_object_object_add(redial_due, id, json_object_get(v));
				uloop_timeout_set(&redial_timer, 3000);
			} else
				ULOG_INFO("radio %s: no redial after the change (%s: %s)\n", id, result ? result : "", why);
		}
		rec_source[0] = '\0';
	}
	json_object_put(due);
}

static struct uloop_timeout redial_timer = { .cb = radio_redial_fired };

static void radio_redial(json_object *rec)
{
	if (!redial_due)
		redial_due = json_object_new_object();
	{
		json_object *e = json_object_new_object();

		json_object_object_add(e, "first", json_object_new_int64(now_mono_ms()));
		json_object_object_add(e, "gen", json_object_new_int64(json_object_get_int64(json_object_object_get(rec, "generation"))));
		json_object_object_add(redial_due, jstr(rec, "device_id"), e);
	}
	uloop_timeout_set(&redial_timer, 2000);
}

void session_redial(json_object *rec)
{
	radio_redial(rec);
}

/*
 * A port that opens and says nothing is mended as a hung one is (the owner, 2026-11-27: «нам нужны универсальные подходы
 * к повторам попыток»): the FM350's AT port fell silent after ModemManager probed it beside the engine's dial, and every
 * job after it was «no answer to the command» for good - nothing counted that as a fault. Jobs on the engine's own port
 * with not one answer, AT_SILENT_JOBS in a row over AT_SILENT_MS, go to at_stuck_fix: the port's interface rebound (twice,
 * 5 min apart), then the modem's USB reset through the recovery and its caps. Any answer ends the count.
 */
#define AT_SILENT_JOBS 3
#ifndef AT_SILENT_MS
#define AT_SILENT_MS 60000
#endif
static json_object *at_silence;	/* device_id -> {generation, jobs, since} */

static void at_silence_note(struct at_job *j, json_object *r, const char *error)
{
	json_object *responses = NULL, *e;
	bool answered = false;
	long long now = now_mono_ms();
	int jobs;

	if (!j->node[0] || j->kind == AT_PROBE || j->killed)
		return;		/* QModem's or ModemManager's port, a probe of other ports, or a hang at_stuck handles */
	if (!at_silence)
		at_silence = json_object_new_object();
	if (json_object_object_get_ex(r, "responses", &responses) && json_object_is_type(responses, json_type_object)) {
		json_object_object_foreach(responses, cmd, raw) {
			(void)cmd;
			if (json_object_get_string(raw) && *json_object_get_string(raw))
				answered = true;
		}
	}
	/* the background heat read asks an optional command every few minutes: its silence is no fault of the port and
	 * must never end in the modem's USB reset */
	if (j->kind == AT_HEAT && !answered)
		return;
	if (answered || !error || !strstr(error, "no answer to ")) {
		json_object_object_del(at_silence, j->device_id);
		return;
	}
	e = json_object_object_get(at_silence, j->device_id);
	if (!e || json_object_get_int64(json_object_object_get(e, "generation")) != j->generation) {
		e = json_object_new_object();
		json_object_object_add(e, "generation", json_object_new_int64(j->generation));
		json_object_object_add(e, "since", json_object_new_int64(now));
		json_object_object_add(at_silence, j->device_id, e);
	}
	jobs = json_object_get_int(json_object_object_get(e, "jobs")) + 1;
	json_object_object_add(e, "jobs", json_object_new_int(jobs));
	if (jobs < AT_SILENT_JOBS || now - json_object_get_int64(json_object_object_get(e, "since")) < AT_SILENT_MS)
		return;
	json_object_object_del(at_silence, j->device_id);
	/* a connected modem carries its traffic all the same: its silent port is said, never a reason to reset it */
	{
		json_object *ss = sessions ? json_object_object_get(sessions, j->device_id) : NULL;

		if (jstr(ss, "state") && !strcmp(jstr(ss, "state"), "connected")) {
			ULOG_WARN("%s: the AT port %s gave no answer to %d jobs in a row; the session is up, so it is left as it is\n",
				  j->device_id, j->node, jobs);
			return;
		}
	}
	ULOG_WARN("%s: the AT port %s gave no answer to %d jobs in a row: mended as a stuck one\n", j->device_id, j->node, jobs);
	at_stuck_fix(j->device_id, j->node, j->generation);
}

/* whose SIM it is beyond its network code, for the APN pick (audit of r70: an MVNO's SIM got its host's APN) */
static void sim_carrier(const char *id, json_object *responses)
{
	json_object *sec = sim_secret ? json_object_object_get(sim_secret, id) : NULL;
	char spn[64], gid1[48];

	if (!sec)
		return;
	if (simid_spn_from_crsm(jstr(responses, SIM_CRSM_SPN), spn, sizeof(spn)))
		json_object_object_add(sec, "spn", json_object_new_string(spn));
	if (simid_gid1_from_crsm(jstr(responses, SIM_CRSM_GID1), gid1, sizeof(gid1)) ||
	    simid_gid1_from_crsm(jstr(responses, SIM_CRSM_GID1_4), gid1, sizeof(gid1)))
		json_object_object_add(sec, "gid1", json_object_new_string(gid1));
}

static void at_exited(struct uloop_process *p, int ret)
{
	struct at_job *j = container_of(p, struct at_job, proc);
	json_object *r, *responses = NULL, *rec, *o;
	const char *error = NULL;

	(void)ret;
	uloop_timeout_cancel(&j->kill);
	load_add_at_killed(j->killed);
	at_drain(j);
	at_close_out(j);
	r = j->buf ? json_tokener_parse(j->buf) : NULL;
	json_object_object_get_ex(r, "responses", &responses);
	/* a port that hung or failed settles a moment; a QModem job has no port of ours (no "" entry) */
	if (j->node[0] && (j->killed || jstr(r, "error")))
		json_object_object_add(cut_nodes, j->node, json_object_new_int64(now_mono_ms()));
	rec = mm_registry_find(&registry, j->device_id);
	if (j->killed)
		error = j->why;
	else if (!rec || json_object_get_int64(json_object_object_get(rec, "generation")) != j->generation)
		error = "the modem was re-attached; the answer is discarded";
	else if (!r)
		error = "the worker returned nothing";
	else if (jstr(r, "error") && !json_object_get_int(json_object_object_get(r, "complete")) && j->kind != AT_SMS)
		error = jstr(r, "error");

	at_silence_note(j, r, error);
	if (j->kind == AT_SMS) {
		sms_at_exited(j, r, error);
		json_object_put(r);
		return;
	}

	if (j->kind == AT_PROBE) {
		/* binary bytes are "not-at", nothing at all "silent": neither is an AT port */
		const char *verdict = j->killed && !strncmp(j->why, "lease", 5) ? "interrupted" :
			mm_at_probe_verdict(jstr(responses, "AT") ? jstr(responses, "AT") : "",
					    jstr(responses, "AT+CGMI") ? jstr(responses, "AT+CGMI") : "");
		json_object_object_add(j->results, j->node, json_object_new_string(verdict));
		at_release(j);
		json_object_put(r);
		if (at_probe_next(j))
			return;
		o = at_reply(j, NULL);
		json_object_object_del(o, "port");
		if (rec && json_object_get_int64(json_object_object_get(rec, "generation")) == j->generation) {
			json_object *entry = json_object_new_object();
			json_object_object_add(entry, "generation", json_object_new_int64(j->generation));
			json_object_object_add(entry, "results", json_object_get(j->results));
			json_object_object_add(probes, j->device_id, entry);
			ULOG_INFO("probe %s: %s\n", j->device_id, json_object_to_json_string(j->results));
		}
		json_object_object_add(o, "results", json_object_get(j->results));
		at_finish(j, o);
		return;
	}
	o = at_reply(j, error);
	if (j->kind == AT_RADIO) {
		bool qm = !j->node[0] && !jstr(j->results, "mm_index");
		json_object *b = NULL, *srv;

		/* stage 2: a change or its rollback; the reads after it refresh the reading */
		if (jstr(j->results, "op") && radio_txn_done(j, responses, error, o) && rec &&
		    jstr(j->results, "dialect") && !strcmp(jstr(j->results, "dialect"), "fibocom-mtk"))
			radio_redial(rec);
		if (!j->node[0] && jstr(j->results, "mm_index")) {
			mm_schedule(0);
		} else if (!error && qm)
			b = mm_radio_from_qmodem(json_object_object_get(responses, "get_network_prefer"),
						 json_object_object_get(responses, "get_lockband"));
		else if (!error)
			b = mm_radio_from_at(jstr(j->results, "dialect"), responses);
		if (b && rec) {
			/* a profile that takes its NR lock in another form (radio.nr_lock_off) offers the LTE one only */
			srv = served(rec);
			if (json_object_object_get(json_object_object_get(json_object_object_get(srv, "profile"), "radio"), "nr_lock_off"))
				mm_radio_no_nr_lock(b);
			json_object_put(srv);
		}
		if (b) {
			json_object *entry = json_object_new_object();

			json_object_object_add(entry, "generation", json_object_new_int64(j->generation));
			json_object_object_add(entry, "at", json_object_new_int64(now_mono_ms()));
			json_object_object_add(entry, "via", json_object_new_string(qm ? "qmodem" : "at"));
			json_object_object_add(entry, "radio", b);
			json_object_object_add(radio_cache, j->device_id, entry);
		} else if (!error && !jstr(j->results, "op")) {
			json_object_object_add(o, "error", json_object_new_string(qm ? "QModem's answers said nothing about the radio settings"
										      : "the modem's answers were not understood"));
		}
		if (rec) {
			srv = served(rec);
			json_object_object_add(o, "radio_settings", json_object_get(json_object_object_get(srv, "radio_settings")));
			json_object_put(srv);
		}
		ULOG_INFO("radio %s via %s: %s\n", j->device_id, jstr(j->results, "mm_index") ? "modemmanager" : qm ? "qmodem" : "at",
			  jstr(o, "error") ? jstr(o, "error") : jstr(j->results, "op") ? jstr(j->results, "op") : "read");
		json_object_put(r);
		at_finish(j, o);
		return;
	}
	if (j->kind == AT_SLOT) {
		simslot_at_exited(j, responses, error, o);
		json_object_put(r);
		at_finish(j, o);
		return;
	}
	if (j->kind == AT_ADDR) {
		sessaddr_at_exited(j, responses, error);
		json_object_put(r);
		at_finish(j, o);
		return;
	}
	if (j->kind == AT_DNS) {
		mbimdns_at_exited(j, responses, error);
		json_object_put(r);
		at_finish(j, o);
		return;
	}
	if (j->kind == AT_SIM) {
		/* the identifiers stay here: never in the reply, the log or the flash (the operator reads them on the page) */
		char imsi[24] = "", iccid[24] = "";
		bool qmodem = !j->node[0];
		bool direct = false;
		long long gen = rec ? json_object_get_int64(json_object_object_get(rec, "generation")) : -1;

		if (!error && qmodem && !jstr(j->results, "via")) {
			simid_from_qmodem(responses, imsi, sizeof(imsi), iccid, sizeof(iccid));
		} else if (!error && qmodem) {
			/* QModem's own send_at on its AT port: the same two commands as on the port */
			simid_imsi_from_cimi(sim_send_at_res(responses, "step0"), imsi, sizeof(imsi));
			simid_iccid_from_crsm(sim_send_at_res(responses, "step1"), iccid, sizeof(iccid));
		} else if (!error) {
			simid_imsi_from_cimi(jstr(responses, "AT+CIMI"), imsi, sizeof(imsi));
			simid_iccid_from_crsm(jstr(responses, SIM_CRSM), iccid, sizeof(iccid));
		}
		/* QModem answered its sim_info without an ICCID: its send_at on the port is asked at once, by the timer. A
		 * killed or failed read, and a fallback that gave nothing, wait (sim_fail): never a loop on QModem */
		direct = !error && !j->killed && qmodem && !jstr(j->results, "via") && !iccid[0];
		if (rec && gen == j->generation) {
			if (!error && !j->killed && (imsi[0] || iccid[0] || direct)) {
				sim_store(j->device_id, j->generation, qmodem && !jstr(j->results, "via") ? "qmodem" : "at", imsi, iccid, direct);
				if (!qmodem)
					sim_carrier(j->device_id, responses);
			} else {
				sim_fail(j->device_id, j->generation);
			}
		}
		/* two lines for one QModem read were taken for a doubled read (bench 2026-10-20): each names its step */
		ULOG_INFO("sim %s: identity %s%s\n", j->device_id,
			  !qmodem ? "read on the AT port" : jstr(j->results, "via") ? "read through QModem's send_at" :
			  "read through QModem's sim_info",
			  error || j->killed ? " (no answer)" : direct ? " (no ICCID in it; asking its send_at)" :
			  !imsi[0] && !iccid[0] ? " (nothing in the answer)" : "");
		json_object_put(r);
		at_finish(j, o);	/* puts the reply made above */
		if (direct)
			uloop_timeout_set(&sim_timer, 0);
		return;
	}
	if (j->kind == AT_CELLS || j->kind == AT_HEAT) {
		const char *cmd = mm_cells_command(jstr(j->results, "dialect"));
		/* through QModem's send_at (r96): its at_cfg.res holds the answer */
		const char *raw = !j->node[0] ? sim_send_at_res(responses, "step0") : cmd ? jstr(responses, cmd) : NULL;	/* no dialect: the heat alone */
		/* spec 26.1 step 2: a T77's ^CA_INFO? (its own command: a firmware without it answers ERROR to that alone) */
		const char *ca = j->node[0] ? jstr(responses, MM_T77_CA_COMMAND) : NULL;
		char *both = NULL;
		json_object *c, *heat = j->node[0] && !error ? mm_heat_from_at(jstr(responses, MM_SDX_TEMP_COMMAND),
									      jstr(responses, MM_SDX_THERM_COMMAND)) : NULL;

		if (!heat && j->node[0] && !error)
			heat = mm_heat_from_at(jstr(responses, MM_T77W676_TEMP_COMMAND), NULL);
		if (!heat && j->node[0] && !error)
			heat = mm_quectel_temp_from_at(jstr(responses, MM_EP06_TEMP_COMMAND));
		if (!heat && j->node[0] && !error && (heat = mm_fibocom_temp_from_at(jstr(responses, MM_FM350_THERMAL_COMMAND),
										     jstr(responses, MM_FM350_SOC_TEMP_COMMAND))))
			heat_steady_fm350(j->device_id, heat);

		if (raw && ca && asprintf(&both, "%s\n%s", raw, ca) < 0)
			both = NULL;
		if (raw && !strcmp(jstr(j->results, "dialect") ? jstr(j->results, "dialect") : "", "quectel-ep06")) {
			const char *serv = jstr(responses, MM_EP06_SERVING_COMMAND), *neigh = jstr(responses, MM_EP06_NEIGHBOUR_COMMAND);
			const char *rx = jstr(responses, MM_EP06_RX_COMMAND);
			char *mix = NULL;
			if (asprintf(&mix, "%s\n%s\n%s\n%s", raw, serv ? serv : "", neigh ? neigh : "", rx ? rx : "") >= 0) {
				free(both);
				both = mix;
			}
		}
		c = !error && cmd && raw ? mm_cells_from_at(jstr(j->results, "dialect"), both ? both : raw) : NULL;
		free(both);
		/* a cell answer that says the modem's heat itself (Sierra !GSTATUS?) */
		if (!heat && json_object_object_get(c, "heat"))
			heat = json_object_get(json_object_object_get(c, "heat"));
		/* the alerts (mgr_health.c), after every source of the heat, Sierra's !GSTATUS? included (r68 audit) */
		if (heat && json_object_object_get(heat, "modem_c")) {
			char lb[128];

			/* by its model when the operator gave no name: an SMS said «usb-serial:790cac97» (the bench, 2026-12-22) */
			health_modem_heat(j->device_id, daemon_modem_label(j->device_id, lb, sizeof(lb)),
					  json_object_get_double(json_object_object_get(heat, "modem_c")));
		} else if (j->kind == AT_HEAT) {	/* one cut short for a job that matters more says nothing */
			if (j->killed)
				health_modem_cut(j->device_id);
			else
				health_modem_no_heat(j->device_id);
		}
		if (j->kind == AT_HEAT) {	/* the heat alone was asked: the cells kept for the page stay as they are */
			json_object_put(c);
			json_object_put(heat);
			json_object_put(r);
			at_finish(j, o);
			return;
		}

		/* the answer itself is never kept or logged: SDX/X20 print the TMSI and the IP address in it */
		if (c) {
			json_object *entry = json_object_new_object();

			json_object_object_add(entry, "generation", json_object_new_int64(j->generation));
			json_object_object_add(entry, "at", json_object_new_int64(now_mono_ms()));
			json_object_object_add(entry, "cells", json_object_get(json_object_object_get(c, "cells")));
			if (heat)
				json_object_object_add(entry, "heat", json_object_get(heat));
			json_object_object_add(cells_cache, j->device_id, entry);
			json_object_object_add(o, "cells", json_object_get(json_object_object_get(c, "cells")));
			json_object_put(c);
		} else if (!error) {
			json_object_object_add(o, "cells", json_object_new_array());	/* not on a cell now */
			json_object_object_del(cells_cache, j->device_id);
		}
		if (heat)
			json_object_object_add(o, "heat", heat);
		json_object_object_add(o, "source", json_object_new_string("at"));
		json_object_put(r);
		at_finish(j, o);
		return;
	}
	if (j->kind == AT_DIAL || j->kind == AT_HANGUP) {
		json_object *x = j->results;
		char err[256] = "";

		json_object_object_add(o, "action", json_object_new_string(j->kind == AT_DIAL ? "dial" : "hangup"));
		if (j->kind == AT_DIAL && jstr(x, "flow")) {
			json_object *res = error ? NULL : mm_dial_flow_result(json_object_object_get(x, "recipe"), r, err, sizeof(err));

			if (json_object_object_get(r, "steps"))
				json_object_object_add(o, "steps", json_object_get(json_object_object_get(r, "steps")));
			if (res) {
				json_object_object_foreach(res, k, v)
					json_object_object_add(o, k, json_object_get(v));
				if (jstr(res, "plmn")) {
					if (!dial_plmn)
						dial_plmn = json_object_new_object();
					json_object_object_add(dial_plmn, j->device_id, json_object_new_string(jstr(res, "plmn")));
				}
				json_object_put(res);
			} else if (!error) {
				json_object_object_add(o, "error", json_object_new_string(err));
			}
		} else if (!error && j->kind == AT_DIAL) {
			json_object *res = mm_dial_result(json_object_object_get(x, "recipe"), responses, jstr(x, "apn"), jstr(x, "pdp"),
							  err, sizeof(err));
			if (res) {
				json_object_object_foreach(res, k, v)
					json_object_object_add(o, k, json_object_get(v));
				json_object_put(res);
			} else {
				json_object_object_add(o, "error", json_object_new_string(err));
			}
		} else if (!error) {
			/* teardown: every command answered OK */
			json_object_object_foreach(responses, cmd, raw) {
				json_object *p = mm_at_parse(cmd, json_object_get_string(raw));
				if (!json_object_get_boolean(json_object_object_get(p, "ok")) && !err[0])
					snprintf(err, sizeof(err), "%s: %s", cmd, jstr(p, "final") ? jstr(p, "final") : "no final result");
				json_object_put(p);
			}
			if (err[0])
				json_object_object_add(o, "error", json_object_new_string(err));
		}
		json_object_object_add(o, "result", json_object_new_string(json_object_object_get(o, "error") ? "failed" :
									   j->kind == AT_DIAL ? "connected" : "released"));
		json_object_object_add(o, "recipe_status", json_object_get(json_object_object_get(json_object_object_get(x, "recipe"), "status")));
		if (j->kind == AT_DIAL) {
			/* the page shows how the last dial went (the owner, 2026-10-17): the steps and the outcome, no address */
			static const char *const keep[] = { "result", "steps", "pdp", "reused", "error", NULL };
			json_object *last = json_object_new_object();
			int i;

			json_object_object_add(last, "t", json_object_new_int64((long long)time(NULL)));
			for (i = 0; keep[i]; i++)
				if (json_object_object_get(o, keep[i]))
					json_object_object_add(last, keep[i], json_object_get(json_object_object_get(o, keep[i])));
			if (!dial_last)
				dial_last = json_object_new_object();
			json_object_object_add(dial_last, j->device_id, last);
		}
		ULOG_INFO("%s %s: %s%s%s\n", j->kind == AT_DIAL ? "dial" : "hangup", j->device_id, jstr(o, "result"),
			  jstr(o, "error") ? ": " : "", jstr(o, "error") ? jstr(o, "error") : "");
		broadcast(j->kind == AT_DIAL ? "medvemodem.dial" : "medvemodem.hangup", o);
		json_object_put(r);
		at_finish(j, o);
		return;
	}
	if (!error && j->kind == AT_CONSOLE) {
		const char *cmd = json_object_get_string(json_object_array_get_idx(j->cmds, 0));
		json_object *parsed = mm_at_parse(cmd, jstr(responses, cmd) ? jstr(responses, cmd) : "");

		json_object_object_add(o, "command", json_object_new_string(cmd));
		json_object_object_foreach(parsed, k, v)
			json_object_object_add(o, k, json_object_get(v));
		json_object_put(parsed);
		at_hist_add(j->device_id, cmd, o);
	} else if (j->kind == AT_CONSOLE && rec) {
		/* a late answer of a modem gone from the registry feeds no history (HANDOFF 200 item 17) */
		at_hist_add(j->device_id, json_object_get_string(json_object_array_get_idx(j->cmds, 0)), o);
	} else if (!error) {
		bool via_q = jstr(j->results, "qmodem_section") != NULL;
		json_object *m = metrics_clean(via_q ? mm_qmodem_metrics(responses) : mm_at_metrics(responses)), *entry = json_object_new_object();
		int complete = json_object_get_int(json_object_object_get(r, "complete"));
		const char *ca_raw = via_q ? sim_send_at_res(responses, "step2") : jstr(responses, FIBOCOM_CA);
		json_object *ca = ca_raw ? mm_fibocom_ca(ca_raw) : NULL;

		if (via_q)
			fibocom_operator_from_at(m, sim_send_at_res(responses, "step1"));

		if (ca)	/* the shape of ModemManager's QMI carriers: the pages read both alike */
			json_object_object_add(m, "ca", ca);
		/* the FM350 on the engine's AT: the SINR from its serving cells (the owner, 2026-11-06: «sinr FM350 не умеет
		 * отдавать?» — CESQ has none); NR's levels too where the 3GPP commands gave none */
		/* r32: any dialect's serving-cell command the same way (its dialect said by the job) */
		const char *ccd = !via_q && jstr(responses, FIBOCOM_CC) ? "fibocom-mtk" :
				  !via_q && jstr(j->results, "dialect") && mm_cells_command(jstr(j->results, "dialect")) &&
				  jstr(responses, mm_cells_command(jstr(j->results, "dialect"))) ? jstr(j->results, "dialect") : NULL;

		bool cells_said = false, offered = false;

		if (ccd) {
			json_object *cc = mm_cells_from_at(ccd, jstr(responses, mm_cells_command(ccd)));
			json_object *cl = json_object_object_get(cc, "cells");
			bool serving = false, nr_serving = false;

			for (size_t k = 0; cl && k < json_object_array_length(cl); k++) {
				json_object *c = json_object_array_get_idx(cl, k), *v;
				bool nr = jstr(c, "type") && !strcmp(jstr(c, "type"), "5gnr");
				json_object *to = m;

				if (!json_object_get_boolean(json_object_object_get(c, "serving")))
					continue;
				serving = true;
				nr_serving |= nr;
				if (nr) {
					if (!(to = json_object_object_get(m, "nr"))) {
						to = json_object_new_object();
						json_object_object_add(m, "nr", to);
					}
					if ((v = json_object_object_get(c, "rsrp")) && !json_object_object_get(to, "rsrp_dbm"))
						json_object_object_add(to, "rsrp_dbm", json_object_new_int((int)json_object_get_double(v)));
					if ((v = json_object_object_get(c, "rsrq")) && !json_object_object_get(to, "rsrq_db"))
						json_object_object_add(to, "rsrq_db", json_object_new_double(json_object_get_double(v)));
				} else {
					/* the network's code a +COPS with only names did not give («MegaFon MegaFon», the T77W968) */
					if (jstr(c, "plmn") && !json_object_object_get(m, "operator_code"))
						json_object_object_add(m, "operator_code", json_object_new_string(jstr(c, "plmn")));
					/* LTE: the RSRP and RSRQ a CESQ without them did not give (the T77W968) */
					if ((v = json_object_object_get(c, "rsrp")) && !json_object_object_get(to, "rsrp_dbm"))
						json_object_object_add(to, "rsrp_dbm", json_object_new_int((int)json_object_get_double(v)));
					if ((v = json_object_object_get(c, "rsrq")) && !json_object_object_get(to, "rsrq_db"))
						json_object_object_add(to, "rsrq_db", json_object_new_double(json_object_get_double(v)));
				}
				if ((v = json_object_object_get(c, "sinr")) && !json_object_object_get(to, "sinr_db"))
					json_object_object_add(to, "sinr_db", json_object_new_double(json_object_get_double(v)));
			}
			/* +COPS act 13 says «LTE with 5G NSA», yet an FM350 in LTE only says it of an anchor cell that offers 5G (the
			 * owner's bench, 2026-12-21: +COPS ...,13 with +GTACT: 2 and every +GTCCINFO cell LTE): the serving cells
			 * the modem listed are the truth, and without an NR one it is LTE */
			if (serving)
				cells_said = true;
			offered = serving && !nr_serving && mm_cells_list_nr(ccd);
			json_object_put(cc);
		}
		/* no answer about the cells this once: what the last one said stands, or «5G» would blink (an outside audit) */
		if (!cells_said && !via_q) {
			json_object *last = json_object_object_get(metrics_cache, j->device_id);

			offered = json_object_get_int64(json_object_object_get(last, "generation")) == j->generation &&
				  json_object_get_boolean(json_object_object_get(json_object_object_get(last, "metrics"), "nr_offered"));
		}
		if (offered && jstr(m, "access_technology") && !strcmp(jstr(m, "access_technology"), "nr-nsa")) {
			json_object_object_add(m, "access_technology", json_object_new_string("lte"));
			json_object_object_add(m, "nr_offered", json_object_new_boolean(true));	/* the page says so */
		}

		json_object_object_add(o, "source", json_object_new_string(via_q ? "qmodem" : "at"));
		json_object_object_add(o, "age_ms", json_object_new_int(0));
		if (complete < (int)json_object_array_length(j->cmds))
			json_object_object_add(o, "partial", json_object_new_boolean(true));
		json_object_object_add(o, "metrics", json_object_get(m));
		json_object_object_add(entry, "generation", json_object_new_int64(j->generation));
		json_object_object_add(entry, "at", json_object_new_int64(now_mono_ms()));
		json_object_object_add(entry, "port", json_object_new_string(via_q ? "qmodem" : j->node));
		json_object_object_add(entry, "metrics", m);
		json_object_object_add(metrics_cache, j->device_id, entry);
		signal_sample_reading(j->device_id, m, (long long)time(NULL));	/* the history of a modem not ModemManager's */
	}
	json_object_put(r);
	at_finish(j, o);
}

static bool at_probe_next(struct at_job *j)
{
	while (json_object_array_length(j->queue)) {
		char detail[160];
		const char *why;

		snprintf(j->node, sizeof(j->node), "%s", json_object_get_string(json_object_array_get_idx(j->queue, 0)));
		json_object_array_del_idx(j->queue, 0, 1);
		why = at_lease(j, detail, sizeof(detail));
		if (why) {
			char msg[256];
			snprintf(msg, sizeof(msg), "skipped: %s%s%s", why, detail[0] ? ", " : "", detail);
			json_object_object_add(j->results, j->node, json_object_new_string(msg));
			continue;
		}
		if (at_spawn(j))
			return true;
		at_release(j);
		json_object_object_add(j->results, j->node, json_object_new_string("skipped: cannot start a worker"));
	}
	return false;
}

void at_lease_ended(const char *lease_id, const char *reason)
{
	int i;

	for (i = 0; lease_id && i < MM_AT_JOBS; i++) {
		struct at_job *j = &at_jobs[i];
		if (j->active && j->lease_id[0] && !strcmp(j->lease_id, lease_id)) {
			j->lease_id[0] = '\0';	/* already gone from the lease list */
			if (j->proc.pid > 0) {
				j->killed = true;
				snprintf(j->why, sizeof(j->why), "lease ended: %s", reason);
				kill(-j->proc.pid, at_kill_signal());
				/* a worker the kill does not end is stuck in the kernel: let go after the grace (at_kill_fired) */
				uloop_timeout_set(&j->kill, AT_STUCK_GRACE_MS);
				/* the job that took the lease spawns before this one is reaped: it settles now, not after (audit
				 * 2026-10-21: the late answer of the cut command came into the next job's first read) */
				if (j->node[0])
					json_object_object_add(cut_nodes, j->node, json_object_new_int64(now_mono_ms()));
			}
		}
	}
}

struct at_job *at_slot(const char *device_id, enum at_kind kind, bool *same)
{
	struct at_job *free_slot = NULL;
	int i;

	*same = false;
	for (i = 0; i < MM_AT_JOBS; i++) {
		if (at_jobs[i].active && !strcmp(at_jobs[i].device_id, device_id) && at_jobs[i].kind == kind)
			*same = true;
		if (!at_jobs[i].active && !free_slot)
			free_slot = &at_jobs[i];
	}
	return *same ? NULL : free_slot;
}

bool at_running(const char *device_id, enum at_kind kind)
{
	int i;

	for (i = 0; i < MM_AT_JOBS; i++)
		if (at_jobs[i].active && !strcmp(at_jobs[i].device_id, device_id) && at_jobs[i].kind == kind)
			return true;
	return false;
}

int at_refuse(struct ubus_context *ctx, struct ubus_request_data *req, const char *id, const char *why,
		     const char *hazard)
{
	json_object *o = json_object_new_object();
	int rc;

	json_object_object_add(o, "device_id", json_object_new_string(id));
	json_object_object_add(o, "refused", json_object_new_string(why));
	if (hazard)
		json_object_object_add(o, "hazard", json_object_new_string(hazard));
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/* The device's AT node usable by the engine, or NULL with why. */
const char *engine_at_port(json_object *srv, const char **why)
{
	json_object *roles = json_object_object_get(srv, "port_roles"), *at = json_object_object_get(roles, "at");
	const char *owner = jstr(json_object_object_get(srv, "owner"), "at");

	*why = NULL;
	if (frozen(jstr(srv, "device_id"))) {
		*why = "the modem is frozen by the operator";
		return NULL;
	}
	if (owner && !strcmp(owner, "qmodem")) {
		*why = "QModem owns this modem's AT ports; use `ubus call qmodem send_at`";
		return NULL;
	}
	if (owner && !strcmp(owner, "modemmanager")) {
		*why = "the AT port belongs to ModemManager (spec 11.6); use mmcli for this modem";
		return NULL;
	}
	if (!jstr(at, "node")) {
		*why = "no AT port is known for this modem; `medvemodem probe <id>` looks for one";
		return NULL;
	}
	return jstr(at, "node");
}


int at_begin(struct ubus_context *ctx, struct ubus_request_data *req, json_object *rec, enum at_kind kind,
		    const char *node, json_object *cmds, json_object *queue, int timeout_ms, json_object *extra)
{
	const char *id = jstr(rec, "device_id"), *why = NULL;
	json_object *o = NULL;
	char detail[160] = "";
	bool same, started;
	struct at_job *j = at_slot(id, kind, &same);
	int rc;

	/* a recovery done with its steps waits for the session to come back, and the engine's own dial brings it: refused,
	 * the wait ran out every time and the dial passed the moment it gave up (the owner's FM350, 2026-12-14: «Перезапустить
	 * соединение» brought mm4 down and up, netifd's dial was refused for 2 min, connected at once after) */
	if (rec_busy(id) && !(kind == AT_DIAL && rec_awaits_session(id))) {
		json_object_put(cmds);
		json_object_put(queue);
		json_object_put(extra);
		return ctx ? at_refuse(ctx, req, id, "a recovery is running on this modem", NULL) : UBUS_STATUS_UNKNOWN_ERROR;
	}
	/* «Заморозить»: a job without a port of ours (ModemManager's, QModem's) leases nothing, so the lease's check of the
	 * freeze was never reached: band and mode writes and their automatic rollback went to a frozen modem (an external
	 * audit of r18) */
	if (frozen(id)) {
		json_object_put(cmds);
		json_object_put(queue);
		json_object_put(extra);
		return ctx ? at_refuse(ctx, req, id, "the modem is frozen by the operator", NULL) : UBUS_STATUS_UNKNOWN_ERROR;
	}
	if ((kind == AT_METRICS || kind == AT_CELLS || kind == AT_SIM || kind == AT_HEAT) && native_redo_waits(id)) {
		/* r58's bench build: back to back on a port that did not answer yet, the reads kept «an AT job is running» for
		 * the whole minute a replaced netdev's session waits to be brought up, and the watch took it two minutes later */
		json_object_put(cmds);
		json_object_put(queue);
		json_object_put(extra);
		return ctx ? at_refuse(ctx, req, id, "the session is being brought up again; the readings wait for it", NULL) :
			     UBUS_STATUS_UNKNOWN_ERROR;
	}
	if ((kind == AT_METRICS || kind == AT_CELLS || kind == AT_SIM || kind == AT_HEAT) && ussd_running(id)) {
		/* bench 2026-10-16 (T99): readings beside a USSD request; they wait until it ends */
		json_object_put(cmds);
		json_object_put(queue);
		json_object_put(extra);
		return ctx ? at_refuse(ctx, req, id, "a USSD request is running on this modem; the readings wait for it", NULL) :
			     UBUS_STATUS_UNKNOWN_ERROR;
	}
	/* r33, the profile's radio.at_fragile (another modem manager's handling of the DW5821e family; the owner's T77 left USB when
	 * the page read its radio over AT while its QMI was setting the session up, 2026-11-30): the engine's own reads go one
	 * at a time, and none while the session is being set up; the operator's console, a radio write (mgr_radio's job, with
	 * its «op») and a dial are not held. Not «only once connected»: a modem with no SIM or a wrong APN never connects, and
	 * its SIM, its levels and the watch after a SIM change were never read (the external audit of r33, #4) */
	if (kind != AT_CONSOLE && kind != AT_DIAL && kind != AT_HANGUP) {
		json_object *srv = served(rec);
		bool fragile = json_object_object_get(json_object_object_get(json_object_object_get(srv, "profile"), "radio"), "at_fragile") != NULL;
		const char *fw = NULL;

		json_object_put(srv);
		for (int k = 0; fragile && !fw && k < MM_AT_JOBS; k++)
			if (at_jobs[k].active && !strcmp(at_jobs[k].device_id, id))
				fw = "this modem takes one AT job at a time (its AT is fragile)";
		if (fragile && !fw && (kind == AT_METRICS || kind == AT_CELLS || kind == AT_HEAT || kind == AT_SIM || (kind == AT_RADIO && !jstr(extra, "op")))) {
			const char *st = jstr(sessions ? json_object_object_get(sessions, id) : NULL, "state");

			if (st && (!strcmp(st, "connecting") || !strcmp(st, "configuring")))
				fw = "this modem's AT is fragile: it is read once its connection is set up";
			/* nor while ModemManager probes it (the owner's DW5821e in MBIM, 2026-12-09: the engine read its SIM and
			 * radio over AT through MM's probe, the AT answered late, MM never exported the modem and the module left
			 * USB 2 min into a probe); the wait is the probe the engine watches for a modem MM should hold and does
			 * not yet (5 min at most, mm_absent's «probing»), the reads come once it lets go or gives up */
			else if (!strcmp(mm_backend, "available") &&
				 json_object_get_boolean(json_object_object_get(mm_absent ? json_object_object_get(mm_absent, id) : NULL, "probing")))
				fw = "this modem's AT is fragile: it is read once ModemManager has probed it";
		}
		if (fw) {
			json_object_put(cmds);
			json_object_put(queue);
			json_object_put(extra);
			return ctx ? at_refuse(ctx, req, id, fw, NULL) : UBUS_STATUS_UNKNOWN_ERROR;
		}
	}
	if (!j) {
		json_object_put(cmds);
		json_object_put(queue);
		json_object_put(extra);
		return ctx ? at_refuse(ctx, req, id, same ? "the same kind of AT job is already running for this modem"
							  : "too many AT jobs are running", NULL) : UBUS_STATUS_UNKNOWN_ERROR;
	}
	memset(j, 0, sizeof(*j));
	j->out.fd = -1;
	j->active = true;
	j->kind = kind;
	j->started = now_mono_ms();
	j->timeout_ms = timeout_ms;
	j->cmds = cmds;
	j->queue = queue;
	j->results = extra ? extra : json_object_new_object();
	j->generation = json_object_get_int64(json_object_object_get(rec, "generation"));
	snprintf(j->device_id, sizeof(j->device_id), "%s", id);
	if (kind == AT_PROBE) {
		started = at_probe_next(j);
		if (!started) {
			/* nothing left to probe: answer with what was skipped, if anything */
			o = at_reply(j, NULL);
			json_object_object_add(o, "results", json_object_get(j->results));
		}
	} else {
		/* a QModem job (no node) asks QModem, not a port: nothing to lease */
		snprintf(j->node, sizeof(j->node), "%s", node ? node : "");
		why = node ? at_lease(j, detail, sizeof(detail)) : NULL;
		started = !why && at_spawn(j);
		if (!started) {
			char msg[256];
			snprintf(msg, sizeof(msg), "%s%s%s", why ? why : "cannot start a worker", detail[0] ? ": " : "", detail);
			o = at_reply(j, NULL);
			json_object_object_add(o, "refused", json_object_new_string(msg));
		}
	}
	if (!started) {
		/* a job the engine started itself (no caller) says so in its result */
		rc = ctx ? reply_json(ctx, req, NULL, o) : UBUS_STATUS_UNKNOWN_ERROR;
		at_finish(j, o);
		return rc;
	}
	if (!ctx)
		return UBUS_STATUS_OK;
	j->ctx = ctx;
	ubus_defer_request(ctx, req, &j->req);
	j->deferred = true;
	return UBUS_STATUS_OK;
}

enum { AT_ID, AT_COMMAND, AT_TIMEOUT, __AT_MAX };
const struct blobmsg_policy at_policy[3] = {
	[AT_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[AT_COMMAND] = { .name = "command", .type = BLOBMSG_TYPE_STRING },
	[AT_TIMEOUT] = { .name = "timeout_ms", .type = BLOBMSG_TYPE_INT32 },
};

json_object *present_record(struct blob_attr *idattr)
{
	json_object *rec = idattr ? mm_registry_find(&registry, blobmsg_get_string(idattr)) : NULL;

	return rec && json_object_get_boolean(json_object_object_get(rec, "present")) ? rec : NULL;
}

int m_at_command(struct ubus_context *ctx, struct ubus_object *obj,
			struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__AT_MAX];
	json_object *rec, *srv, *cmds;
	const char *cmd, *refusal, *node, *why;
	int timeout = MM_AT_CONSOLE_MS, rc;

	(void)obj; (void)method;
	blobmsg_parse(at_policy, __AT_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[AT_ID] || !tb[AT_COMMAND])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = present_record(tb[AT_ID])))
		return mm_registry_find(&registry, blobmsg_get_string(tb[AT_ID])) ?
			at_refuse(ctx, req, blobmsg_get_string(tb[AT_ID]), "device not present", NULL) : UBUS_STATUS_NOT_FOUND;
	cmd = blobmsg_get_string(tb[AT_COMMAND]);
	if ((refusal = mm_at_device_refusal(cmd, jstr(rec, "vidpid")))) {
		ULOG_WARN("AT console refused for %s: %s (%s)\n", jstr(rec, "device_id"), refusal, mm_at_hazard(cmd));
		{
			json_object *h = json_object_new_object();

			json_object_object_add(h, "refused", json_object_new_string(refusal));
			at_hist_add(jstr(rec, "device_id"), cmd, h);
			json_object_put(h);
		}
		return at_refuse(ctx, req, jstr(rec, "device_id"), refusal, mm_at_hazard(cmd));
	}
	if (tb[AT_TIMEOUT])
		timeout = (int)blobmsg_get_u32(tb[AT_TIMEOUT]);
	if (timeout < 200)
		timeout = 200;
	if (timeout > 30000)
		timeout = 30000;
	srv = served(rec);
	node = engine_at_port(srv, &why);
	if (!node) {
		rc = at_refuse(ctx, req, jstr(rec, "device_id"), why, NULL);
		json_object_put(srv);
		return rc;
	}
	cmds = json_object_new_array();
	json_object_array_add(cmds, json_object_new_string(cmd));
	rc = at_begin(ctx, req, rec, AT_CONSOLE, node, cmds, NULL, timeout, NULL);
	json_object_put(srv);
	return rc;
}


enum { MT_ID, MT_AGE, MT_KEPT, __MT_MAX };
const struct blobmsg_policy metrics_policy[3] = {
	[MT_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[MT_AGE] = { .name = "max_age_ms", .type = BLOBMSG_TYPE_INT32 },
	/* kept: the last reading only, whatever its age; nothing is asked of the modem's ports (the report without --at,
	 * the owner 2026-10-21 and 2026-11-04) */
	[MT_KEPT] = { .name = "kept", .type = BLOBMSG_TYPE_BOOL },
};

/* metrics ModemManager already has: no AT traffic beside it */
json_object *metrics_clean(json_object *m)
{
	json_object_iter it;
	char *drop[64];
	int n = 0, i;

	if (!json_object_is_type(m, json_type_object))
		return m;
	json_object_object_foreachC(m, it) {
		if (!it.val) {
			if (n < 64)
				drop[n++] = it.key;
		} else if (json_object_is_type(it.val, json_type_object)) {
			metrics_clean(it.val);
		}
	}
	for (i = 0; i < n; i++)
		json_object_object_del(m, drop[i]);
	return m;
}

static json_object *mm_metrics(json_object *mm)
{
	json_object *m = json_object_new_object();
	static const char *const keys[][2] = {
		{ "signal_quality", "signal_quality_percent" }, { "access_tech", "access_technology" },
		{ "operator", "operator" }, { "registration", "registration" }, { "state", "state" },
		{ "manufacturer", "manufacturer" }, { "model", "model" }, { "revision", "firmware" },
	};
	json_object *sig = json_object_object_get(mm, "signal");
	json_object *carrier = json_object_object_get(sig, "lte") ? json_object_object_get(sig, "lte") : json_object_object_get(sig, "5g");
	size_t i;

	for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		json_object *v = json_object_object_get(mm, keys[i][0]);
		if (v)
			json_object_object_add(m, keys[i][1], json_object_get(v));
	}
	/* the primary carrier (LTE, the anchor of NSA; else NR) in the AT metrics' names */
	if (json_object_object_get(carrier, "rsrp"))
		json_object_object_add(m, "rsrp_dbm", json_object_get(json_object_object_get(carrier, "rsrp")));
	if (json_object_object_get(carrier, "rsrq"))
		json_object_object_add(m, "rsrq_db", json_object_get(json_object_object_get(carrier, "rsrq")));
	if (json_object_object_get(carrier, "snr"))
		json_object_object_add(m, "sinr_db", json_object_get(json_object_object_get(carrier, "snr")));
	if (sig)
		json_object_object_add(m, "signal", json_object_get(sig));
	return m;
}

/*
 * A reading of the levels over QModem's tool or the engine's own AT port: for the page (ctx) or, with no caller, for
 * the history (signal_history_read). srv stays the caller's.
 */
static int metrics_refuse(struct ubus_context *ctx, struct ubus_request_data *req, const char *id, const char *why)
{
	return ctx ? at_refuse(ctx, req, id, why, NULL) : UBUS_STATUS_NOT_SUPPORTED;
}

static int metrics_launch(struct ubus_context *ctx, struct ubus_request_data *req, json_object *rec, json_object *srv)
{
	const char *id = jstr(rec, "device_id"), *node, *why;
	json_object *cmds, *x = NULL;
	int i, rc;

	/* QModem holds the modem's AT ports: its own cell_info answers (the owner, 2026-10-19: the FM350 under QModem) */
	if (!strcmp(jstr(json_object_object_get(srv, "owner"), "control") ? jstr(json_object_object_get(srv, "owner"), "control") : "", "qmodem")) {
		const char *sec = qmodem_section_of(rec);
		json_object *x;

		if (!sec || !qmodem_installed())
			rc = metrics_refuse(ctx, req, id, "QModem drives this modem but has no section for it");
		else if (qmodem_foreign_port(rec, sec))
			rc = metrics_refuse(ctx, req, id, "QModem's section names an AT port that is not this modem's; nothing is sent");
		else {
			const char *port = jstr(qmodem_section_obj(sec), "at_port");
			char ca[320];

			cmds = json_object_new_array();
			json_object_array_add(cmds, json_object_new_string("cell_info"));
			/* Fibocom MTK: QModem's own send_at serializes on the port lock.
			 * First get a printable carrier name (+GTCURCAR), then LTE CA.
			 * Never open the tty beside tom_modem. */
			if (port && fibocom_mtk(srv)) {
				if (snprintf(ca, sizeof(ca), "send_at\x1f{\"at\":\"%s\",\"port\":\"%s\"}", FIBOCOM_OPERATOR, port) < (int)sizeof(ca))
					json_object_array_add(cmds, json_object_new_string(ca));
				if (snprintf(ca, sizeof(ca), "send_at\x1f{\"at\":\"%s\",\"port\":\"%s\"}", FIBOCOM_CA, port) < (int)sizeof(ca))
					json_object_array_add(cmds, json_object_new_string(ca));
			}
			x = json_object_new_object();
			json_object_object_add(x, "qmodem_section", json_object_new_string(sec));
			rc = at_begin(ctx, req, rec, AT_METRICS, NULL, cmds, NULL, MM_QMODEM_CTRL_MS, x);
		}
		return rc;
	}
	node = engine_at_port(srv, &why);
	if (!node)
		return metrics_refuse(ctx, req, id, why);
	cmds = json_object_new_array();
	/* the identity queries (AT+CGMI, +CGMM, +CGMR) last: a job stops at the first command with no answer, and the owner's
	 * DW5821e-eSIM (GCF firmware) answers none of them: the serving cell's AT^DEBUG? after them was never sent and the
	 * card said «Сигнал: нет данных» (2026-11-30) */
	for (i = 0; mm_at_metrics_commands[i]; i++)
		if (strncasecmp(mm_at_metrics_commands[i], "AT+CGM", 6))
			json_object_array_add(cmds, json_object_new_string(mm_at_metrics_commands[i]));
	if (fibocom_mtk(srv)) {	/* the FM350's carriers and cells, last: an older firmware that refuses one costs no other */
		json_object_array_add(cmds, json_object_new_string(FIBOCOM_CA));
		json_object_array_add(cmds, json_object_new_string(FIBOCOM_CC));
	} else {
		/* a modem under the engine whose dialect has a serving-cell command (the owner's T77W968 in QMI native,
		 * 2026-11-30: «Сигнал: нет данных» while the internet worked; «не только для T77, но и T99 и прочих»): its CESQ
		 * may give no RSRP; the serving cell's levels and network code from its own command, last, as the FM350's */
		const char *d = jstr(json_object_object_get(srv, "radio_settings"), "dialect");

		if (d && mm_cells_command(d)) {
			json_object_array_add(cmds, json_object_new_string(mm_cells_command(d)));
			x = json_object_new_object();
			json_object_object_add(x, "dialect", json_object_new_string(d));
		}
	}
	for (i = 0; mm_at_metrics_commands[i]; i++)
		if (!strncasecmp(mm_at_metrics_commands[i], "AT+CGM", 6))
			json_object_array_add(cmds, json_object_new_string(mm_at_metrics_commands[i]));
	return at_begin(ctx, req, rec, AT_METRICS, node, cmds, NULL, MM_AT_METRICS_MS, x);
}

/*
 * The history of a modem neither ModemManager nor its own web reads (the FM350 under QModem or the engine's AT): one
 * reading a minute with no page open (the owner, 2026-11-06: «график приема почему-то с прерываниями» — it filled only
 * while a page asked). Not a frozen modem, not beside a recovery or a USSD (at_begin refuses those), not when a reading
 * younger than 45 s is kept.
 */
void signal_history_read(void)
{
	if (!registry.devices)
		return;
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *srv, *cached = json_object_object_get(metrics_cache, id);
		const char *ctl, *atown;

		if (!json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id))
			continue;
		if (cached && json_object_get_int64(json_object_object_get(cached, "generation")) == json_object_get_int64(json_object_object_get(rec, "generation")) &&
		    now_mono_ms() - json_object_get_int64(json_object_object_get(cached, "at")) < 45000)
			continue;
		srv = served(rec);
		ctl = jstr(json_object_object_get(srv, "owner"), "control");
		atown = jstr(json_object_object_get(srv, "owner"), "at");
		/* QModem's tool, or an AT port that is the engine's own; ModemManager's and a web modem's have their timers */
		if (ctl && strcmp(ctl, "modemmanager") && strcmp(ctl, "hilink") &&
		    (!strcmp(ctl, "qmodem") || (atown && !strcmp(atown, "medvemodem"))))
			metrics_launch(NULL, NULL, rec, srv);
		json_object_put(srv);
	}
}

int m_metrics(struct ubus_context *ctx, struct ubus_object *obj,
		     struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__MT_MAX];
	json_object *rec, *srv, *mm, *cached, *o;
	const char *id;
	long long max_age = MM_METRICS_MAX_AGE_MS;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(metrics_policy, __MT_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[MT_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = present_record(tb[MT_ID])))
		return mm_registry_find(&registry, blobmsg_get_string(tb[MT_ID])) ?
			at_refuse(ctx, req, blobmsg_get_string(tb[MT_ID]), "device not present", NULL) : UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	/* a frozen modem is read by no one: not its AT port, not QModem's tool, not its own web page */
	if (frozen(id))
		return at_refuse(ctx, req, id, "the modem is frozen by the operator", NULL);
	if (tb[MT_AGE])
		max_age = (int)blobmsg_get_u32(tb[MT_AGE]);
	mm_maybe_refresh();
	srv = served(rec);
	mm = json_object_object_get(srv, "modemmanager");
	if (mm && !strcmp(jstr(json_object_object_get(srv, "owner"), "control") ? jstr(json_object_object_get(srv, "owner"), "control") : "", "modemmanager")) {
		o = json_object_new_object();
		json_object_object_add(o, "device_id", json_object_new_string(id));
		json_object_object_add(o, "source", json_object_new_string("modemmanager"));
		json_object_object_add(o, "age_ms", mm_last_done < 0 ? NULL : json_object_new_int64(now_mono_ms() - mm_last_done));
		json_object_object_add(o, "metrics", metrics_clean(mm_metrics(mm)));
		rc = reply_json(ctx, req, NULL, o);
		json_object_put(o);
		json_object_put(srv);
		return rc;
	}
	/* a HiLink or ZTE web modem: its own web page gives the signal (HANDOFF 164) */
	if (jstr(json_object_object_get(srv, "owner"), "control") && !strcmp(jstr(json_object_object_get(srv, "owner"), "control"), "hilink")) {
		rc = web_metrics(ctx, req, rec, srv, max_age);
		json_object_put(srv);
		return rc;
	}
	cached = json_object_object_get(metrics_cache, id);
	if (tb[MT_KEPT] && blobmsg_get_bool(tb[MT_KEPT]))
		max_age = 1LL << 60;
	if (cached && json_object_get_int64(json_object_object_get(cached, "generation")) == json_object_get_int64(json_object_object_get(rec, "generation")) &&
	    now_mono_ms() - json_object_get_int64(json_object_object_get(cached, "at")) <= max_age) {
		o = json_object_new_object();
		json_object_object_add(o, "device_id", json_object_new_string(id));
		json_object_object_add(o, "port", json_object_get(json_object_object_get(cached, "port")));
		json_object_object_add(o, "source", json_object_new_string(jstr(cached, "port") && !strcmp(jstr(cached, "port"), "qmodem") ? "qmodem" : "at"));
		json_object_object_add(o, "age_ms", json_object_new_int64(now_mono_ms() - json_object_get_int64(json_object_object_get(cached, "at"))));
		json_object_object_add(o, "metrics", json_object_get(json_object_object_get(cached, "metrics")));
		rc = reply_json(ctx, req, NULL, o);
		json_object_put(o);
		json_object_put(srv);
		return rc;
	}
	if (tb[MT_KEPT] && blobmsg_get_bool(tb[MT_KEPT])) {
		json_object_put(srv);
		return at_refuse(ctx, req, id, "no reading of the modem kept yet", NULL);
	}
	rc = metrics_launch(ctx, req, rec, srv);
	json_object_put(srv);
	return rc;
}

/*
 * The serving cells over AT (r34, bench 2026-10-15 F18): with ModemManager's cell info off
 * the page asks this while «Радио» is open; one dialect command (Foxconn AT^DEBUG?) at most
 * once in CELLS_EVERY_MS per modem, through the engine's AT port. The cells then stand in the
 * device record's modemmanager.cells for CELLS_SHOWN_MS.
 */
enum { CL_ID, CL_LEVELS, __CL_MAX };
const struct blobmsg_policy cells_policy[2] = {
	[CL_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	/* spec 26.1 step 3: the page has the carriers (QMI's CA info) without the secondaries' levels; an SDX55's AT^DEBUG?
	 * gives them, so it is asked even where ModemManager's cell info is on */
	[CL_LEVELS] = { .name = "levels", .type = BLOBMSG_TYPE_BOOL },
};

/* the commands that read a modem's heat, beside its cells or alone; none for a modem that has no such command */
static void heat_commands(json_object *cmds, const char *dialect, const char *profile_id)
{
	/* Only the known EP06 profile receives the optional QTEMP query; never ask it on an MM-owned AT port. */
	if (profile_id && !strcmp(profile_id, "quectel-ep06"))
		json_object_array_add(cmds, json_object_new_string(MM_EP06_TEMP_COMMAND));
	if (profile_id && (!strcmp(profile_id, "fibocom-fm350") || !strcmp(profile_id, "fibocom-fm350-rndis"))) {
		json_object_array_add(cmds, json_object_new_string(MM_FM350_THERMAL_COMMAND));
		json_object_array_add(cmds, json_object_new_string(MM_FM350_SOC_TEMP_COMMAND));
	}
	/* the modem's heat beside the cells (2026-11-02): degrees on a T99, a throttling level where there are none */
	if (dialect && !strcmp(dialect, "foxconn-sdx")) {
		json_object_array_add(cmds, json_object_new_string(MM_SDX_TEMP_COMMAND));
		json_object_array_add(cmds, json_object_new_string(MM_SDX_THERM_COMMAND));
	}
	if (profile_id && !strncmp(profile_id, "foxconn-t77w676", 15))
		json_object_array_add(cmds, json_object_new_string(MM_T77W676_TEMP_COMMAND));
	/* the T77's degrees by the same command: the page showed them, the bot and the alerts had none (the owner, 2026-12-23) */
	if (dialect && !strcmp(dialect, "foxconn-t77"))
		json_object_array_add(cmds, json_object_new_string(MM_SDX_TEMP_COMMAND));
}

/*
 * The heat alone, without a caller (mgr_health.c, r69: the cells are read only while the modem's page is open, so a
 * modem overheating with the page closed was never said). The engine's own AT port only; a modem whose AT is fragile (the
 * T77) only with its session up, the port being free; nothing beside another job, a recovery, an eSIM operation or a session being set up.
 */
int at_heat_read(json_object *rec)
{
	const char *id = jstr(rec, "device_id"), *dialect, *node, *why = NULL, *st;
	json_object *srv, *profile, *cmds, *extra;
	int i, rc;

	if (!id || frozen(id) || rec_busy(id) || esim_reserved(id))
		return 0;
	st = jstr(sessions ? json_object_object_get(sessions, id) : NULL, "state");
	if (st && (!strcmp(st, "connecting") || !strcmp(st, "configuring")))
		return 0;
	for (i = 0; i < MM_AT_JOBS; i++)
		if (at_jobs[i].active && !strcmp(at_jobs[i].device_id, id))
			return 0;
	srv = served(rec);
	profile = json_object_object_get(srv, "profile");
	dialect = jstr(json_object_object_get(srv, "radio_settings"), "dialect");
	cmds = json_object_new_array();
	heat_commands(cmds, dialect, jstr(profile, "id"));
	if (dialect && !strcmp(dialect, "sierra"))	/* its !GSTATUS? carries the heat */
		json_object_array_add(cmds, json_object_new_string(mm_cells_command(dialect)));
	if (json_object_object_get(json_object_object_get(profile, "radio"), "at_fragile") &&
	    strcmp(jstr(json_object_object_get(srv, "session"), "state") ? jstr(json_object_object_get(srv, "session"), "state") : "", "connected")) {
		json_object_put(cmds);
		json_object_put(srv);
		return 0;
	}
	if (!json_object_array_length(cmds) || !(node = engine_at_port(srv, &why))) {
		json_object_put(cmds);
		json_object_put(srv);
		return -1;
	}
	extra = json_object_new_object();
	json_object_object_add(extra, "dialect", json_object_new_string(dialect ? dialect : ""));
	rc = at_begin(NULL, NULL, rec, AT_HEAT, node, cmds, NULL, dialect && !strcmp(dialect, "foxconn-sdx") ? 5000 : 3000, extra);
	json_object_put(srv);
	return rc == UBUS_STATUS_OK;
}

int m_cells(struct ubus_context *ctx, struct ubus_object *obj,
		   struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__CL_MAX];
	json_object *rec, *srv, *o, *cached, *cmds, *extra;
	const char *id, *dialect, *cmd, *node, *why = NULL, *profile_id;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(cells_policy, __CL_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[CL_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = present_record(tb[CL_ID])))
		return mm_registry_find(&registry, blobmsg_get_string(tb[CL_ID])) ?
			at_refuse(ctx, req, blobmsg_get_string(tb[CL_ID]), "device not present", NULL) : UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	srv = served(rec);
	dialect = jstr(json_object_object_get(srv, "radio_settings"), "dialect");
	profile_id = jstr(json_object_object_get(srv, "profile"), "id");
	cmd = mm_cells_command(dialect);
	o = json_object_new_object();
	json_object_object_add(o, "device_id", json_object_new_string(id));
	/* Compal RXM-G1 (SG500M2-X) shares 05c6:9025 with the T99W175 and answers AT^DEBUG? with nothing (a reference project's field notes) */
	{
		json_object *mmv = json_object_object_get(srv, "modemmanager");
		const char *model = jstr(mmv, "model"), *maker = jstr(mmv, "manufacturer");

		if (cmd && ((model && (strcasestr(model, "SG500") || strcasestr(model, "RXM"))) || (maker && strcasestr(maker, "compal"))))
			cmd = NULL;
	}
	/* ModemManager's cell info stands in only for a modem it holds (an FM350 on the engine's AT is not one) */
	if ((cell_info_on && json_object_object_get(srv, "modemmanager") &&
	     !strcmp(jstr(json_object_object_get(srv, "owner"), "control") ? jstr(json_object_object_get(srv, "owner"), "control") : "", "modemmanager") &&
	     !(tb[CL_LEVELS] && blobmsg_get_bool(tb[CL_LEVELS]) && dialect && (!strcmp(dialect, "foxconn-sdx") || !strcmp(dialect, "quectel")))) || !cmd) {
		bool mm_cells = cell_info_on && json_object_object_get(srv, "modemmanager");

		json_object_object_add(o, "source", json_object_new_string(mm_cells ? "modemmanager" : "none"));
		if (!mm_cells)
			json_object_object_add(o, "why", json_object_new_string("no cell report over AT for this modem yet"));
		goto reply;
	}
	cached = json_object_object_get(cells_cache, id);
	if (cached && json_object_get_int64(json_object_object_get(cached, "generation")) == json_object_get_int64(json_object_object_get(rec, "generation")) &&
	    now_mono_ms() - json_object_get_int64(json_object_object_get(cached, "at")) < CELLS_EVERY_MS) {
		json_object_object_add(o, "source", json_object_new_string("at"));
		json_object_object_add(o, "age_ms", json_object_new_int64(now_mono_ms() - json_object_get_int64(json_object_object_get(cached, "at"))));
		json_object_object_add(o, "cells", json_object_get(json_object_object_get(cached, "cells")));
		if (json_object_object_get(cached, "heat"))
			json_object_object_add(o, "heat", json_object_get(json_object_object_get(cached, "heat")));
		goto reply;
	}
	/* r96: QModem holds the FM350's AT ports: its own send_at asks the cell report on the port its section names, as
	 * for the carriers (the owner, 2026-10-24: «смс/соседи максимально у всех моделей») */
	if (!strcmp(jstr(json_object_object_get(srv, "owner"), "control") ? jstr(json_object_object_get(srv, "owner"), "control") : "", "qmodem")) {
		const char *sec = qmodem_section_of(rec), *port = jstr(qmodem_section_obj(sec), "at_port");
		char line[320];

		json_object_put(o);
		/* spec 26.1 step 5: a Quectel's AT+QCAINFO goes on the engine's own port only, never through QModem's */
		if (!strcmp(dialect, "quectel") || !strcmp(dialect, "quectel-ep06") || !sec || !qmodem_installed() || !port || qmodem_foreign_port(rec, sec) ||
		    snprintf(line, sizeof(line), "send_at\x1f{\"at\":\"%s\",\"port\":\"%s\"}", cmd, port) >= (int)sizeof(line)) {
			rc = at_refuse(ctx, req, id, (!strcmp(dialect, "quectel") || !strcmp(dialect, "quectel-ep06")) ? "QModem drives this modem; its carriers are read on the engine's own AT port only" :
					     "QModem drives this modem and names no AT port of it", NULL);
			json_object_put(srv);
			return rc;
		}
		cmds = json_object_new_array();
		json_object_array_add(cmds, json_object_new_string(line));
		extra = json_object_new_object();
		json_object_object_add(extra, "dialect", json_object_new_string(dialect));
		json_object_object_add(extra, "qmodem_section", json_object_new_string(sec));
		rc = at_begin(ctx, req, rec, AT_CELLS, NULL, cmds, NULL, MM_QMODEM_CTRL_MS, extra);
		json_object_put(srv);
		return rc;
	}
	if (!(node = engine_at_port(srv, &why))) {
		json_object_put(o);
		rc = at_refuse(ctx, req, id, why, NULL);
		json_object_put(srv);
		return rc;
	}
	json_object_put(o);
	cmds = json_object_new_array();
	json_object_array_add(cmds, json_object_new_string(cmd));
	heat_commands(cmds, dialect, profile_id);
	if (dialect && !strcmp(dialect, "quectel-ep06")) {
		json_object_array_add(cmds, json_object_new_string(MM_EP06_SERVING_COMMAND));
		json_object_array_add(cmds, json_object_new_string(MM_EP06_NEIGHBOUR_COMMAND));
		/* no AT+QRSRP: the EP06 answers ERROR (r51 bench); its chains come through QMI (tx-rx info) */
	}
	if (!strcmp(dialect, "foxconn-t77"))
		json_object_array_add(cmds, json_object_new_string(MM_T77_CA_COMMAND));
	extra = json_object_new_object();
	json_object_object_add(extra, "dialect", json_object_new_string(dialect));
	rc = at_begin(ctx, req, rec, AT_CELLS, node, cmds, NULL, !strcmp(dialect, "foxconn-sdx") ? 5000 : 3000, extra);
	json_object_put(srv);
	return rc;
reply:
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	json_object_put(srv);
	return rc;
}

/*
 * The SIM's identity of the modems ModemManager does not hold, read by the engine itself (r64): a job without a caller
 * (QModem's sim_info first, the AT port for an ICCID QModem did not give), once per attachment and every SIM_EVERY_MS.
 */
static void sim_tick(struct uloop_timeout *t)
{
	json_object *list = mm_registry_list(&registry, false);
	long long now = now_mono_ms();
	size_t i;

	(void)t;
	for (i = 0; list && i < json_object_array_length(list); i++) {
		json_object *rec = json_object_array_get_idx(list, i), *srv, *mm, *e, *x, *cmds;
		const char *id = jstr(rec, "device_id"), *why = NULL, *node, *section;
		long long gen = json_object_get_int64(json_object_object_get(rec, "generation"));
		bool direct, fresh;

		/* a frozen modem is touched by no one, QModem's methods included */
		if (!id || !json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id))
			continue;
		e = sim_entry(id);
		direct = e && json_object_get_boolean(json_object_object_get(e, "direct"));
		fresh = e && json_object_get_int64(json_object_object_get(e, "generation")) == gen && !direct &&
			now - json_object_get_int64(json_object_object_get(e, "at")) < sim_wait(e);
		if (fresh)
			continue;
		srv = served(rec);
		mm = json_object_object_get(srv, "modemmanager");
		/* ModemManager holds the modem and its SIM: its own card is the reading */
		if (jstr(json_object_object_get(mm, "sim_card"), "iccid")) {
			json_object_put(srv);
			continue;
		}
		section = jstr(json_object_object_get(srv, "owner"), "control") && !strcmp(jstr(json_object_object_get(srv, "owner"), "control"), "qmodem") ?
			  qmodem_section_of(rec) : NULL;
		if (section && qmodem_installed() && !qmodem_foreign_port(rec, section)) {
			/* QModem holds the AT ports: its sim_info first, then its own send_at on the port its section names (the
			 * engine keeps off a port QModem owns; qmodem_foreign_port above made sure it is this modem's) */
			const char *port = jstr(qmodem_section_obj(section), "at_port");
			char a[320], b[320];

			cmds = json_object_new_array();
			x = json_object_new_object();
			json_object_object_add(x, "qmodem_section", json_object_new_string(section));
			if (!direct) {
				json_object_array_add(cmds, json_object_new_string("sim_info"));
			} else if (port && snprintf(a, sizeof(a), "send_at\x1f{\"at\":\"AT+CIMI\",\"port\":\"%s\"}", port) < (int)sizeof(a) &&
				   snprintf(b, sizeof(b), "send_at\x1f{\"at\":\"%s\",\"port\":\"%s\"}", SIM_CRSM, port) < (int)sizeof(b)) {
				json_object_array_add(cmds, json_object_new_string(a));
				json_object_array_add(cmds, json_object_new_string(b));
				json_object_object_add(x, "via", json_object_new_string("send_at"));
			} else {
				json_object_put(cmds);
				json_object_put(x);
				json_object_put(srv);
				continue;
			}
			/* refused (a recovery, USSD, a busy port): waits like a failed read */
			if (at_begin(NULL, NULL, rec, AT_SIM, NULL, cmds, NULL, MM_QMODEM_CTRL_MS, x) != UBUS_STATUS_OK)
				sim_fail(id, gen);
		} else if (!section && (node = engine_at_port(srv, &why))) {
			cmds = json_object_new_array();
			json_object_array_add(cmds, json_object_new_string("AT+CIMI"));
			json_object_array_add(cmds, json_object_new_string(SIM_CRSM));
			json_object_array_add(cmds, json_object_new_string(SIM_CRSM_SPN));
			json_object_array_add(cmds, json_object_new_string(SIM_CRSM_GID1));
			json_object_array_add(cmds, json_object_new_string(SIM_CRSM_GID1_4));
			if (at_begin(NULL, NULL, rec, AT_SIM, node, cmds, NULL, 3000, NULL) != UBUS_STATUS_OK)
				sim_fail(id, gen);
		}
		json_object_put(srv);
	}
	json_object_put(list);
	uloop_timeout_set(&sim_timer, SIM_TICK_MS);
	apn_auto_sync();	/* the SIMs read here; ModemManager's modems have it after each of its reads */
}

/* The SIM is known: ModemManager holds the modem, or the engine read the IMSI of this attachment (r69 2026-12-22, the
 * owner's FM350: a modem MedveModem drives over AT never had an APN suggestion) */
bool sim_known(json_object *srv)
{
	const char *src = jstr(json_object_object_get(srv, "sim_operator"), "source");

	return json_object_object_get(srv, "modemmanager") || (src && !strcmp(src, "imsi"));
}

void sim_mgr_start(void)
{
	/* half a minute after the start: the bring-ups and the first readings go first (MEDVEMODEM_SIM_FIRST_MS: tests) */
	const char *first = getenv("MEDVEMODEM_SIM_FIRST_MS");

	sim_timer.cb = sim_tick;
	uloop_timeout_set(&sim_timer, first && *first ? atoi(first) : 30000);
}

/* ---- radio settings (spec 25.9.12): read through QModem or the AT dialect ---- */

/* a modem ModemManager holds whose cell lock the engine reads over its own AT port (T99W175: AT^LTE_LOCK?) */
bool mm_lock_dialect(const char *dialect)
{
	/* r34.1: the EP06's QNWLOCK too (the owner, 2026-12-01: its neighbours shown under ModemManager, no «Lock»); its AT
	 * port beside ModemManager's, as the T99's */
	return dialect && (!strcmp(dialect, "foxconn-sdx") || !strcmp(dialect, "quectel-ep06") || !strcmp(dialect, "quectel"));
}

static bool mm_lock_beside(json_object *srv, json_object *cached, bool refresh)
{
	const char *why = NULL;

	if (!mm_lock_dialect(jstr(json_object_object_get(srv, "radio_settings"), "dialect")) || !engine_at_port(srv, &why))
		return false;
	return refresh || !cached || strcmp(jstr(cached, "via") ? jstr(cached, "via") : "", "at") ||
	       json_object_get_int64(json_object_object_get(cached, "generation")) != json_object_get_int64(json_object_object_get(srv, "generation")) ||
	       now_mono_ms() - json_object_get_int64(json_object_object_get(cached, "at")) > MM_RADIO_MAX_AGE_MS;
}

enum { RS_ID, RS_REFRESH, __RS_MAX };
const struct blobmsg_policy radio_policy[2] = {
	[RS_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[RS_REFRESH] = { .name = "refresh", .type = BLOBMSG_TYPE_BOOL },
};

int m_radio(struct ubus_context *ctx, struct ubus_object *obj,
		   struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__RS_MAX];
	json_object *rec, *srv, *rs, *cmds, *cached, *o;
	const char *id, *via, *dialect, *node = NULL, *why = NULL, *const *list;
	bool refresh;
	int rc, i;

	(void)obj; (void)method;
	blobmsg_parse(radio_policy, __RS_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[RS_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = present_record(tb[RS_ID])))
		return mm_registry_find(&registry, blobmsg_get_string(tb[RS_ID])) ?
			at_refuse(ctx, req, blobmsg_get_string(tb[RS_ID]), "device not present", NULL) : UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	refresh = tb[RS_REFRESH] && blobmsg_get_bool(tb[RS_REFRESH]);
	mm_maybe_refresh();
	srv = served(rec);
	rs = json_object_object_get(srv, "radio_settings");
	via = jstr(rs, "via");
	dialect = jstr(rs, "dialect");
	cached = json_object_object_get(radio_cache, id);
	/* ModemManager's report is always current; a recent reading stands unless asked again. A T99 under
	 * ModemManager is still read over the engine's AT port for its cell lock, which ModemManager has not */
	if ((!strcmp(via, "modemmanager") && !mm_lock_beside(srv, cached, refresh)) ||
	    (strcmp(via, "none") && !refresh && cached &&
	     now_mono_ms() - json_object_get_int64(json_object_object_get(cached, "at")) <= MM_RADIO_MAX_AGE_MS)) {
		o = json_object_new_object();
		json_object_object_add(o, "device_id", json_object_new_string(id));
		json_object_object_add(o, "radio_settings", json_object_get(rs));
		rc = reply_json(ctx, req, NULL, o);
		json_object_put(o);
		json_object_put(srv);
		return rc;
	}
	if (!strcmp(jstr(json_object_object_get(srv, "owner"), "control") ? jstr(json_object_object_get(srv, "owner"), "control") : "", "qmodem")) {
		const char *sec = qmodem_section_of(rec);
		json_object *x;

		if (!sec || !qmodem_installed()) {
			json_object_put(srv);
			return at_refuse(ctx, req, id, "QModem drives this modem but has no section for it", NULL);
		}
		if (qmodem_foreign_port(rec, sec)) {
			json_object_put(srv);
			return at_refuse(ctx, req, id, "QModem's section names an AT port that is not this modem's; nothing is sent", NULL);
		}
		cmds = json_object_new_array();
		json_object_array_add(cmds, json_object_new_string("get_network_prefer"));
		json_object_array_add(cmds, json_object_new_string("get_lockband"));
		x = json_object_new_object();
		json_object_object_add(x, "qmodem_section", json_object_new_string(sec));
		rc = at_begin(ctx, req, rec, AT_RADIO, NULL, cmds, NULL, MM_QMODEM_CTRL_MS, x);
		json_object_put(srv);
		return rc;
	}
	if (!dialect || !(list = mm_radio_commands(dialect))) {
		rc = at_refuse(ctx, req, id, jstr(rs, "why") ? jstr(rs, "why") : "no reader for this modem", NULL);
		json_object_put(srv);
		return rc;
	}
	node = engine_at_port(srv, &why);
	if (!node) {
		rc = at_refuse(ctx, req, id, why, NULL);
		json_object_put(srv);
		return rc;
	}
	cmds = json_object_new_array();
	for (i = 0; list[i]; i++)
		json_object_array_add(cmds, json_object_new_string(list[i]));
	o = json_object_new_object();
	json_object_object_add(o, "dialect", json_object_new_string(dialect));
	rc = at_begin(ctx, req, rec, AT_RADIO, node, cmds, NULL, MM_AT_RADIO_MS, o);
	json_object_put(srv);
	return rc;
}


int m_probe(struct ubus_context *ctx, struct ubus_object *obj,
		   struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__DEVICE_MAX];
	json_object *rec, *srv, *cands, *queue, *cmds;
	const char *id, *control;
	bool ignored;
	size_t i;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(device_policy, __DEVICE_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[DEVICE_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = present_record(tb[DEVICE_ID])))
		return mm_registry_find(&registry, blobmsg_get_string(tb[DEVICE_ID])) ?
			at_refuse(ctx, req, blobmsg_get_string(tb[DEVICE_ID]), "device not present", NULL) : UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	srv = served(rec);
	control = jstr(json_object_object_get(srv, "owner"), "control");
	if (control && !strcmp(control, "qmodem")) {
		json_object_put(srv);
		return at_refuse(ctx, req, id, "QModem owns this modem and has resolved its ports", NULL);
	}
	/* a control-only modem (profile mm_ports "control"): ModemManager ignores its ttys by the engine's own
	 * rule (F12), so they are probed beside it without a race; before, the T99 had no way to an AT port */
	ignored = jstr(json_object_object_get(srv, "profile"), "mm_ports") &&
		  !strcmp(jstr(json_object_object_get(srv, "profile"), "mm_ports"), "control");
	if (control && !strcmp(control, "modemmanager") && !ignored) {
		json_object_put(srv);
		return at_refuse(ctx, req, id, "ModemManager owns this modem and has resolved its ports", NULL);
	}
	/* an inhibited modem is out of ModemManager's reach: nothing probes beside us */
	if (!inhibited(id) && !ignored &&
	    (!strcmp(mm_backend, "available") || !strcmp(mm_backend, "unknown") || !strcmp(mm_backend, "timeout"))) {
		json_object_put(srv);
		return at_refuse(ctx, req, id, "ModemManager may still be probing this modem (spec 11.7); "
					       "probing beside it would race for the ports", NULL);
	}
	cands = json_object_object_get(json_object_object_get(srv, "port_roles"), "candidates");
	queue = json_object_new_array();
	for (i = 0; cands && i < json_object_array_length(cands); i++) {
		json_object *c = json_object_array_get_idx(cands, i);
		if (strcmp(jstr(c, "kind"), "tty") || strcmp(jstr(c, "role"), "unknown") || strcmp(jstr(c, "owner"), "none"))
			continue;
		if (jstr(c, "source") && !strcmp(jstr(c, "source"), "probe"))
			continue;	/* already probed in this generation */
		if (mm_at_no_at_port(jstr(rec, "vidpid"), jstr(c, "number")))
			continue;	/* H12: never sent AT */
		json_object_array_add(queue, json_object_new_string(jstr(c, "node")));
	}
	cmds = json_object_new_array();
	json_object_array_add(cmds, json_object_new_string("AT"));
	json_object_array_add(cmds, json_object_new_string("AT+CGMI"));
	rc = at_begin(ctx, req, rec, AT_PROBE, NULL, cmds, queue, MM_AT_PROBE_MS, NULL);
	json_object_put(srv);
	return rc;
}


void core_at_init(void)
{
	int k;

	metrics_cache = json_object_new_object();
	radio_cache = json_object_new_object();
	cells_cache = json_object_new_object();
	cut_nodes = json_object_new_object();
	stuck_nodes = json_object_new_object();
	probes = json_object_new_object();
	for (k = 0; k < MM_AT_JOBS; k++)
		at_jobs[k].out.fd = -1;
}

void core_at_stop(void)
{
	int k;

	if (stuck_proc.pending && stuck_proc.pid > 0) {
		kill(-stuck_proc.pid, SIGKILL);
		kill(stuck_proc.pid, SIGKILL);
		uloop_process_delete(&stuck_proc);
	}
	for (k = 0; k < MM_AT_JOBS; k++)
		if (at_jobs[k].active) {
			if (at_jobs[k].proc.pid > 0)
				kill(-at_jobs[k].proc.pid, SIGKILL);
			at_close_out(&at_jobs[k]);
			free(at_jobs[k].buf);
			json_object_put(at_jobs[k].cmds);
			json_object_put(at_jobs[k].queue);
			json_object_put(at_jobs[k].results);
		}
	json_object_put(metrics_cache);
	metrics_cache = NULL;
	json_object_put(radio_cache);
	radio_cache = NULL;
	json_object_put(cells_cache);
	cells_cache = NULL;
	json_object_put(cut_nodes);
	cut_nodes = NULL;
	json_object_put(stuck_nodes);
	stuck_nodes = NULL;
	json_object_put(probes);
	probes = NULL;
	json_object_put(stuck_fixes);
	stuck_fixes = NULL;
}
