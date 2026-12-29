/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Uplink reachability checks, route-metric failover (spec 20.8),
 * DNS switching (R35), proxy guard, and tunnel supervision.
 * Extracted from medvemodemd.c (core split stage 5).
 */
#define _GNU_SOURCE
#include <ifaddrs.h>
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <net/if.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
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
#include "cfgplan.h"
#include "arbiter.h"
#include "chain.h"
#include "classify.h"
#include "failover.h"
#include "history.h"
#include "hwstat.h"
#include "recovery.h"
#include "sysfs.h"
#include "mm_paths.h"
#include "netcfg.h"
#include "profile.h"
#include "quota.h"
#include "registry.h"
#include "roles.h"
#include "session.h"
#include "sighist.h"
#include "subnet.h"
#include "ucistore.h"
#include "uplink.h"
#include "daemon.h"
#include "core_config.h"
#include "core_at.h"
#include "core_mm.h"
#include "core_session.h"
#include "core_recovery.h"
#include "core_uplink.h"

#define UPLINK_SAMPLE_MS 5000
#define UPLINK_PRIMARY_MS 60000
#define UPLINK_BACKUP_MS 300000
#define UPLINK_CONNECT_MS 3000
#define UPLINK_CONNECT_PPP_MS 10000
#define UPLINK_RECHECK_MS 10000
#define UPLINK_JOBS 8
#define UPLINK_SAVE_MS 60000
#define FAILOVER_PROBE_MS 30000

enum { DEVICE_ID, __DEVICE_MAX };

json_object *uplinks;		/* device_id or "dev:<netdev>" -> {dev, since, traffic, reach, next} */
static char default_dev[IFNAMSIZ + 1];
static struct uloop_timeout uplink_timer;
static long long uplink_saved_ms;

struct reach_job {
	bool active;
	char key[128], dev[IFNAMSIZ + 1], target[80], world_target[80], world_error[64];
	int index, phase;
	bool near;
	bool slow;
	bool v6only;	/* the channel has IPv6 and no IPv4: the IPv4 targets say nothing about it */
	long long start;
	struct uloop_fd fd;
	struct uloop_timeout timer;
};
static struct reach_job reach_jobs[UPLINK_JOBS];
static json_object *defaults, *restricted_defaults, *restricted_none;

static json_object *reach_targets(void)
{
	json_object *core = json_object_object_get(medvemodem_uci(), "core");
	json_object *t = core ? json_object_object_get(core, "reach_target") : NULL;

	if (t && json_object_is_type(t, json_type_array) && json_object_array_length(t))
		return t;
	if (!defaults) {
		defaults = json_object_new_array();
		json_object_array_add(defaults, json_object_new_string("1.1.1.1:443"));
		json_object_array_add(defaults, json_object_new_string("8.8.8.8:443"));
	}
	return defaults;
}

static json_object *reach_restricted(void)
{
	json_object *core = json_object_object_get(medvemodem_uci(), "core");
	json_object *t = core ? json_object_object_get(core, "reach_restricted") : NULL;
	size_t i;

	if (!restricted_none)
		restricted_none = json_object_new_array();
	if (t && json_object_is_type(t, json_type_array) && json_object_array_length(t)) {
		for (i = 0; i < json_object_array_length(t); i++)
			if (!strcmp(json_object_get_string(json_object_array_get_idx(t, i)), "none"))
				return restricted_none;
		return t;
	}
	if (!restricted_defaults) {
		restricted_defaults = json_object_new_array();
		json_object_array_add(restricted_defaults, json_object_new_string("77.88.55.242:443"));	/* ya.ru */
		json_object_array_add(restricted_defaults, json_object_new_string("87.240.132.72:443"));	/* vk.com */
	}
	return restricted_defaults;
}

/* The IPv6 targets of a list for a channel without IPv4, and when it names none the same services' IPv6 addresses: the
 * default targets are IPv4 alone, so a live IPv6-only channel was «no internet» and its session reconnected again and
 * again (a field report, 2026-12-22). An emptied restricted list stays empty. */
static json_object *reach_v6(json_object *list, bool restricted)
{
	static json_object *kept[2];
	static const char *const world[] = { "[2606:4700:4700::1111]:443", "[2001:4860:4860::8888]:443" };
	json_object *out = json_object_new_array();
	size_t i, n = json_object_array_length(list);

	for (i = 0; i < n; i++) {
		const char *t = json_object_get_string(json_object_array_get_idx(list, i));

		if (t && *t == '[')
			json_object_array_add(out, json_object_new_string(t));
	}
	if (n && !json_object_array_length(out)) {
		if (restricted)
			json_object_array_add(out, json_object_new_string("[2a02:6b8::2:242]:443"));	/* ya.ru */
		for (i = 0; !restricted && i < sizeof(world) / sizeof(world[0]); i++)
			json_object_array_add(out, json_object_new_string(world[i]));
	}
	json_object_put(kept[restricted]);
	return kept[restricted] = out;
}

static json_object *reach_list(struct reach_job *j)
{
	json_object *l = j->phase ? reach_restricted() : reach_targets();

	return j->v6only ? reach_v6(l, j->phase) : l;
}

/* A global IPv6 address and no IPv4 one, by netifd for a modem's session and by the kernel for the device itself (with
 * 464XLAT the IPv4 address is on another device, and a check bound to this one has no way out over IPv4). */
static bool reach_v6only(const char *dev, json_object *sess)
{
	json_object *nd = json_object_object_get(sess, "netifd");
	struct ifaddrs *all, *a;
	bool v4 = false, v6 = false;

	if (json_object_get_boolean(json_object_object_get(nd, "ipv6")) &&
	    !json_object_get_boolean(json_object_object_get(nd, "ipv4")))
		return true;
	if (getifaddrs(&all))
		return false;
	for (a = all; a; a = a->ifa_next) {
		if (!a->ifa_addr || !a->ifa_name || strcmp(a->ifa_name, dev))
			continue;
		if (a->ifa_addr->sa_family == AF_INET)
			v4 = true;
		else if (a->ifa_addr->sa_family == AF_INET6 &&
			 !IN6_IS_ADDR_LINKLOCAL(&((struct sockaddr_in6 *)a->ifa_addr)->sin6_addr) &&
			 !IN6_IS_ADDR_LOOPBACK(&((struct sockaddr_in6 *)a->ifa_addr)->sin6_addr))
			v6 = true;
	}
	freeifaddrs(all);
	return v6 && !v4;
}

static int uplink_period(int normal)
{
	return uplink_override_ms ? uplink_override_ms : normal;
}

json_object *uplink_state(const char *key)
{
	json_object *st;

	if (!uplinks)
		uplinks = json_object_new_object();
	if (!(st = json_object_object_get(uplinks, key))) {
		st = json_object_new_object();
		json_object_object_add(uplinks, key, st);
	}
	return st;
}

/* "1.1.1.1:443" or "[2606:4700::1111]:443" */
static bool parse_target(const char *t, struct sockaddr_storage *sa, socklen_t *len)
{
	char host[64];
	const char *colon;
	long port;
	size_t n;

	memset(sa, 0, sizeof(*sa));
	if (*t == '[') {
		const char *end = strchr(t, ']');
		if (!end || end[1] != ':' || (n = (size_t)(end - t - 1)) >= sizeof(host))
			return false;
		memcpy(host, t + 1, n);
		host[n] = 0;
		colon = end + 1;
	} else {
		if (!(colon = strrchr(t, ':')) || (n = (size_t)(colon - t)) >= sizeof(host))
			return false;
		memcpy(host, t, n);
		host[n] = 0;
	}
	port = strtol(colon + 1, NULL, 10);
	if (port <= 0 || port > 65535)
		return false;
	if (inet_pton(AF_INET, host, &((struct sockaddr_in *)sa)->sin_addr) == 1) {
		((struct sockaddr_in *)sa)->sin_family = AF_INET;
		((struct sockaddr_in *)sa)->sin_port = htons((uint16_t)port);
		*len = sizeof(struct sockaddr_in);
		return true;
	}
	if (inet_pton(AF_INET6, host, &((struct sockaddr_in6 *)sa)->sin6_addr) == 1) {
		((struct sockaddr_in6 *)sa)->sin6_family = AF_INET6;
		((struct sockaddr_in6 *)sa)->sin6_port = htons((uint16_t)port);
		*len = sizeof(struct sockaddr_in6);
		return true;
	}
	return false;
}

static void reach_close(struct reach_job *j)
{
	if (j->fd.registered)
		uloop_fd_delete(&j->fd);
	if (j->fd.fd >= 0)
		close(j->fd.fd);
	j->fd.fd = -1;
	uloop_timeout_cancel(&j->timer);
}

/*
 * R24: a modem path that answers and whose interface is in a firewall zone
 * gets one look at fw4's compiled rules per device (the reload hook's
 * fw-check verb); a miss reloads the firewall, written to the history.
 */
/*
 * R34: the carrying path that answers by IP also gets the router's resolver
 * asked (UCI core.dns_server, default 127.0.0.1:53; "none" turns it off) for
 * core.dns_name (default ya.ru, reachable under whitelists). Two failures in a
 * row make st.dns.ok false: sites will not open although the link works.
 */
#define DNS_TIMEOUT_MS 3000
struct dns_job {
	bool active;
	char key[128];
	unsigned int id;
	struct uloop_fd fd;
	struct uloop_timeout timer;
};
static struct dns_job dns_job;

const char *core_opt(const char *name, const char *dflt)
{
	json_object *core = json_object_object_get(medvemodem_uci(), "core");
	const char *v = jstr(core, name);

	return v && *v ? v : dflt;
}

static void dns_finish(bool ok, const char *error)
{
	struct dns_job *j = &dns_job;
	json_object *st = uplinks ? json_object_object_get(uplinks, j->key) : NULL, *d, *was;
	int fails;

	if (j->fd.registered)
		uloop_fd_delete(&j->fd);
	if (j->fd.fd >= 0)
		close(j->fd.fd);
	j->fd.fd = -1;
	uloop_timeout_cancel(&j->timer);
	j->active = false;
	if (!st)
		return;
	was = json_object_object_get(st, "dns");
	fails = ok ? 0 : (int)json_object_get_int(json_object_object_get(was, "fails")) + 1;
	d = json_object_new_object();
	/* one lost datagram is no verdict: false only after two failures in a row */
	json_object_object_add(d, "ok", json_object_new_boolean(ok || (fails < 2 && (!was ||
		json_object_get_boolean(json_object_object_get(was, "ok"))))));
	json_object_object_add(d, "name", json_object_new_string(core_opt("dns_name", "ya.ru")));
	if (!ok)
		json_object_object_add(d, "error", json_object_new_string(error));
	json_object_object_add(d, "fails", json_object_new_int(fails));
	json_object_object_add(d, "at", json_object_new_int64((long long)time(NULL)));
	if ((!was || json_object_get_boolean(json_object_object_get(was, "ok"))) &&
	    !json_object_get_boolean(json_object_object_get(d, "ok")))
		ULOG_WARN("the router's resolver does not answer for %s: %s\n", core_opt("dns_name", "ya.ru"), error);
	json_object_object_add(st, "dns", d);
}

static void dns_readable(struct uloop_fd *fd, unsigned int events)
{
	unsigned char buf[512];
	ssize_t n;
	int rcode = 0, r;
	char why[48];

	(void)events;
	n = recv(fd->fd, buf, sizeof(buf), 0);
	if (n < 0) {
		dns_finish(false, strerror(errno));
		return;
	}
	r = mm_dns_answer(buf, (size_t)n, dns_job.id, &rcode);
	if (r < 0)
		return;		/* not ours: keep waiting */
	snprintf(why, sizeof(why), rcode == 3 ? "no such name" : rcode == 5 ? "refused" : rcode == 2 ? "server failure" :
		 rcode ? "error code %d" : "no address in the answer", rcode);
	dns_finish(r == 1, why);
}

static void dns_timeout(struct uloop_timeout *t)
{
	(void)t;
	dns_finish(false, "no answer");
}

static void dns_start(const char *key)
{
	const char *server = core_opt("dns_server", "127.0.0.1:53");
	struct sockaddr_storage sa;
	socklen_t len;
	unsigned char q[300];
	int n, fd;

	if (dns_job.active || !strcmp(server, "none") || !parse_target(server, &sa, &len))
		return;
	memset(&dns_job, 0, sizeof(dns_job));
	snprintf(dns_job.key, sizeof(dns_job.key), "%s", key);
	dns_job.id = (unsigned int)(now_mono_ms() & 0xffff);
	n = mm_dns_query(q, sizeof(q), core_opt("dns_name", "ya.ru"), dns_job.id);
	fd = n ? socket(sa.ss_family, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0) : -1;
	if (fd < 0)
		return;
	dns_job.active = true;
	dns_job.fd.fd = fd;
	dns_job.timer.cb = dns_timeout;
	if (sendto(fd, q, (size_t)n, 0, (struct sockaddr *)&sa, len) < 0) {
		dns_finish(false, strerror(errno));
		return;
	}
	dns_job.fd.cb = dns_readable;
	uloop_fd_add(&dns_job.fd, ULOOP_READ);
	uloop_timeout_set(&dns_job.timer, DNS_TIMEOUT_MS);
}

struct fw_job {
	bool active;
	char id[128], dev[IFNAMSIZ + 1];
	struct uloop_process proc;
	struct uloop_timeout kill;	/* a hook that never ends must not hold every later check (review 2026-11-15) */
};
static struct fw_job fw_job;

static void fw_kill_fired(struct uloop_timeout *t)
{
	struct fw_job *j = container_of(t, struct fw_job, kill);

	if (j->active && j->proc.pid > 0) {
		ULOG_WARN("the firewall check of %s did not end in %d s: stopped\n", j->dev, CHILD_KILL_MS / 1000);
		kill(j->proc.pid, SIGKILL);
	}
}

static void fw_exited(struct uloop_process *p, int ret)
{
	struct fw_job *j = container_of(p, struct fw_job, proc);

	j->active = false;
	uloop_timeout_cancel(&j->kill);
	if (WIFEXITED(ret) && WEXITSTATUS(ret) == 3) {
		char detail[96];

		ULOG_WARN("firewall rules did not name %s of %s: firewall reloaded\n", j->dev, j->id);
		snprintf(detail, sizeof(detail), "firewall reloaded: its rules missed %s", j->dev);
		mm_history_add(&history, j->id, (long long)time(NULL), now_mono_ms(), "config", detail);
		history_dirty = true;
	}
}

static void fw_check(const char *id, json_object *st, const char *dev)
{
	json_object *checks = iface_checks ? json_object_object_get(iface_checks, id) : NULL;
	bool zoned = false;
	size_t i;
	pid_t pid;

	if (fw_job.active || !strcmp(reload_hook, "none") ||
	    (jstr(st, "fw_dev") && !strcmp(jstr(st, "fw_dev"), dev)))
		return;
	for (i = 0; checks && json_object_is_type(checks, json_type_array) && i < json_object_array_length(checks); i++)
		zoned = zoned || jstr(json_object_array_get_idx(checks, i), "zone");
	if (!zoned)
		return;
	json_object_object_add(st, "fw_dev", json_object_new_string(dev));
	pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		int fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
		}
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		execl(reload_hook, reload_hook, "fw-check", dev, (char *)NULL);
		_exit(127);
	}
	snprintf(fw_job.id, sizeof(fw_job.id), "%s", id);
	snprintf(fw_job.dev, sizeof(fw_job.dev), "%s", dev);
	fw_job.active = true;
	fw_job.proc.pid = pid;
	fw_job.proc.cb = fw_exited;
	uloop_process_add(&fw_job.proc);
	fw_job.kill.cb = fw_kill_fired;
	uloop_timeout_set(&fw_job.kill, CHILD_KILL_MS);
}

/*
 * A session just brought up re-registers, gets its routes and DNS: a «down» in this first minute is not the verdict
 * (the owner's bench, 2026-12-21: an FM350 after a network mode change, «no internet» said at 29 s, the internet back
 * at 49 s by itself).
 */
#ifndef RECOVERY_SETTLE_MS
#define RECOVERY_SETTLE_MS (60 * 1000LL)
#endif

/* the first verdict after a recovery that «succeeded»: a session without the internet is said, not called restored */
static void reach_after_recovery(const char *id, json_object *st, const char *level, long long now)
{
	long long at = json_object_get_int64(json_object_object_get(st, "after_recovery"));
	json_object *last = json_object_object_get(rec_state(id), "last_steps");

	if (!strcmp(level, "down") && now - at < RECOVERY_SETTLE_MS) {
		if (!json_object_object_get(st, "settle_said")) {	/* once: the next verdicts judge */
			ULOG_INFO("recovery of %s: no internet yet, the session is given %lld s to settle\n", id, (long long)(RECOVERY_SETTLE_MS / 1000));
			json_object_object_add(st, "settle_said", json_object_new_boolean(true));
		}
		return;
	}
	json_object_object_del(st, "settle_said");
	if (!strcmp(level, "down")) {
		ULOG_WARN("recovery of %s brought the session up, but the internet is still down\n", id);
		mm_history_add(&history, id, (long long)time(NULL), now, "recovery-no-internet", NULL);
		history_dirty = true;
		if (last)
			json_object_object_add(last, "internet", json_object_new_boolean(false));
	} else if (strcmp(level, "ok") && strcmp(level, "limited") && now - at < 10 * 60 * 1000LL) {
		return;		/* not judged yet */
	} else if (last && strcmp(level, "ok") == 0) {
		json_object_object_add(last, "internet", json_object_new_boolean(true));
	}
	json_object_object_del(st, "after_recovery");
}

/* the page that answers in the internet's place: the modem's own (it has no data connection), or the operator's */
static void reach_page(json_object *reach, const char *dev, const char *host)
{
	struct ifaddrs *all = NULL;
	bool own = mm_page_of_modem(host, 0, 0);

	if (!own && !getifaddrs(&all)) {
		for (struct ifaddrs *i = all; i && !own; i = i->ifa_next)
			if (i->ifa_addr && i->ifa_netmask && i->ifa_addr->sa_family == AF_INET && dev && !strcmp(i->ifa_name, dev))
				own = mm_page_of_modem(host, ntohl(((struct sockaddr_in *)(void *)i->ifa_addr)->sin_addr.s_addr),
						       ntohl(((struct sockaddr_in *)(void *)i->ifa_netmask)->sin_addr.s_addr));
		freeifaddrs(all);
	}
	json_object_object_del(reach, own ? "redirect" : "modem_page");	/* one page at a time: the last seen */
	json_object_object_add(reach, own ? "modem_page" : "redirect", json_object_new_string(host));
}

void reach_redirect_found(const char *key, const char *host)
{
	json_object *st = uplinks ? json_object_object_get(uplinks, key) : NULL, *reach = json_object_object_get(st, "reach");

	if (reach && !json_object_get_boolean(json_object_object_get(reach, "ok"))) {
		reach_page(reach, jstr(st, "dev"), host);
		uplink_saved_ms = 0;
	}
}

/*
 * The arbitration (mgr_arbiter.c, 2026-12-08). «intercepted»: the link answers the plain check, but no certificate
 * verified, no 204 came back, and something answered in the internet's place: the check says so at once, and every
 * later «ok» of the plain check is held back (reach_done) until the arbitration finds the internet again.
 */
#ifndef ARBITER_EVERY_MS
#define ARBITER_EVERY_MS (10 * 60 * 1000LL)	/* a link the arbitration let pass, asked again */
#endif
#ifndef ARBITER_AGAIN_MS
#define ARBITER_AGAIN_MS (3 * 60 * 1000LL)	/* an intercepted one: the balance paid, it comes back soon */
#endif
#ifndef ARBITER_MIN_MS
#define ARBITER_MIN_MS (60 * 1000LL)		/* never more often, whatever the plain check does */
#endif

static bool arbiter_on(void)
{
	json_object *c = core_uci();
	const char *v = c ? jstr(c, "reach_arbiter") : NULL;

	return !(v && !strcmp(v, "0"));
}

/* the last verdict of the arbitration for this path's device, or NULL */
static json_object *arbiter_of(json_object *st, const char *dev)
{
	json_object *a = json_object_object_get(st, "arbiter");
	long long age = a ? now_mono_ms() - json_object_get_int64(json_object_object_get(a, "mono")) : 0;

	/* one from before a restart, or one the helper never came back to renew, says nothing any more */
	if (a && (age < 0 || age > 3 * ARBITER_EVERY_MS)) {
		json_object_object_del(st, "arbiter");
		return NULL;
	}
	return a && jstr(a, "dev") && !strcmp(jstr(a, "dev"), dev) ? a : NULL;
}

static bool arbiter_due(json_object *st, const char *dev, const char *was, long long now)
{
	json_object *a = arbiter_of(st, dev);
	const char *v = a ? jstr(a, "verdict") : NULL;
	long long age = a ? now - json_object_get_int64(json_object_object_get(a, "mono")) : 0;

	if (!a)
		return true;
	if (age < ARBITER_MIN_MS)
		return false;
	if (v && strcmp(v, "internet") && strcmp(v, "unknown"))
		return age >= ARBITER_AGAIN_MS;
	/* back from no internet: what came back is asked at once, not after ten minutes */
	return age >= ARBITER_EVERY_MS || (was && strcmp(was, "ok"));
}

static void chanhist_dev_label(const char *dev, char *id_out, size_t id_sz, char *name_out, size_t name_sz);

/* whitelists are told apart at all (core.reach_restricted 'none' says they are not) */
bool reach_whitelist_known(void)
{
	return json_object_array_length(reach_restricted()) > 0;
}

/* a verdict that holds back the plain check's «ok»: no internet, or only the operator's whitelist */
static bool arbiter_holds(const char *v)
{
	return v && (!strcmp(v, "intercepted") || !strcmp(v, "limited"));
}

