// SPDX-License-Identifier: GPL-3.0-only
/*
 * The fast read (r57, the owner 2026-12-15: «ускоренный опрос при измерении скорости … уровня антенн, агрегаций и rsrp
 * sinr … для тонкой юстировки антенн или понимания, какая антенна отпала»): the first step of the antenna aim plan
 * (docs/ANTENNA-AIM-PLAN.md) without its page and its sound.
 *
 * A lease, in RAM, on one modem of the router at a time: while a page renews it (the speed test of a card, «Быстрый
 * опрос» on the modem page), a modem under ModemManager has its antennas, its carriers and its levels read every 3 s
 * instead of every 30, through the QMI proxy ModemManager itself uses, read only, as the ModemManager pass reads them
 * (medvemodemd.c mm_script); ModemManager's own signal refresh goes to 3 s for the lease and back to 30 after it. The
 * other modems and the ModemManager pass keep their pace. A modem read over the engine's AT port, QModem or its web
 * is read when the page asks (metrics): the lease only says the page may ask every 3 s.
 *
 * Refused for a frozen modem, one under recovery, a bring-up, an eSIM operation, one not on the bus. A lease nobody
 * renews ends by itself (15..60 s, 30 by default); a new one on another modem ends the last.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <libubox/ulog.h>
#include <libubox/uloop.h>

#include "daemon.h"
#include "mmgr.h"

#define AIM_STEP_MS 3000
#define AIM_KILL_MS 10000
#define AIM_TTL_MIN 15
#define AIM_TTL_MAX 60
#define AIM_TTL_DEF 30
#define AIM_OUT_MAX 65536

static struct {
	char id[160];
	char modem[16];		/* ModemManager's index of the modem, "" when the page reads it */
	long long until;	/* monotonic ms */
	long long started;
	long long last_at;	/* the last read that came back */
	unsigned reads;
	bool mm;
	bool setup;		/* ModemManager's signal refresh set to the fast step */
	struct uloop_timeout timer, kill;
	struct uloop_process proc;
	int fd;
	char *buf;
	size_t len;
	bool running;
} aim = { .fd = -1 };

/* the ModemManager pass's reads of the antennas, the carriers and the NR levels, for one modem (mm_script) */
static const char aim_script[] =
	"m=$1; i=$2\n"
	"mj=$(\"$m\" -J -m \"$i\" 2>/dev/null) || exit 3\n"
	"printf '%s\\n' \"$mj\"\n"
	"[ \"$7\" = setup ] && \"$m\" -m \"$i\" --signal-setup=3 >/dev/null 2>&1\n"
	"\"$m\" -J -m \"$i\" --signal-get 2>/dev/null && printf '\\n'\n"
	"w=$(printf '%s' \"$mj\" | tr ',[]' '\\n\\n\\n' | sed -nE 's#.*\"(cdc-wdm[0-9]+) \\((qmi|mbim)\\)\".*#\\1 \\2#p' | head -n 1)\n"
	"q=$(command -v \"$3\" 2>/dev/null || PATH=/usr/sbin:/usr/bin:/sbin:/bin command -v \"$3\" 2>/dev/null); t=$(command -v timeout 2>/dev/null); if [ -z \"$t\" ]; then b=$(command -v medvemodem 2>/dev/null); [ -z \"$b\" ] && [ -x /usr/sbin/medvemodem ] && b=/usr/sbin/medvemodem; [ -n \"$b\" ] && t=\"$b _timeout\"; fi\n"
	"[ -n \"$q\" ] && [ -n \"$w\" ] || exit 0\n"
	"o=; [ \"${w#* }\" = mbim ] && o=--device-open-mbim\n"
	"for r in lte 5gnr; do\n"
	"  [ $r = 5gnr ] && case $(printf '%s' \"$mj\" | tr -d ' ') in *'5gnr'*) ;; *) continue;; esac\n"
	"  ${t:+$t 3} \"$q\" -p $o -d \"/dev/${w% *}\" --nas-get-tx-rx-info=$r 2>/dev/null | awk -F\"'\" -v ri=$r \"$4\"\n"
	"done\n"
	"case $(printf '%s' \"$mj\" | tr -d ' ') in *'\"lte\"'*) ${t:+$t 3} \"$q\" -p $o -d \"/dev/${w% *}\" --nas-get-lte-cphy-ca-info 2>/dev/null | awk -F\"'\" \"$5\";; esac\n"
	"case $(printf '%s' \"$mj\" | tr -d ' ') in *'5gnr'*) ${t:+$t 3} \"$q\" -p $o -d \"/dev/${w% *}\" --nas-get-signal-info 2>/dev/null | awk -F\"'\" \"$6\";; esac\n"
	"exit 0\n";

