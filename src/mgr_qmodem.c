/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * QModem integration: cached UCI image, section/port lookup, stale section/interface
 * cleanup, foreign AT port repair, handoff release check, and modem_ctrl.sh worker.
 * Extracted from medvemodemd.c (core split stage 2).
 */

#include <ctype.h>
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

#include <libubox/ulog.h>

#include "daemon.h"
#include "netcfg.h"
#include "ucistore.h"

#define MM_RELOAD_TIMEOUT_MS 30000

static const char *qmodem_dir = QMODEM_DIR;
static json_object *qmodem_img;		/* the qmodem UCI package, re-read when its file changes */
static struct timespec qmodem_mtime;

void qmodem_set_dir(const char *dir)
{
	qmodem_dir = dir;
}

/* QModem's UCI package, read again only when its file changed. Borrowed reference. */
/*
 * A replaced image is freed on the main loop's next turn, not at once: callers keep section names from it on their
 * stack across calls that may read the image again (served(), qmodem_foreign_port, another record's section), and
 * QModem's hotplug rewrites /etc/config/qmodem on USB add and remove (bench 2026-10-22, r82: SIGSEGV on a replug).
 */
static json_object *qmodem_img_old;
static struct uloop_timeout qmodem_img_reap;

static void qmodem_img_reaped(struct uloop_timeout *t)
{
	(void)t;
	json_object_put(qmodem_img_old);
	qmodem_img_old = NULL;
}

static void qmodem_img_retire(void)
{
	if (!qmodem_img)
		return;
	if (!qmodem_img_old)
		qmodem_img_old = json_object_new_array();
	json_object_array_add(qmodem_img_old, qmodem_img);	/* the array takes its reference */
	qmodem_img = NULL;
	qmodem_img_reap.cb = qmodem_img_reaped;
	uloop_timeout_set(&qmodem_img_reap, 0);
}

static json_object *qmodem_image(void)
{
	static const char *const pk[] = { "qmodem", NULL };
	char path[300], err[160];
	struct stat st;

	snprintf(path, sizeof(path), "%s/qmodem", conf_dir);
	if (stat(path, &st)) {
		qmodem_img_retire();
		memset(&qmodem_mtime, 0, sizeof(qmodem_mtime));
		return NULL;
	}
	if (!qmodem_img || st.st_mtim.tv_sec != qmodem_mtime.tv_sec || st.st_mtim.tv_nsec != qmodem_mtime.tv_nsec) {
		json_object *all = mm_uci_read(conf_dir, pk, err, sizeof(err));
		qmodem_img_retire();
		qmodem_img = all ? json_object_get(json_object_object_get(all, "qmodem")) : NULL;
		json_object_put(all);
		qmodem_mtime = st.st_mtim;
	}
	return qmodem_img;
}

json_object *qmodem_section_obj(const char *sec)
{
	return sec && qmodem_img ? json_object_object_get(qmodem_img, sec) : NULL;
}

bool qmodem_installed(void)
{
	char path[300];

	snprintf(path, sizeof(path), "%s/modem_scan.sh", qmodem_dir);
	return access(path, X_OK) == 0;
}

const char *qmodem_scan_script(char *buf, size_t size)
{
	snprintf(buf, size, "%s/modem_scan.sh", qmodem_dir);
	return buf;
}

/* QModem's modem_ctrl.sh (r95: the SMS of a modem QModem holds go through it) */
const char *qmodem_ctrl_script(char *buf, size_t size)
{
	snprintf(buf, size, "%s/modem_ctrl.sh", qmodem_dir);
	return buf;
}

/* QModem's section for this record, or NULL (borrowed from the image) */
const char *qmodem_section_of(json_object *rec)
{
	json_object *wrap = json_object_new_object();
	const char *sec;

	json_object_object_add(wrap, "qmodem", json_object_get(qmodem_image()));
	sec = mm_netcfg_qmodem_section(wrap, rec);
	json_object_put(wrap);
	/* the name lives on in the cached image */
	if (sec && qmodem_img) {
		json_object_object_foreach(qmodem_img, k, v) {
			(void)v;
			if (!strcmp(k, sec))
				return k;
		}
	}
	return NULL;
}

