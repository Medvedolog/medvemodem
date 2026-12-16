/* SPDX-License-Identifier: GPL-3.0-only */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libubox/ulog.h>

#include "daemon.h"
#include "dial.h"

/*
 * The modem's address against the interface's (r60; a colleague's field report on the FM350, 2026-12-16).
 *
 * A session the engine dialled over AT (proto medvemodem, a profile's "dial" with transport "at" and flow "3gpp") gets
 * its IPv4 address from AT+CGPADDR, and netifd puts it on the interface. The network may change the address on the
 * active context without taking the link down, or drop the context while the device stays up with the old address
 * (ModemManager took the modem at boot and turned it off): the interface is up, its address answers nothing, and only
 * the internet check and the recovery ladder found it, minutes later. Here the modem is asked AT+CGPADDR=<cid> once a
 * minute; an address other than the interface's, or none, on two reads in a row fails the session, and the core brings it
 * up again at once (native_session_fail). An unanswered or refused read counts for nothing. A frozen modem, one being
 * recovered, dialled, hung up or changing its radio settings, one held for an eSIM read are left alone.
 */

#define SESSADDR_MS 60000	/* between reads of a healthy session */
#define SESSADDR_AGAIN_MS 10000	/* the second read after a mismatch */
#define SESSADDR_AT_MS 5000

static json_object *state;	/* device_id -> {iface, since, next, bad, asked} */

static long long period_ms(void)
{
	const char *e = getenv("MEDVEMODEM_SESSADDR_MS");	/* the tests' clock */

	return e && atoll(e) > 0 ? atoll(e) : SESSADDR_MS;
}

/* the IPv4 address netifd put on the interface (what the dial gave it), or false */
static bool iface_addr(const char *iface, char out[16])
{
	json_object *st = netifd_status(iface), *a4 = json_object_object_get(st, "ipv4-address");
	const char *a = json_object_is_type(a4, json_type_array) && json_object_array_length(a4) ?
			jstr(json_object_array_get_idx(a4, 0), "address") : NULL;

	snprintf(out, 16, "%s", a ? a : "");
	json_object_put(st);
	return out[0] != '\0';
}

/* a radio change between its write and its outcome: its own watch decides the session */
static bool radio_moving(const char *id)
{
	json_object *v = radio_change_view(id);
	const char *st = jstr(v, "state");
	bool moving = st && (!strcmp(st, "applying") || !strcmp(st, "applied") || !strcmp(st, "waiting") ||
			     !strcmp(st, "rolling_back"));

	json_object_put(v);
	return moving;
}

static json_object *entry_of(const char *id, const char *iface, long long since)
{
	json_object *e = state ? json_object_object_get(state, id) : NULL;

	if (!state)
		state = json_object_new_object();
	if (e && (!jstr(e, "iface") || strcmp(jstr(e, "iface"), iface) ||
		  since != json_object_get_int64(json_object_object_get(e, "since"))))
		e = NULL;
	if (!e) {
		e = json_object_new_object();
		json_object_object_add(e, "iface", json_object_new_string(iface));
		json_object_object_add(e, "since", json_object_new_int64(since));
		json_object_object_add(e, "next", json_object_new_int64(now_mono_ms() + period_ms()));
		json_object_object_add(state, id, e);
	}
	return e;
}