static int aim_step_ms(void)
{
	return uplink_override_ms ? uplink_override_ms : AIM_STEP_MS;	/* -N: shorter in tests */
}

/* ModemManager's index of a modem it holds now, from the last pass */
static bool aim_mm_index(const char *id, char *out, size_t size)
{
	const char *obj = jstr(mm_devices ? json_object_object_get(mm_devices, id) : NULL, "object"), *slash;

	if (!obj || !(slash = strrchr(obj, '/')) || !slash[1] || strspn(slash + 1, "0123456789") != strlen(slash + 1))
		return false;
	snprintf(out, size, "%s", slash + 1);
	return true;
}

static void aim_close(void)
{
	if (aim.fd >= 0)
		close(aim.fd);
	aim.fd = -1;
	free(aim.buf);
	aim.buf = NULL;
	aim.len = 0;
}

static void aim_drain(void)
{
	char chunk[4096];
	ssize_t n;

	while (aim.fd >= 0 && (n = read(aim.fd, chunk, sizeof(chunk))) > 0) {
		char *b;

		if (aim.len + (size_t)n > AIM_OUT_MAX || !(b = realloc(aim.buf, aim.len + (size_t)n + 1)))
			continue;
		aim.buf = b;
		memcpy(aim.buf + aim.len, chunk, (size_t)n);
		aim.len += (size_t)n;
		aim.buf[aim.len] = '\0';
	}
}

/* the read into the record ModemManager's pass made: the levels, the antennas and the carriers it read just now */
static void aim_merge(void)
{
	json_object *modems = mm_mmgr_parse(aim.buf ? aim.buf : "", aim.len), *dev, *m;
	static const char *const take[] = { "signal", "antennas", "ca" };
	size_t k;

	dev = mm_devices ? json_object_object_get(mm_devices, aim.id) : NULL;
	m = json_object_array_length(modems) ? json_object_array_get_idx(modems, 0) : NULL;
	/* the same ModemManager object only: a modem it took again under another index waits for its next pass */
	if (dev && m && jstr(m, "object") && jstr(dev, "object") && !strcmp(jstr(m, "object"), jstr(dev, "object"))) {
		for (k = 0; k < sizeof(take) / sizeof(take[0]); k++) {
			json_object *v = json_object_object_get(m, take[k]);

			if (v)
				json_object_object_add(dev, take[k], json_object_get(v));
		}
		aim.last_at = now_mono_ms();
		aim.reads++;
	}
	json_object_put(modems);
}

static void aim_tick(struct uloop_timeout *t);

static void aim_exited(struct uloop_process *p, int status)
{
	(void)p; (void)status;
	uloop_timeout_cancel(&aim.kill);
	aim_drain();
	aim.running = false;
	if (aim.id[0] && aim.mm)
		aim_merge();
	aim_close();
	if (aim.id[0]) {
		long long next = aim.started + aim_step_ms() - now_mono_ms();

		aim.timer.cb = aim_tick;
		uloop_timeout_set(&aim.timer, next > 0 ? (int)next : 0);
	}
}

static void aim_killed(struct uloop_timeout *t)
{
	(void)t;
	if (aim.running && aim.proc.pid > 0)
		kill(-aim.proc.pid, SIGKILL);
}

