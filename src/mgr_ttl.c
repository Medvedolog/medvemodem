/* SPDX-License-Identifier: GPL-3.0-only */
#define _GNU_SOURCE
#include <limits.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

#include <libubox/ulog.h>

#include "daemon.h"
#include "ucistore.h"

/* ---- the fixed TTL of a modem's outgoing packets (a tariff for phones; field request 2026-10-13) ---- */

#define TTL_REFRESH_MS (10 * 60 * 1000)
#define TTL_RETRY_MS 60000
static char ttl_applied[512] = "?";	/* " dev ttl since" per modem, as the helper last ran; "?" clears leftovers once */
static long long ttl_applied_ms;
static struct uloop_process ttl_proc;
static bool ttl_running;
static int ttl_status = -1;		/* the helper's last exit: 0 done, 3 no egress hook, else refused */

/* config device / option ttl: 1..255, 0 when not set */
/*
 * The TTL asked for a modem, one more for a modem in router mode (the owner, 2026-12-02): a HiLink, a ZTE or a UFI
 * routes itself and takes one off what leaves the router, so 64 here reached the network as 63, a computer's look
 */
static bool routes_itself(const char *id)
{
	json_object *rec = mm_registry_find(&registry, id);
	const char *prefer = jstr(json_object_object_get(rec, "profile"), "prefer_owner");

	/* the profile's word, not served(): its connection view asks the TTL (a recursion) */
	return prefer && !strcmp(prefer, "hilink");
}

static int device_ttl(const char *id)
{
	const char *v = jstr(decision_of(id), "ttl");
	char *end = NULL;
	long n = v && *v ? strtol(v, &end, 10) : 0;

	if (!end || *end || n < 1 || n > 255)
		return 0;
	return n < 255 && routes_itself(id) ? (int)n + 1 : (int)n;
}

/*
 * config device / option ttl_in '1': the TTL of what comes in through the modem raised to 64 (the owner, 2026-12-06:
 * «Увеличивать TTL входящих пакетов», off by default). An operator sending TTL 1 down lets the router online and
 * the LAN not: a forwarded packet needs TTL 2 at least. The router's own packets keep theirs (the probe's look).
 */
static bool ttl_in_asked(const char *id)
{
	const char *v = jstr(decision_of(id), "ttl_in");

	return v && !strcmp(v, "1");
}

static void ttl_exited(struct uloop_process *p, int ret)
{
	int code = WIFEXITED(ret) ? WEXITSTATUS(ret) : 1;

	(void)p;
	ttl_running = false;
	/* a removal of every rule that failed is said too (an external audit of r43: with nothing wanted it said nothing) */
	if (code != ttl_status && code)
		ULOG_WARN("ttl: %s\n", code == 3 ? "no egress hook on a modem's device: offloaded connections keep their TTL" :
						   *ttl_applied ? "nft refused the TTL rules" : "nft kept the TTL rules turned off");
	ttl_status = code;
}

/* the sessions up with a TTL asked for, applied again on a change, a new session or every 10 min */
void ttl_turn(void)
{
	char want[sizeof(ttl_applied)] = "", path[PATH_MAX], list[sizeof(ttl_applied)], *save = NULL, *w;
	const char *argv[2 + 2 * 16];
	size_t used = 0;
	int n = 0, k = 0;
	bool failed;
	pid_t pid;

	if (ttl_running)
		return;
	if (uplinks) {
		json_object_object_foreach(uplinks, id, st) {
			int ttl = strncmp(id, "dev:", 4) && jstr(st, "dev") ? device_ttl(id) : 0;
			char key[48];

			/* the key: the session's start and the device's index, a new device of the same name is applied again at
			 * once, not at the next refresh (the r53 audit) */
			snprintf(key, sizeof(key), "%s@%u", jstr(st, "since") && *jstr(st, "since") ? jstr(st, "since") : "-",
				 jstr(st, "dev") ? if_nametoindex(jstr(st, "dev")) : 0);
			if (ttl && used + strlen(jstr(st, "dev")) + 96 < sizeof(want))
				used += (size_t)snprintf(want + used, sizeof(want) - used, " %s %d %s", jstr(st, "dev"), ttl, key);
			/* the TTL of what comes in raised (option ttl_in, the operator's choice: an operator sending TTL 1 down) */
			if (ttl_in_asked(id) && strncmp(id, "dev:", 4) && jstr(st, "dev") && used + strlen(jstr(st, "dev")) + 96 < sizeof(want))
				used += (size_t)snprintf(want + used, sizeof(want) - used, " %s in %s", jstr(st, "dev"), key);
		}
	}
	/* a helper that failed is asked again after a minute, the removal of every rule too (the external audit of
	 * fb354160, 06: a failed removal said nothing, and with nothing wanted it was never tried again) */
	failed = ttl_status > 0 && ttl_status != 3;
	if (!strcmp(want, ttl_applied) && (failed ? now_mono_ms() - ttl_applied_ms < TTL_RETRY_MS :
					   !*want || now_mono_ms() - ttl_applied_ms < TTL_REFRESH_MS))
		return;
	helper_path("ttl-fix", path, sizeof(path));
	snprintf(list, sizeof(list), "%s", want);
	argv[n++] = path;
	/* dev ttl since triples: the helper takes the pairs */
	for (w = strtok_r(list, " ", &save); w && n < 1 + 2 * 16; w = strtok_r(NULL, " ", &save), k++)
		if (k % 3 != 2)
			argv[n++] = w;
	argv[n] = NULL;
	if ((pid = failover_exec(argv)) > 0) {
		ttl_running = true;
		ttl_proc.pid = pid;
		ttl_proc.cb = ttl_exited;
		uloop_process_add(&ttl_proc);
		snprintf(ttl_applied, sizeof(ttl_applied), "%s", want);
		ttl_applied_ms = now_mono_ms();
	}
}