/*
 * QModem's AT port for this modem is one of its own ports (bench 2026-10-19: the FM350's section 3_1_3, written when
 * it had ttyUSB ports, still named /dev/ttyUSB5 after it came back as ttyACM; that node was the T99's by then, and
 * every radio read through QModem's modem_ctrl.sh ran tom_modem on the T99). NULL when it is, else the node.
 */
const char *qmodem_foreign_port(json_object *rec, const char *sec)
{
	json_object *qs = sec && qmodem_img ? json_object_object_get(qmodem_img, sec) : NULL;
	json_object *tty = json_object_object_get(json_object_object_get(rec, "ports"), "tty");
	const char *at = jstr(qs, "at_port"), *b;
	size_t i;

	if (!at || !*at)
		return NULL;
	b = strrchr(at, '/');
	b = b ? b + 1 : at;
	for (i = 0; json_object_is_type(tty, json_type_array) && i < json_object_array_length(tty); i++) {
		const char *p = json_object_get_string(json_object_array_get_idx(tty, i)), *pb = p ? strrchr(p, '/') : NULL;

		if (p && !strcmp(pb ? pb + 1 : p, b))
			return NULL;
	}
	return at;
}

/*
 * QModem's sections of modems it was not handed (field 2026-10-13). Our
 * block_auto_probe also switches off what QModem 3.3.0 does by itself at boot
 * and on a USB remove: disable the section of a modem no longer at its path.
 * A section left enabled is dialled at boot through its old AT node, which may
 * be another modem's DIAG port by then (an Orange Pi Zero 3 numbers its USB
 * buses anew at every boot; a FM350 section's ttyUSB1 was a T99's, its dialer
 * hung in the kernel there). So while the engine hands modems to QModem, every
 * enabled modem-device section that is not one of them is disabled through the
 * reload hook ("qmodem-stale <section>...": state disabled, qmodem_network
 * reloaded, which stops its dialer). QModem enables a section again when it is
 * handed the modem.
 */
#define QSTALE_RETRY_MS 60000
static struct uloop_process qstale_proc;
static bool qstale_running;
static struct uloop_timeout qstale_kill;	/* a hook that hangs is stopped: qstale_running must not stay true for good */

static void qstale_kill_fired(struct uloop_timeout *t)
{
	(void)t;
	if (qstale_proc.pid > 0)
		kill(-qstale_proc.pid, SIGKILL);
}
static long long qstale_at = -QSTALE_RETRY_MS;

static void qstale_exited(struct uloop_process *p, int ret)
{
	(void)p;
	qstale_running = false;
	qstale_proc.pid = 0;
	uloop_timeout_cancel(&qstale_kill);
	if (!WIFEXITED(ret) || WEXITSTATUS(ret))
		ULOG_WARN("disabling stale QModem sections failed (status %d)\n", ret);
}

/*
 * QModem's section of a modem handed to it names an AT port that is not this modem's (bench 2026-10-20: the FM350's
 * 2_1_3 kept a ttyUSB number another modem had taken after the sticks were moved; the engine rightly kept QModem off
 * that port, so QModem's dial had no instance, «qmodem_network» looked stopped, and «Исправить» changed nothing).
 * QModem's own boot scan would have rewritten it, but block_auto_probe keeps that off: the engine writes the modem's
 * own AT port into the section and QModem's dial starts again. Once per section and port; a look a minute.
 */
static long long qport_at;
static json_object *qport_done;	/* "<section>|<node>" -> true */

void qmodem_port_exited(int status)
{
	if (!WIFEXITED(status) || WEXITSTATUS(status))
		ULOG_WARN("QModem's AT port could not be written (status %d)\n", status);
}

static void qmodem_port_pass(void);