void reach_arbiter_done(const char *key, const char *dev, const char *verdict, const char *why, const char *host)
{
	json_object *st = uplinks ? json_object_object_get(uplinks, key) : NULL, *a, *prev, *reach;
	char was_buf[16], why_buf[512] = "", host_buf[64] = "";
	const char *was = NULL;
	bool quiet = false;
	long long now = now_mono_ms(), evidence = now;

	if (!st || !jstr(st, "dev") || strcmp(jstr(st, "dev"), dev) || !arbiter_on())
		return;
	prev = arbiter_of(st, dev);
	/* copied: the old verdict's object is freed when the new one takes its place */
	if (prev && jstr(prev, "verdict")) {
		snprintf(was_buf, sizeof(was_buf), "%s", jstr(prev, "verdict"));
		was = was_buf;
		if (json_object_object_get(prev, "evidence"))
			evidence = json_object_get_int64(json_object_object_get(prev, "evidence"));
		else
			evidence = json_object_get_int64(json_object_object_get(prev, "mono"));
	}
	/* silence on the plain check's own address (the owner, 2026-12-09: «после двух подряд»): the first is asked again
	 * in three minutes, the second in a row takes the link; while it is taken, silence keeps it so (only proof of the
	 * internet brings it back) and the evidence it was taken on stays */
	if (!strcmp(verdict, "silent") && was && !strcmp(was, "limited") &&
	    !json_object_get_boolean(json_object_object_get(prev, "quiet"))) {
		/* a whitelisted link's first silence is asked again too */
		snprintf(why_buf, sizeof(why_buf), "%s", jstr(prev, "why") ? jstr(prev, "why") : "");
		snprintf(host_buf, sizeof(host_buf), "%s", jstr(prev, "host") ? jstr(prev, "host") : "");
		verdict = was;
		why = why_buf;
		host = host_buf;
		quiet = true;
	} else if (!strcmp(verdict, "silent") && was && (!strcmp(was, "silent") || arbiter_holds(was))) {
		if (!strcmp(was, "intercepted")) {
			snprintf(why_buf, sizeof(why_buf), "%s", jstr(prev, "why") ? jstr(prev, "why") : "");
			snprintf(host_buf, sizeof(host_buf), "%s", jstr(prev, "host") ? jstr(prev, "host") : "");
		}
		if (!*why_buf)
			snprintf(why_buf, sizeof(why_buf), "%s",
				 "not the internet: the plain check passes, but no strict request answered twice in a row");
		verdict = "intercepted";
		why = why_buf;
		host = host_buf;
		evidence = now;
	} else if (!strcmp(verdict, "unknown") && arbiter_holds(was) && now - evidence < 3 * ARBITER_EVERY_MS) {
		/* a taken link comes back on proof of the internet only (r48 audit: a killed helper, a tunnel's FakeIP or
		 * silence on another address said «unknown» and gave it back, to be taken a minute later, and again); with no
		 * evidence either way for half an hour it is given back, so that a broken helper cannot hold it for ever */
		snprintf(why_buf, sizeof(why_buf), "%s", jstr(prev, "why") ? jstr(prev, "why") : "");
		snprintf(host_buf, sizeof(host_buf), "%s", jstr(prev, "host") ? jstr(prev, "host") : "");
		verdict = was;
		why = why_buf;
		host = host_buf;
	} else if (strcmp(verdict, "unknown") || !arbiter_holds(was)) {
		evidence = now;
	}
	a = json_object_new_object();
	json_object_object_add(a, "verdict", json_object_new_string(verdict));
	json_object_object_add(a, "dev", json_object_new_string(dev));
	json_object_object_add(a, "mono", json_object_new_int64(now));
	json_object_object_add(a, "evidence", json_object_new_int64(evidence));
	json_object_object_add(a, "at", json_object_new_int64((long long)time(NULL)));
	if (why && *why)
		json_object_object_add(a, "why", json_object_new_string(why));
	if (host && *host)
		json_object_object_add(a, "host", json_object_new_string(host));
	if (quiet)
		json_object_object_add(a, "quiet", json_object_new_boolean(true));
	json_object_object_add(st, "arbiter", a);
	reach = json_object_object_get(st, "reach");
	if (!strcmp(verdict, "intercepted")) {
		if (!(was && !strcmp(was, "intercepted")))
			ULOG_WARN("reachability through %s: the plain check passes, but %s\n", dev, why);
		if (reach && (json_object_get_boolean(json_object_object_get(reach, "ok")) || (was && !strcmp(was, "limited")))) {
			json_object_object_add(reach, "ok", json_object_new_boolean(false));
			json_object_object_del(reach, "limited");
			json_object_object_add(reach, "level", json_object_new_string("down"));
			json_object_object_add(reach, "error", json_object_new_string(why));
			json_object_object_add(reach, "arbiter", json_object_new_string("intercepted"));
			json_object_object_del(reach, "latency_ms");
			json_object_object_del(reach, "pending");
			if (host && *host)
				reach_page(reach, dev, host);
			if (strncmp(key, "dev:", 4)) {
				mm_history_add(&history, key, (long long)time(NULL), now, "internet", "down");
				history_dirty = true;
			}
			{
				char ch_id[128], ch_name[128];
				chanhist_dev_label(dev, ch_id, sizeof(ch_id), ch_name, sizeof(ch_name));
				chanhist_channel(dev, ch_id[0] ? ch_id : NULL, ch_name, "down", "intercepted", why);
			}
		}
	} else if (!strcmp(verdict, "limited")) {
		if (!(was && !strcmp(was, "limited")))
			ULOG_WARN("reachability through %s: limited (White Lists), the plain check passes, but %s\n", dev, why);
		if (reach && !json_object_get_boolean(json_object_object_get(reach, "limited"))) {
			char ch_id[128], ch_name[128];

			json_object_object_add(reach, "ok", json_object_new_boolean(false));
			json_object_object_add(reach, "limited", json_object_new_boolean(true));
			json_object_object_add(reach, "level", json_object_new_string("limited"));
			json_object_object_add(reach, "error", json_object_new_string(why));
			json_object_object_del(reach, "arbiter");
			json_object_object_del(reach, "latency_ms");
			json_object_object_del(reach, "pending");
			if (strncmp(key, "dev:", 4)) {
				mm_history_add(&history, key, (long long)time(NULL), now, "internet", "limited");
				history_dirty = true;
			}
			chanhist_dev_label(dev, ch_id, sizeof(ch_id), ch_name, sizeof(ch_name));
			chanhist_channel(dev, ch_id[0] ? ch_id : NULL, ch_name, "limited", "whitelist", why);
		}
	} else if (arbiter_holds(was)) {
		ULOG_INFO("reachability through %s: %s\n", dev, !strcmp(verdict, "internet") ?
			  "the arbitration finds the internet again" : "the arbitration finds no interception any more");
		json_object_object_add(st, "next", json_object_new_int64(now));
	}
	uplink_saved_ms = 0;
}

static void chanhist_dev_label(const char *dev, char *id_out, size_t id_sz, char *name_out, size_t name_sz)
{
	if (id_out && id_sz)
		id_out[0] = 0;
	if (name_out && name_sz)
		snprintf(name_out, name_sz, "%s", dev ? dev : "");
	if (!dev || !*dev || !uplinks)
		return;
	json_object_object_foreach(uplinks, key, st) {
		if (!jstr(st, "dev") || strcmp(jstr(st, "dev"), dev))
			continue;
		if (strncmp(key, "dev:", 4)) {
			char buf[128];
			const char *nm = daemon_modem_label(key, buf, sizeof(buf));	/* the operator's name first */

			if (id_out && id_sz)
				snprintf(id_out, id_sz, "%s", key);
			if (nm && *nm && strcmp(nm, key) && name_out && name_sz)
				snprintf(name_out, name_sz, "%s", nm);
			return;
		}
	}
}

static void reach_done(struct reach_job *j, bool ok, const char *error)
{
	json_object *st = uplink_state(j->key), *r = json_object_new_object();
	long long now = now_mono_ms();
	bool primary = !strcmp(jstr(st, "dev") ? jstr(st, "dev") : "", default_dev);
	bool limited = ok && j->phase, recheck = false;

	reach_close(j);
	json_object_object_add(r, "ok", json_object_new_boolean(ok && !limited));
	if (limited)
		json_object_object_add(r, "limited", json_object_new_boolean(true));
	json_object_object_add(r, "device", json_object_new_string(j->dev));
	/* a failure names the world target that failed last, not the restricted ones */
	if (!ok && j->phase && *j->world_target)
		json_object_object_add(r, "target", json_object_new_string(j->world_target));
	else if (*j->target)
		json_object_object_add(r, "target", json_object_new_string(j->target));
	if (ok)
		json_object_object_add(r, "latency_ms", json_object_new_int64(now - j->start));
	if (!ok || limited)
		json_object_object_add(r, "error", json_object_new_string(j->phase && *j->world_error ? j->world_error :
									 error ? error : "no answer"));
	json_object_object_add(r, "at", json_object_new_int64((long long)time(NULL)));
	json_object_object_add(r, "mono", json_object_new_int64(now));
	/* a result for the device the path has now (a session may have moved meanwhile) */
	if (jstr(st, "dev") && !strcmp(jstr(st, "dev"), j->dev)) {
		json_object *arb = strncmp(j->key, "dev:", 4) && arbiter_on() ? arbiter_of(st, j->dev) : NULL;
		json_object *prev, *v;

		/* the arbitration found something else answering in the internet's place: the plain «ok» is its answer */
		if (ok && !limited && arb && jstr(arb, "verdict") && !strcmp(jstr(arb, "verdict"), "limited")) {
			json_object_object_add(r, "ok", json_object_new_boolean(false));
			json_object_object_add(r, "limited", json_object_new_boolean(true));
			json_object_object_add(r, "error", json_object_new_string(jstr(arb, "why") ? jstr(arb, "why") : "not the internet"));
			json_object_object_del(r, "latency_ms");
		} else if (ok && !limited && arb && jstr(arb, "verdict") && !strcmp(jstr(arb, "verdict"), "intercepted")) {
			json_object_object_add(r, "ok", json_object_new_boolean(false));
			json_object_object_add(r, "error", json_object_new_string(jstr(arb, "why") ? jstr(arb, "why") : "not the internet"));
			json_object_object_add(r, "arbiter", json_object_new_string("intercepted"));
			if (jstr(arb, "host"))
				reach_page(r, j->dev, jstr(arb, "host"));
			json_object_object_del(r, "latency_ms");
		}
		prev = json_object_object_get(st, "reach");
		v = mm_reach_judge(prev, r, &recheck);
		const char *was = prev ? jstr(prev, "level") : NULL, *level = jstr(v, "level");

		if (prev ? strcmp(was ? was : "", level) : strcmp(level, "ok"))
			ULOG_INFO("reachability through %s: %s%s\n", j->dev, !strcmp(level, "ok") ? "ok via " :
				  !strcmp(level, "limited") ? "limited (White Lists), only " : "failed: ",
				  strcmp(level, "down") ? j->target : error ? error : "no answer");
		/* the internet through the modem as it changes (the owner, 2026-10-28: when the whitelists came, when the
		 * internet went), in its journal; the first verdict only when it is not the whole internet */
		if (strncmp(j->key, "dev:", 4) && (!strcmp(level, "ok") || !strcmp(level, "limited") || !strcmp(level, "down")) &&
		    (was ? strcmp(was, level) : strcmp(level, "ok"))) {
			mm_history_add(&history, j->key, (long long)time(NULL), now, "internet", level);
			history_dirty = true;
		}
		if (!strcmp(level, "ok") || !strcmp(level, "limited") || !strcmp(level, "down")) {
			char ch_id[128], ch_name[128];
			const char *why_code = !strcmp(level, "limited") ? (jstr(v, "redirect") ? "restricted" : "whitelist") :
					       !strcmp(level, "down") ? (jstr(v, "arbiter") ? "intercepted" : "no-answer") : NULL;
			chanhist_dev_label(j->dev, ch_id, sizeof(ch_id), ch_name, sizeof(ch_name));
			chanhist_channel(j->dev, ch_id[0] ? ch_id : NULL, ch_name, level, why_code,
					 strcmp(level, "ok") ? jstr(v, "error") : NULL);
		}
		/* an operator's page (r156, a tester's Tele2 SIM with no money): the TLS hello cut or answered with HTTP
		 * asks one plain HTTP request on a change of the verdict; its host stays with the check until it is ok */
		if (strncmp(j->key, "dev:", 4) && strcmp(level, "ok")) {
			const char *e = jstr(r, "error");

			/* once a bad episode: «asked» rides with the check until it is ok again (a verdict taken over from the
			 * device's own check before ModemManager named the modem counts as no change) */
			if (prev && jstr(prev, "redirect"))
				json_object_object_add(v, "redirect", json_object_new_string(jstr(prev, "redirect")));
			if (prev && jstr(prev, "modem_page"))
				json_object_object_add(v, "modem_page", json_object_new_string(jstr(prev, "modem_page")));
			if (prev && json_object_get_boolean(json_object_object_get(prev, "redirect_asked")))
				json_object_object_add(v, "redirect_asked", json_object_new_boolean(1));
			if (e && (strstr(e, "cut right after it opened") || strstr(e, "an answer that is not TLS")) &&
			    !json_object_get_boolean(json_object_object_get(v, "redirect_asked"))) {
				json_object_object_add(v, "redirect_asked", json_object_new_boolean(1));
				redirect_probe(j->key, j->dev, jstr(r, "target"));
			}
		}
		/* asked before the new check replaces the old one: was points into it */
		bool due = ok && !limited && strncmp(j->key, "dev:", 4) && arbiter_on() && arbiter_due(st, j->dev, was, now);

		json_object_object_add(st, "reach", v);
		/* the plain check passed: is it the internet (mgr_arbiter.c); a wired WAN is left to the plain check */
		if (due)
			arbiter_probe(j->key, j->dev, j->target);
		else if (!arbiter_on())
			json_object_object_del(st, "arbiter");
		if (strncmp(j->key, "dev:", 4) && json_object_object_get(st, "after_recovery"))
			reach_after_recovery(j->key, st, level, now);
		if (strncmp(j->key, "dev:", 4) && strcmp(level, "down"))
			fw_check(j->key, st, j->dev);
		if (primary && strcmp(level, "down"))
			dns_start(j->key);
		else if (!primary)
			json_object_object_del(st, "dns");
		json_object_object_add(st, "next", json_object_new_int64(now + (recheck ?
			(uplink_override_ms ? uplink_override_ms : UPLINK_RECHECK_MS) :
			uplink_period(failover_active() ? FAILOVER_PROBE_MS : primary ? UPLINK_PRIMARY_MS : UPLINK_BACKUP_MS))));
	}
	json_object_put(r);
	j->active = false;
}

static void reach_try(struct reach_job *j);

/*
 * A world target «answering» a modem's path in under 4 ms is the modem itself: the owner's E3372 without its SIM
 * (r123) took every TCP connect for its own «no service» page, 1.1.1.1 in 2 ms, and the card said «Интернет
 * работает». No radio path is that near; a wired WAN (dev:) and a local target are left alone.
 */
#define REACH_NEAR "answered in under 4 ms: the modem itself, not the internet"

static bool reach_too_near(struct reach_job *j)
{
	if (!strncmp(j->key, "dev:", 4) || !strncmp(j->target, "127.", 4) || !strncmp(j->target, "[::1]", 5))
		return false;
	/* once the modem answered for itself, every later answer of the same check is taken as its own: the owner's
	 * E3372-325 without its SIM (r131) answered 1.1.1.1 in under 4 ms and vk.com a little slower, and the card said
	 * «only the second group answers: whitelists» */
	if (now_mono_ms() - j->start < 4)
		j->near = true;
	return j->near;
}

static void reach_next(struct reach_job *j, const char *error)
{
	reach_close(j);
	j->index++;
	if (j->index < (int)json_object_array_length(reach_list(j))) {
		reach_try(j);
	} else if (!j->phase && j->near) {
		/* the modem itself answered: its «restricted» answers would be its own too (no whitelists without a SIM) */
		reach_done(j, false, REACH_NEAR);
	} else if (!j->phase && json_object_array_length(reach_restricted())) {
		snprintf(j->world_target, sizeof(j->world_target), "%s", j->target);
		snprintf(j->world_error, sizeof(j->world_error), "%s", error ? error : "no answer");
		j->phase = 1;
		j->index = 0;
		reach_try(j);
	} else {
		reach_done(j, false, error);
	}
}


/*
 * A connection to :443 proves no internet by itself: with no money on the SIM an operator accepts every TCP connection
 * to show its «top up» page (a tester's T99, MTS? 2026-11-03: 1.1.1.1:443 «connected», curl https 000, generate_204 302;
 * the path was called ok and failover flapped down/back every 45 s). A TLS server answers a ClientHello with a TLS
 * record (a handshake or an alert); an operator's page answers HTTP or cuts the connection. One small hello, no
 * certificate needed. core.reach_tls '1' asks it of every target, '0' of none; by default of :443 ones.
 */
#define REACH_NOT_TLS "an answer that is not TLS: the operator's own page (no money or a block)"
#define REACH_CUT "the connection was cut right after it opened (the operator's page or a block)"
static const unsigned char reach_hello[60] = {
	0x16, 0x03, 0x01, 0x00, 0x37,			/* a handshake record of 55 bytes */
	0x01, 0x00, 0x00, 0x33, 0x03, 0x03,		/* ClientHello of 51, TLS 1.2 */
	0x6d, 0x65, 0x64, 0x76, 0x65, 0x6d, 0x6f, 0x64, 0x65, 0x6d, 0x2d, 0x72, 0x65, 0x61, 0x63, 0x68,
	0x2d, 0x63, 0x68, 0x65, 0x63, 0x6b, 0x2d, 0x6e, 0x6f, 0x6e, 0x63, 0x65, 0x2d, 0x30, 0x30, 0x31,	/* random */
	0x00,						/* no session id */
	0x00, 0x0c, 0x13, 0x01, 0x13, 0x02, 0xc0, 0x2b, 0xc0, 0x2f, 0x00, 0x9c, 0x00, 0x2f,	/* six suites */
	0x01, 0x00					/* no compression */
};

static bool reach_wants_tls(struct reach_job *j)
{
	json_object *c = core_uci();
	const char *v = c ? jstr(c, "reach_tls") : NULL;
	size_t n = strlen(j->target);

	if (v && !strcmp(v, "1"))
		return true;
	if (v && !strcmp(v, "0"))
		return false;
	return n > 4 && !strcmp(j->target + n - 4, ":443");
}

static void reach_readable(struct uloop_fd *fd, unsigned int events)
{
	struct reach_job *j = container_of(fd, struct reach_job, fd);
	unsigned char b[5];
	ssize_t n = recv(fd->fd, b, sizeof(b), 0);

	(void)events;
	if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
		return;
	if (n >= 1 && (b[0] == 0x16 || b[0] == 0x15))
		reach_done(j, true, NULL);
	else
		reach_next(j, n > 0 ? REACH_NOT_TLS : REACH_CUT);
}

static void reach_tls_timeout(struct uloop_timeout *t)
{
	reach_next(container_of(t, struct reach_job, timer), REACH_CUT);
}

/* connected: done, or the hello first */
static void reach_connected(struct reach_job *j)
{
	if (!reach_wants_tls(j)) {
		reach_done(j, true, NULL);
		return;
	}
	if (send(j->fd.fd, reach_hello, sizeof(reach_hello), MSG_NOSIGNAL) != (ssize_t)sizeof(reach_hello)) {
		reach_next(j, REACH_CUT);
		return;
	}
	if (j->fd.registered)
		uloop_fd_delete(&j->fd);
	j->fd.cb = reach_readable;
	uloop_fd_add(&j->fd, ULOOP_READ);
	j->timer.cb = reach_tls_timeout;
	uloop_timeout_set(&j->timer, j->slow ? UPLINK_CONNECT_PPP_MS : UPLINK_CONNECT_MS);
}

static void reach_writable(struct uloop_fd *fd, unsigned int events)
{
	struct reach_job *j = container_of(fd, struct reach_job, fd);
	int err = 0;
	socklen_t len = sizeof(err);

	(void)events;
	if (getsockopt(fd->fd, SOL_SOCKET, SO_ERROR, &err, &len))
		err = errno;
	if (!err && reach_too_near(j))
		reach_next(j, REACH_NEAR);
	else if (!err)
		reach_connected(j);
	else
		reach_next(j, strerror(err));
}

static void reach_timeout(struct uloop_timeout *t)
{
	reach_next(container_of(t, struct reach_job, timer), "no answer");
}

static void reach_try(struct reach_job *j)
{
	struct sockaddr_storage sa;
	socklen_t len;
	const char *t = json_object_get_string(json_object_array_get_idx(reach_list(j), (size_t)j->index));
	int fd;

	snprintf(j->target, sizeof(j->target), "%s", t ? t : "");
	if (!t || !parse_target(t, &sa, &len)) {
		reach_next(j, "bad target");
		return;
	}
	fd = socket(sa.ss_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		reach_next(j, strerror(errno));
		return;
	}
	j->fd.fd = fd;
	if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, j->dev, (socklen_t)strlen(j->dev) + 1)) {
		reach_next(j, strerror(errno));
		return;
	}
	j->start = now_mono_ms();
	if (!connect(fd, (struct sockaddr *)&sa, len)) {
		if (reach_too_near(j))
			reach_next(j, REACH_NEAR);
		else
			reach_connected(j);
		return;
	}
	if (errno != EINPROGRESS) {
		reach_next(j, strerror(errno));
		return;
	}
	j->fd.cb = reach_writable;
	uloop_fd_add(&j->fd, ULOOP_WRITE);
	j->timer.cb = reach_timeout;
	uloop_timeout_set(&j->timer, j->slow ? UPLINK_CONNECT_PPP_MS : UPLINK_CONNECT_MS);
}

static bool reach_running(const char *key)
{
	int k;

	for (k = 0; k < UPLINK_JOBS; k++)
		if (reach_jobs[k].active && !strcmp(reach_jobs[k].key, key))
			return true;
	return false;
}

static void reach_start(const char *key, const char *dev, json_object *sess)
{
	int k;

	for (k = 0; k < UPLINK_JOBS && reach_jobs[k].active; k++)
		;
	if (k == UPLINK_JOBS)
		return;	/* all busy: the next tick tries again */
	memset(&reach_jobs[k], 0, sizeof(reach_jobs[k]));
	reach_jobs[k].active = true;
	reach_jobs[k].fd.fd = -1;
	snprintf(reach_jobs[k].key, sizeof(reach_jobs[k].key), "%s", key);
	snprintf(reach_jobs[k].dev, sizeof(reach_jobs[k].dev), "%s", dev);
	reach_jobs[k].slow = !strncmp(dev, "ppp", 3);
	reach_jobs[k].v6only = reach_v6only(dev, sess);
	if (!reach_jobs[k].slow && strncmp(key, "dev:", 4) && mm_devices) {
		json_object *at = json_object_object_get(json_object_object_get(mm_devices, key), "access_tech");
		size_t i, n = json_object_is_type(at, json_type_array) ? json_object_array_length(at) : 0;

		reach_jobs[k].slow = n > 0;
		for (i = 0; i < n; i++) {
			const char *v = json_object_get_string(json_object_array_get_idx(at, i));

			if (!v || !strncmp(v, "lte", 3) || !strcmp(v, "5gnr"))
				reach_jobs[k].slow = false;
		}
	}
	/* a router-mode stick whose own web says no SIM or no network: no probe, it would answer for itself */
	if (strncmp(key, "dev:", 4)) {
		const char *off = web_offline(mm_registry_find(&registry, key));

		if (off) {
			reach_done(&reach_jobs[k], false, off);
			return;
		}
	}
	reach_try(&reach_jobs[k]);
}

static bool read_ll(const char *dev, const char *file, long long *v)
{
	char path[PATH_MAX], line[32];

	snprintf(path, sizeof(path), "%s/%s/%s", SYS_NET, dev, file);
	if (!mm_read_line(path, line, sizeof(line)))
		return false;
	*v = strtoll(line, NULL, 10);
	return true;
}

/* the day's bucket says from when it counts: midnight when it rolled over here, else the first sample (the dashboard's
 * «Итого … с 14:05», the owner 2026-10-26) */
static void traffic_mark_from(json_object *traffic)
{
	json_object *d = json_object_object_get(traffic, "day");

	if (d && !json_object_object_get(d, "from"))
		json_object_object_add(d, "from", json_object_new_int64((long long)time(NULL)));
}

/* a wired WAN, a tunnel or PPP the failover watches or the default route goes through: its bytes as a modem's */
static void dev_traffic(json_object *st, const char *dev, long long now, const char *day, const char *month)
{
	json_object *traffic = json_object_object_get(st, "traffic");
	const char *counter = "hardware", *was;
	long long rx, tx;

	/* the port's hardware counters first: with hardware flow offload the netdev's miss the forwarded traffic (the
	 * owner's bench, r41: 60 MB on the wired WAN counted 1.5 MB) */
	if (!mm_hwstat_read(dev, &rx, &tx)) {
		counter = "netdev";
		if (!read_ll(dev, "statistics/rx_bytes", &rx) || !read_ll(dev, "statistics/tx_bytes", &tx))
			return;
	}
	if (!traffic) {
		traffic = json_object_new_object();
		json_object_object_add(st, "traffic", traffic);
	}
	/* another counter (or device) is another origin: its first sample adds nothing */
	was = jstr(traffic, "counter");
	if (!was || strcmp(was, counter) || !jstr(traffic, "dev") || strcmp(jstr(traffic, "dev"), dev))
		json_object_object_del(traffic, "last");
	json_object_object_add(traffic, "counter", json_object_new_string(counter));
	json_object_object_add(traffic, "dev", json_object_new_string(dev));
	mm_traffic_sample(traffic, rx, tx, now, false, day, month);
	traffic_mark_from(traffic);
}