/* one read; with no mode the lease is over: ModemManager's refresh back to 30 s */
static void aim_spawn(const char *modem, const char *mode)
{
	int fds[2];
	pid_t pid;

	if (pipe2(fds, O_CLOEXEC))
		return;
	pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		return;
	}
	if (pid == 0) {
		int nul = open("/dev/null", O_RDWR);

		setpgid(0, 0);
		for (int fd = 3; fd < 1024; fd++)
			if (fd != fds[1] && fd != nul)
				close(fd);
		dup2(nul, 0);
		dup2(fds[1], 1);
		dup2(nul, 2);
		if (!mode)
			execlp(mmcli_path, mmcli_path, "-m", modem, "--signal-setup=30", (char *)NULL);	/* by PATH, as sh finds it */
		else
			execl("/bin/sh", "sh", "-c", aim_script, "medvemodem-aim", mmcli_path, modem, qmicli_path, txrx_awk, ca_awk,
			      nr_awk, mode, (char *)NULL);
		_exit(126);
	}
	close(fds[1]);
	if (!mode) {
		/* nothing to wait for: uloop reaps a child it does not know (waitpid(-1) in its SIGCHLD handling) */
		close(fds[0]);
		return;
	}
	fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
	aim.fd = fds[0];
	aim.started = now_mono_ms();
	aim.proc.pid = pid;
	aim.proc.cb = aim_exited;
	uloop_process_add(&aim.proc);
	aim.kill.cb = aim_killed;
	uloop_timeout_set(&aim.kill, AIM_KILL_MS);
	aim.running = true;
}

static const char *aim_refused(const char *id)
{
	json_object *rec = mm_registry_find(&registry, id);

	if (!rec || !json_object_get_boolean(json_object_object_get(rec, "present")))
		return "the modem is not connected";
	if (frozen(id))
		return "the modem is frozen by the operator";
	if (rec_busy(id))
		return "a recovery is running on this modem";
	if (bringup_busy(id))
		return "the modem's interface is being set up";
	if (esim_reserved(id))
		return "an eSIM operation holds this modem";
	return NULL;
}

static void aim_end(const char *why)
{
	if (!aim.id[0])
		return;
	ULOG_INFO("fast read of %s: off (%s, %u reads)\n", aim.id, why, aim.reads);
	uloop_timeout_cancel(&aim.timer);
	if (aim.running && aim.proc.pid > 0) {
		uloop_timeout_cancel(&aim.kill);
		uloop_process_delete(&aim.proc);
		kill(-aim.proc.pid, SIGKILL);
		waitpid(aim.proc.pid, NULL, WNOHANG);
		aim.running = false;
	}
	aim_close();
	if (aim.mm && aim.setup && aim.modem[0])
		aim_spawn(aim.modem, NULL);
	aim.id[0] = '\0';
	aim.modem[0] = '\0';
	aim.mm = aim.setup = false;
}

static void aim_tick(struct uloop_timeout *t)
{
	const char *why;
	char idx[16];

	(void)t;
	if (!aim.id[0])
		return;
	if (now_mono_ms() >= aim.until) {
		aim_end("not renewed");
		return;
	}
	if ((why = aim_refused(aim.id))) {
		aim_end(why);
		return;
	}
	if (!aim.mm) {
		/* the page reads it: the lease only lasts */
		aim.timer.cb = aim_tick;
		uloop_timeout_set(&aim.timer, aim_step_ms());
		return;
	}
	/* ModemManager took the modem again under another index: the new one */
	if (aim_mm_index(aim.id, idx, sizeof(idx)) && strcmp(idx, aim.modem)) {
		snprintf(aim.modem, sizeof(aim.modem), "%s", idx);
		aim.setup = false;
	}
	if (!aim.running) {
		aim_spawn(aim.modem, aim.setup ? "read" : "setup");
		aim.setup = true;
	}
}

void aim_mgr_stop(void)
{
	aim_end("the service stops");
}