/*
 * The section names a pass reads (qmodem_section_of, qmodem_foreign_port) point into the QModem image, and served()
 * inside the pass re-reads /etc/config/qmodem when its mtime changed — QModem's hotplug rewrites it on USB add and
 * remove — and frees the old image: the names were read freed (bench 2026-10-22, r82: SIGSEGV on a replug). The pass
 * holds the image it started with.
 */
void qmodem_port_sync(void)
{
	json_object *hold = json_object_get(qmodem_image());

	qmodem_port_pass();
	json_object_put(hold);
}

void qmodem_port_retry_now(void)
{
	qport_at = 0;
	json_object_put(qport_done);	/* a write that did not stick is tried again */
	qport_done = NULL;
	qmodem_port_sync();
}

static void qmodem_port_pass(void)
{
	if (!registry.devices || !strcmp(reload_hook, "none") || !qmodem_installed() || hook_busy() ||
	    now_mono_ms() - qport_at < (uplink_override_ms ? 5 * uplink_override_ms : 60000))
		return;
	if (!qport_done)
		qport_done = json_object_new_object();
	json_object_object_foreach(registry.devices, id, rec) {
		const char *choice = jstr(decision_of(id), "backend"), *sec, *foreign, *node;
		json_object *srv;
		char key[200], detail[240];

		/* QModem drives it: the engine handed it over, the operator chose QModem, or (choice automatic) QModem's own
		 * scan has a section for it (field 2026-10-20: the FM350 left on «auto» was not repaired, picked by hand it
		 * was); a modem the operator gives to another backend is not QModem's to fix */
		if (choice && *choice && strcmp(choice, "auto") && strcmp(choice, "qmodem"))
			continue;
		if (!json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id) ||
		    !(sec = qmodem_section_of(rec)) || !uci_plain_name(sec) || !(foreign = qmodem_foreign_port(rec, sec)))
			continue;
		srv = served(rec);
		node = jstr(json_object_object_get(json_object_object_get(srv, "port_roles"), "at"), "node");
		if (!node || strncmp(node, "/dev/tty", 8) || node[strspn(node, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789/_.-")]) {
			json_object_put(srv);
			continue;	/* its own AT port is not known (yet): the conflict stays said, nothing written */
		}
		snprintf(key, sizeof(key), "%s|%s", sec, node);
		if (json_object_object_get(qport_done, key)) {
			json_object_put(srv);
			continue;
		}
		qport_at = now_mono_ms();	/* a minute between attempts, not between looks */
		{
			const char *argv[] = { reload_hook, "qmodem-port", sec, node, NULL };

			if (!hook_run(argv, qmodem_port_exited)) {
				json_object_put(srv);
				return;
			}
		}
		json_object_object_add(qport_done, key, json_object_new_boolean(1));
		snprintf(detail, sizeof(detail), "QModem's section %s named %s, another modem's port: now %s, QModem's dial started again",
			 sec, foreign, node);
		ULOG_WARN("%s: %s\n", id, detail);
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "qmodem-port", detail);
		history_dirty = true;
		json_object_put(srv);
		return;	/* one hook at a time */
	}
}

/* a handed modem gone from USB this long is QModem's no more: until then its section and interfaces stay (the owner's
 * FM350, 2026-10-21: the engine's own USB reset sent it through its bootloader for a minute, and the stale pass in that
 * minute switched its section off and dropped its interfaces, so nobody dialled when it came back) */
#define QMODEM_AWAY_S 600

static bool qmodem_handed_section(const char *sec)
{
	const char *jsec;

	if (!registry.devices)
		return false;
	json_object_object_foreach(registry.devices, id, rec) {
		const char *b = ledger_backend(id), *q;

		if (!b || strcmp(b, "qmodem"))
			continue;
		if (!json_object_get_boolean(json_object_object_get(rec, "present")) &&
		    (long long)time(NULL) - json_object_get_int64(json_object_object_get(rec, "last_change")) >= QMODEM_AWAY_S)
			continue;
		if ((q = qmodem_section_of(rec)) && !strcmp(q, sec))
			return true;
	}
	jsec = bringup_qmodem_section();
	return jsec && !strcmp(jsec, sec);
}

