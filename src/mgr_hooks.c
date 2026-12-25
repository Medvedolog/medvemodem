/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Carrier-switch hooks (conntrack-flush + medvemodem.switch) and
 * services-on-uplink restart (svc-restart + medvemodem.ready).
 * Extracted from medvemodemd.c (core split stage 1).
 */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <libubox/ulog.h>

#include "daemon.h"

/* ---- the carrier switched: the old channel's tracked connections go, the hooks hear it (spec 20.8) ---- */
static struct uloop_process flush_proc;
static bool flush_running;

/* core.failover_flush: 'link' (unset) the old channel's connections, 'all' the whole table, '0' none */
static const char *flush_mode(void)
{
	json_object *c = core_uci();
	const char *v = c ? jstr(c, "failover_flush") : NULL;

	return v && !strcmp(v, "0") ? NULL : v && !strcmp(v, "all") ? "all" : "link";
}

static void flush_exited(struct uloop_process *p, int ret)
{
	(void)p;
	flush_running = false;
	if (ret)
		ULOG_WARN("failover: the connection flush ended with status %d\n", WIFEXITED(ret) ? WEXITSTATUS(ret) : 128 + WTERMSIG(ret));
}

/* the default route moved from one device to another (failover's move or the operator's order) */
void carrier_switched(const char *from, const char *to, const char *why)
{
	const char *mode = flush_mode();
	char path[PATH_MAX];
	json_object *e = json_object_new_object(), *reason;
	pid_t pid;

	ULOG_NOTE("the traffic moved from %s to %s (%s)\n", from, to, why);
	if (mode && !flush_running) {
		const char *argv[] = { path, mode, from, NULL };

		helper_path("conntrack-flush", path, sizeof(path));
		if ((pid = failover_exec(argv)) > 0) {
			flush_running = true;
			flush_proc.pid = pid;
			flush_proc.cb = flush_exited;
			uloop_process_add(&flush_proc);
		}
	}
	json_object_object_add(e, "dev", json_object_new_string(to));
	json_object_object_add(e, "previous", json_object_new_string(from));
	json_object_object_add(e, "why", json_object_new_string(why));
	json_object_object_add(e, "at", json_object_new_int64((long long)time(NULL)));
	/* why the old carrier lost it, when failover moved it for a cause */
	if ((reason = failover_reason_of_dev(from)))
		json_object_object_add(e, "reason", json_object_get(reason));
	broadcast("medvemodem.switch", e);
	json_object_put(e);
}

/*
 * ---- the router's internet works again: the services the operator chose start anew (field request 2026-10-23) ----
 * A tunnel or a bypass (podkop, zapret, passwall, a clash) starts at boot before the modem has dialled, finds no
 * internet (its lists not fetched, its tunnel to nowhere) and notices only at its own check, minutes later
 * (a FM350 owner's report: up to 10 min with ZeroBlock). Under an
 * operator's whitelist the modem's channel is «limited», yet the VLESS server on a whitelisted address answers: a
 * limited carrier counts as working. Restarted when the channel that carries the traffic answers: the first answer
 * after a boot (the engine started within 10 min of it), and again after it was without one for a minute or more.
 * Not when a backup comes up while the carrier works (a restart then only breaks the tunnel). At most once in 5 min.
 * core list restart_on_uplink names the services (/etc/init.d/<name>); the hooks hear ACTION=ready either way.
 */
#ifndef MM_PROC_UPTIME
#define MM_PROC_UPTIME "/proc/uptime"
#endif
#ifndef READY_LOST_MS
#define READY_LOST_MS 60000
#endif
#ifndef READY_EVERY_MS
#define READY_EVERY_MS (5 * 60 * 1000)
#endif
#define READY_BOOT_S 600
static int ready_state = -1;		/* -1 not known yet, 0 no working carrier, 1 one works */
static long long ready_lost_ms, ready_fired_ms = -1;
static double ready_start_uptime = -1;	/* the system's uptime when the engine started */
static struct uloop_process ready_proc;
static bool ready_running;

static const char *initd_dir(void)
{
	const char *d = getenv("MEDVEMODEM_INITD");

	return d && *d ? d : "/etc/init.d";
}