/* the lease as the page of a modem sees it (none: the router's lease, whichever modem holds it) */
static void aim_state(json_object *o, const char *id)
{
	long long now = now_mono_ms();
	bool on = aim.id[0] && (!id || !*id || !strcmp(id, aim.id));

	json_object_object_add(o, "active", json_object_new_boolean(on));
	if (!on)
		return;
	json_object_object_add(o, "device_id", json_object_new_string(aim.id));
	json_object_object_add(o, "poll_ms", json_object_new_int(aim_step_ms()));
	json_object_object_add(o, "expires_in_s", json_object_new_int64(aim.until > now ? (aim.until - now + 999) / 1000 : 0));
	json_object_object_add(o, "source", json_object_new_string(aim.mm ? "modemmanager" : "page"));
	json_object_object_add(o, "reads", json_object_new_int64(aim.reads));
	if (aim.last_at >= 0 && aim.reads)
		json_object_object_add(o, "age_ms", json_object_new_int64(now - aim.last_at));
}

void aim_call(const char *id, const char *action, int ttl, json_object *o)
{
	const char *why;
	char idx[16];

	if (!action || !*action)
		action = "poll";
	if (!strcmp(action, "stop")) {
		if (aim.id[0] && (!id || !strcmp(id, aim.id)))
			aim_end("stopped by the page");
		json_object_object_add(o, "ok", json_object_new_boolean(1));
		aim_state(o, id);
		return;
	}
	if (!id || !*id) {
		json_object_object_add(o, "ok", json_object_new_boolean(1));
		aim_state(o, id);
		return;
	}
	if ((why = aim_refused(id))) {
		json_object_object_add(o, "ok", json_object_new_boolean(0));
		json_object_object_add(o, "result", json_object_new_string("refused"));
		json_object_object_add(o, "reason", json_object_new_string(why));
		if (aim.id[0] && !strcmp(aim.id, id))
			aim_end(why);
		aim_state(o, id);
		return;
	}
	if (strcmp(action, "start") && strcmp(aim.id, id)) {
		/* a poll of a lease that is over (or another modem's): not started again by a poll */
		json_object_object_add(o, "ok", json_object_new_boolean(1));
		aim_state(o, id);
		return;
	}
	if (ttl <= 0)
		ttl = AIM_TTL_DEF;
	ttl = ttl < AIM_TTL_MIN ? AIM_TTL_MIN : ttl > AIM_TTL_MAX ? AIM_TTL_MAX : ttl;
	if (strcmp(aim.id, id)) {
		aim_end("another modem");
		snprintf(aim.id, sizeof(aim.id), "%s", id);
		aim.mm = aim_mm_index(id, idx, sizeof(idx));
		snprintf(aim.modem, sizeof(aim.modem), "%s", aim.mm ? idx : "");
		aim.setup = false;
		aim.reads = 0;
		aim.last_at = -1;
		ULOG_INFO("fast read of %s: on (%s)\n", id, aim.mm ? "ModemManager, every 3 s" : "read by the page");
		aim.until = now_mono_ms() + (long long)ttl * 1000;
		aim.timer.cb = aim_tick;
		uloop_timeout_set(&aim.timer, 0);
	} else
		aim.until = now_mono_ms() + (long long)ttl * 1000;
	json_object_object_add(o, "ok", json_object_new_boolean(1));
	aim_state(o, id);
}

enum { AI_ID, AI_ACTION, AI_TTL, __AI_MAX };
const struct blobmsg_policy aim_policy[3] = {
	[AI_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[AI_ACTION] = { .name = "action", .type = BLOBMSG_TYPE_STRING },
	[AI_TTL] = { .name = "ttl_s", .type = BLOBMSG_TYPE_INT32 },
};

int m_aim(struct ubus_context *ctx, struct ubus_object *obj, struct ubus_request_data *req, const char *method,
	  struct blob_attr *msg)
{
	struct blob_attr *tb[__AI_MAX];
	json_object *o = json_object_new_object();
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(aim_policy, __AI_MAX, tb, blob_data(msg), blob_len(msg));
	aim_call(tb[AI_ID] ? blobmsg_get_string(tb[AI_ID]) : NULL, tb[AI_ACTION] ? blobmsg_get_string(tb[AI_ACTION]) : NULL,
		 tb[AI_TTL] ? (int)blobmsg_get_u32(tb[AI_TTL]) : 0, o);
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}