/* the modem a QModem section names (option path ".../3-1.3/") is on USB now */
static bool qmodem_slot_present(json_object *qs)
{
	const char *path = jstr(qs, "path");
	char slot[64], att[72];
	size_t n;

	if (!path || !registry.devices)
		return false;
	snprintf(slot, sizeof(slot), "%s", path);
	while ((n = strlen(slot)) && slot[n - 1] == '/')
		slot[n - 1] = 0;
	snprintf(att, sizeof(att), "usb:%s", strrchr(slot, '/') ? strrchr(slot, '/') + 1 : slot);
	json_object_object_foreach(registry.devices, id, rec) {
		(void)id;
		if (json_object_get_boolean(json_object_object_get(rec, "present")) && jstr(rec, "attachment_id") &&
		    !strcmp(jstr(rec, "attachment_id"), att))
			return true;
	}
	return false;
}

/*
 * QModem's sections and interfaces left behind (field 2026-10-13, 2026-10-15). With block_auto_probe
 * (ours) QModem's own clean-ups do not run: its USB-remove only disables the section, and its boot check
 * that deletes the interfaces of a gone path is skipped. So: sections no modem handed to QModem uses are
 * switched off, and QModem's network interfaces (option modem_config) go when their section is gone or
 * off, their USB device is gone, or they are an old name of a modem now handed under ours (3_1_3 beside
 * mm1). A modem QModem runs by itself, present and on, keeps its interfaces as they are.
 */