/* hardware flow offloading (fw4 defaults flow_offloading_hw '1', MediaTek's PPE): offloaded flows pass the kernel by,
 * no hook sees them and they keep their TTL (a WH3000 Pro owner's report, 2026-11-03: Beeline saw the tethering) */
static bool fw_hw_offload(void)
{
	static const char *const pk[] = { "firewall", NULL };
	char err[160];
	json_object *all = mm_uci_read(conf_dir, pk, err, sizeof(err)), *fw = all ? json_object_object_get(all, "firewall") : NULL;
	bool on = false;

	if (fw && json_object_is_type(fw, json_type_object)) {
		json_object_object_foreach(fw, k, sec) {
			(void)k;
			if (jstr(sec, ".type") && !strcmp(jstr(sec, ".type"), "defaults") && jstr(sec, "flow_offloading_hw") &&
			    !strcmp(jstr(sec, "flow_offloading_hw"), "1") && (!jstr(sec, "flow_offloading") || !strcmp(jstr(sec, "flow_offloading"), "1")))
				on = true;
		}
	}
	json_object_put(all);
	return on;
}

/* a flow is offloaded only between two devices of a hardware flowtable: a modem outside them keeps our rules
 * (the owner's WBR3000, r51: fw4's flowtable held the LAN ports and the wired WAN, not wwan0, and the card warned).
 * ttl-fix writes run_dir/ttl-flowtable with each run; before its first run the warning stands as it did. */
static bool hw_flowtable_has(const char *dev)
{
	char path[PATH_MAX], buf[2048], word[72];
	FILE *f;
	size_t n;
	bool in = false;

	snprintf(path, sizeof(path), "%s/ttl-flowtable", run_dir);
	if (!(f = fopen(path, "r")))
		return true;
	n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = 0;
	if (!dev || !*dev)
		return true;
	snprintf(word, sizeof(word), " %s ", dev);
	for (char *c = buf; *c; c++)
		if (*c == '\n' || *c == '\t')
			*c = ' ';
	if (n + 2 >= sizeof(buf))
		return true;	/* a list cut short proves nothing */
	memmove(buf + 1, buf, n + 1);
	buf[0] = ' ';
	strcat(buf, " ");
	in = strstr(buf, word) != NULL;
	return in;
}

/* the TTL of what comes in: the probe's last answer (mgr_ttlin.c) and the raise asked for, with its state */
json_object *ttl_in_view(const char *id)
{
	json_object *st = uplinks ? json_object_object_get(uplinks, id) : NULL, *o = ttlin_of(id);
	char mine[96];

	if (!ttl_in_asked(id))
		return o;
	if (!o)
		o = json_object_new_object();
	snprintf(mine, sizeof(mine), " %s in ", jstr(st, "dev") ? jstr(st, "dev") : "");
	json_object_object_add(o, "raise", json_object_new_boolean(1));
	json_object_object_add(o, "state", json_object_new_string(
		!jstr(st, "dev") ? "waiting" : !strstr(ttl_applied, mine) || ttl_running || ttl_status < 0 ? "applying" :
		ttl_status == 0 || ttl_status == 3 ? "on" : "failed"));
	return o;
}

/* what the modem page says: asked for, and whether the rules stand on this session's device */
json_object *ttl_view(const char *id)
{
	json_object *st = uplinks ? json_object_object_get(uplinks, id) : NULL, *o;
	int ttl = device_ttl(id);
	char mine[128];

	if (!ttl)
		return NULL;
	o = json_object_new_object();
	json_object_object_add(o, "value", json_object_new_int(ttl));
	snprintf(mine, sizeof(mine), " %s %d ", jstr(st, "dev") ? jstr(st, "dev") : "", ttl);
	json_object_object_add(o, "state", json_object_new_string(
		!jstr(st, "dev") ? "waiting" : !strstr(ttl_applied, mine) || ttl_running || ttl_status < 0 ? "applying" :
		ttl_status == 0 ? "on" : ttl_status == 3 ? "no-egress" : "failed"));
	if (jstr(st, "dev"))
		json_object_object_add(o, "device", json_object_new_string(jstr(st, "dev")));
	if (fw_hw_offload() && hw_flowtable_has(jstr(st, "dev")))
		json_object_object_add(o, "hw_offload", json_object_new_boolean(true));
	if (routes_itself(id))
		json_object_object_add(o, "router_mode", json_object_new_boolean(true));
	return o;
}

