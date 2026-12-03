/* SPDX-License-Identifier: GPL-3.0-only */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <libubox/ulog.h>

#include "at.h"
#include "daemon.h"
#include "dial.h"
#include "history.h"

/*
 * The network's DNS for a native MBIM interface (r34.1; the owner, 2026-12-01: «интерфейс оставлять без DNS нельзя»).
 *
 * OpenWrt 25.12's umbim mbim.sh hands the DNS servers the modem reported to <iface>_4 only with `option dhcp '1'`; the
 * default is auto, so the static address comes without them and a router whose only uplink is that modem resolves no
 * name (24.10 added them unless peerdns was 0; a colleague's field report on 25.12.6). MedveModem writes proto mbim
 * itself for a native MBIM modem (netcfg.c), so it fills them in: an interface of proto mbim, connected, with no DNS on
 * any of its parts gets a dynamic `<iface>_dns` (proto none on @<iface>, the servers as its dns), which netifd puts into
 * resolv.conf.auto and takes away with the interface.
 *
 * The servers: the lines mbim.sh itself logged for this session (`ipv4dnsserver:` after its «Setting up»), what the
 * modem gave over MBIM; else the modem's +CGCONTRDP over the engine's AT port. Nothing is invented: no servers found,
 * nothing added, and the journal says so once.
 */

#define MBIMDNS_TRIES 3		/* reads per session before it is said and left */
#define MBIMDNS_AT_MS 5000
#define MBIMDNS_MAX 4		/* servers kept */

static json_object *state;	/* device_id -> {iface, since, tries, said, done} */

static bool ip_ok(const char *s)
{
	unsigned char buf[16];

	return s && *s && (inet_pton(AF_INET, s, buf) == 1 || inet_pton(AF_INET6, s, buf) == 1) &&
	       strcmp(s, "0.0.0.0") && strcmp(s, "::");
}

static void add_server(json_object *list, const char *s)
{
	size_t i, n = json_object_array_length(list);

	if (!ip_ok(s) || n >= MBIMDNS_MAX)
		return;
	for (i = 0; i < n; i++)
		if (!strcmp(json_object_get_string(json_object_array_get_idx(list, i)), s))
			return;
	json_object_array_add(list, json_object_new_string(s));
}

/*
 * mbim.sh's own lines for the interface, netifd's prefix «netifd: <iface> (<pid>): »: the servers after the last
 * «mbim[<pid>] Setting up» (the current session), as the modem reported them over MBIM.
 */
static json_object *servers_from_log(const char *iface)
{
	const char *prog = getenv("MEDVEMODEM_LOGREAD") ? getenv("MEDVEMODEM_LOGREAD") : "logread";
	char cmd[256], line[512], tag[96];
	json_object *list = json_object_new_array();
	FILE *f;

	snprintf(tag, sizeof(tag), "netifd: %s (", iface);
	snprintf(cmd, sizeof(cmd), "%s 2>/dev/null", prog);
	if (!(f = popen(cmd, "r")))
		return list;
	while (fgets(line, sizeof(line), f)) {
		char *p = strstr(line, tag), *v;

		if (!p)
			continue;
		p = strchr(p + strlen(tag), ')');
		if (!p)
			continue;
		if (strstr(p, "mbim[") && strstr(p, "Setting up")) {
			json_object_put(list);	/* a newer session: what came before is not its */
			list = json_object_new_array();
			continue;
		}
		if (!(v = strstr(p, "ipv4dnsserver:")) && !(v = strstr(p, "ipv6dnsserver:")))
			continue;
		v = strchr(v, ':') + 1;
		v += strspn(v, " \t");
		v[strcspn(v, " \t\r\n")] = '\0';
		add_server(list, v);
	}
	pclose(f);
	return list;
}

static bool apply(const char *id, const char *iface, json_object *servers, const char *from)
{
	json_object *cfg = json_object_new_object();
	char name[64], dev[64], detail[160];
	bool ok;

	snprintf(name, sizeof(name), "%s_dns", iface);
	snprintf(dev, sizeof(dev), "@%s", iface);
	json_object_object_add(cfg, "name", json_object_new_string(name));
	json_object_object_add(cfg, "ifname", json_object_new_string(dev));
	json_object_object_add(cfg, "proto", json_object_new_string("none"));
	json_object_object_add(cfg, "dns", json_object_get(servers));
	ok = netifd_add_dynamic(cfg);
	json_object_put(cfg);
	snprintf(detail, sizeof(detail), "%s: %d from %s%s", iface, (int)json_object_array_length(servers), from,
		 ok ? "" : ", netifd refused");
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "mbim-dns", detail);
	history_dirty = true;
	ULOG_INFO("mbim dns %s: %s %s\n", id, detail, json_object_to_json_string_ext(servers, JSON_C_TO_STRING_PLAIN));
	return ok;
}