void qmodem_stale_sync(void)
{
	static const char *const npk[] = { "network", NULL };
	json_object *devs = ledger_devices(), *img, *all;
	const char *argv[48];
	static char on_again[8][80];	/* «+<section>»: argv points here */
	int n_on = 0;
	char err[160];
	int n = 0, k, first_if;
	pid_t pid;

	static struct timespec seen;	/* QModem's file as the last pass saw it */

	if (qstale_running || !strcmp(reload_hook, "none") || !devs || !json_object_object_get(devs, "@qmodem") ||
	    !qmodem_installed() || !(img = qmodem_image()))
		return;
	/* once a minute, and at once when QModem's file changed: its USB-remove switching a handed modem's section off is
	 * undone in seconds, not after the dial was down a minute (the owner's FM350, 2026-10-21) */
	if (now_mono_ms() - qstale_at < (uplink_override_ms ? 5 * uplink_override_ms : QSTALE_RETRY_MS) &&
	    seen.tv_sec == qmodem_mtime.tv_sec && seen.tv_nsec == qmodem_mtime.tv_nsec)
		return;
	seen = qmodem_mtime;
	qstale_at = now_mono_ms();
	/* held for the pass: qmodem_handed_section() reads the image again when QModem rewrote its file meanwhile,
	 * which freed the one walked here, its section names in argv with it (valgrind, 2026-10-17) */
	json_object_get(img);
	argv[n++] = reload_hook;
	argv[n++] = "qmodem-stale";
	json_object_object_foreach(img, sec, val) {
		/* a modem handed to QModem, on USB, its section off: QModem's USB-remove switched it off when the stick came
		 * back after a reset, and its add is off under block_auto_probe (ours) — on again, or nobody dials it */
		if (n < 18 && n_on < 8 && !strcmp(jstr(val, ".type") ? jstr(val, ".type") : "", "modem-device") &&
		    jstr(val, "state") && !strcmp(jstr(val, "state"), "disabled") && qmodem_handed_section(sec) &&
		    qmodem_slot_present(val) && uci_plain_name(sec) && strlen(sec) < sizeof(on_again[0]) - 1) {
			snprintf(on_again[n_on], sizeof(on_again[0]), "+%s", sec);
			argv[n++] = on_again[n_on++];
			continue;
		}
		/* a section whose modem is on USB now is QModem's own (or ours): only one at a path gone is switched off */
		if (n >= 18 || strcmp(jstr(val, ".type") ? jstr(val, ".type") : "", "modem-device") ||
		    (jstr(val, "state") && !strcmp(jstr(val, "state"), "disabled")) || qmodem_handed_section(sec) ||
		    qmodem_slot_present(val))
			continue;
		if (!uci_plain_name(sec))
			continue;	/* a name uci would not take as it is */
		argv[n++] = sec;
	}
	argv[n++] = "--";
	first_if = n;
	if ((all = mm_uci_read(conf_dir, npk, err, sizeof(err)))) {
		json_object_object_foreach(json_object_object_get(all, "network"), iface, v) {
			const char *mc = jstr(v, "modem_config");
			json_object *qs = mc ? json_object_object_get(img, mc) : NULL;
			bool drop = false;

			if (!mc || strcmp(jstr(v, ".type") ? jstr(v, ".type") : "", "interface") || n >= 46 || !uci_plain_name(iface))
				continue;
			if (!qs) {
				drop = true;					/* its section is gone */
			} else if (qmodem_handed_section(mc)) {
				/* ours: only what is not its present name (alias, or the section's own) */
				const char *alias = jstr(qs, "alias"), *name = alias && *alias && strcmp(alias, "-") ? alias : mc;
				size_t l = strlen(name);

				drop = strcmp(iface, name) && !(!strncmp(iface, name, l) && !strcmp(iface + l, "v6"));
			} else {
				drop = (jstr(qs, "state") && !strcmp(jstr(qs, "state"), "disabled")) || !qmodem_slot_present(qs);
				for (k = 2; k < first_if - 1 && !drop; k++)
					drop = !strcmp(argv[k], mc);		/* switched off in this pass */
			}
			if (drop)
				argv[n++] = iface;
		}
	}
	if (n == 3) {
		json_object_put(all);
		json_object_put(img);
		return;
	}
	argv[n] = NULL;
	for (k = 2; k < first_if - 1; k++)
		if (argv[k][0] == '+')
			ULOG_WARN("QModem section %s of a modem handed to QModem was off (its USB came back): on again\n", argv[k] + 1);
		else
			ULOG_WARN("QModem section %s is no modem handed to QModem: disabled\n", argv[k]);
	for (k = first_if; k < n; k++)
		ULOG_WARN("QModem's interface %s is left behind (its modem gone, off or renamed): removed\n", argv[k]);
	pid = fork();
	if (pid < 0) {
		json_object_put(all);
		json_object_put(img);
		return;
	}
	if (pid == 0) {
		int fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			if (fd > 2)
				close(fd);
		}
		/* the engine's descriptors (its ubus socket among them) are not the hook's to keep (audit 2026-10-20) */
		setpgid(0, 0);
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		execv(reload_hook, (char *const *)argv);
		_exit(127);
	}
	json_object_put(all);		/* the child has its own copy of argv's strings */
	json_object_put(img);
	qstale_running = true;
	qstale_proc.pid = pid;
	qstale_proc.cb = qstale_exited;
	uloop_process_add(&qstale_proc);
	qstale_kill.cb = qstale_kill_fired;
	uloop_timeout_set(&qstale_kill, MM_RELOAD_TIMEOUT_MS);
}

/*
 * The operator chose another way to drive a modem the engine had handed to QModem (bench 2026-10-19: the
 * FM350 set to «MedveModem напрямую» stayed QModem's, every page said QModem and ModemManager, the planner
 * refused "release it from QModem first" and nothing told the operator). QModem lets go first: its section,
 * its interface and its dialer, through its own script; a section QModem made by itself stays the operator's
 * to remove in QModem.
 */