/* a channel's row: today's bytes and from when they count */
static void path_traffic(json_object *p, json_object *traffic)
{
	json_object *d = json_object_object_get(traffic, "day");

	/* where a wired uplink's bytes come from: the port's own counters or the kernel's (a field check of r45 asked) */
	if (json_object_object_get(traffic, "counter")) {
		json_object_object_add(p, "counter", json_object_get(json_object_object_get(traffic, "counter")));
		if (json_object_object_get(traffic, "dev"))
			json_object_object_add(p, "counter_dev", json_object_get(json_object_object_get(traffic, "dev")));
	}
	if (!d)
		return;
	json_object_object_add(p, "today_bytes", json_object_new_int64(json_object_get_int64(json_object_object_get(d, "rx_bytes")) +
								       json_object_get_int64(json_object_object_get(d, "tx_bytes"))));
	if (json_object_object_get(d, "from"))
		json_object_object_add(p, "today_from", json_object_get(json_object_object_get(d, "from")));
}

char *slurp(const char *path)
{
	FILE *f = fopen(path, "r");
	char *buf;
	size_t n = 0, cap = 4096;

	if (!f)
		return NULL;
	buf = malloc(cap);
	while (buf) {
		size_t got = fread(buf + n, 1, cap - n - 1, f);
		char *more;

		n += got;
		if (n < cap - 1)
			break;
		/* a failed realloc keeps the old block: freed, not lost */
		if (!(more = realloc(buf, cap *= 2)))
			free(buf);
		buf = more;
	}
	if (buf)
		buf[n] = 0;
	fclose(f);
	return buf;
}

static void read_default_dev(void)
{
	char *r4 = slurp(PROC_NET_ROUTE), *r6 = slurp(PROC_NET_ROUTE6);

	if (!mm_uplink_default_dev(r4, r6, default_dev, sizeof(default_dev)))
		default_dev[0] = 0;
	free(r4);
	free(r6);
}

/* the network device of a served session, when it is connected */
const char *session_dev(json_object *sess)
{
	json_object *n = json_object_object_get(sess, "netifd");

	if (jstr(n, "l3_device"))
		return jstr(n, "l3_device");
	if (jstr(sess, "source") && !strcmp(jstr(sess, "source"), "modemmanager"))
		return jstr(sess, "interface");
	return NULL;
}

/*
 * The day and month totals of each modem: in the run directory every minute (an engine restart keeps them) and on flash
 * (the state directory) once a day and at the engine's stop, so a reboot keeps the month too (the owner, 2026-12-02:
 * «сбросом раз в сутки на флеш чтобы не терять по перезагрузке»; a power cut loses at most the day). The SIM's quota
 * book has been on flash since 2026-10-19 (mgr_quota.c).
 */
static char traffic_flashed_day[16];

/* true when written; on flash (durable) the file is synced before it replaces the old one (the r36 audit) */
static bool uplink_save_to(const char *dir, json_object *o, bool durable)
{
	char path[PATH_MAX], tmp[PATH_MAX + 8];
	const char *text = json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN);
	size_t len = strlen(text), off = 0;
	int fd;

	snprintf(path, sizeof(path), "%s/traffic.json", dir);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	mkdir(dir, 0755);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return false;
	while (off < len) {
		ssize_t w = write(fd, text + off, len - off);

		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			break;
		off += (size_t)w;
	}
	{
		bool ok = off == len && (!durable || !fsync(fd));

		ok = !close(fd) && ok;
		if (!ok) {
			unlink(tmp);
			return false;
		}
	}
	if (rename(tmp, path)) {
		unlink(tmp);
		return false;
	}
	return true;
}

static void uplink_save(bool stopping)
{
	json_object *o;
	char today[16];
	time_t now = time(NULL);
	struct tm tmv;

	if (!uplinks)
		return;
	o = json_object_new_object();
	json_object_object_foreach(uplinks, key, st) {
		json_object *t = json_object_object_get(st, "traffic"), *keep = json_object_new_object();
		if (json_object_object_get(t, "day"))
			json_object_object_add(keep, "day", json_object_get(json_object_object_get(t, "day")));
		if (json_object_object_get(t, "month"))
			json_object_object_add(keep, "month", json_object_get(json_object_object_get(t, "month")));
		if (json_object_object_length(keep))
			json_object_object_add(o, key, keep);
		else
			json_object_put(keep);
	}
	uplink_save_to(run_dir, o, false);
	localtime_r(&now, &tmv);
	strftime(today, sizeof(today), "%Y-%m-%d", &tmv);
	if (stopping || strcmp(today, traffic_flashed_day)) {
		/* the first save of a run only marks the day: what was just loaded is on flash already. A failed write (a full
		 * overlay) leaves the day unmarked: the next minute tries again (the r36 audit) */
		if (!(stopping || traffic_flashed_day[0]) || uplink_save_to(state_dir, o, true))
			snprintf(traffic_flashed_day, sizeof(traffic_flashed_day), "%s", today);
		else if (!stopping)
			ULOG_WARN("traffic: %s/traffic.json not written; tried again in a minute\n", state_dir);
	}
	json_object_put(o);
}

/* day and month totals of an earlier engine run: the run directory's (an engine restart), else the flash's (a reboot) */
static bool traffic_bucket_ok(json_object *b)
{
	const char *k = jstr(b, "key");
	json_object *rx = json_object_object_get(b, "rx_bytes"), *tx = json_object_object_get(b, "tx_bytes");

	return json_object_is_type(b, json_type_object) && k && strlen(k) >= 7 && isdigit((unsigned char)k[0]) &&
	       json_object_is_type(rx, json_type_int) && json_object_get_int64(rx) >= 0 &&
	       json_object_is_type(tx, json_type_int) && json_object_get_int64(tx) >= 0;
}

static void uplink_load(void)
{
	char path[PATH_MAX];
	json_object *o;

	snprintf(path, sizeof(path), "%s/traffic.json", run_dir);
	o = json_object_from_file(path);
	/* the RAM copy, unless it is no object (the second r36 audit): then the flash one */
	if (!json_object_is_type(o, json_type_object)) {
		json_object_put(o);
		snprintf(path, sizeof(path), "%s/traffic.json", state_dir);
		if (!(o = json_object_from_file(path)))
			return;
	}
	if (json_object_is_type(o, json_type_object)) {
		json_object_object_foreach(o, key, keep) {
			json_object *t, *day = json_object_object_get(keep, "day"), *month = json_object_object_get(keep, "month");

			/* an earlier version saved null for a modem it had not counted yet; a bucket of the wrong shape (a key that is
			 * no date, counters that are no numbers) is left out, not taken (the r36 audit) */
			if (!traffic_bucket_ok(day))
				day = NULL;
			if (!traffic_bucket_ok(month))
				month = NULL;
			if (!day && !month)
				continue;
			t = json_object_new_object();
			if (json_object_is_type(day, json_type_object))
				json_object_object_add(t, "day", json_object_get(day));
			if (json_object_is_type(month, json_type_object))
				json_object_object_add(t, "month", json_object_get(month));
			json_object_object_add(uplink_state(key), "traffic", t);
		}
	}
	json_object_put(o);
}

/*
 * R11: once a minute the kernel log (MEDVEMODEM_KMSG_FILE and
 * MEDVEMODEM_KMSG_NOW in tests) is searched for USB power trouble of each
 * modem's USB path during the last 10 minutes; absent modems included (an
 * under-powered modem may never finish enumerating).
 */
#define USB_POWER_EVERY_MS 60000
static long long usb_power_ms;

/*
 * USB autosuspend off for a modem: a suspended usbnet modem's transmit queue hangs («NETDEV WATCHDOG») and the
 * kernel's endpoint reset that follows has taken a whole USB controller down (a field report: an
 * FM350 over RNDIS on a Banana Pi R4). «auto» becomes «on» once per modem; core.usb_autosuspend '1' leaves it be.
 */

/* ---- uplink failover by route metrics (spec 20.8): off by default ---- */

#define FAILOVER_PENALTY 10000
#define FAILOVER_EVENTS 20
#define FAILOVER_MOVES 8	/* per family and turn: more routes wait for the next turn */
static json_object *fo_state;		/* dev -> {base, set?, down?, demoted?}, IPv4 */
static json_object *fo_state6;		/* the same for IPv6 */
static json_object *fo_events;		/* the last moves, newest last */
static json_object *fo_routes;		/* the IPv4 default routes of the last turn */
static struct uloop_process fo_proc;
static bool fo_running;
static long long fo_retry_ms;		/* the helper failed: no new turn before this */
#define FAILOVER_RETRY_MS 60000

json_object *core_uci(void)
{
	return json_object_object_get(medvemodem_uci(), "core");
}

/* the operator's switch (UCI medvemodem.core.failover, off unless '1') */
static bool failover_enabled(void)
{
	json_object *c = core_uci();

	return c && jstr(c, "failover") && !strcmp(jstr(c, "failover"), "1");
}

/* why the switch is on but failover does not act; NULL when it acts */
static const char *failover_blocked(void)
{
	char path[300];

	/* one owner of routing policy: mwan3 decides when it is there (spec 20.7) */
	snprintf(path, sizeof(path), "%s/mwan3", conf_dir);
	return access(path, F_OK) == 0 ? "mwan3 is installed: it owns the routing policy" : NULL;
}

bool failover_active(void)
{
	return failover_enabled() && !failover_blocked();
}

/* the modem the operator pinned (core.pin, its device_id; «Закрепить» on its card, the owner, 2026-11-20: «чтобы не
 * убегало даже если инет упал, даже если в настройках стоит автоматика») */
static const char *pin_id(void)
{
	json_object *c = core_uci();
	const char *v = c ? jstr(c, "pin") : NULL;

	return v && *v ? v : NULL;
}

/* ... its uplink's device while it has one; never with mwan3, which owns the routes */
static const char *pin_dev(void)
{
	const char *id = pin_id();
	/* a frozen pinned modem holds no traffic: failover does not move routes for it (r48 audit) */
	json_object *u = id && !frozen(id) && uplinks ? json_object_object_get(uplinks, id) : NULL;

	return u && jstr(u, "dev") && !failover_blocked() ? jstr(u, "dev") : NULL;
}

/* the plan's options: active, penalty, manual links (core.failover_manual), failback (core.failback) */
static json_object *failover_opts(bool active)
{
	json_object *c = core_uci(), *o = json_object_new_object(), *m = c ? json_object_object_get(c, "failover_manual") : NULL;
	long p = c && jstr(c, "failover_penalty") ? atol(jstr(c, "failover_penalty")) : 0;

	json_object_object_add(o, "active", json_object_new_boolean(active));
	/* above every metric a channel may have (the channel table takes 0..9999): a lower one reads as a penalty
	 * already given (failover.c), review 2026-11-15 */
	json_object_object_add(o, "penalty", json_object_new_int64(p >= 10000 && p <= 1000000 ? p : FAILOVER_PENALTY));
	if (m && json_object_is_type(m, json_type_string)) {
		json_object *one = json_object_new_array();

		json_object_array_add(one, json_object_get(m));
		json_object_object_add(o, "manual", one);
	} else {
		json_object_object_add(o, "manual", m && json_object_is_type(m, json_type_array) ? json_object_get(m) : json_object_new_array());
	}
	json_object_object_add(o, "demote", json_object_new_boolean(c && jstr(c, "failback") && !strcmp(jstr(c, "failback"), "demote")));
	json_object_object_add(o, "quota", quota_held_devs());
	if (pin_dev())
		json_object_object_add(o, "pin", json_object_new_string(pin_dev()));
	return o;
}

/*
 * Failover's memory of each route (its base, the metric it was moved to) kept in RAM across engine restarts (the owner's
 * WBR3000 on r51, 2026-12-10: a wired WAN put behind a pinned modem at 50000 -> 60000 -> 70000, +10000 at every restart
 * of the engine while pinned). A new engine took the metric it found, the penalty already given, for netifd's base and
 * gave the penalty again; the unpin then went back to that base. RAM only: a reboot gives netifd's routes afresh.
 */
static char *fo_saved;		/* the last text written: no size limit (a large fleet stopped being saved at 4 KB, the r53 audit) */
static bool fo_first_done;	/* failover's first turn of this engine has looked at netifd's metrics */
static bool fo_journal;		/* failover.json was there: an engine of r53 or later ran since the boot */
static json_object *fo_loaded, *fo_loaded6;	/* the devices the journal had: only their bases are healed */
/* with no journal, a route a whole number of penalties over netifd's metric: maybe a penalty an engine before r53 left at
 * its stop, maybe another service's route. Never taken back by itself (the r55 audit: a service's own 40100 over
 * netifd's 100 went to 100 on the first start); the dashboard shows it and «Восстановить приоритет» takes it back */
static json_object *fo_older, *fo_older6;
static bool fo_heal_bases(json_object *state, json_object *loaded, const char *only, long long penalty, json_object *routes, bool v6);

static void fo_save(void)
{
	json_object *o;
	const char *text;
	char path[PATH_MAX];

	if (!run_dir || !fo_state || snprintf(path, sizeof(path), "%s/failover.json", run_dir) >= (int)sizeof(path))
		return;
	o = json_object_new_object();
	json_object_object_add(o, "v4", json_object_get(fo_state));
	json_object_object_add(o, "v6", fo_state6 ? json_object_get(fo_state6) : json_object_new_object());
	/* the routes waiting for the operator's word: still offered after a restart (it finds the journal and looks no more) */
	if (fo_older && json_object_object_length(fo_older))
		json_object_object_add(o, "older4", json_object_get(fo_older));
	if (fo_older6 && json_object_object_length(fo_older6))
		json_object_object_add(o, "older6", json_object_get(fo_older6));
	text = json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN);
	if (!fo_saved || strcmp(text, fo_saved)) {
		/* kept when empty too: the file says an engine of r55 or later ran since the boot, so a route it has no record
		 * of is not ours (an empty journal removed made a restarted engine take an admin's route for an old penalty,
		 * the r54 audit) */
		char tmp[PATH_MAX + 8];

		mkdir(run_dir, 0755);
		snprintf(tmp, sizeof(tmp), "%s.tmp", path);
		if (json_object_to_file_ext(tmp, o, JSON_C_TO_STRING_PLAIN) || rename(tmp, path))
			goto out;
		free(fo_saved);
		fo_saved = strdup(text);
	}
out:
	json_object_put(o);
}

/* a saved state with the devices of the right shape only: an object with integer base and set per device (a file of the
 * right syntax but another shape is not taken on faith, the r53 audit); a new object. An entry with a base and no set
 * is a route failover left alone (failover.h: "set" is optional): not taken over, as since r53 (a restart reads its
 * base from netifd again; taken over, a route left at an older engine's penalty was healed without the operator's
 * word), and not warned about either (2026-12-17: five warnings on every restart of the bench) */
static json_object *fo_state_checked(json_object *v)
{
	json_object *out = json_object_new_object();

	json_object_object_foreach(v, dev, st) {
		json_object *b = json_object_object_get(st, "base"), *t = json_object_object_get(st, "set");

		if (*dev && json_object_is_type(st, json_type_object) && !t && json_object_is_type(b, json_type_int))
			continue;
		if (!*dev || strlen(dev) > IFNAMSIZ || !json_object_is_type(st, json_type_object) ||
		    !json_object_is_type(b, json_type_int) || !json_object_is_type(t, json_type_int) ||
		    json_object_get_int64(b) < 0 || json_object_get_int64(t) < 0) {
			ULOG_WARN("failover: the saved state of %s is not of the expected shape; left out\n", dev);
			continue;
		}
		json_object_object_add(out, dev, json_object_get(st));
	}
	return out;
}

/* the memory a previous engine left, once, before failover's first look at the routes */
static void fo_load(void)
{
	static bool loaded;
	json_object *o, *v;
	char path[PATH_MAX];

	if (loaded || !run_dir || snprintf(path, sizeof(path), "%s/failover.json", run_dir) >= (int)sizeof(path))
		return;
	loaded = true;
	fo_journal = !access(path, F_OK);
	if (!(o = json_object_from_file(path)))
		return;
	if ((v = json_object_object_get(o, "v4")) && json_object_is_type(v, json_type_object) && !fo_state)
		fo_state = fo_state_checked(v);
	if ((v = json_object_object_get(o, "v6")) && json_object_is_type(v, json_type_object) && !fo_state6)
		fo_state6 = fo_state_checked(v);
	if ((v = json_object_object_get(o, "older4")) && json_object_is_type(v, json_type_object) && !fo_older)
		fo_older = fo_state_checked(v);
	if ((v = json_object_object_get(o, "older6")) && json_object_is_type(v, json_type_object) && !fo_older6)
		fo_older6 = fo_state_checked(v);
	if (fo_state)
		json_object_deep_copy(fo_state, &fo_loaded, NULL);
	if (fo_state6)
		json_object_deep_copy(fo_state6, &fo_loaded6, NULL);
	json_object_put(o);
	if (fo_state)
		ULOG_INFO("failover: the routes' bases kept by the previous engine taken over\n");
}

/* the IPv6 default routes of the main table (the proc file mixes every table) */
static json_object *failover_routes6(void)
{
#ifdef MM_ROUTE6_MAIN
	char *r6 = slurp(MM_ROUTE6_MAIN);	/* tests: the table as a file */
#else
	char *r6 = mm_failover_main6();
#endif
	json_object *r = mm_failover_routes6(r6);

	free(r6);
	return r;
}

static json_object *fo_reasons;		/* dev -> {reason, since}: kept from the move away to the move back */
static bool rr_running;			/* route_repair's helper runs (failover waits for it) */
static char fo_switch_from[IFNAMSIZ + 1], fo_switch_to[IFNAMSIZ + 1];	/* the carrier the running moves change */
static char fo_switch_reason[32], fo_switch_detail[64];

/* a channel with a default route in the kernel, IPv4 or IPv6 */
static bool dev_routed(const char *dev)
{
	char *r4 = slurp(PROC_NET_ROUTE);
	json_object *all[2] = { mm_failover_routes(r4 ? r4 : ""), failover_routes6() };
	bool found = false;

	free(r4);
	for (int k = 0; k < 2; k++) {
		for (size_t i = 0; all[k] && i < json_object_array_length(all[k]); i++) {
			const char *d = jstr(json_object_array_get_idx(all[k], i), "dev");

			found = found || (d && !strcmp(d, dev));
		}
		json_object_put(all[k]);
	}
	return found;
}

static void failover_exited(struct uloop_process *p, int ret)
{
	(void)p;
	fo_running = false;
	if (!ret && *fo_switch_from && *fo_switch_to) {
		char fn[128], tn[128];
		chanhist_dev_label(fo_switch_from, NULL, 0, fn, sizeof(fn));
		chanhist_dev_label(fo_switch_to, NULL, 0, tn, sizeof(tn));
		chanhist_switch(fo_switch_from, fn, fo_switch_to, tn,
				fo_switch_reason[0] ? fo_switch_reason : "no_answer",
				fo_switch_detail[0] ? fo_switch_detail : NULL);
		carrier_switched(fo_switch_from, fo_switch_to, "failover");
	}
	fo_switch_from[0] = fo_switch_to[0] = fo_switch_reason[0] = fo_switch_detail[0] = 0;
	if (ret) {
		/* a route the helper cannot move would be planned again every turn */
		fo_retry_ms = now_mono_ms() + FAILOVER_RETRY_MS;
		ULOG_WARN("failover: the route helper ended with status %d, next turn in %d s\n", ret, FAILOVER_RETRY_MS / 1000);
	}
}

/* a helper in its own process group, stdin and stdout on /dev/null (stderr reaches the log) */
pid_t failover_exec(const char *const *argv)
{
	pid_t pid = fork();

	if (pid == 0) {
		int fd = open("/dev/null", O_RDWR);

		setpgid(0, 0);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			if (fd > 2)
				close(fd);
		}
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		execv(argv[0], (char *const *)argv);
		_exit(127);
	}
	/* and in the parent too: a kill(-pid) before the child ran its setpgid found no group (the r53 audit) */
	if (pid > 0)
		setpgid(pid, pid);
	return pid;
}

/* argv: helper, then dev from to per move, the IPv6 ones after -6 */
/* waitpid that a signal does not cut short: a SIGCHLD of another child or a second SIGTERM returned EINTR and the
 * engine went on (stopped) while the route helper still ran (the failover tests' flake under load, r84) */
static pid_t wait_child(pid_t pid, int *status)
{
	pid_t r;

	while ((r = waitpid(pid, status, 0)) < 0 && errno == EINTR)
		;
	return r;
}

/* the same with a time limit (the engine's stop: an `ip` stuck on netlink must not hold it for ever, the r55 audit):
 * over it, the child's group is killed and reaped; -1 */
static pid_t wait_child_for(pid_t pid, int *status, int ms)
{
	long long end = now_mono_ms() + ms;
	pid_t r;

	for (;;) {
		r = waitpid(pid, status, WNOHANG);
		if (r == pid || (r < 0 && errno != EINTR))
			return r;
		if (now_mono_ms() >= end)
			break;
		usleep(10000);
	}
	ULOG_WARN("the route helper %d ran over %d s: stopped\n", (int)pid, ms / 1000);
	kill(-pid, SIGKILL);
	kill(pid, SIGKILL);
	wait_child(pid, NULL);
	return -1;
}

static pid_t failover_spawn(json_object *moves, json_object *moves6)
{
	const char *argv[2 * 3 * FAILOVER_MOVES + 4];
	char nums[2 * FAILOVER_MOVES][2][24];
	json_object *fam[2] = { moves, moves6 };
	int n = 0, k = 0, f;
	size_t i;

	argv[n++] = route_helper;
	for (f = 0; f < 2; f++) {
		if (!fam[f] || !json_object_array_length(fam[f]))
			continue;
		if (f)
			argv[n++] = "-6";
		for (i = 0; i < json_object_array_length(fam[f]) && i < FAILOVER_MOVES; i++, k++) {
			json_object *m = json_object_array_get_idx(fam[f], i);

			snprintf(nums[k][0], sizeof(nums[k][0]), "%lld", (long long)json_object_get_int64(json_object_object_get(m, "from")));
			snprintf(nums[k][1], sizeof(nums[k][1]), "%lld", (long long)json_object_get_int64(json_object_object_get(m, "to")));
			argv[n++] = jstr(m, "dev");
			argv[n++] = nums[k][0];
			argv[n++] = nums[k][1];
		}
	}
	argv[n] = NULL;
	return failover_exec(argv);
}

/* ---- the carrier switched: the old channel's tracked connections go, the hooks hear it (spec 20.8) ---- */
json_object *failover_reason_of_dev(const char *dev)
{
	json_object *entry = fo_reasons && dev ? json_object_object_get(fo_reasons, dev) : NULL;

	return entry ? json_object_object_get(entry, "reason") : NULL;
}