static void said_none(const char *id, json_object *e)
{
	char detail[96];

	if (json_object_get_boolean(json_object_object_get(e, "said")))
		return;
	json_object_object_add(e, "said", json_object_new_boolean(1));
	snprintf(detail, sizeof(detail), "%s: the modem reported no DNS servers", jstr(e, "iface") ? jstr(e, "iface") : "?");
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "mbim-dns", detail);
	history_dirty = true;
	ULOG_WARN("mbim dns %s: %s\n", id, detail);
}

/* +CGCONTRDP: the dial's own reading of it (dial.c), empty fields kept in their places (the r36 audit: a bare empty
 * gateway moved the DNS into its column) */
static json_object *servers_from_cgcontrdp(const char *raw)
{
	json_object *list = json_object_new_array(), *dns = json_object_new_array();
	char gw[16];
	size_t i;

	if (mm_dial_cgcontrdp(raw, gw, dns))
		for (i = 0; i < json_object_array_length(dns); i++)
			add_server(list, json_object_get_string(json_object_array_get_idx(dns, i)));
	json_object_put(dns);
	return list;
}

static json_object *entry_of(const char *id, const char *iface, long long since)
{
	json_object *e = state ? json_object_object_get(state, id) : NULL;

	if (!state)
		state = json_object_new_object();
	/* another interface, or another session (it came up again): read afresh */
	if (e && (!jstr(e, "iface") || strcmp(jstr(e, "iface"), iface) ||
		  since != json_object_get_int64(json_object_object_get(e, "since"))))
		e = NULL;
	if (!e) {
		e = json_object_new_object();
		json_object_object_add(e, "iface", json_object_new_string(iface));
		json_object_object_add(e, "since", json_object_new_int64(since));
		json_object_object_add(state, id, e);
	}
	return e;
}

void mbimdns_at_exited(struct at_job *j, json_object *responses, const char *error)
{
	json_object *e = state ? json_object_object_get(state, j->device_id) : NULL, *servers;
	const char *raw = jstr(responses, "AT+CGCONTRDP");

	if (!e || json_object_get_boolean(json_object_object_get(e, "done")))
		return;
	servers = !error && raw ? servers_from_cgcontrdp(raw) : json_object_new_array();
	if (json_object_array_length(servers) && jstr(e, "iface") && !frozen(j->device_id))
		json_object_object_add(e, "done", json_object_new_boolean(apply(j->device_id, jstr(e, "iface"), servers, "AT+CGCONTRDP")));
	else if (json_object_get_int(json_object_object_get(e, "tries")) >= MBIMDNS_TRIES)
		said_none(j->device_id, e);
	json_object_put(servers);
}

void mbimdns_tick(void)
{
	if (!registry.devices)
		return;
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *srv, *sess, *e, *servers, *dns;
		const char *iface, *proto, *st, *node, *why = NULL;
		int tries;

		if (!json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id) || rec_busy(id))
			continue;
		srv = served(rec);
		sess = json_object_object_get(srv, "session");
		iface = jstr(sess, "interface");
		proto = jstr(sess, "proto");
		st = jstr(sess, "state");
		/* the DNS of all its parts: mm0, mm0_4/_6 (umbim's) and mm0_dns (ours) */
		dns = json_object_object_get(json_object_object_get(sess, "netifd"), "dns");
		if (!iface || !proto || strcmp(proto, "mbim") || !st || strcmp(st, "connected") ||
		    (json_object_is_type(dns, json_type_array) && json_object_array_length(dns) > 0)) {
			json_object_put(srv);
			continue;
		}
		e = entry_of(id, iface, json_object_get_int64(json_object_object_get(sess, "since")));
		tries = json_object_get_int(json_object_object_get(e, "tries"));
		if (json_object_get_boolean(json_object_object_get(e, "done")) || tries >= MBIMDNS_TRIES) {
			json_object_put(srv);
			continue;
		}
		/* a question already asked: its answer first, no log read meanwhile (the second r36 audit) */
		if (at_running(id, AT_DNS)) {
			json_object_put(srv);
			continue;
		}
		servers = servers_from_log(iface);
		if (json_object_array_length(servers)) {
			json_object_object_add(e, "tries", json_object_new_int(++tries));
			json_object_object_add(e, "done", json_object_new_boolean(apply(id, iface, servers, "the MBIM session")));
		} else if ((node = engine_at_port(srv, &why))) {
			/* a try is one question that was asked: a port busy with another job spends none (the r36 audit) */
			json_object *cmds = json_object_new_array(), *x = json_object_new_object();

			json_object_array_add(cmds, json_object_new_string("AT+CGCONTRDP"));
			json_object_object_add(x, "op", json_object_new_string("mbim_dns"));
			if (at_begin(NULL, NULL, rec, AT_DNS, node, cmds, NULL, MBIMDNS_AT_MS, x) == 0)
				json_object_object_add(e, "tries", json_object_new_int(++tries));
		} else {
			json_object_object_add(e, "tries", json_object_new_int(++tries));
			if (tries >= MBIMDNS_TRIES)
				said_none(id, e);
		}
		json_object_put(servers);
		json_object_put(srv);
	}
}