bool qmodem_leaving(json_object *rec, char *sec, size_t size)
{
	const char *id = jstr(rec, "device_id"), *b = ledger_backend(id), *choice = jstr(decision_of(id), "backend");
	const char *preferred = jstr(json_object_object_get(rec, "profile"), "prefer_owner");
	const char *att = jstr(rec, "attachment_id"), *q = qmodem_section_of(rec);
	/* Auto must release an existing QModem handoff when this profile prefers
	 * ModemManager/native. Keep it only when auto would select QModem itself. */
	bool auto_keeps_qmodem = choice && !strcmp(choice, "auto") && preferred &&
		!strcmp(preferred, "qmodem") && qmodem_installed() && att && !strncmp(att, "usb:", 4);

	if (!b || strcmp(b, "qmodem") || !choice ||
	    (strcmp(choice, "native") && strcmp(choice, "modemmanager") &&
	     (strcmp(choice, "auto") || auto_keeps_qmodem)))
		return false;
	/* A failed QModem adoption can leave the ledger behind without ever
	 * creating a modem-device section. That still needs an explicit release. */
	if (q)
		snprintf(sec, size, "%s", q);
	else
		sec[0] = '\0';
	return true;
}

/*
 * In the worker: QModem's `modem_ctrl.sh <method> <section>` for each method,
 * {"responses": {method: its JSON}} (spec 25.9.12). QModem owns the modem's
 * AT ports, so the engine asks QModem rather than the port.
 */
json_object *qmodem_ctrl_run(const char *section, const char *const *methods, int n, char *err, size_t size)
{
	json_object *r = json_object_new_object(), *resp = json_object_new_object();
	char script[300];
	int i, complete = 0;

	snprintf(script, sizeof(script), "%s/modem_ctrl.sh", qmodem_dir);
	json_object_object_add(r, "responses", resp);
	for (i = 0; i < n; i++) {
		/* a write is "method\x1fargument": modem_ctrl.sh <method> <section> <argument> */
		char method[64], key[80];
		const char *sep = strchr(methods[i], '\x1f');
		const char *argv[] = { script, method, section, sep ? sep + 1 : NULL, NULL };
		char buf[16384];
		size_t len = 0;
		ssize_t got;
		int fds[2], fd;
		pid_t pid;
		json_object *parsed;
		char *brace;

		snprintf(method, sizeof(method), "%.*s", sep ? (int)(sep - methods[i]) : (int)strlen(methods[i]), methods[i]);
		if (sep)
			snprintf(key, sizeof(key), "step%d", i);
		else
			snprintf(key, sizeof(key), "%s", method);
		if (pipe(fds))
			break;
		/* not into the other children forked meanwhile (audit STAB-07): the child's dup2 clears the flag on fd 1 */
		fcntl(fds[0], F_SETFD, FD_CLOEXEC);
		fcntl(fds[1], F_SETFD, FD_CLOEXEC);
		pid = fork();
		if (pid < 0) {
			close(fds[0]);
			close(fds[1]);
			break;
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
		while (len + 1 < sizeof(buf) && (got = read(fds[0], buf + len, sizeof(buf) - 1 - len)) > 0)
			len += (size_t)got;
		buf[len] = '\0';
		close(fds[0]);
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)	/* a signal must not leave a zombie (audit STAB-03) */
			;
		/* its shell libraries may say something before the JSON */
		brace = strchr(buf, '{');
		parsed = brace ? json_tokener_parse(brace) : NULL;
		if (parsed && json_object_is_type(parsed, json_type_object)) {
			json_object_object_add(resp, key, parsed);
			complete++;
		} else {
			json_object_put(parsed);
			if (!err[0])
				snprintf(err, size, "QModem's modem_ctrl.sh %s gave no JSON", method);
		}
	}
	/* one answer is worth reading: the other may be a method this modem lacks */
	json_object_object_add(r, "complete", json_object_new_int(complete));
	return r;
}

void qmodem_stop(void)
{
	uloop_timeout_cancel(&qmodem_img_reap);
	uloop_timeout_cancel(&qstale_kill);
	json_object_put(qmodem_img);
	qmodem_img = NULL;
	json_object_put(qmodem_img_old);
	qmodem_img_old = NULL;
	json_object_put(qport_done);
	qport_done = NULL;
}