static const char *failover_why_text(const char *why)
{
	return !strcmp(why, "down") ? "has no internet, traffic steered away" :
	       !strcmp(why, "manual") ? "is a manual link, kept behind the others" :
	       !strcmp(why, "demoted") ? "answers again, kept last until the operator takes it back" :
	       !strcmp(why, "quota") ? "its SIM spent the monthly quota, kept behind the others" :
	       !strcmp(why, "limited") ? "limited (White Lists), another link carries the traffic" :
	       !strcmp(why, "back") ? "answers again, its priority restored" :
	       !strcmp(why, "pinned") ? "is pinned: it alone carries the traffic" :
	       !strcmp(why, "pin") ? "waits behind the pinned modem" :
	       !strcmp(why, "unpinned") ? "the pin taken off, its priority restored" : "restored (failover off or one uplink left)";
}

/*
 * Why a channel lost the traffic (the owner, 2026-11-20: «продумай где писать причину ухода на резерв и откуда брать»),
 * as the engine knows it at the move, the deepest cause first: the modem gone from USB or under recovery, its session
 * down (netifd's code), the first broken link of its chain (SIM, registration, session), a wired link without carrier;
 * else what the reach check said. {code, detail?, target?, error?}: the codes are the chain's (mm_chain) and a few more
 * (recovery, paused, no-link). A new object.
 */

static json_object *failover_reason(const char *dev)
{
	json_object *o = json_object_new_object(), *st = NULL, *reach = NULL;
	const char *id = NULL, *code = NULL;
	char detail[64] = "";

	if (uplinks) {
		json_object_object_foreach(uplinks, k, v)
			if (!id && jstr(v, "dev") && !strcmp(jstr(v, "dev"), dev)) {
				id = k;
				st = v;
			}
	}
	reach = st ? json_object_object_get(st, "reach") : NULL;
	if (id && strncmp(id, "dev:", 4)) {
		json_object *rec = mm_registry_find(&registry, id);

		if (!rec || !json_object_get_boolean(json_object_object_get(rec, "present"))) {
			code = "absent";
		} else if (rec_busy(id)) {
			code = "recovery";
		} else {
			json_object *srv = served(rec), *conn = json_object_object_get(srv, "connection");
			json_object *de = json_object_object_get(conn, "deactivated"), *dg = json_object_object_get(srv, "diagnosis");

			if (frozen(id) || (de && jstr(de, "by") && !strcmp(jstr(de, "by"), "operator"))) {
				code = "paused";
			} else if (de) {
				code = "session-failed";
				if (jstr(de, "why"))
					snprintf(detail, sizeof(detail), "%s", jstr(de, "why"));
			} else if (dg && !json_object_get_boolean(json_object_object_get(dg, "ok")) && jstr(dg, "reason") && jstr(dg, "link") &&
				   strcmp(jstr(dg, "link"), "internet") && strcmp(jstr(dg, "link"), "dns")) {
				static char held[32];

				snprintf(held, sizeof(held), "%s", jstr(dg, "reason"));
				code = held;
			}
			json_object_put(srv);
		}
	} else {
		char path[300], *c;

		snprintf(path, sizeof(path), "%s/%s/carrier", SYS_NET, dev);
		if ((c = slurp(path)) && c[0] == '0')
			code = "no-link";
		free(c);
	}
	if (!code && reach && jstr(reach, "modem_page"))
		code = "modem-offline";
	if (!code)
		code = reach && json_object_get_boolean(json_object_object_get(reach, "limited")) ?
		       (jstr(reach, "redirect") ? "restricted" : "whitelist") : "no-answer";
	json_object_object_add(o, "code", json_object_new_string(code));
	if (*detail)
		json_object_object_add(o, "detail", json_object_new_string(detail));
	if (reach && jstr(reach, "target"))
		json_object_object_add(o, "target", json_object_new_string(jstr(reach, "target")));
	if (reach && jstr(reach, "error"))
		json_object_object_add(o, "error", json_object_new_string(jstr(reach, "error")));
	return o;
}

/* the cause failover keeps for an uplink (its key: a device_id or "dev:<netdev>"), or NULL: the alerts say it */
const char *failover_cause_of(const char *key)
{
	json_object *st = key && uplinks ? json_object_object_get(uplinks, key) : NULL;
	json_object *k = st && jstr(st, "dev") && fo_reasons ? json_object_object_get(fo_reasons, jstr(st, "dev")) : NULL;

	return k ? jstr(json_object_object_get(k, "reason"), "code") : NULL;
}

static void failover_record(json_object *moves, bool v6)
{
	size_t i;

	for (i = 0; i < json_object_array_length(moves) && i < FAILOVER_MOVES; i++) {
		json_object *m = json_object_array_get_idx(moves, i), *e = json_object_get(m);

		const char *why = jstr(m, "why") ? jstr(m, "why") : "?";
		json_object *kept = fo_reasons ? json_object_object_get(fo_reasons, jstr(m, "dev")) : NULL;
		long long now_s = (long long)time(NULL), away_s = -1;

		json_object_object_add(e, "at", json_object_new_int64(now_s));
		if (v6)
			json_object_object_add(e, "ipv6", json_object_new_boolean(1));
		/* the cause, taken once at the move away and kept until the move back, which says how long it lasted */
		if (!strcmp(why, "down") || !strcmp(why, "limited")) {
			if (!kept) {
				if (!fo_reasons)
					fo_reasons = json_object_new_object();
				kept = json_object_new_object();
				json_object_object_add(kept, "reason", failover_reason(jstr(m, "dev")));
				json_object_object_add(kept, "since", json_object_new_int64(now_s));
				json_object_object_add(fo_reasons, jstr(m, "dev"), kept);
			}
			json_object_object_add(e, "reason", json_object_get(json_object_object_get(kept, "reason")));
		} else if (kept && (!strcmp(why, "back") || !strcmp(why, "off") || !strcmp(why, "demoted"))) {
			away_s = now_s - json_object_get_int64(json_object_object_get(kept, "since"));
			json_object_object_add(e, "reason", json_object_get(json_object_object_get(kept, "reason")));
			json_object_object_add(e, "away_s", json_object_new_int64(away_s));
			if (!v6)
				json_object_object_del(fo_reasons, jstr(m, "dev"));
		}
		ULOG_WARN("failover: %s%s %s%s%s (metric %lld -> %lld)\n", jstr(m, "dev"), v6 ? " (IPv6)" : "", failover_why_text(jstr(m, "why")),
			  json_object_object_get(e, "reason") ? ": " : "",
			  json_object_object_get(e, "reason") ? jstr(json_object_object_get(e, "reason"), "code") : "",
			  (long long)json_object_get_int64(json_object_object_get(m, "from")),
			  (long long)json_object_get_int64(json_object_object_get(m, "to")));
		broadcast("medvemodem.failover", e);
		/* in the journal of the modem whose route it is: «why dev» */
		if (!v6 && uplinks) {
			json_object_object_foreach(uplinks, id, st) {
				char d[96];

				if (!strncmp(id, "dev:", 4) || !jstr(st, "dev") || strcmp(jstr(st, "dev"), jstr(m, "dev")))
					continue;
				/* «why dev [cause] [seconds away]»: the readers (LuCI, the bot, evtext.c) take the first two alone too */
				json_object *rs = json_object_object_get(e, "reason");

				if (away_s >= 0)
					snprintf(d, sizeof(d), "%s %s %s %llds", why, jstr(m, "dev"), rs ? jstr(rs, "code") : "-", away_s);
				else if (rs)
					snprintf(d, sizeof(d), "%s %s %s", why, jstr(m, "dev"), jstr(rs, "code"));
				else
					snprintf(d, sizeof(d), "%s %s", why, jstr(m, "dev"));
				mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "failover", d);
				history_dirty = true;
			}
		}
		json_object_array_add(fo_events, e);
		while (json_object_array_length(fo_events) > FAILOVER_EVENTS)
			json_object_array_del_idx(fo_events, 0, 1);
	}
}

/* ---- DNS follows the traffic (R35): the dead links' servers leave dnsmasq's list ---- */

#ifndef MM_RESOLV_AUTO
#define MM_RESOLV_AUTO "/tmp/resolv.conf.d/resolv.conf.auto"
#endif
static char fo_dns_applied[256];	/* the devices the helper last ran with, " a b" */
static long long fo_dns_mtime;		/* netifd's file as the helper left it */
static struct uloop_process fo_dns_proc;
static bool fo_dns_running;

/* on with failover unless core.failover_dns '0' */
static bool failover_dns_enabled(void)
{
	json_object *c = core_uci();

	return !(c && jstr(c, "failover_dns") && !strcmp(jstr(c, "failover_dns"), "0"));
}

static long long resolv_mtime(void)
{
	struct stat sb;

	return stat(MM_RESOLV_AUTO, &sb) ? 0 : (long long)sb.st_mtim.tv_sec * 1000000000LL + sb.st_mtim.tv_nsec;
}

static void failover_dns_exited(struct uloop_process *p, int ret)
{
	(void)p;
	fo_dns_running = false;
	fo_dns_mtime = resolv_mtime();
	if (ret)
		ULOG_WARN("failover: the DNS helper ended with status %d\n", ret);
}

/* dns-follow next to the route helper, with the given devices */
static pid_t failover_dns_spawn(const char *devs)
{
	const char *argv[2 + 16];
	char path[PATH_MAX], list[sizeof(fo_dns_applied)], *save = NULL, *w;
	const char *slash = strrchr(route_helper, '/');
	int n = 0;

	snprintf(path, sizeof(path), "%.*sdns-follow", slash ? (int)(slash - route_helper + 1) : 0, route_helper);
	snprintf(list, sizeof(list), "%s", devs);
	argv[n++] = path;
	for (w = strtok_r(list, " ", &save); w && n < 17; w = strtok_r(NULL, " ", &save))
		argv[n++] = w;
	argv[n] = NULL;
	return failover_exec(argv);
}

/* after a turn: the links steered away as dead, and netifd's file rewritten since the last run */
static void failover_dns(bool active)
{
	char dead[sizeof(fo_dns_applied)] = "";
	size_t used = 0;
	pid_t pid;

	if (fo_dns_running)
		return;
	if (active && failover_dns_enabled() && fo_state) {
		json_object_object_foreach(fo_state, dev, st) {
			if (json_object_object_get(st, "down") && json_object_object_get(st, "set") && strlen(dev) + 2 < sizeof(dead) - used)
				used += (size_t)snprintf(dead + used, sizeof(dead) - used, " %s", dev);
		}
	}
	if (!strcmp(dead, fo_dns_applied) && (!*dead || resolv_mtime() == fo_dns_mtime))
		return;
	if ((pid = failover_dns_spawn(dead)) > 0) {
		fo_dns_running = true;
		fo_dns_proc.pid = pid;
		fo_dns_proc.cb = failover_dns_exited;
		uloop_process_add(&fo_dns_proc);
		snprintf(fo_dns_applied, sizeof(fo_dns_applied), "%s", dead);
	}
}

/* the reach verdict of the carrier (the default route's device); NULL before its first */
static const char *carrier_level(void)
{
	const char *level = NULL;

	if (*default_dev && uplinks) {
		json_object_object_foreach(uplinks, key, st) {
			json_object *r = json_object_object_get(st, "reach");

			(void)key;
			if (jstr(st, "dev") && !strcmp(jstr(st, "dev"), default_dev) && r && jstr(r, "level"))
				level = jstr(r, "level");
		}
	}
	return level;
}

/* one turn after the reach checks: decide, then move the routes in a worker */
static void failover_turn(void)
{
	json_object *levels, *moves, *moves6, *routes6, *opts;
	char *r4;
	bool active = failover_active();

	fo_load();
	if (fo_running || rr_running || priority_live_moving() || now_mono_ms() < fo_retry_ms ||
	    (fo_first_done && !active && !pin_dev() && (!fo_state || !json_object_object_length(fo_state)) && (!fo_state6 || !json_object_object_length(fo_state6)) &&
	     !*fo_dns_applied))
		return;
	if (!fo_state)
		fo_state = json_object_new_object();
	if (!fo_state6)
		fo_state6 = json_object_new_object();
	if (!fo_events)
		fo_events = json_object_new_array();
	r4 = slurp(PROC_NET_ROUTE);
	json_object_put(fo_routes);
	fo_routes = mm_failover_routes(r4);
	free(r4);
	routes6 = failover_routes6();
	/* IPv6 follows the device's verdict: the checks run over IPv4 */
	levels = json_object_new_object();
	if (uplinks) {
		json_object_object_foreach(uplinks, key, st) {
			json_object *r = json_object_object_get(st, "reach");

			(void)key;
			if (jstr(st, "dev") && r && jstr(r, "level"))
				json_object_object_add(levels, jstr(st, "dev"), json_object_new_string(jstr(r, "level")));
		}
	}
	opts = failover_opts(active);
	/* once per engine: routes a previous engine left moved (before r53 its stop kept the pin's penalties) */
	if (!fo_first_done) {
		long long penalty = json_object_get_int64(json_object_object_get(opts, "penalty"));

		/* spent only by a pass that read netifd: a failed dump (netifd not answering yet at boot) leaves it for the next
		 * turn, the only migration of a previous engine's moves (the r53 audit) */
		static long long first_at;

		if (!first_at)
			first_at = now_mono_ms();
		/* a device still down after 10 min (gone for good) ends the look too: no dump each turn for ever */
		fo_first_done = (fo_heal_bases(fo_state, fo_loaded, NULL, penalty, fo_routes, false) &
				 fo_heal_bases(fo_state6, fo_loaded6, NULL, penalty, routes6, true)) ||
				now_mono_ms() - first_at > 600000;
	}
	moves = mm_failover_plan(fo_routes, levels, fo_state, opts);
	moves6 = mm_failover_plan(routes6, levels, fo_state6, opts);
	json_object_put(opts);
	json_object_put(levels);
	json_object_put(routes6);
	if (json_object_array_length(moves) || json_object_array_length(moves6)) {
		/* the IPv4 carrier these moves change, told once they stand */
		const char *top0 = mm_failover_top(fo_routes, NULL), *top1 = mm_failover_top(fo_routes, moves);
		pid_t pid;

		fo_switch_from[0] = fo_switch_to[0] = fo_switch_reason[0] = fo_switch_detail[0] = 0;
		if (top0 && top1 && strcmp(top0, top1) && strlen(top0) <= IFNAMSIZ && strlen(top1) <= IFNAMSIZ) {
			const char *why_r = "no_answer", *det = NULL, *pd = pin_dev();
			size_t mi;

			snprintf(fo_switch_from, sizeof(fo_switch_from), "%s", top0);
			snprintf(fo_switch_to, sizeof(fo_switch_to), "%s", top1);
			if (pd && !strcmp(pd, top1)) {
				why_r = "pin";
				det = "pin";
			} else {
				for (mi = 0; mi < json_object_array_length(moves); mi++) {
					json_object *mv = json_object_array_get_idx(moves, mi);
					const char *md = jstr(mv, "dev"), *mw = jstr(mv, "why");
					if (!md || !mw)
						continue;
					if (!strcmp(md, top0)) {
						if (!strcmp(mw, "limited")) { why_r = "limited"; det = "whitelist"; break; }
						if (!strcmp(mw, "quota")) { why_r = "quota"; det = "quota"; break; }
						if (!strcmp(mw, "manual")) { why_r = "manual"; det = "failover_manual"; break; }
						if (!strcmp(mw, "pin")) { why_r = "pin"; det = "pin"; break; }
						if (!strcmp(mw, "down")) { why_r = "no_answer"; det = "down"; break; }
					} else if (!strcmp(md, top1) && (!strcmp(mw, "back") || !strcmp(mw, "off"))) {
						why_r = "failback";
						det = mw;
					}
				}
			}
			snprintf(fo_switch_reason, sizeof(fo_switch_reason), "%s", why_r);
			if (det)
				snprintf(fo_switch_detail, sizeof(fo_switch_detail), "%s", det);
		}
		pid = failover_spawn(moves, moves6);
		if (pid > 0) {
			fo_running = true;
			fo_proc.pid = pid;
			fo_proc.cb = failover_exited;
			uloop_process_add(&fo_proc);
		}
		failover_record(moves, false);
		failover_record(moves6, true);
	}
	json_object_put(moves);
	json_object_put(moves6);
	fo_save();
	failover_dns(active);
}

/*
 * A connected modem whose interface netifd holds up with an IPv4 default route, while the kernel has none through its
 * device (the owner's T99W175 on r153, 2026-11-04: «резерв готов · нет маршрута по умолчанию», «100 / —»; the traffic
 * never came back to it, not by failover, not by the order). netifd adds a route with NLM_F_REPLACE: an interface
 * brought up again (the HiLink's recovery at 13:48) with the metric netifd still keeps — «Сделать основным» moves the
 * live routes only, without a reload — replaced the T99's default route of that metric. The route goes back as netifd
 * has it, at the configured metric or the first free one above it; failover takes it as the base. Seen on two passes
 * in a row, so an ifup on its way is not raced.
 */
json_object *route_lost;	/* device_id -> passes seen without the route */
static json_object *uplink_srv(json_object *rec, const char *id);

static json_object *route_warned;	/* device ids told «the helper could not add it» until their route is back */
static json_object *route_backoff;	/* device id -> monotonic ms before which no new --add is tried after a failure */

/*
 * The helper runs asynchronously under a deadline (Astra's r50 audit, 2026-12-13): it was waited for in place, and a hung
 * `ip` held the whole event loop (ubus, the other modems) with it. A failure waits ROUTE_RETRY_MS before the next try;
 * a device that is down or without an IPv4 address is not tried at all (the FM350 on OPIZ3, 2026-12-12: «Device for
 * nexthop is not up» every 10 s while its eth1 was a new, down netdev after a USB hub drop).
 */
#define ROUTE_DEADLINE_MS 10000
#define ROUTE_RETRY_MS 60000
static struct uloop_process rr_proc;
static struct uloop_timeout rr_deadline;
static char rr_id[256], rr_dev[IFNAMSIZ + 1], rr_iface[64], rr_metric[24];
static unsigned rr_ifindex;	/* rr_dev's index at the start: a new device of the same name is not the one repaired */

/* the device is up and has an IPv4 address in the kernel (not netifd's memory of one) */
static bool route_dev_live(const char *dev)
{
	struct ifreq ifr;
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	bool ok = false;

	if (fd < 0 || strlen(dev) >= sizeof(ifr.ifr_name)) {
		if (fd >= 0)
			close(fd);
		return false;
	}
	memset(&ifr, 0, sizeof(ifr));
	snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", dev);
	if (!ioctl(fd, SIOCGIFFLAGS, &ifr) && (ifr.ifr_flags & IFF_UP)) {
		memset(&ifr.ifr_addr, 0, sizeof(ifr.ifr_addr));
		ifr.ifr_addr.sa_family = AF_INET;
		ok = !ioctl(fd, SIOCGIFADDR, &ifr);
	}
	close(fd);
	return ok;
}

static void route_repair_failed(const char *why)
{
	json_object_object_add(route_backoff, rr_id, json_object_new_int64(now_mono_ms() + ROUTE_RETRY_MS));
	if (!json_object_object_get_ex(route_warned, rr_id, NULL)) {
		/* said once until the route is back: the device may be down while ModemManager connects the modem (the owner's
		 * bench on r35, 2026-12-02: «Nexthop device is not up») */
		ULOG_WARN("route %s: %s (%s) has no default route and the helper could not add it (%s; said once)\n",
			  rr_id, rr_dev, rr_iface, why);
		json_object_object_add(route_warned, rr_id, json_object_new_boolean(1));
	}
}

static void route_repair_exited(struct uloop_process *p, int ret)
{
	(void)p;
	uloop_timeout_cancel(&rr_deadline);
	rr_running = false;
	/* the session moved on meanwhile (another netdev, down): the route was added for a binding gone; said as a failure,
	 * the next pass looks again (the r52 audit) */
	if (WIFEXITED(ret) && WEXITSTATUS(ret) == 0) {
		json_object *s = json_object_object_get(sessions, rr_id);
		const char *now_dev = jstr(json_object_object_get(s, "netifd"), "l3_device");

		if (!jstr(s, "state") || strcmp(jstr(s, "state"), "connected") || !now_dev || strcmp(now_dev, rr_dev) ||
		    !rr_ifindex || if_nametoindex(rr_dev) != rr_ifindex) {
			route_repair_failed("the session moved to another device meanwhile");
			return;
		}
	}
	if (WIFEXITED(ret) && WEXITSTATUS(ret) == 0) {
		ULOG_WARN("route %s: %s (%s) had no default route while netifd holds it up; added back at metric %s\n",
			  rr_id, rr_dev, rr_iface, rr_metric);
		mm_history_add(&history, rr_id, (long long)time(NULL), now_mono_ms(), "route", "default route restored");
		history_dirty = true;
		json_object_object_del(route_warned, rr_id);
		json_object_object_del(route_backoff, rr_id);
	} else {
		route_repair_failed(WIFSIGNALED(ret) ? "stopped at its deadline" : "it failed");
	}
}

static void route_repair_deadline(struct uloop_timeout *t)
{
	(void)t;
	if (rr_running && rr_proc.pid > 0)
		kill(-rr_proc.pid, SIGKILL);	/* its own process group: `ip` with it */
}

/*
 * A native session (proto medvemodem) whose network device went away under it. The handler declares no_device, so
 * netifd neither sees the netdev go nor takes the interface down: the FM350 on OPIZ3 (2026-12-12) stayed «up» 16 h on
 * a new, down eth1 after a USB hub drop, and recovery saw only «no internet» (Astra's r50 audit: session_stuck waits for
 * failed/down/disconnected). The device the session came up on is remembered by its ifindex; gone, replaced by another
 * netdev of the same name, down, or without the IPv4 address netifd gave it, on two passes in a row (20 s), the session
 * is failed, and the watch's session_stuck restarts the engine's own interface. A frozen modem and one in a bring-up
 * are left alone; a session taken down by hand is not «connected» here.
 */
static json_object *native_ifx;		/* device id -> the ifindex its connected native session came up on (-1: unknown) */
static json_object *native_dead;	/* device id -> passes seen dead */
static json_object *native_redo;	/* device id -> {dev, first}: a failed session to bring up again at once */
#define NATIVE_REDO_MS 60000

/* a session failed on a replaced netdev waits to be brought up: the engine's own AT reads on its modem hold off */
bool native_redo_waits(const char *id)
{
	json_object *v = native_redo ? json_object_object_get(native_redo, id) : NULL;

	return v && now_mono_ms() - json_object_get_int64(json_object_object_get(v, "first")) <= NATIVE_REDO_MS;
}

static const char *native_dead_why(const char *dev, long long rec, bool v4)
{
	char path[PATH_MAX], line[32];
	long long idx = -1;
	struct ifreq ifr;
	int fd;
	const char *why = NULL;

	snprintf(path, sizeof(path), "%s/%s", SYS_NET, dev);
	if (access(path, F_OK))
		return "its network device is gone";
	if (rec >= 0 && read_ll(dev, "ifindex", &idx) && idx != rec)
		return "its network device was replaced (the modem came back on USB)";
	snprintf(path, sizeof(path), "%s/%s/flags", SYS_NET, dev);
	if (mm_read_line(path, line, sizeof(line)) && !(strtoll(line, NULL, 0) & IFF_UP))
		return "its network device is down";
	/* the address: only a device the kernel knows (not a test's sysfs stand-in) */
	if (!v4 || strlen(dev) >= sizeof(ifr.ifr_name) || (fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0)) < 0)
		return NULL;
	memset(&ifr, 0, sizeof(ifr));
	snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", dev);
	if (!ioctl(fd, SIOCGIFFLAGS, &ifr)) {
		memset(&ifr.ifr_addr, 0, sizeof(ifr.ifr_addr));
		ifr.ifr_addr.sa_family = AF_INET;
		if (ioctl(fd, SIOCGIFADDR, &ifr))
			why = "its network device has no IPv4 address";
	}
	close(fd);
	return why;
}