void sessaddr_at_exited(struct at_job *j, json_object *responses, const char *error)
{
	json_object *e = state ? json_object_object_get(state, j->device_id) : NULL, *rec, *srv, *s;
	const char *cmd = jstr(j->results, "cmd"), *raw = cmd ? jstr(responses, cmd) : NULL;
	char modem[16], have[16], why[160];
	int bad;

	if (!e)
		return;
	json_object_object_add(e, "asked", json_object_new_boolean(0));
	rec = registry.devices ? json_object_object_get(registry.devices, j->device_id) : NULL;
	srv = rec ? served(rec) : NULL;
	s = json_object_object_get(srv, "session");
	/* unanswered, refused, or the session gone meanwhile: nothing learned; the interface without IPv4: the core's own
	 * liveness check says so */
	if (error || !raw || !strstr(raw, "OK") || !s || !jstr(s, "state") || strcmp(jstr(s, "state"), "connected") ||
	    !jstr(s, "interface") || frozen(j->device_id) || rec_busy(j->device_id) || esim_reserved(j->device_id) ||
	    radio_moving(j->device_id) || !iface_addr(jstr(s, "interface"), have)) {
		/* asked again at the healthy pace, not at every pass (the r60 audit: an ERROR read every 5 s) */
		json_object_object_add(e, "next", json_object_new_int64(now_mono_ms() + period_ms()));
		json_object_put(srv);
		return;
	}
	json_object_put(srv);
	if (mm_dial_cgpaddr(raw, modem) && !strcmp(modem, have)) {
		json_object_object_add(e, "bad", json_object_new_int(0));
		json_object_object_add(e, "next", json_object_new_int64(now_mono_ms() + period_ms()));
		return;
	}
	bad = json_object_get_int(json_object_object_get(e, "bad")) + 1;
	json_object_object_add(e, "bad", json_object_new_int(bad));
	if (bad < 2) {
		json_object_object_add(e, "next", json_object_new_int64(now_mono_ms() + SESSADDR_AGAIN_MS));
		return;
	}
	if (modem[0])
		snprintf(why, sizeof(why), "the modem's context has the address %s, the interface %s (the network changed it)",
			 modem, have);
	else
		snprintf(why, sizeof(why), "the modem's context has no address (the session is gone on the modem)");
	json_object_object_del(state, j->device_id);
	native_session_fail(j->device_id, why);
}

void sessaddr_tick(void)
{
	if (!registry.devices)
		return;
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *srv = served(rec), *s = json_object_object_get(srv, "session"), *recipe, *cid, *e, *cmds, *x;
		const char *iface = jstr(s, "interface"), *node, *why = NULL;
		char cmd[32];

		if (!s || !jstr(s, "state") || strcmp(jstr(s, "state"), "connected") || !jstr(s, "proto") ||
		    strcmp(jstr(s, "proto"), "medvemodem") || !iface || !jstr(json_object_object_get(s, "netifd"), "l3_device") ||
		    !json_object_get_boolean(json_object_object_get(json_object_object_get(s, "netifd"), "ipv4"))) {
			if (state)
				json_object_object_del(state, id);
			json_object_put(srv);
			continue;
		}
		e = entry_of(id, iface, json_object_get_int64(json_object_object_get(s, "since")));
		if (!json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id) || rec_busy(id) ||
		    esim_reserved(id) || at_running(id, AT_DIAL) || at_running(id, AT_HANGUP) || at_running(id, AT_RADIO) ||
		    at_running(id, AT_ADDR) || radio_moving(id) || json_object_get_boolean(json_object_object_get(e, "asked")) ||
		    now_mono_ms() < json_object_get_int64(json_object_object_get(e, "next"))) {
			json_object_put(srv);
			continue;
		}
		recipe = json_object_object_get(json_object_object_get(srv, "profile"), "dial");
		cid = json_object_object_get(recipe, "cid");
		if (!jstr(recipe, "transport") || strcmp(jstr(recipe, "transport"), "at") || !jstr(recipe, "flow") ||
		    strcmp(jstr(recipe, "flow"), "3gpp") || !json_object_is_type(cid, json_type_int) ||
		    !(node = engine_at_port(srv, &why))) {
			json_object_object_add(e, "next", json_object_new_int64(now_mono_ms() + period_ms()));
			json_object_put(srv);
			continue;
		}
		snprintf(cmd, sizeof(cmd), "AT+CGPADDR=%d", json_object_get_int(cid));
		cmds = json_object_new_array();
		json_object_array_add(cmds, json_object_new_string(cmd));
		x = json_object_new_object();
		json_object_object_add(x, "op", json_object_new_string("session_address"));
		json_object_object_add(x, "cmd", json_object_new_string(cmd));
		/* a port busy with another job: asked again on the next pass */
		if (at_begin(NULL, NULL, rec, AT_ADDR, node, cmds, NULL, SESSADDR_AT_MS, x) == 0)
			json_object_object_add(e, "asked", json_object_new_boolean(1));
		json_object_put(srv);
	}
}