static bool service_name_ok(const char *n)
{
	/* never the router's own services, ModemManager or MedveModem itself (r48 audit: «network» would have restarted
	 * the whole network); files/usr/libexec/medvemodem/svc-restart holds the same list */
	static const char *const never[] = { "network", "firewall", "dnsmasq", "odhcpd", "dropbear", "uhttpd", "rpcd", "system", "sysntpd", "log", "boot", "done", "umount", "sysfixtime", "urandom_seed", "gpio_switch", "led", "cron", "modemmanager", "medvemodem", NULL };

	if (!n || !*n || strlen(n) >= 64 || strspn(n, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") != strlen(n) ||
	    n[0] == '.')
		return false;
	for (int i = 0; never[i]; i++)
		if (!strcmp(n, never[i]))
			return false;
	return true;
}

/* the services the operator chose: core list restart_on_uplink (one value or a list); «-» alone is «none». Never set:
 * ZeroBlock when it is installed (the owner, 2026-11-08, from a whitelist guide: it waits for its own check up to
 * 10 min after a boot, HANDOFF 211) */
static json_object *ready_services(void)
{
	json_object *c = core_uci(), *v = c ? json_object_object_get(c, "restart_on_uplink") : NULL, *out = json_object_new_array();
	size_t i, n = v && json_object_is_type(v, json_type_array) ? json_object_array_length(v) : v ? 1 : 0;

	if (!v) {
		char path[PATH_MAX];

		snprintf(path, sizeof(path), "%s/zeroblock", initd_dir());
		if (access(path, X_OK) == 0)
			json_object_array_add(out, json_object_new_string("zeroblock"));
		return out;
	}
	for (i = 0; i < n; i++) {
		const char *name = json_object_get_string(json_object_is_type(v, json_type_array) ? json_object_array_get_idx(v, i) : v);

		if (service_name_ok(name) && strcmp(name, "-"))
			json_object_array_add(out, json_object_new_string(name));
	}
	return out;
}

json_object *ready_services_view(void)
{
	/* the tunnels and bypasses on this router that may start anew when the internet works (ready_turn), the
	 * operator's choice first */
	static const char *const known[] = { "podkop", "zapret", "zapret2", "youtubeUnblock", "byedpi", "passwall", "passwall2",
					     "ssclash", "clash", "mihomo", "nikki", "openclash", "sing-box", "xray", "v2ray",
					     "zeroblock", "tor", "https-dns-proxy", "dnscrypt-proxy", "stubby", "adguardhome",
					     "AdGuardHome", NULL };
	json_object *chosen = ready_services(), *svcs = json_object_new_array();
	char path[PATH_MAX];

	for (size_t i = 0; i < json_object_array_length(chosen); i++) {
		json_object *one = json_object_new_object();
		const char *n = json_object_get_string(json_object_array_get_idx(chosen, i));

		snprintf(path, sizeof(path), "%s/%s", initd_dir(), n);
		json_object_object_add(one, "name", json_object_new_string(n));
		json_object_object_add(one, "restart", json_object_new_boolean(1));
		json_object_object_add(one, "installed", json_object_new_boolean(access(path, X_OK) == 0));
		json_object_array_add(svcs, one);
	}
	for (int i = 0; known[i]; i++) {
		bool seen = false;

		for (size_t k = 0; k < json_object_array_length(chosen); k++)
			seen = seen || !strcmp(json_object_get_string(json_object_array_get_idx(chosen, k)), known[i]);
		snprintf(path, sizeof(path), "%s/%s", initd_dir(), known[i]);
		if (!seen && access(path, X_OK) == 0) {
			json_object *one = json_object_new_object();

			json_object_object_add(one, "name", json_object_new_string(known[i]));
			json_object_object_add(one, "restart", json_object_new_boolean(0));
			json_object_object_add(one, "installed", json_object_new_boolean(1));
			json_object_array_add(svcs, one);
		}
	}
	json_object_put(chosen);
	return svcs;
}

static void ready_exited(struct uloop_process *p, int ret)
{
	(void)p;
	ready_running = false;
	if (ret)
		ULOG_WARN("ready: restarting the services ended with status %d\n", WIFEXITED(ret) ? WEXITSTATUS(ret) : 128 + WTERMSIG(ret));
}

static void ready_fire(const char *dev, const char *level, const char *why)
{
	json_object *svcs = ready_services(), *e = json_object_new_object();
	long long now = now_mono_ms();

	if (json_object_array_length(svcs) && !ready_running && (ready_fired_ms < 0 || now - ready_fired_ms >= READY_EVERY_MS)) {
		const char *argv[2 + 16];
		char path[PATH_MAX];
		int n = 0;
		pid_t pid;

		helper_path("svc-restart", path, sizeof(path));
		argv[n++] = path;
		for (size_t i = 0; i < json_object_array_length(svcs) && n < 17; i++)
			argv[n++] = json_object_get_string(json_object_array_get_idx(svcs, i));
		argv[n] = NULL;
		if ((pid = failover_exec(argv)) > 0) {
			ready_running = true;
			ready_proc.pid = pid;
			ready_proc.cb = ready_exited;
			uloop_process_add(&ready_proc);
			ready_fired_ms = now;
			ULOG_NOTE("ready: the internet works through %s (%s): restarting %s\n", dev, why,
				  json_object_to_json_string_ext(svcs, JSON_C_TO_STRING_PLAIN));
		}
	}
	json_object_object_add(e, "dev", json_object_new_string(dev));
	json_object_object_add(e, "level", json_object_new_string(level));
	json_object_object_add(e, "why", json_object_new_string(why));
	json_object_object_add(e, "at", json_object_new_int64((long long)time(NULL)));
	broadcast("medvemodem.ready", e);
	json_object_put(e);
	json_object_put(svcs);
}

/* after the reach checks of a pass: does the carrier (the default route's device) answer? */
void ready_turn(const char *dev, const char *level)
{
	bool alive;
	long long now = now_mono_ms();

	if (ready_start_uptime < 0) {
		FILE *f = fopen(MM_PROC_UPTIME, "r");

		if (!f || fscanf(f, "%lf", &ready_start_uptime) != 1)
			ready_start_uptime = 1e9;
		if (f)
			fclose(f);
	}
	if (*dev && !level)
		return;		/* the carrier's first verdict is not in yet */
	alive = level && (!strcmp(level, "ok") || !strcmp(level, "limited"));
	if (ready_state < 0) {
		ready_state = alive;
		if (alive && ready_start_uptime < READY_BOOT_S)
			ready_fire(dev, level, "boot");
		else if (!alive)
			ready_lost_ms = now;
		return;
	}
	if (!alive && ready_state == 1) {
		ready_state = 0;
		ready_lost_ms = now;
	} else if (alive && ready_state == 0) {
		ready_state = 1;
		if (now - ready_lost_ms >= READY_LOST_MS)
			ready_fire(dev, level, "back");
	}
}