/*
 * A session failed here is brought up again as soon as its modem is back, not after the watch's session_stuck threshold
 * (the owner's OPIZ3 on r56, 2026-12-15: a hub drop, the FM350's eth1 replaced at 15:09:13, the session restarted at
 * 15:11:39; the modems under ModemManager were back in 20 s). Its network device there again and the modem present: one
 * session recovery, the watch's ladder and caps as for any; busy or refused is asked again for a minute, then the watch
 * takes it. A frozen modem, one connected again or brought up meanwhile is left alone.
 */
static void native_redo_turn(void)
{
	json_object *done = json_object_new_array();
	size_t i;

	json_object_object_foreach(native_redo, id, v) {
		json_object *rec = mm_registry_find(&registry, id), *s = sessions ? json_object_object_get(sessions, id) : NULL;
		const char *result = NULL;
		char path[PATH_MAX], why[200];

		if (!rec || frozen(id) || (deactivated && json_object_object_get(deactivated, id)) ||
		    now_mono_ms() - json_object_get_int64(json_object_object_get(v, "first")) > NATIVE_REDO_MS ||
		    (s && jstr(s, "state") && !strcmp(jstr(s, "state"), "connected")) || (job_for(id))) {
			json_object_array_add(done, json_object_new_string(id));
			continue;
		}
		snprintf(path, sizeof(path), "%s/%s", SYS_NET, jstr(v, "dev") ? jstr(v, "dev") : "");
		if (!json_object_get_boolean(json_object_object_get(rec, "present")) || !jstr(v, "dev") || access(path, F_OK))
			continue;	/* the modem not back yet */
		snprintf(rec_source, sizeof(rec_source), "native");
		if (rec_start(rec, MM_REC_SESSION, "session_stuck", true, &result, why, sizeof(why)) != REC_NOT)
			json_object_array_add(done, json_object_new_string(id));
		rec_source[0] = '\0';
	}
	for (i = 0; i < json_object_array_length(done); i++)
		json_object_object_del(native_redo, json_object_get_string(json_object_array_get_idx(done, i)));
	json_object_put(done);
}

/* a connected native session found dead: failed, and brought up again as soon as its device is there (mgr_sessaddr.c too) */
void native_session_fail(const char *id, const char *why)
{
	json_object *s = sessions ? json_object_object_get(sessions, id) : NULL, *a;
	char iface[64], dev[IFNAMSIZ + 1];

	if (!s || !jstr(s, "interface"))
		return;
	a = json_object_get(json_object_object_get(s, "netifd"));
	snprintf(iface, sizeof(iface), "%s", jstr(s, "interface"));
	snprintf(dev, sizeof(dev), "%s", jstr(a, "l3_device") ? jstr(a, "l3_device") : "");
	ULOG_WARN("session %s: netifd holds %s up on %s, but %s\n", id, iface, dev, why);
	if (native_ifx)
		json_object_object_del(native_ifx, id);
	if (native_dead)
		json_object_object_del(native_dead, id);
	session_set(id, "failed", iface, "medvemodem", why, a);
	json_object_put(a);
	if (*dev) {
		json_object *v = json_object_new_object();

		if (!native_redo)
			native_redo = json_object_new_object();
		json_object_object_add(v, "dev", json_object_new_string(dev));
		json_object_object_add(v, "first", json_object_new_int64(now_mono_ms()));
		json_object_object_add(native_redo, id, v);
	}
}

static void native_liveness(void)
{
	json_object *fail = json_object_new_array();
	size_t i;

	if (native_redo && json_object_object_length(native_redo))
		native_redo_turn();
	if (!sessions)
		goto out;
	if (!native_ifx)
		native_ifx = json_object_new_object();
	if (!native_dead)
		native_dead = json_object_new_object();
	json_object_object_foreach(sessions, id, s) {
		json_object *a = json_object_object_get(s, "netifd");
		const char *dev = jstr(a, "l3_device"), *why;
		json_object *rec;
		char path[PATH_MAX];
		long long idx = -1;
		int n;

		if (!jstr(s, "state") || strcmp(jstr(s, "state"), "connected") || !jstr(s, "proto") ||
		    strcmp(jstr(s, "proto"), "medvemodem") || !jstr(s, "interface") || !dev || frozen(id) ||
		    (job_for(id))) {
			json_object_object_del(native_ifx, id);
			json_object_object_del(native_dead, id);
			continue;
		}
		snprintf(path, sizeof(path), "%s/%s", SYS_NET, dev);
		if (!json_object_object_get_ex(native_ifx, id, NULL)) {
			rec = mm_registry_find(&registry, id);

			/* first seen connected: remembered when its device is there (a test's netdev may have no sysfs entry) */
			if (!access(path, F_OK)) {
				if (!read_ll(dev, "ifindex", &idx))
					idx = -1;
				json_object_object_add(native_ifx, id, json_object_new_int64(idx));
				continue;
			}
			/* gone before the first look: the modem off USB is a dead session too (the r52 audit: a hub drop
			 * before the first pass left it «connected» for good) */
			if (rec && json_object_get_boolean(json_object_object_get(rec, "present"))) {
				char lo[PATH_MAX];

				/* a real sysfs (it has lo) without the device: gone, not a test's stand-in (the r53 audit) */
				snprintf(lo, sizeof(lo), "%s/lo", SYS_NET);
				if (access(lo, F_OK))
					continue;
				why = "its network device is gone";
			} else {
				why = "its modem left USB before its device was seen";
			}
		} else {
			idx = json_object_get_int64(json_object_object_get(native_ifx, id));
			/* an index not read when first seen is read once it can be (the r52 audit) */
			if (idx < 0 && !access(path, F_OK) && read_ll(dev, "ifindex", &idx))
				json_object_object_add(native_ifx, id, json_object_new_int64(idx));
			why = native_dead_why(dev, idx, json_object_get_boolean(json_object_object_get(a, "ipv4")));
		}
		if (!why) {
			json_object_object_del(native_dead, id);
			continue;
		}
		n = json_object_get_int(json_object_object_get(native_dead, id)) + 1;
		if (n < 2) {
			json_object_object_add(native_dead, id, json_object_new_int(n));
			continue;
		}
		json_object_array_add(fail, json_object_new_string(id));
		json_object_array_add(fail, json_object_new_string(why));
	}
	/* out of the walk: session_set replaces the entries walked */
	for (i = 0; i + 1 < json_object_array_length(fail); i += 2)
		native_session_fail(json_object_get_string(json_object_array_get_idx(fail, i)),
				    json_object_get_string(json_object_array_get_idx(fail, i + 1)));
	if (native_redo && json_object_object_length(native_redo))
		native_redo_turn();
out:
	json_object_put(fail);
}

static void route_repair(void)
{
	json_object *routes;
	char *r4;

	if (!registry.devices || fo_running || rr_running || priority_live_moving())
		return;
	if (!route_lost)
		route_lost = json_object_new_object();
	if (!route_warned)
		route_warned = json_object_new_object();
	if (!route_backoff)
		route_backoff = json_object_new_object();
	r4 = slurp(PROC_NET_ROUTE);
	routes = mm_failover_routes(r4 ? r4 : "");
	free(r4);
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *srv, *sess, *conn, *st = NULL, *rl;
		const char *dev, *iface, *gw = NULL;
		long long metric = 0;
		bool has = false, wants = false;
		size_t i;
		int seen;

		if (!json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id)) {
			json_object_object_del(route_lost, id);
			continue;
		}
		srv = uplink_srv(rec, id);
		sess = json_object_object_get(srv, "session");
		dev = session_dev(sess);
		for (i = 0; dev && i < json_object_array_length(routes); i++)
			has = has || !strcmp(jstr(json_object_array_get_idx(routes, i), "dev"), dev);
		if (!dev || has || !jstr(sess, "state") || strcmp(jstr(sess, "state"), "connected") || rr_running ||
		    now_mono_ms() < json_object_get_int64(json_object_object_get(route_backoff, id))) {
			json_object_object_del(route_lost, id);
			if (has) {
				json_object_object_del(route_warned, id);
				json_object_object_del(route_backoff, id);
			}
			json_object_put(srv);
			continue;
		}
		conn = connection_of(id, srv);
		iface = jstr(conn, "interface");
		if (iface && (st = netifd_call(iface, "status")) && json_object_get_boolean(json_object_object_get(st, "up")) &&
		    jstr(st, "l3_device") && !strcmp(jstr(st, "l3_device"), dev)) {
			rl = json_object_object_get(st, "route");
			for (i = 0; rl && i < json_object_array_length(rl); i++) {
				json_object *r = json_object_array_get_idx(rl, i);

				if (jstr(r, "target") && !strcmp(jstr(r, "target"), "0.0.0.0") &&
				    !json_object_get_int(json_object_object_get(r, "mask"))) {
					wants = true;
					gw = jstr(r, "nexthop");
				}
			}
			metric = json_object_object_get(conn, "metric") ? json_object_get_int64(json_object_object_get(conn, "metric")) :
				 json_object_object_get(st, "metric") ? json_object_get_int64(json_object_object_get(st, "metric")) : 0;
		}
		/* a down device or one without an IPv4 address: there is nothing to route through, the session check sees it */
		wants = wants && route_dev_live(dev);
		seen = wants ? json_object_get_int(json_object_object_get(route_lost, id)) + 1 : 0;
		if (!wants) {
			json_object_object_del(route_lost, id);
		} else if (seen < 2) {
			json_object_object_add(route_lost, id, json_object_new_int(seen));
		} else {
			char m[24], d[IFNAMSIZ + 1], g[48];
			const char *argv[6];
			pid_t pid;

			/* the kernel keeps one IPv4 default route per metric: the first free one from the configured up */
			for (;;) {
				bool held = false;

				for (i = 0; i < json_object_array_length(routes); i++)
					held = held || json_object_get_int64(json_object_object_get(json_object_array_get_idx(routes, i), "metric")) == metric;
				if (!held)
					break;
				metric++;
			}
			snprintf(m, sizeof(m), "%lld", metric);
			snprintf(d, sizeof(d), "%s", dev);
			snprintf(g, sizeof(g), "%s", gw && strspn(gw, "0123456789.") == strlen(gw) ? gw : "");
			argv[0] = route_helper;
			argv[1] = "--add";
			argv[2] = d;
			argv[3] = m;
			argv[4] = *g ? g : NULL;
			argv[5] = NULL;
			json_object_object_del(route_lost, id);
			snprintf(rr_id, sizeof(rr_id), "%s", id);
			snprintf(rr_dev, sizeof(rr_dev), "%s", d);
			snprintf(rr_iface, sizeof(rr_iface), "%s", iface ? iface : "");
			snprintf(rr_metric, sizeof(rr_metric), "%s", m);
			rr_ifindex = if_nametoindex(d);
			pid = failover_exec(argv);
			if (pid > 0) {
				rr_running = true;
				rr_proc.pid = pid;
				rr_proc.cb = route_repair_exited;
				uloop_process_add(&rr_proc);
				rr_deadline.cb = route_repair_deadline;
				uloop_timeout_set(&rr_deadline, ROUTE_DEADLINE_MS);
			} else {
				route_repair_failed("it did not start");
			}
		}
		json_object_put(st);
		json_object_put(conn);
		json_object_put(srv);
	}
	json_object_put(routes);
}

/*
 * The live routes in the configured order again. An order set without a network reload stays unknown to netifd: a modem back
 * on USB gets the metric netifd remembers, takes the place of another one, and route_repair puts that one behind it (the
 * owner's OPIZ3, 2026-12-23: the FM350, third, back at 110, the T77, second, at 111 instead of 110). Two connected modems
 * whose metrics contradict the configured order, on two looks in a row, are moved as «Сделать основным» moves them; a
 * penalty of failover stays on top, a frozen modem's route is not touched.
 */
static int order_seen;
static long long order_next;

static void order_repair(void)
{
	json_object *moved, *routes, *opts;
	long long penalty;
	bool wrong = false;
	size_t i, j;
	char *r4;

	if (!registry.devices || fo_running || rr_running || priority_live_busy() || job_is_active() || reload_is_running() ||
	    now_mono_ms() < order_next)
		return;
	moved = json_object_new_array();
	opts = failover_opts(false);
	penalty = json_object_get_int64(json_object_object_get(opts, "penalty"));
	json_object_put(opts);
	r4 = slurp(PROC_NET_ROUTE);
	routes = mm_failover_routes(r4 ? r4 : "");
	free(r4);
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *srv, *sess, *conn, *want;
		const char *dev;

		if (!json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id))
			continue;
		srv = uplink_srv(rec, id);
		sess = json_object_object_get(srv, "session");
		dev = session_dev(sess);
		conn = connection_of(id, srv);
		want = json_object_object_get(conn, "metric");
		for (i = 0; dev && want && jstr(sess, "state") && !strcmp(jstr(sess, "state"), "connected") &&
			    i < json_object_array_length(routes); i++) {
			json_object *r = json_object_array_get_idx(routes, i), *m, *st;
			long long now = json_object_get_int64(json_object_object_get(r, "metric"));

			if (strcmp(jstr(r, "dev"), dev))
				continue;
			st = fo_state ? json_object_object_get(fo_state, dev) : NULL;
			if (st && json_object_object_get(st, "set") && json_object_get_int64(json_object_object_get(st, "set")) == now)
				now = json_object_get_int64(json_object_object_get(st, "base"));
			if (penalty > 0 && now >= penalty)
				break;		/* a route put behind whose base is not known: failover's own business */
			m = json_object_new_object();
			json_object_object_add(m, "dev", json_object_new_string(dev));
			json_object_object_add(m, "metric", json_object_get(want));
			json_object_object_add(m, "now", json_object_new_int64(now));
			json_object_array_add(moved, m);
			break;
		}
		json_object_put(conn);
		json_object_put(srv);
	}
	for (i = 0; i < json_object_array_length(moved); i++)
		for (j = 0; j < json_object_array_length(moved); j++) {
			json_object *a = json_object_array_get_idx(moved, i), *b = json_object_array_get_idx(moved, j);

			wrong = wrong || (json_object_get_int64(json_object_object_get(a, "metric")) <
						  json_object_get_int64(json_object_object_get(b, "metric")) &&
					  json_object_get_int64(json_object_object_get(a, "now")) >
						  json_object_get_int64(json_object_object_get(b, "now")));
		}
	/* a metric two of them want, or a route not ours to move holds (a frozen modem's, the WAN's): the move would fail */
	for (i = 0; wrong && i < json_object_array_length(moved); i++) {
		json_object *a = json_object_array_get_idx(moved, i);
		long long want = json_object_get_int64(json_object_object_get(a, "metric"));

		for (j = 0; j < i; j++)
			wrong = wrong && json_object_get_int64(json_object_object_get(json_object_array_get_idx(moved, j), "metric")) != want;
		for (j = 0; wrong && j < json_object_array_length(routes); j++) {
			json_object *r = json_object_array_get_idx(routes, j);
			bool ours = false;

			for (size_t k = 0; k < json_object_array_length(moved); k++)
				ours = ours || !strcmp(jstr(json_object_array_get_idx(moved, k), "dev"), jstr(r, "dev"));
			wrong = ours || json_object_get_int64(json_object_object_get(r, "metric")) != want;
		}
	}
	order_seen = wrong ? order_seen + 1 : 0;
	if (order_seen >= 2) {
		ULOG_INFO("priority: the live routes left the configured order (a modem came back with netifd's older metric): set again\n");
		order_seen = 0;
		order_next = now_mono_ms() + ROUTE_RETRY_MS;
		priority_live_start(NULL, NULL, json_object_new_object(), moved, mm_failover_top(routes, NULL));
	}
	json_object_put(routes);
	json_object_put(moved);
}

/* the engine stops: every route it moved goes back (synchronously, the helper is quick) */
static void failover_restore_all(void)
{
	json_object *moves, *moves6, *routes6, *opts;
	pid_t pid;
	char *r4;

	/* an operator's order still moving routes: stopped, its reply given (failed); the restore below reads the table */
	if (priority_live_busy()) {
		priority_live_kill();
		priority_live_done(-1);
	}
	/* the servers of the dead links come back first */
	if (fo_dns_running && fo_dns_proc.pid > 0)
		wait_child_for(fo_dns_proc.pid, NULL, 5000);
	if (*fo_dns_applied && (pid = failover_dns_spawn("")) > 0) {
		wait_child_for(pid, NULL, 5000);
		fo_dns_applied[0] = 0;
	}
	if ((!fo_state || !json_object_object_length(fo_state)) && (!fo_state6 || !json_object_object_length(fo_state6)))
		return;
	if (!fo_state)
		fo_state = json_object_new_object();
	if (!fo_state6)
		fo_state6 = json_object_new_object();
	if (fo_running && fo_proc.pid > 0)
		wait_child_for(fo_proc.pid, NULL, 5000);
	/* the routes as they are now: the last move may have landed after the last read */
	r4 = slurp(PROC_NET_ROUTE);
	json_object_put(fo_routes);
	fo_routes = mm_failover_routes(r4);
	free(r4);
	routes6 = failover_routes6();
	opts = failover_opts(false);
	/* every route back to its base, the pinned one's neighbours too: left behind, the next engine took the penalty for
	 * netifd's base and gave it again (the owner's WBR3000, 2026-12-10) */
	json_object_object_del(opts, "pin");
	moves = mm_failover_plan(fo_routes, NULL, fo_state, opts);
	moves6 = mm_failover_plan(routes6, NULL, fo_state6, opts);
	if ((json_object_array_length(moves) || json_object_array_length(moves6)) && (pid = failover_spawn(moves, moves6)) > 0) {
		int status = 0;

		/* the bases stay saved either way: a failed restore is retried by the next engine's first pass (fo_heal_bases)
		 * from them; said, not taken for done (the r53 audit) */
		if (wait_child_for(pid, &status, 10000) != pid || !WIFEXITED(status) || WEXITSTATUS(status))
			ULOG_WARN("failover: the routes were not all given back at the stop; the next start restores them\n");
	}
	fo_save();
	json_object_put(opts);
	json_object_put(routes6);
	json_object_put(moves);
	json_object_put(moves6);
}

/* «Сделать основным» on the live routes: each moved device's default routes go to the new metric, one put
 * behind by failover stays the same distance behind it, and failover's memory takes the new base. The helper runs
 * watched by uloop and the ubus reply waits for it (deferred): the engine answers every other call meanwhile */
#ifndef PRIORITY_LIVE_MS
#define PRIORITY_LIVE_MS 10000
#endif

static struct {
	bool active, spawned;
	struct ubus_context *ctx;
	struct ubus_request_data req;
	struct uloop_process proc;
	struct uloop_timeout timer;
	json_object *reply, *moved, *pending;
	char top0[IFNAMSIZ + 1];
	long long deadline;
} pl;

bool priority_live_busy(void)
{
	return pl.active;
}

bool priority_live_moving(void)
{
	return pl.spawned;
}

void priority_live_done(int rc)
{
	size_t i;

	uloop_timeout_cancel(&pl.timer);
	if (rc >= 0) {
		for (i = 0; pl.pending && i < json_object_array_length(pl.pending); i++) {
			json_object *p = json_object_array_get_idx(pl.pending, i), *st = json_object_object_get(p, "st");

			json_object_object_add(st, "base", json_object_get(json_object_object_get(p, "base")));
			if (json_object_object_get(st, "set"))
				json_object_object_add(st, "set", json_object_get(json_object_object_get(p, "set")));
		}
		fo_save();
	} else {
		ULOG_WARN("priority: the route helper could not move the routes; failover keeps its order\n");
	}
	if (rc > 0 && *pl.top0) {
		/* the order put another channel first: its connections start anew there */
		char *r4 = slurp(PROC_NET_ROUTE);
		json_object *routes = mm_failover_routes(r4 ? r4 : "");

		free(r4);
		if (mm_failover_top(routes, NULL) && strcmp(mm_failover_top(routes, NULL), pl.top0)) {
			const char *ntop = mm_failover_top(routes, NULL);
			char fn[128], tn[128];
			chanhist_dev_label(pl.top0, NULL, 0, fn, sizeof(fn));
			chanhist_dev_label(ntop, NULL, 0, tn, sizeof(tn));
			/* without a caller the engine put its own order back: the main channel returned */
			chanhist_switch(pl.top0, fn, ntop, tn, pl.ctx ? "manual" : "failback", NULL);
			carrier_switched(pl.top0, ntop, "priority");
		}
		json_object_put(routes);
	}
	json_object_object_add(pl.reply, "routes", json_object_new_string(rc > 0 ? "moved" : rc < 0 ? "failed" : "unchanged"));
	if (pl.ctx) {
		reply_json(pl.ctx, &pl.req, NULL, pl.reply);
		ubus_complete_deferred_request(pl.ctx, &pl.req, UBUS_STATUS_OK);
	}
	json_object_put(pl.reply);
	json_object_put(pl.moved);
	json_object_put(pl.pending);
	pl.reply = pl.moved = pl.pending = NULL;
	pl.ctx = NULL;
	pl.active = pl.spawned = false;
}

static void priority_live_exited(struct uloop_process *p, int ret)
{
	(void)p;
	pl.spawned = false;
	priority_live_done(WIFEXITED(ret) && WEXITSTATUS(ret) == 0 ? 1 : -1);
}

/* the helper over its time: its whole group goes (an `ip` stuck on a netlink socket), the move counts as failed */
void priority_live_kill(void)
{
	if (!pl.spawned || pl.proc.pid <= 0)
		return;
	kill(-pl.proc.pid, SIGKILL);
	kill(pl.proc.pid, SIGKILL);
	wait_child(pl.proc.pid, NULL);
	uloop_process_delete(&pl.proc);
	pl.spawned = false;
}

static void priority_live_step(struct uloop_timeout *t)
{
	json_object *fam[2], *state[2], *moves[2];
	char *r4;
	pid_t pid;
	size_t i, j;
	int f;

	(void)t;
	if (pl.spawned) {
		ULOG_WARN("priority: the route helper ran over %d s: stopped\n", PRIORITY_LIVE_MS / 1000);
		priority_live_kill();
		priority_live_done(-1);
		return;
	}
	/* the routes as failover's last move leaves them: its helper (quick, watched by uloop) ends first */
	if (fo_running || rr_running) {
		if (now_mono_ms() >= pl.deadline) {
			priority_live_done(-1);
			return;
		}
		uloop_timeout_set(&pl.timer, 50);
		return;
	}
	r4 = slurp(PROC_NET_ROUTE);
	fam[0] = mm_failover_routes(r4);
	free(r4);
	fam[1] = failover_routes6();
	state[0] = fo_state;
	state[1] = fo_state6;
	for (f = 0; f < 2; f++) {
		moves[f] = json_object_new_array();
		for (i = 0; i < json_object_array_length(pl.moved); i++) {
			json_object *mv = json_object_array_get_idx(pl.moved, i);
			long long want = json_object_get_int64(json_object_object_get(mv, "metric"));

			for (j = 0; j < json_object_array_length(fam[f]); j++) {
				json_object *r = json_object_array_get_idx(fam[f], j), *st, *m;
				long long now = json_object_get_int64(json_object_object_get(r, "metric")), to = want;

				if (strcmp(jstr(r, "dev"), jstr(mv, "dev")))
					continue;
				st = state[f] ? json_object_object_get(state[f], jstr(r, "dev")) : NULL;
				if (st) {
					long long base = json_object_get_int64(json_object_object_get(st, "base"));
					json_object *p;

					if (now > base)
						to = want + (now - base);
					/* failover learns the new base only once the routes stand so (review 2026-10-22: set before
					 * the helper ran, a failed move made failover adopt the old metric as the base) */
					p = json_object_new_object();
					json_object_object_add(p, "st", json_object_get(st));
					json_object_object_add(p, "base", json_object_new_int64(want));
					json_object_object_add(p, "set", json_object_new_int64(to));
					json_object_array_add(pl.pending, p);
				}
				if (to == now)
					break;
				m = json_object_new_object();
				json_object_object_add(m, "dev", json_object_new_string(jstr(r, "dev")));
				json_object_object_add(m, "from", json_object_new_int64(now));
				json_object_object_add(m, "to", json_object_new_int64(to));
				json_object_array_add(moves[f], m);
				break;
			}
		}
	}
	pid = json_object_array_length(moves[0]) || json_object_array_length(moves[1]) ? failover_spawn(moves[0], moves[1]) : 0;
	for (f = 0; f < 2; f++) {
		json_object_put(fam[f]);
		json_object_put(moves[f]);
	}
	if (pid < 0) {
		priority_live_done(-1);
		return;
	}
	if (!pid) {
		priority_live_done(0);
		return;
	}
	memset(&pl.proc, 0, sizeof(pl.proc));
	pl.proc.pid = pid;
	pl.proc.cb = priority_live_exited;
	uloop_process_add(&pl.proc);
	pl.spawned = true;
	uloop_timeout_set(&pl.timer, PRIORITY_LIVE_MS);
}

void priority_live_start(struct ubus_context *ctx, struct ubus_request_data *req, json_object *reply, json_object *moved,
				const char *top0)
{
	pl.active = true;
	pl.ctx = ctx;
	if (ctx)
		ubus_defer_request(ctx, req, &pl.req);
	pl.reply = reply;
	pl.moved = json_object_get(moved);
	pl.pending = json_object_new_array();
	snprintf(pl.top0, sizeof(pl.top0), "%s", top0 ? top0 : "");
	pl.deadline = now_mono_ms() + PRIORITY_LIVE_MS;
	pl.timer.cb = priority_live_step;
	if (!json_object_array_length(moved)) {
		priority_live_done(0);
		return;
	}
	priority_live_step(&pl.timer);
}

static void failover_view_routes(json_object *out, json_object *now, json_object *state, json_object *manual, json_object *quota, bool v6)
{
	json_object *older = v6 ? fo_older6 : fo_older;
	size_t i, j;

	for (i = 0; i < json_object_array_length(now); i++) {
		json_object *r = json_object_array_get_idx(now, i), *v = json_object_new_object();
		json_object *st = state ? json_object_object_get(state, jstr(r, "dev")) : NULL;
		bool is_manual = false;

		for (j = 0; manual && j < json_object_array_length(manual); j++)
			is_manual = is_manual || !strcmp(json_object_get_string(json_object_array_get_idx(manual, j)), jstr(r, "dev"));
		json_object_object_add(v, "device", json_object_new_string(jstr(r, "dev")));
		if (v6)
			json_object_object_add(v, "ipv6", json_object_new_boolean(1));
		json_object_object_add(v, "metric", json_object_get(json_object_object_get(r, "metric")));
		if (st)
			json_object_object_add(v, "base", json_object_get(json_object_object_get(st, "base")));
		/* a route that may be an older engine's penalty, still where it was found: netifd's metric, for the operator */
		if (older && json_object_object_get(older, jstr(r, "dev")) &&
			 json_object_get_int64(json_object_object_get(json_object_object_get(older, jstr(r, "dev")), "set")) ==
			 json_object_get_int64(json_object_object_get(r, "metric")))
			json_object_object_add(v, "older_penalty", json_object_get(json_object_object_get(
				json_object_object_get(older, jstr(r, "dev")), "base")));
		/* what the kernel has, not what the last turn decided: the move may still be running */
		json_object_object_add(v, "steered_away", json_object_new_boolean(st &&
			json_object_get_int64(json_object_object_get(r, "metric")) > json_object_get_int64(json_object_object_get(st, "base"))));
		if (is_manual)
			json_object_object_add(v, "manual", json_object_new_boolean(1));
		for (j = 0; quota && j < json_object_array_length(quota); j++)
			if (!strcmp(json_object_get_string(json_object_array_get_idx(quota, j)), jstr(r, "dev")))
				json_object_object_add(v, "quota", json_object_new_boolean(1));
		if (st && json_object_object_get(st, "demoted"))
			json_object_object_add(v, "demoted", json_object_new_boolean(1));
		/* behind the operator's pin, not for want of internet (the dashboard said «нет интернета через WAN») */
		if (st && json_object_get_boolean(json_object_object_get(st, "by_pin")))
			json_object_object_add(v, "by_pin", json_object_new_boolean(1));
		/* why it was steered away and since when (failover_reason) */
		if (fo_reasons && json_object_object_get(fo_reasons, jstr(r, "dev"))) {
			json_object *k = json_object_object_get(fo_reasons, jstr(r, "dev"));

			json_object_object_add(v, "reason", json_object_get(json_object_object_get(k, "reason")));
			json_object_object_add(v, "since", json_object_get(json_object_object_get(k, "since")));
		}
		json_object_array_add(out, v);
	}
}

/* the uplink reply's failover block */
static json_object *failover_view(void)
{
	json_object *o = json_object_new_object(), *routes = json_object_new_array(), *now, *now6, *opts = failover_opts(false);
	const char *blocked = failover_blocked();
	char *r4 = slurp(PROC_NET_ROUTE);

	/* the table as it is now, not as the last turn read it */
	now = mm_failover_routes(r4);
	free(r4);
	now6 = failover_routes6();

	json_object_object_add(o, "enabled", json_object_new_boolean(failover_enabled()));
	json_object_object_add(o, "active", json_object_new_boolean(failover_enabled() && !blocked));
	if (failover_enabled() && blocked)
		json_object_object_add(o, "why", json_object_new_string(blocked));
	json_object_object_add(o, "failback", json_object_new_string(
		json_object_get_boolean(json_object_object_get(opts, "demote")) ? "demote" : "restore"));
	json_object_object_add(o, "manual", json_object_get(json_object_object_get(opts, "manual")));
	if (pin_id()) {
		json_object *p = json_object_new_object();

		json_object_object_add(p, "device_id", json_object_new_string(pin_id()));
		if (pin_dev())
			json_object_object_add(p, "dev", json_object_new_string(pin_dev()));
		else if (blocked)
			json_object_object_add(p, "why", json_object_new_string(blocked));
		json_object_object_add(o, "pin", p);
	}
	failover_view_routes(routes, now, fo_state, json_object_object_get(opts, "manual"), json_object_object_get(opts, "quota"), false);
	failover_view_routes(routes, now6, fo_state6, json_object_object_get(opts, "manual"), json_object_object_get(opts, "quota"), true);
	json_object_put(now);
	json_object_put(now6);
	json_object_put(opts);
	json_object_object_add(o, "routes", routes);
	json_object_object_add(o, "events", fo_events ? json_object_get(fo_events) : json_object_new_array());
	return o;
}

/* is dev one of the default routes failover watches */
static bool failover_watches(const char *dev)
{
	size_t i;

	for (i = 0; fo_routes && i < json_object_array_length(fo_routes); i++)
		if (!strcmp(jstr(json_object_array_get_idx(fo_routes, i), "dev"), dev))
			return true;
	return false;
}

/*
 * A native interface the engine chose by itself ("auto") while an installed
 * ModemManager did not answer (boot, a restart) stays native: the ledger keeps
 * it, ModemManager is inhibited for it, so ModemManager never takes the modem
 * again, and at every attach both reach for the control port before the
 * inhibition holds (field 2026-10-13, T99: uqmi and ModemManager on cdc-wdm0,
 * the session up and down). When such a modem has no connection and
 * ModemManager answers, the engine takes its native interface down and lifts
 * the inhibition; once ModemManager has taken the modem, a bring-up moves the
 * interface to proto modemmanager. One try per attachment; a connected native
 * session is never broken for it. An operator's backend 'native' is left alone.
 */
#define MM_RETURN_WAIT_MS 300000
static json_object *mm_return;		/* device_id -> {generation, since, iface} */
json_object *mm_return_tried;	/* "<id>|<generation>" -> true */

bool mm_installed(void)
{
	return access(mm_init_path, X_OK) == 0;
}

bool mm_returning(const char *id)
{
	return mm_return && json_object_object_get(mm_return, id);
}

/* ModemManager may take the modem now: lift the inhibition, bring it up once it has it */
void mm_return_wait(const char *id, long long generation)
{
	json_object *ret = json_object_new_object();

	if (!mm_return)
		mm_return = json_object_new_object();
	json_object_object_add(ret, "generation", json_object_new_int64(generation));
	json_object_object_add(ret, "since", json_object_new_int64(now_mono_ms()));
	json_object_object_add(mm_return, id, ret);
}

static void mm_return_sync(void)
{
	long long now = now_mono_ms();
	json_object *gone = json_object_new_array();
	size_t i;

	if (!registry.devices || !strcmp(mm_backend, "disabled")) {
		json_object_put(gone);
		return;
	}
	if (!mm_return)
		mm_return = json_object_new_object();
	if (!mm_return_tried)
		mm_return_tried = json_object_new_object();
	json_object_object_foreach(registry.devices, id, rec) {
		/* borrowed: mm_cfgtxn_ledger() hands a reference out, and this loop never gave it back, so every ledger a
		 * bring-up or a setting replaced stayed allocated (valgrind, 2026-10-17); the walk changes no ledger before
		 * its last use of this one */
		json_object *led = json_object_object_get(json_object_object_get(cfg.ledger, "devices"), id), *dec = decision_of(id);
		json_object *ret = json_object_object_get(mm_return, id), *srv;
		const char *b = jstr(led, "backend"), *choice = jstr(dec, "backend"), *iface = jstr(led, "interface"), *state, *control;
		long long gen = json_object_get_int64(json_object_object_get(rec, "generation"));
		char key[200];

		/* one try per attachment and choice: the operator's new choice tries again */
		snprintf(key, sizeof(key), "%s|%lld|%s", id, gen, choice ? choice : "auto");
		if (ret) {
			/* waiting for ModemManager: a bring-up once it has the modem, the native interface back if it never comes */
			srv = served(rec);
			control = jstr(json_object_object_get(srv, "owner"), "control");
			if (!json_object_get_boolean(json_object_object_get(rec, "present")) ||
			    json_object_get_int64(json_object_object_get(ret, "generation")) != gen) {
				/* the modem went away or came back as another attachment while ModemManager was awaited: its native
				 * interface goes up again, or it stays down for good (field 2026-11-19: the FM350 left mm7 down for an
				 * hour after a USB reset, autostart off, AT alive again) */
				if (jstr(ret, "iface")) {
					ULOG_INFO("%s: the wait for ModemManager ended with the attachment; the native interface again\n", id);
					json_object_put(netifd_call(jstr(ret, "iface"), "up"));
				}
				json_object_array_add(gone, json_object_new_string(id));
			} else if (control && !strcmp(control, "modemmanager") && !job_is_active() && !reload_is_running() && !pending_release_active()) {
				json_object *o = json_object_new_object();
				bool ok = bringup_go(rec, o);

				ULOG_INFO("%s: ModemManager has the modem again: bring-up %s\n", id, ok ? "started" : jstr(o, "result"));
				mm_history_add(&history, id, (long long)time(NULL), now, "backend-return", ok ? "ModemManager took the modem" : "bring-up refused");
				history_dirty = true;
				json_object_put(o);
				json_object_array_add(gone, json_object_new_string(id));
			} else if (now - json_object_get_int64(json_object_object_get(ret, "since")) > MM_RETURN_WAIT_MS) {
				ULOG_WARN("%s: ModemManager did not take the modem; the native interface again\n", id);
				mm_history_add(&history, id, (long long)time(NULL), now, "backend-return", "ModemManager did not take the modem");
				history_dirty = true;
				if (jstr(ret, "iface"))
					json_object_put(netifd_call(jstr(ret, "iface"), "up"));
				json_object_array_add(gone, json_object_new_string(id));
			}
			json_object_put(srv);
			continue;
		}
		/* auto, or the operator's choice of ModemManager (field 2026-10-13: «ModemManager» chosen while the ledger
		 * said native kept uqmi, the inhibition kept ModemManager away, the choice could never take) */
		bool want_mm = choice && !strcmp(choice, "modemmanager");

		/* only a modem the engine has recognised and that holds still: one coming back through a USB reset has no profile
		 * yet (the FM350 through its MediaTek preloader, 0e8d:2000, field 2026-11-19), so its profile's «native first»
		 * cannot be read, and a hand-back then takes a modem ModemManager cannot dial off its own interface */
		if (!jstr(json_object_object_get(rec, "profile"), "id"))
			continue;
		{
			json_object *stab = mm_history_stability(&history, id, now, &stability_cfg);
			bool steady = !jstr(stab, "state") || !strcmp(jstr(stab, "state"), "stable");

			json_object_put(stab);
			if (!steady)
				continue;
		}
		if (!b || strcmp(b, "native") || (choice && *choice && strcmp(choice, "auto") && !want_mm) || !iface || frozen(id) ||
		    !json_object_get_boolean(json_object_object_get(rec, "present")) || !mm_installed() ||
		    strcmp(mm_backend, "available") || json_object_object_get(mm_return_tried, key))
			continue;
		/* a model ModemManager cannot dial (its profile's next owner is the engine: FM350) is native under auto on
		 * purpose, not for want of ModemManager: handing it back would only bring it back here */
		if (!want_mm && jstr(json_object_object_get(rec, "profile"), "fallback_owner") &&
		    !strcmp(jstr(json_object_object_get(rec, "profile"), "fallback_owner"), "native"))
			continue;
		/* nor one whose profile puts the engine first (FM350: owner_priority native, qmodem, modemmanager): handed back,
		 * ModemManager found «not supported by any plugin» and the engine took it again, every recovery a tug of war
		 * (the owner, 2026-11-16: «что за драка») */
		if (!want_mm && jstr(json_object_object_get(rec, "profile"), "prefer_owner") &&
		    !strcmp(jstr(json_object_object_get(rec, "profile"), "prefer_owner"), "native"))
			continue;
		state = jstr(sessions ? json_object_object_get(sessions, id) : NULL, "state");
		/* a working auto session is not broken for it; the operator's choice is */
		if ((!want_mm && state && !strcmp(state, "connected")) || (job_for(id)) || rec_busy(id) ||
		    esim_reserved(id))
			continue;
		json_object_object_add(mm_return_tried, key, json_object_new_boolean(1));
		ret = json_object_new_object();
		json_object_object_add(ret, "generation", json_object_new_int64(gen));
		json_object_object_add(ret, "since", json_object_new_int64(now));
		json_object_object_add(ret, "iface", json_object_new_string(iface));
		json_object_object_add(mm_return, id, ret);
		ULOG_WARN("%s: native interface %s chosen while ModemManager did not answer; handing the modem back to ModemManager\n", id, iface);
		mm_history_add(&history, id, (long long)time(NULL), now, "backend-return", "native interface down, ModemManager may take the modem");
		history_dirty = true;
		json_object_put(netifd_call(iface, "down"));
	}
	for (i = 0; i < json_object_array_length(gone); i++)
		json_object_object_del(mm_return, json_object_get_string(json_object_array_get_idx(gone, i)));
	if (json_object_array_length(gone) || json_object_object_length(mm_return))
		inhibits_sync();
	json_object_put(gone);
}

/*
 * What the uplink tick needs of a device: its session (as served() picks it: the engine's, else ModemManager's),
 * ModemManager's view for the SIM card and the engine's own SIM reading for the quota. Not a whole served() for
 * every modem every 5 s, with its file checks and views (audit 2026-10-20).
 */
static json_object *uplink_srv(json_object *rec, const char *id)
{
	json_object *o = json_object_new_object(), *mm = mm_devices ? json_object_object_get(mm_devices, id) : NULL, *e;

	if (mm)
		json_object_object_add(o, "modemmanager", json_object_get(mm));
	if (sessions && json_object_object_get(sessions, id)) {
		json_object_object_add(o, "session", json_object_get(json_object_object_get(sessions, id)));
	} else if (mm) {
		json_object *mms = session_from_mm(mm);

		if (mms)
			json_object_object_add(o, "session", mms);
	}
	e = sim_entry(id);
	if (e && jstr(e, "iccid") && json_object_get_int64(json_object_object_get(e, "generation")) ==
				     json_object_get_int64(json_object_object_get(rec, "generation"))) {
		json_object *s = json_object_new_object();

		json_object_object_add(s, "iccid", json_object_new_string(jstr(e, "iccid")));
		json_object_object_add(o, "sim", s);
	}
	return o;
}

/* a modem's link this pass: the day's downtime and the SMS alerts */
static void link_note(const char *id, const char *state, const char *day)
{
	downtime_note(id, state, day);
	alert_note(id, state);
}

static void uplink_tick(struct uloop_timeout *t)
{
	long long now = now_mono_ms();
	char day[16], month[8];
	time_t wall = time(NULL);
	struct tm tm;
	bool modem_default = false;

	(void)t;
	localtime_r(&wall, &tm);
	strftime(day, sizeof(day), "%Y-%m-%d", &tm);
	strftime(month, sizeof(month), "%Y-%m", &tm);
	read_default_dev();
	/* a router-mode modem moved to another port: its name follows without ModemManager's reads too (at most every 30 s) */
	{
		static long long id_sync_ms;

		if (!id_sync_ms || now - id_sync_ms >= (uplink_override_ms ? 5 * uplink_override_ms : 30000)) {
			id_sync_ms = now;
			identity_sync();
			gone_down_sync();
		}
	}
	quota_pass_begin();
	signal_mgr_tick();
	qmodem_stale_sync();
	qmodem_port_sync();
	mm_return_sync();
	if (!usb_power_ms || now - usb_power_ms >= (uplink_override_ms ? uplink_override_ms : USB_POWER_EVERY_MS)) {
		usb_power_scan();
		usb_power_ms = now;
	}
	if (registry.devices) {
		json_object_object_foreach(registry.devices, id, rec) {
			json_object *srv, *sess, *st, *traffic;
			const char *dev, *since;
			long long rx, tx;
			bool restart;

			if (!json_object_get_boolean(json_object_object_get(rec, "present"))) {
				arbiter_forget(id);
				if (uplinks && (st = json_object_object_get(uplinks, id))) {
					json_object_object_del(st, "dev");
					json_object_object_del(st, "reach");
				}
				link_note(id, NULL, day);
				continue;
			}
			srv = uplink_srv(rec, id);
			sess = json_object_object_get(srv, "session");
			dev = session_dev(sess);
			st = uplink_state(id);
			if (!dev || !jstr(sess, "state") || strcmp(jstr(sess, "state"), "connected")) {
				arbiter_forget(id);
				json_object_object_del(st, "dev");
				json_object_object_del(st, "reach");
				/* no session: an outage only for a modem with an interface that should have one (not a frozen one) */
				link_note(id, ledger_backend(id) && !frozen(id) ? "off" : NULL, day);
				json_object_put(srv);
				continue;
			}
			since = json_object_get_string(json_object_object_get(sess, "since"));
			restart = !jstr(st, "dev") || strcmp(jstr(st, "dev"), dev) ||
				  strcmp(since ? since : "", jstr(st, "since") ? jstr(st, "since") : "");
			if (restart) {
				arbiter_forget(id);
				json_object_object_add(st, "dev", json_object_new_string(dev));
				json_object_object_add(st, "since", json_object_new_string(since ? since : ""));
				json_object_object_del(st, "reach");
				json_object_object_add(st, "next", json_object_new_int64(now));
				{
					/* checked as a plain device before ModemManager named it: keep that answer, but not a
					 * failure: it may be of the break before this session (the owner's T99, 2026-12-24:
					 * «Network unreachable» of a 4 s redial held a working modem away for 40 s) */
					char key[IFNAMSIZ + 8];
					json_object *was;

					snprintf(key, sizeof(key), "dev:%s", dev);
					was = uplinks ? json_object_object_get(uplinks, key) : NULL;
					if (was && jstr(json_object_object_get(was, "reach"), "level") &&
					    strcmp(jstr(json_object_object_get(was, "reach"), "level"), "down")) {
						json_object_object_add(st, "reach", json_object_get(json_object_object_get(was, "reach")));
						json_object_object_add(st, "next", json_object_get(json_object_object_get(was, "next")));
					}
				}
			}
			if (!(traffic = json_object_object_get(st, "traffic"))) {
				traffic = json_object_new_object();
				json_object_object_add(st, "traffic", traffic);
			}
			if (read_ll(dev, "statistics/rx_bytes", &rx) && read_ll(dev, "statistics/tx_bytes", &tx)) {
				/* the month bucket's growth is this sample's bytes (a new month starts from zero) */
				json_object *mb = json_object_object_get(traffic, "month");
				long long before = mb && jstr(mb, "key") && !strcmp(jstr(mb, "key"), month) ?
						   json_object_get_int64(json_object_object_get(mb, "rx_bytes")) +
						   json_object_get_int64(json_object_object_get(mb, "tx_bytes")) : 0;

				mm_traffic_sample(traffic, rx, tx, now, restart, day, month);
				traffic_mark_from(traffic);
				if (!restart)
					traffic_sample(id, traffic, (long long)time(NULL));	/* spec §42 */
				mb = json_object_object_get(traffic, "month");
				quota_count(id, srv, dev, json_object_get_int64(json_object_object_get(mb, "rx_bytes")) +
						      json_object_get_int64(json_object_object_get(mb, "tx_bytes")) - before, day);
			}
			if (!strcmp(dev, default_dev))
				modem_default = true;
			/* a frozen modem left connected (its interface raised by hand) is checked by no one: no probe, no
			 * arbitration, no DNS check through it, and no verdict for failover to act on (r48 audit) */
			if (frozen(id)) {
				json_object_object_del(st, "reach");
				json_object_object_del(st, "arbiter");
				json_object_object_del(st, "dns");
				link_note(id, NULL, day);
				webfwd_note(rec, st, sess);
				json_object_put(srv);
				continue;
			}
			if (now >= json_object_get_int64(json_object_object_get(st, "next")) && !reach_running(id))
				reach_start(id, dev, sess);
			{
				const char *lv = jstr(json_object_object_get(st, "reach"), "level");

				link_note(id, !lv ? NULL : !strcmp(lv, "ok") ? "ok" : !strcmp(lv, "limited") ? "limited" : "none", day);
			}
			dnschk_turn(id, st, sess, dev);
			webfwd_note(rec, st, sess);
			json_object_put(srv);
		}
	}
	quota_pass_end();
	/* the default route goes through something else (WAN, Wi-Fi): is the router online? A plain device's record goes
	 * too once a modem's record has that device (the owner's bench, 2026-11-27: a "dev:wwan1" left from a moment the T99
	 * was a plain device stayed for failover, was never checked again, as a modem's device is not, and its stale «ok»
	 * hid the modem's «limited» from failover and the whitelist mode: the traffic stayed on the whitelisted T99) */
	if (uplinks) {
		json_object_object_foreach(uplinks, key, st) {
			bool owned = false;

			if (strncmp(key, "dev:", 4))
				continue;
			json_object_object_foreach(uplinks, k2, s2)
				owned = owned || (strncmp(k2, "dev:", 4) && jstr(s2, "dev") && !strcmp(jstr(s2, "dev"), key + 4));
			if (owned || ((modem_default || strcmp(key + 4, default_dev)) && !(failover_active() && failover_watches(key + 4))))
				json_object_object_del(uplinks, key);
			(void)st;
		}
	}
	if (*default_dev && !modem_default) {
		char key[IFNAMSIZ + 8];
		json_object *st;

		snprintf(key, sizeof(key), "dev:%s", default_dev);
		st = uplink_state(key);
		if (!jstr(st, "dev")) {
			json_object_object_add(st, "dev", json_object_new_string(default_dev));
			json_object_object_add(st, "next", json_object_new_int64(now));
		}
		dev_traffic(st, default_dev, now, day, month);
		if (now >= json_object_get_int64(json_object_object_get(st, "next")) && !reach_running(key))
			reach_start(key, default_dev, NULL);
	}
	/* failover checks every default route, a modem's or not (spec 20.8) */
	if (failover_active() && fo_routes) {
		size_t i;

		for (i = 0; i < json_object_array_length(fo_routes); i++) {
			const char *dev = jstr(json_object_array_get_idx(fo_routes, i), "dev");
			char key[IFNAMSIZ + 8];
			bool modem = false;
			json_object *st;

			if (uplinks) {
				json_object_object_foreach(uplinks, k2, s2) {
					modem = modem || (strncmp(k2, "dev:", 4) && jstr(s2, "dev") && !strcmp(jstr(s2, "dev"), dev));
				}
			}
			if (modem || strlen(dev) > IFNAMSIZ)
				continue;
			snprintf(key, sizeof(key), "dev:%s", dev);
			st = uplink_state(key);
			if (!jstr(st, "dev")) {
				json_object_object_add(st, "dev", json_object_new_string(dev));
				json_object_object_add(st, "next", json_object_new_int64(now));
			}
			/* the default device was sampled above already */
			if (strcmp(dev, default_dev) || modem_default)
				dev_traffic(st, dev, now, day, month);
			if (now >= json_object_get_int64(json_object_object_get(st, "next")) && !reach_running(key))
				reach_start(key, dev, NULL);
		}
	}
	ttl_turn();
	ttlin_tick();		/* the TTL of what comes in through a modem (mgr_ttlin.c) */
	webfwd_turn();
	{
		const char *lvl = carrier_level();

		tunnel_turn(lvl);
		ready_turn(default_dev, lvl);
	}
	native_liveness();
	route_repair();
	order_repair();
	failover_turn();
	alert_tick(default_dev);
	wlmode_tick(carrier_level());
	{
		static char last_alive_dev[IFNAMSIZ + 1], last_alive_name[128];
		int checked = 0, failing = 0;
		const char *alive_dev = NULL;
		bool on_backup = false;

		if (uplinks) {
			const char *seen[UPLINK_JOBS * 2];
			int sn = 0;

			json_object_object_foreach(uplinks, uk, ust) {
				json_object *ur = json_object_object_get(ust, "reach");
				const char *udev = jstr(ust, "dev"), *ulvl = ur ? jstr(ur, "level") : NULL;
				bool dup = false;

				(void)uk;
				if (!ur || !udev || !ulvl || sn >= (int)(sizeof(seen) / sizeof(seen[0])))
					continue;
				for (int si = 0; si < sn; si++)
					dup = dup || !strcmp(seen[si], udev);
				if (dup)
					continue;
				seen[sn++] = udev;
				checked++;
				if (!strcmp(ulvl, "down")) {
					failing++;
				} else if (!alive_dev || !strcmp(udev, default_dev)) {
					alive_dev = udev;
				}
			}
		}
		if (checked > 0) {
			if (failing == checked) {
				chanhist_outage(true, last_alive_dev[0] ? last_alive_dev : NULL,
						last_alive_name[0] ? last_alive_name : NULL, NULL, NULL);
			} else if (alive_dev) {
				char an[128];
				chanhist_dev_label(alive_dev, NULL, 0, an, sizeof(an));
				snprintf(last_alive_dev, sizeof(last_alive_dev), "%s", alive_dev);
				snprintf(last_alive_name, sizeof(last_alive_name), "%s", an);
				chanhist_outage(false, NULL, NULL, alive_dev, an);
			}
		}
		if (*default_dev && fo_state) {
			json_object_object_foreach(fo_state, fdev, fst) {
				if (strcmp(fdev, default_dev) && json_object_object_get(fst, "set") &&
				    (json_object_object_get(fst, "down") || json_object_object_get(fst, "limited") ||
				     json_object_object_get(fst, "demoted"))) {
					on_backup = true;
					break;
				}
			}
		}
		chanhist_backup(on_backup);
		/* a move under way records itself when it ends */
		if (!fo_running && !pl.active && *default_dev) {
			char dn[128];

			chanhist_dev_label(default_dev, NULL, 0, dn, sizeof(dn));
			chanhist_carrier(default_dev, dn, dev_routed);
		}
		chanhist_tick();
	}
	proxy_guard_turn();
	radio_mgr_tick();
	mbimdns_tick();		/* r34.1: a native MBIM interface on 25.12 without the network's DNS */
	sessaddr_tick();	/* r60: the modem's address on its context against the interface's (mgr_sessaddr.c) */
	fastboot_tick();	/* R14: a modem out of its fastboot loader (mgr_fastboot.c) */
	fcc_native_tick();	/* a native Foxconn with its radio off: the FCC unlock without ModemManager (mgr_fcc.c) */
	usbconf_sync();		/* a choice saved, or a recovery or bring-up over: no uevent says so */
	if (now - uplink_saved_ms >= UPLINK_SAVE_MS) {
		uplink_save(false);
		uplink_saved_ms = now;
	}
	uplink_timer.cb = uplink_tick;
	uloop_timeout_set(&uplink_timer, uplink_period(UPLINK_SAMPLE_MS));
}

/* the checked uplinks, each device once, and how many of them fail */
static void uplinks_count(int *checked, int *failing)
{
	const char *seen[UPLINK_JOBS * 2];
	int n = 0, down = 0, i;
	bool dup;

	json_object_object_foreach(uplinks, key, st) {
		json_object *r = json_object_object_get(st, "reach");

		(void)key;
		if (!r || !jstr(st, "dev") || n >= (int)(sizeof(seen) / sizeof(seen[0])))
			continue;
		for (i = 0, dup = false; i < n; i++)
			dup = dup || !strcmp(seen[i], jstr(st, "dev"));
		if (dup)	/* one device seen as a modem's and as a plain default (boot) */
			continue;
		seen[n++] = jstr(st, "dev");
		down += jstr(r, "level") && !strcmp(jstr(r, "level"), "down");
	}
	*checked = n;
	*failing = down;
}

/* ---- the proxy guard (spec 20.8): direct checks blocked, the internet there through the local proxy ---- */

#define PROXY_GUARD_MS 300000	/* one probe per five minutes at most, its answer good for twice that */
static struct uloop_process pg_proc;
static bool pg_running, pg_ok;
static long long pg_at = -PROXY_GUARD_MS;

/* on unless core.proxy_guard '0'; core.proxy_guard_proxy host:port, else a local clash/mihomo's port */
static bool proxy_guard_enabled(void)
{
	json_object *c = core_uci();

	return !(c && jstr(c, "proxy_guard") && !strcmp(jstr(c, "proxy_guard"), "0"));
}

static void proxy_guard_exited(struct uloop_process *p, int ret)
{
	bool was = pg_ok;

	(void)p;
	pg_running = false;
	pg_at = now_mono_ms();
	pg_ok = ret == 0;
	if (pg_ok && !was)
		ULOG_WARN("every direct check fails, but the internet answers through the local proxy: "
			  "the checks look firewall-blocked, no modem is recovered for it\n");
}

/* every checked uplink fails: ask through the local proxy, now and then */
void proxy_guard_turn(void)
{
	const char *argv[3 + 8], *slash = strrchr(route_helper, '/');
	char path[PATH_MAX];
	json_object *c = core_uci(), *t = reach_targets();
	int n, down, k = 0;
	size_t i;
	pid_t pid;

	if (!uplinks || pg_running || !proxy_guard_enabled())
		return;
	uplinks_count(&n, &down);
	if (n < 1 || down < n) {
		pg_ok = false;
		return;
	}
	if (now_mono_ms() - pg_at < PROXY_GUARD_MS)
		return;
	snprintf(path, sizeof(path), "%.*sproxy-probe", slash ? (int)(slash - route_helper + 1) : 0, route_helper);
	argv[k++] = path;
	argv[k++] = c && jstr(c, "proxy_guard_proxy") ? jstr(c, "proxy_guard_proxy") : "auto";
	for (i = 0; i < json_object_array_length(t) && k < 10; i++)
		argv[k++] = json_object_get_string(json_object_array_get_idx(t, i));
	argv[k] = NULL;
	if ((pid = failover_exec(argv)) > 0) {
		pg_running = true;
		pg_proc.pid = pid;
		pg_proc.cb = proxy_guard_exited;
		uloop_process_add(&pg_proc);
	}
}

/*
 * ---- the internet through the tunnel (the owner 2026-10-23): under an operator's whitelist the carrier is «limited»,
 * yet podkop's VLESS (or another tunnel) on an allowed address carries everything else. tunnel-probe asks the tunnel's
 * own controller once a minute while the carrier is limited; the uplink reply says «works through the tunnel» ----
 */
#ifndef TUNNEL_EVERY_MS
#define TUNNEL_EVERY_MS 60000
#endif
static struct {
	bool running;
	long long at;		/* the last answer, monotonic ms; -1 none */
	char out[PATH_MAX];
	struct uloop_process proc;
} tun = { .at = -1 };
static json_object *tun_result;	/* {ok, via, outbound?, delay_ms?} of the last probe */
static long long tun_every = TUNNEL_EVERY_MS;	/* five times that when the probe runs sing-box's own fetch */

static void tunnel_exited(struct uloop_process *p, int ret)
{
	json_object *r = json_object_from_file(tun.out);
	bool was = tun_result && json_object_get_boolean(json_object_object_get(tun_result, "ok"));

	(void)p;
	tun.running = false;
	unlink(tun.out);
	json_object_put(tun_result);
	tun_result = NULL;
	if (WIFEXITED(ret) && WEXITSTATUS(ret) <= 1 && r && json_object_is_type(r, json_type_object)) {
		tun_result = r;
		r = NULL;
		if (json_object_get_boolean(json_object_object_get(tun_result, "ok")) && !was)
			ULOG_INFO("tunnel: the internet answers through %s (%s)\n", jstr(tun_result, "via") ? jstr(tun_result, "via") : "?",
				  jstr(tun_result, "outbound") ? jstr(tun_result, "outbound") : "?");
	}
	json_object_put(r);
	tun.at = now_mono_ms();
	tun_every = tun_result && jstr(tun_result, "via") && !strcmp(jstr(tun_result, "via"), "sing-box-fetch") ?
		    5 * TUNNEL_EVERY_MS : TUNNEL_EVERY_MS;
}

void tunnel_turn(const char *level)
{
	const char *slash = strrchr(route_helper, '/');
	char path[PATH_MAX];
	long long now = now_mono_ms();
	pid_t pid;

	if (!level || strcmp(level, "limited")) {
		/* a carrier with the whole internet, or none: nothing to say about a tunnel */
		json_object_put(tun_result);
		tun_result = NULL;
		tun.at = -1;
		return;
	}
	if (tun.running || (tun.at >= 0 && now - tun.at < tun_every))
		return;
	snprintf(path, sizeof(path), "%.*stunnel-probe", slash ? (int)(slash - route_helper + 1) : 0, route_helper);
	snprintf(tun.out, sizeof(tun.out), "%s/tunnel.json", run_dir);
	mkdir(run_dir, 0755);
	pid = fork();
	if (pid == 0) {
		int fd = open(tun.out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);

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
		execl(path, path, (char *)NULL);
		_exit(127);
	}
	if (pid < 0) {
		tun.at = now;
		return;
	}
	tun.running = true;
	tun.proc.pid = pid;
	tun.proc.cb = tunnel_exited;
	uloop_process_add(&tun.proc);
}

/* the uplink reply's tunnel block: a fresh answer only (three probes' time) */
static json_object *tunnel_view(void)
{
	json_object *o;

	if (!tun_result || tun.at < 0 || now_mono_ms() - tun.at > 3 * tun_every)
		return NULL;
	o = json_object_get(tun_result);
	return o;
}

/*
 * None of the checked uplinks answers: two or more (R5), or one while the
 * internet answers through the local proxy (the proxy guard): the targets,
 * the upstream or a firewall, not a modem.
 */
bool uplinks_all_failing(void)
{
	int n, down;

	if (!uplinks)
		return false;
	uplinks_count(&n, &down);
	return n >= 1 && down == n && (n >= 2 || (pg_ok && now_mono_ms() - pg_at < 2 * PROXY_GUARD_MS));
}

static json_object *reach_view(json_object *reach)
{
	json_object *r;

	if (!reach)
		return NULL;
	r = json_object_new_object();
	json_object_object_foreach(reach, k, v)
		if (strcmp(k, "mono") && strcmp(k, "redirect_asked"))
			json_object_object_add(r, k, json_object_get(v));
	json_object_object_add(r, "age_s", json_object_new_int64(
		(now_mono_ms() - json_object_get_int64(json_object_object_get(reach, "mono"))) / 1000));
	return r;
}

/* the uplink part of a served device: device, role, check, traffic, network */
json_object *uplink_view_of(const char *id, json_object *sess)
{
	json_object *st = uplinks ? json_object_object_get(uplinks, id) : NULL, *o = json_object_new_object(), *net;
	json_object *n = json_object_object_get(sess, "netifd");
	const char *dev = jstr(st, "dev") ? jstr(st, "dev") : session_dev(sess);
	const char *role = mm_uplink_role(jstr(sess, "state"), dev, default_dev, json_object_object_get(st, "reach"));
	long long mtu;

	json_object_object_add(o, "device", dev ? json_object_new_string(dev) : NULL);
	json_object_object_add(o, "role", json_object_new_string(role));
	/* a check of a session that is gone says nothing (the next sample drops it) */
	json_object_object_add(o, "reach", strcmp(role, "down") ? reach_view(json_object_object_get(st, "reach")) : NULL);
	if (strcmp(role, "down") && json_object_object_get(st, "dns"))
		json_object_object_add(o, "dns", json_object_get(json_object_object_get(st, "dns")));
	if (strcmp(role, "down") && json_object_object_get(st, "dns_check")) {
		json_object *c = json_object_object_get(st, "dns_check"), *v = json_object_new_object();

		json_object_object_foreach(c, k, val)
			if (strcmp(k, "since"))
				json_object_object_add(v, k, json_object_get(val));
		json_object_object_add(o, "dns_check", v);
	}
	if (json_object_object_get(st, "traffic"))
		json_object_object_add(o, "traffic", mm_traffic_view(json_object_object_get(st, "traffic")));
	/* the carrier under a whitelist with a tunnel over it that answers: said on the modem too, not «limited» alone (the
	 * owner, 2026-10-28: «limited access … но инет работает через подкоп, и этого не увидел в интерфейсе») */
	if (!strcmp(role, "limited")) {
		json_object *t = tunnel_view();

		if (t && json_object_get_boolean(json_object_object_get(t, "ok"))) {
			json_object *v = json_object_new_object();

			json_object_object_add(v, "ok", json_object_new_boolean(1));
			if (jstr(t, "via"))
				json_object_object_add(v, "via", json_object_new_string(jstr(t, "via")));
			if (jstr(t, "outbound"))
				json_object_object_add(v, "outbound", json_object_new_string(jstr(t, "outbound")));
			json_object_object_add(o, "tunnel", v);
		}
		json_object_put(t);
	}
	net = json_object_new_object();
	json_object_object_add(net, "default_route", json_object_new_boolean(dev && !strcmp(dev, default_dev)));
	if (dev && read_ll(dev, "mtu", &mtu))
		json_object_object_add(net, "mtu", json_object_new_int64(mtu));
	if (jstr(n, "gateway") || jstr(n, "gateway4") || jstr(n, "gateway6"))
		json_object_object_add(net, "gateway", json_object_new_string(
			jstr(n, "gateway") ? jstr(n, "gateway") : jstr(n, "gateway4") ? jstr(n, "gateway4") : jstr(n, "gateway6")));
	if (json_object_object_get(n, "dns"))
		json_object_object_add(net, "dns", json_object_get(json_object_object_get(n, "dns")));
	if (json_object_object_get(n, "metric"))
		json_object_object_add(net, "metric", json_object_get(json_object_object_get(n, "metric")));
	json_object_object_add(o, "network", net);
	return o;
}


enum { FF_DEVICE, __FF_MAX };
const struct blobmsg_policy forgive_policy[1] = {
	[FF_DEVICE] = { .name = "device", .type = BLOBMSG_TYPE_STRING },
};

/* the operator takes a demoted link back (failback "demote"): one device, or every one */
/*
 * netifd's own metric of each device it holds up (network.interface dump): the base a route had before anyone moved it.
 * «Восстановить приоритет» takes it for a base failover keeps at or above the penalty while netifd's is lower: a penalty
 * taken for a base by an engine before r53 (the owner's WBR3000, 2026-12-10: the wired WAN at 60000, its own 30000; no
 * button could bring it back). Bases the channel table set are below the penalty and stay.
 */
/* an interface of netifd's dump carries this family's default route (wan and wan6 often share one l3_device: the r53
 * audit); a dump with no routes and no addresses is read as IPv4 */
static bool fo_iface_family(json_object *f, bool v6)
{
	json_object *rt = json_object_object_get(f, "route"), *a;

	if (json_object_is_type(rt, json_type_array)) {
		for (size_t i = 0; i < json_object_array_length(rt); i++) {
			json_object *r = json_object_array_get_idx(rt, i);
			const char *t = jstr(r, "target");

			if (t && !json_object_get_int(json_object_object_get(r, "mask")) && !strcmp(t, v6 ? "::" : "0.0.0.0"))
				return true;
		}
		return false;
	}
	a = json_object_object_get(f, v6 ? "ipv6-address" : "ipv4-address");
	if (json_object_is_type(a, json_type_array))
		return json_object_array_length(a) > 0;
	return !v6 && !json_object_object_get(f, "ipv6-address");
}

/* netifd's own default route of the family at metric k: a route the admin gave in UCI (an interface with defaultroute off
 * and its own 40100 over the interface's 100) comes with its metric in the dump; it is netifd's, never a penalty of ours
 * (the r54 audit) */
static bool fo_netifd_route_at(json_object *f, bool v6, long long k)
{
	json_object *rt = json_object_object_get(f, "route");

	for (size_t i = 0; json_object_is_type(rt, json_type_array) && i < json_object_array_length(rt); i++) {
		json_object *r = json_object_array_get_idx(rt, i), *m = json_object_object_get(r, "metric");
		const char *t = jstr(r, "target");

		if (t && m && !json_object_get_int(json_object_object_get(r, "mask")) && !strcmp(t, v6 ? "::" : "0.0.0.0") &&
		    json_object_get_int64(m) == k)
			return true;
	}
	return false;
}

/* a metric failover moved is its base plus whole penalties: an admin's own 42000 over netifd's 100 is not one (the r53
 * audit) */
static bool fo_moved_by_us(long long now, long long base, long long penalty)
{
	return penalty > 0 && now > base && (now - base) % penalty == 0;
}

/* loaded: the journal's devices (the first look heals only those: a base this engine recorded is a base); only: the
 * operator's «Восстановить приоритет» for one device, any record */
static bool fo_heal_bases(json_object *state, json_object *loaded, const char *only, long long penalty, json_object *routes, bool v6)
{
	struct ubus_context *ctx = &conn.ctx;
	struct blob_buf args = { 0 };
	json_object *out = NULL, *ifs, *seen;
	uint32_t id;
	size_t i;
	bool done = true;

	if (!state)
		return true;
	if (!ubus_up || ubus_lookup_id(ctx, "network.interface", &id))
		return false;
	blob_buf_init(&args, 0);
	ubus_invoke(ctx, id, "dump", args.head, ubus_json_cb, &out, 2000);
	blob_buf_free(&args);
	ifs = out ? json_object_object_get(out, "interface") : NULL;
	if (!ifs || !json_object_is_type(ifs, json_type_array)) {
		json_object_put(out);
		return false;
	}
	seen = json_object_new_object();
	for (i = 0; ifs && json_object_is_type(ifs, json_type_array) && i < json_object_array_length(ifs); i++) {
		json_object *f = json_object_array_get_idx(ifs, i), *st, *m = json_object_object_get(f, "metric");
		const char *dev = jstr(f, "l3_device");
		long long base;

		if (!dev || !m || !json_object_get_boolean(json_object_object_get(f, "up")) || (only && strcmp(only, dev)) ||
		    !fo_iface_family(f, v6))
			continue;
		json_object_object_add(seen, dev, json_object_new_boolean(true));
		if (!(st = json_object_object_get(state, dev))) {
			/* failover's first look (routes given), with no journal of r53 or later since the boot: a route at or
			 * above the penalty while netifd's is lower is one moved by an older engine (its stop kept the pin's
			 * penalties); known so, it is not moved again. With a journal, a route it has no record of is not ours
			 * (the r54 audit: an admin's 40100 over netifd's 100 went to 100) */
			size_t j;
			json_object **older = v6 ? &fo_older6 : &fo_older;

			if (fo_journal)
				continue;

			for (j = 0; routes && j < json_object_array_length(routes); j++) {
				json_object *r = json_object_array_get_idx(routes, j);
				long long k = json_object_get_int64(json_object_object_get(r, "metric"));

				if (strcmp(jstr(r, "dev"), dev) || k < penalty || !fo_moved_by_us(k, json_object_get_int64(m), penalty) ||
				    fo_netifd_route_at(f, v6, k))
					continue;
				st = json_object_new_object();
				json_object_object_add(st, "base", json_object_new_int64(json_object_get_int64(m)));
				json_object_object_add(st, "set", json_object_new_int64(k));
				if (!*older)
					*older = json_object_new_object();
				json_object_object_add(*older, dev, st);
				ULOG_INFO("failover: %s at %lld may be a penalty an older engine left (netifd's metric is %lld): "
					  "given back on the operator's word only\n", dev, k, (long long)json_object_get_int64(m));
				break;
			}
			continue;
		}
		if (!only && !json_object_object_get(loaded, dev))
			continue;	/* recorded by this engine: its base is netifd's or the table's own */
		base = json_object_get_int64(json_object_object_get(st, "base"));
		if (base >= penalty && fo_moved_by_us(base, json_object_get_int64(m), penalty)) {
			ULOG_INFO("failover: %s takes netifd's metric %lld for its base again (was %lld)\n", dev,
				    (long long)json_object_get_int64(m), base);
			json_object_object_add(st, "base", json_object_new_int64(json_object_get_int64(m)));
		}
	}
	/* a recorded base at or above the penalty (or, with no journal, a moved-looking route) on a device netifd does not
	 * hold up yet (a WAN down at the boot, an empty early dump): the first look is not over (the r54 audit) */
	if (!only) {
		json_object_object_foreach(state, sdev, sst) {
			if (json_object_object_get(loaded, sdev) && !json_object_object_get(seen, sdev) &&
			    json_object_get_int64(json_object_object_get(sst, "base")) >= penalty)
				done = false;
		}
		/* with no journal, a high route on a device netifd does not hold up yet waits for it: shown, if it is one */
		for (i = 0; !fo_journal && routes && i < json_object_array_length(routes); i++) {
			json_object *r = json_object_array_get_idx(routes, i);
			const char *rd = jstr(r, "dev");

			if (rd && !json_object_object_get(seen, rd) && !json_object_object_get(state, rd) &&
			    json_object_get_int64(json_object_object_get(r, "metric")) >= penalty)
				done = false;
		}
	}
	json_object_put(seen);
	json_object_put(out);
	return done;
}

int m_failover_forgive(struct ubus_context *ctx, struct ubus_object *obj,
			      struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__FF_MAX];
	const char *dev;
	json_object *o;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(forgive_policy, __FF_MAX, tb, blob_data(msg), blob_len(msg));
	dev = tb[FF_DEVICE] ? blobmsg_get_string(tb[FF_DEVICE]) : NULL;
	if (fo_state)
		mm_failover_forgive(fo_state, dev);
	if (fo_state6)
		mm_failover_forgive(fo_state6, dev);
	/* the operator's word for a route that looked like an older engine's penalty: its base is netifd's metric */
	for (int v = 0; v < 2; v++) {
		json_object *older = v ? fo_older6 : fo_older, **state = v ? &fo_state6 : &fo_state, *take;

		if (!older)
			continue;
		take = json_object_new_array();
		json_object_object_foreach(older, odev, ost) {
			if (dev && strcmp(dev, odev))
				continue;
			if (!*state)
				*state = json_object_new_object();
			/* failover took the metric it found for the base: the route is at it, so nothing of failover's is lost */
			if (!json_object_object_get(*state, odev) ||
			    json_object_get_int64(json_object_object_get(json_object_object_get(*state, odev), "base")) ==
			    json_object_get_int64(json_object_object_get(ost, "set"))) {
				json_object *copy = NULL;

				json_object_deep_copy(ost, &copy, NULL);
				json_object_object_add(*state, odev, copy);
				ULOG_INFO("failover: %s goes back to netifd's metric %lld on the operator's word\n", odev,
					  (long long)json_object_get_int64(json_object_object_get(ost, "base")));
			}
			json_object_array_add(take, json_object_new_string(odev));
		}
		for (size_t i = 0; i < json_object_array_length(take); i++)
			json_object_object_del(older, json_object_get_string(json_object_array_get_idx(take, i)));
		json_object_put(take);
	}
	{
		json_object *opts = failover_opts(false);
		long long penalty = json_object_get_int64(json_object_object_get(opts, "penalty"));

		fo_heal_bases(fo_state, NULL, dev, penalty, NULL, false);
		fo_heal_bases(fo_state6, NULL, dev, penalty, NULL, true);
		json_object_put(opts);
	}
	failover_turn();
	o = failover_view();
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/*
 * «Закрепить» on a modem's card (the owner, 2026-11-20: «принудительное приколачивание, чтобы не убегало даже если инет
 * упал, даже если в настройках стоит автоматика»): core.pin names the modem whose route alone carries the traffic, its
 * internet or not, failover on or off (failover.c, opts.pin). One modem at a time; a pin false takes it off.
 */
enum { PIN_ID, PIN_ON, PIN_WHO, __PIN_MAX };
const struct blobmsg_policy pin_policy[3] = {
	[PIN_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[PIN_ON] = { .name = "pin", .type = BLOBMSG_TYPE_BOOL },
	[PIN_WHO] = { .name = "who", .type = BLOBMSG_TYPE_STRING },
};

int m_pin(struct ubus_context *ctx, struct ubus_object *obj, struct ubus_request_data *req, const char *method,
		 struct blob_attr *msg)
{
	struct blob_attr *tb[__PIN_MAX];
	json_object *o = json_object_new_object(), *ops, *op, *rec;
	const char *id, *was = pin_id(), *who;
	char err[160], d[96], prev[160] = "";
	bool on;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(pin_policy, __PIN_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[PIN_ID] || !tb[PIN_ON]) {
		json_object_put(o);
		return UBUS_STATUS_INVALID_ARGUMENT;
	}
	if (was)
		snprintf(prev, sizeof(prev), "%s", was);
	rec = mm_registry_find(&registry, blobmsg_get_string(tb[PIN_ID]));
	on = blobmsg_get_bool(tb[PIN_ON]);
	/* the pinned modem gone since the boot is not in the registry: unpinned by its id all the same (the external audit
	 * of fb354160, the second report: else only pinning another one lifted it) */
	if (!on && (!rec || !jstr(rec, "device_id")) && *prev && !strcmp(prev, blobmsg_get_string(tb[PIN_ID])))
		id = prev;	/* a copy: the apply below reads the config anew */
	else if (!rec || !jstr(rec, "device_id")) {
		json_object_put(o);
		return UBUS_STATUS_NOT_FOUND;
	} else
		id = jstr(rec, "device_id");
	who = tb[PIN_WHO] ? blobmsg_get_string(tb[PIN_WHO]) : "LuCI";
	/* a frozen modem is not pinned (r48 audit); a pin already on it is still lifted */
	if (on && frozen(id)) {
		json_object_object_add(o, "result", json_object_new_string("refused"));
		json_object_object_add(o, "reason", json_object_new_string("the modem is frozen by the operator"));
		goto reply;
	}
	if (!on && strcmp(prev, id)) {
		json_object_object_add(o, "result", json_object_new_string("unchanged"));
		goto reply;
	}
	ops = json_object_new_array();
	op = json_object_new_object();
	json_object_object_add(op, "op", json_object_new_string(on ? "set" : "delete"));
	json_object_object_add(op, "package", json_object_new_string("medvemodem"));
	json_object_object_add(op, "section", json_object_new_string("core"));
	json_object_object_add(op, "option", json_object_new_string("pin"));
	if (on)
		json_object_object_add(op, "value", json_object_new_string(id));
	json_object_array_add(ops, op);
	rc = mm_uci_apply(conf_dir, cfg.savedir, ops, err, sizeof(err));
	json_object_put(ops);
	if (rc) {
		json_object_object_add(o, "result", json_object_new_string("failed"));
		json_object_object_add(o, "reason", json_object_new_string(err));
		goto reply;
	}
	snprintf(d, sizeof(d), "by the operator (%.40s)", who);
	if (on && *prev && strcmp(prev, id))
		mm_history_add(&history, prev, (long long)time(NULL), now_mono_ms(), "unpinned", "another modem pinned");
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), on ? "pinned" : "unpinned", d);
	history_dirty = true;
	ULOG_INFO("failover: %s %s by the operator\n", id, on ? "pinned" : "unpinned");
	failover_turn();
	json_object_object_add(o, "result", json_object_new_string("done"));
reply:
	json_object_object_add(o, "failover", failover_view());
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/*
 * The links failover never makes main by itself (core.failover_manual), set whole: the Telegram bot's exclusion
 * menu edits a draft and applies it at once, with the list it started from in «expect» - when LuCI changed the list
 * in between, nothing is written and the reply carries the list as it is now (result «changed»).
 */
enum { FM_DEVICES, FM_EXPECT, __FM_MAX };
const struct blobmsg_policy manual_policy[2] = {
	[FM_DEVICES] = { .name = "devices", .type = BLOBMSG_TYPE_ARRAY },
	[FM_EXPECT] = { .name = "expect", .type = BLOBMSG_TYPE_ARRAY },
};

static json_object *manual_now(void)
{
	json_object *c = core_uci(), *m = c ? json_object_object_get(c, "failover_manual") : NULL, *out = json_object_new_array();

	if (m && json_object_is_type(m, json_type_string))
		json_object_array_add(out, json_object_get(m));
	for (size_t i = 0; m && json_object_is_type(m, json_type_array) && i < json_object_array_length(m); i++)
		json_object_array_add(out, json_object_get(json_object_array_get_idx(m, i)));
	return out;
}

static bool same_set(json_object *a, struct blob_attr *b)
{
	struct blob_attr *cur;
	size_t rem, n = 0;

	blobmsg_for_each_attr(cur, b, rem) {
		bool found = false;

		if (blobmsg_type(cur) != BLOBMSG_TYPE_STRING)
			return false;
		for (size_t i = 0; i < json_object_array_length(a); i++)
			found = found || !strcmp(json_object_get_string(json_object_array_get_idx(a, i)), blobmsg_get_string(cur));
		if (!found)
			return false;
		n++;
	}
	return n == json_object_array_length(a);
}

int m_failover_manual(struct ubus_context *ctx, struct ubus_object *obj,
			     struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__FM_MAX], *cur;
	json_object *o = json_object_new_object(), *now = manual_now(), *list = json_object_new_array(), *ops, *op;
	char err[160];
	size_t rem;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(manual_policy, __FM_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[FM_DEVICES]) {
		json_object_put(o); json_object_put(now); json_object_put(list);
		return UBUS_STATUS_INVALID_ARGUMENT;
	}
	blobmsg_for_each_attr(cur, tb[FM_DEVICES], rem) {
		const char *d = blobmsg_type(cur) == BLOBMSG_TYPE_STRING ? blobmsg_get_string(cur) : "";
		size_t k, n = strlen(d);
		bool dup = false;

		for (k = 0; k < n && (isalnum((unsigned char)d[k]) || strchr("._@-", d[k])); k++)
			;
		if (!n || n > 15 || k != n || json_object_array_length(list) >= 16) {
			json_object_put(o); json_object_put(now); json_object_put(list);
			return UBUS_STATUS_INVALID_ARGUMENT;
		}
		for (k = 0; k < json_object_array_length(list); k++)
			dup = dup || !strcmp(json_object_get_string(json_object_array_get_idx(list, k)), d);
		if (!dup)
			json_object_array_add(list, json_object_new_string(d));
	}
	if (tb[FM_EXPECT] && !same_set(now, tb[FM_EXPECT])) {
		json_object_object_add(o, "result", json_object_new_string("changed"));
		json_object_object_add(o, "manual", now);
		json_object_put(list);
		goto reply;
	}
	ops = json_object_new_array();
	op = json_object_new_object();
	json_object_object_add(op, "op", json_object_new_string(json_object_array_length(list) ? "set" : "delete"));
	json_object_object_add(op, "package", json_object_new_string("medvemodem"));
	json_object_object_add(op, "section", json_object_new_string("core"));
	json_object_object_add(op, "option", json_object_new_string("failover_manual"));
	if (json_object_array_length(list))
		json_object_object_add(op, "value", json_object_get(list));
	json_object_array_add(ops, op);
	rc = mm_uci_apply(conf_dir, cfg.savedir, ops, err, sizeof(err));
	json_object_put(ops);
	json_object_put(now);
	if (rc) {
		json_object_object_add(o, "result", json_object_new_string("failed"));
		json_object_object_add(o, "reason", json_object_new_string(err));
		json_object_put(list);
		goto reply;
	}
	ULOG_INFO("failover: the links kept manual set by the operator: %zu\n", json_object_array_length(list));
	failover_turn();
	json_object_object_add(o, "result", json_object_new_string("done"));
	json_object_object_add(o, "manual", list);
reply:
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

int m_uplink(struct ubus_context *ctx, struct ubus_object *obj,
		    struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	json_object *paths = json_object_new_array(), *o, *kroutes, *wired;
	char *r4 = slurp(PROC_NET_ROUTE);
	int rc;

	(void)obj; (void)method; (void)msg;
	/* the kernel's metric beside the configured one: the Expert table of the channels (HANDOFF 200 item 16) */
	kroutes = mm_failover_routes(r4 ? r4 : "");
	free(r4);
	if (registry.devices) {
		json_object_object_foreach(registry.devices, id, rec) {
			json_object *srv, *u, *p, *conn;
			size_t k;

			if (!json_object_get_boolean(json_object_object_get(rec, "present")))
				continue;
			srv = served(rec);
			u = json_object_object_get(srv, "uplink");
			p = json_object_new_object();
			json_object_object_add(p, "device_id", json_object_new_string(id));
			if (jstr(srv, "name"))
				json_object_object_add(p, "name", json_object_new_string(jstr(srv, "name")));
			json_object_object_add(p, "device", json_object_get(json_object_object_get(u, "device")));
			json_object_object_add(p, "role", json_object_get(json_object_object_get(u, "role")));
			json_object_object_add(p, "reach", json_object_get(json_object_object_get(u, "reach")));
			if (json_object_object_get(srv, "phone"))
				json_object_object_add(p, "phone", json_object_get(json_object_object_get(srv, "phone")));
			if (json_object_object_get(u, "dns"))
				json_object_object_add(p, "dns", json_object_get(json_object_object_get(u, "dns")));
			json_object_object_add(p, "rx_rate", json_object_get(json_object_object_get(json_object_object_get(u, "traffic"), "rx_rate")));
			json_object_object_add(p, "tx_rate", json_object_get(json_object_object_get(json_object_object_get(u, "traffic"), "tx_rate")));
			path_traffic(p, json_object_object_get(u, "traffic"));
			if (traffic_peak_of(id))	/* spec §42: the highest 5 s rates since the router booted */
				json_object_object_add(p, "peak", json_object_get(traffic_peak_of(id)));
			conn = json_object_object_get(srv, "connection");
			if (json_object_object_get(conn, "metric"))
				json_object_object_add(p, "metric", json_object_get(json_object_object_get(conn, "metric")));
			for (k = 0; jstr(u, "device") && k < json_object_array_length(kroutes); k++) {
				json_object *r = json_object_array_get_idx(kroutes, k);

				if (jstr(r, "dev") && !strcmp(jstr(r, "dev"), jstr(u, "device")))
					json_object_object_add(p, "kernel_metric", json_object_get(json_object_object_get(r, "metric")));
			}
			json_object_array_add(paths, p);
			json_object_put(srv);
		}
	}
	if (uplinks) {
		json_object_object_foreach(uplinks, key, st) {
			json_object *p, *ph;

			bool modem = false;
			size_t i;

			if (strncmp(key, "dev:", 4))
				continue;
			/* the engine learned this device is a modem's: the modem's path says it */
			for (i = 0; i < json_object_array_length(paths); i++)
				modem = modem || !strcmp(jstr(json_object_array_get_idx(paths, i), "device") ?
							 jstr(json_object_array_get_idx(paths, i), "device") : "", key + 4);
			if (modem)
				continue;
			p = json_object_new_object();
			json_object_object_add(p, "device", json_object_new_string(key + 4));
			if ((ph = phone_of(key)))	/* a phone sharing over Wi-Fi (mgr_phonetel.c) */
				json_object_object_add(p, "phone", ph);
			json_object_object_add(p, "role", json_object_new_string(
				mm_uplink_role("connected", key + 4, default_dev, json_object_object_get(st, "reach"))));
			json_object_object_add(p, "reach", reach_view(json_object_object_get(st, "reach")));
			path_traffic(p, json_object_object_get(st, "traffic"));
			for (size_t k = 0; k < json_object_array_length(kroutes); k++)
				if (jstr(json_object_array_get_idx(kroutes, k), "dev") && !strcmp(jstr(json_object_array_get_idx(kroutes, k), "dev"), key + 4))
					json_object_object_add(p, "kernel_metric", json_object_get(json_object_object_get(json_object_array_get_idx(kroutes, k), "metric")));
			json_object_array_add(paths, p);
		}
	}
	/* the router's own uplinks (a wired WAN) with netifd's device: the order of «Приоритет» and the channels' names */
	wired = wired_now(NULL);
	for (size_t i = 0; i < json_object_array_length(wired); i++) {
		json_object *w = json_object_array_get_idx(wired, i), *st = netifd_call(jstr(w, "interface"), "status");

		bool listed = false;
		json_object *a4 = json_object_object_get(st, "ipv4-address");
		const char *addr = json_object_is_type(a4, json_type_array) && json_object_array_length(a4) ?
				   jstr(json_object_array_get_idx(a4, 0), "address") : NULL;

		json_object_object_add(w, "up", json_object_new_boolean(json_object_get_boolean(json_object_object_get(st, "up"))));
		if (jstr(st, "l3_device")) {
			json_object_object_add(w, "device", json_object_new_string(jstr(st, "l3_device")));
			for (size_t k = 0; k < json_object_array_length(paths); k++) {
				json_object *p = json_object_array_get_idx(paths, k);

				if (!jstr(p, "device_id") && jstr(p, "device") && !strcmp(jstr(p, "device"), jstr(st, "l3_device"))) {
					json_object_object_add(p, "interface", json_object_new_string(jstr(w, "interface")));
					/* the page names the channel by it: wired WAN, PPPoE, L2TP (the owner, 2026-10-25) */
					json_object_object_add(p, "proto", json_object_get(json_object_object_get(w, "proto")));
					json_object_object_add(p, "metric", json_object_get(json_object_object_get(w, "metric")));
					if (addr)
						json_object_object_add(p, "address", json_object_new_string(addr));
					listed = true;
				}
			}
		}
		/* a wired uplink the checks do not watch (behind a modem, failover off) or down (no cable, no lease) is a row
		 * too: the channels table showed the modems alone (the owner's R3S, r14: «почему тут не видно wan») */
		if (!listed) {
			json_object *p = json_object_new_object();
			bool up = json_object_get_boolean(json_object_object_get(st, "up"));

			bool carries = up && jstr(st, "l3_device") && *default_dev && !strcmp(jstr(st, "l3_device"), default_dev);

			/* a device only while up: netifd may keep l3_device on a down interface, and the page reads a path with a
			 * device as one with a session; the wire that carries the default route before the first check is the
			 * primary, not «standing by» (Gemini's review of r15) */
			if (up && jstr(st, "l3_device"))
				json_object_object_add(p, "device", json_object_new_string(jstr(st, "l3_device")));
			json_object_object_add(p, "interface", json_object_new_string(jstr(w, "interface")));
			json_object_object_add(p, "proto", json_object_get(json_object_object_get(w, "proto")));
			json_object_object_add(p, "metric", json_object_get(json_object_object_get(w, "metric")));
			json_object_object_add(p, "role", json_object_new_string(carries ? "carrying" : up ? "standby" : "down"));
			if (addr && up)
				json_object_object_add(p, "address", json_object_new_string(addr));
			for (size_t k = 0; up && jstr(st, "l3_device") && k < json_object_array_length(kroutes); k++)
				if (jstr(json_object_array_get_idx(kroutes, k), "dev") &&
				    !strcmp(jstr(json_object_array_get_idx(kroutes, k), "dev"), jstr(st, "l3_device")))
					json_object_object_add(p, "kernel_metric", json_object_get(json_object_object_get(json_object_array_get_idx(kroutes, k), "metric")));
			json_object_array_add(paths, p);
		}
		json_object_put(st);
	}
	json_object_put(kroutes);
	o = mm_uplink_summary(paths, *default_dev ? default_dev : NULL);
	{
		json_object *wl = wlmode_view();

		if (wl)
			json_object_object_add(o, "wlmode", wl);
	}
	json_object_object_add(o, "default_device", *default_dev ? json_object_new_string(default_dev) : NULL);
	json_object_object_add(o, "paths", paths);
	json_object_object_add(o, "wired", wired);
	json_object_object_add(o, "services", ready_services_view());
	json_object_object_add(o, "failover", failover_view());
	{
		json_object *t = tunnel_view();

		if (t) {
			json_object *v = json_object_new_object();

			json_object_object_foreach(t, k, val)
				json_object_object_add(v, k, json_object_get(val));
			json_object_object_add(v, "age_s", json_object_new_int64((now_mono_ms() - tun.at) / 1000));
			json_object_object_add(o, "tunnel", v);
			json_object_put(t);
		}
	}
	{
		json_object *g = json_object_new_object();

		json_object_object_add(g, "enabled", json_object_new_boolean(proxy_guard_enabled()));
		/* the checks fail, the internet answers through the local proxy: no recovery for it */
		json_object_object_add(g, "blocked_checks", json_object_new_boolean(pg_ok && now_mono_ms() - pg_at < 2 * PROXY_GUARD_MS));
		if (pg_at >= 0)
			json_object_object_add(g, "age_s", json_object_new_int64((now_mono_ms() - pg_at) / 1000));
		json_object_object_add(o, "proxy_guard", g);
	}
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/* the recovery history and the last pre-reset snapshot (22.1.6), for diagnostic bundles */
/* «Проверить связь»: the reach and DNS check of a connected modem now, not at its next turn */
int m_check(struct ubus_context *ctx, struct ubus_object *obj,
		   struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__DEVICE_MAX];
	json_object *rec, *st, *o, *srv, *sess;
	const char *id, *result;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(device_policy, __DEVICE_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[DEVICE_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = mm_registry_find(&registry, blobmsg_get_string(tb[DEVICE_ID]))))
		return UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	srv = served(rec);
	sess = json_object_object_get(srv, "session");
	if (!json_object_get_boolean(json_object_object_get(rec, "present")) || !session_dev(sess) ||
	    !jstr(sess, "state") || strcmp(jstr(sess, "state"), "connected"))
		result = "not-connected";
	else if (frozen(id))
		result = "frozen";
	else if (reach_running(id))
		result = "running";
	else {
		/* a session the sampler has not seen yet is checked on this pass anyway; a check asked by hand asks the
		 * operator's page again too (r163 §10: `check` sent no plain HTTP once the episode had asked) */
		if (uplinks && (st = json_object_object_get(uplinks, id))) {
			json_object_object_add(st, "next", json_object_new_int64(0));
			json_object *rch = json_object_object_get(st, "reach");

			if (rch)	/* json-c's object_del on NULL crashes: no check yet, nothing asked */
				json_object_object_del(rch, "redirect_asked");
		}
		uloop_timeout_set(&uplink_timer, 0);
		result = "started";
	}
	json_object_put(srv);
	o = json_object_new_object();
	json_object_object_add(o, "device_id", json_object_new_string(id));
	json_object_object_add(o, "result", json_object_new_string(result));
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}


void core_uplink_start(void)
{
	uplink_load();
	uplink_timer.cb = uplink_tick;
	uloop_timeout_set(&uplink_timer, 0);
}

void core_uplink_stop_procs(void)
{
	struct uloop_process *left[] = { &fo_proc, &tun.proc };
	size_t k;

	for (k = 0; k < sizeof(left) / sizeof(left[0]); k++)
		if (left[k]->pending && left[k]->pid > 0) {
			kill(-left[k]->pid, SIGKILL);
			kill(left[k]->pid, SIGKILL);
			uloop_process_delete(left[k]);
		}
}

void core_uplink_stop_jobs(void)
{
	int k;

	for (k = 0; k < UPLINK_JOBS; k++)
		if (reach_jobs[k].active)
			reach_close(&reach_jobs[k]);
	if (dns_job.active) {
		if (dns_job.fd.registered)
			uloop_fd_delete(&dns_job.fd);
		close(dns_job.fd.fd);
		uloop_timeout_cancel(&dns_job.timer);
	}
	uplink_save(true);
}

void core_uplink_restore_and_free(void)
{
	if (rr_running && rr_proc.pid > 0) {
		kill(-rr_proc.pid, SIGKILL);
		wait_child(rr_proc.pid, NULL);
		uloop_process_delete(&rr_proc);
		uloop_timeout_cancel(&rr_deadline);
		rr_running = false;
	}
	failover_restore_all();
	free(fo_saved);
	fo_saved = NULL;
	json_object_put(fo_state);
	fo_state = NULL;
	json_object_put(fo_state6);
	fo_state6 = NULL;
	json_object_put(fo_loaded);
	fo_loaded = NULL;
	json_object_put(fo_loaded6);
	fo_loaded6 = NULL;
	json_object_put(fo_older);
	fo_older = NULL;
	json_object_put(fo_older6);
	fo_older6 = NULL;
	json_object_put(fo_events);
	fo_events = NULL;
	json_object_put(fo_reasons);
	fo_reasons = NULL;
	json_object_put(fo_routes);
	fo_routes = NULL;
	json_object_put(route_lost);
	route_lost = NULL;
	json_object_put(uplinks);
	uplinks = NULL;
	json_object_put(mm_return);
	mm_return = NULL;
	json_object_put(mm_return_tried);
	mm_return_tried = NULL;
	json_object_put(defaults);
	defaults = NULL;
	json_object_put(restricted_defaults);
	restricted_defaults = NULL;
	json_object_put(restricted_none);
	restricted_none = NULL;
}
