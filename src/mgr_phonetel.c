// SPDX-License-Identifier: GPL-3.0-only
/*
 * What a phone in tethering says of itself (r71, docs/PHONE-TELEMETRY-TZ.md): its signal, cell, battery and heat, sent by
 * an app on the phone with `phone_report`. The router cannot read any of it: a tether has no control channel.
 * Reading only: nothing here changes the phone, and a report changes nothing but what the pages show.
 *
 * Owns: the last report of each phone, RAM only, PHONE_TTL_MS long: a phone that fell silent leaves no old signal behind.
 * A value out of its range is dropped alone, the rest of the report stands. The phone's random id is never served.
 *
 * A second thing for the apps: the contract in `status` (app_contract), so that an app asks for what is there instead of
 * guessing by the package's version.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <libubox/blobmsg_json.h>
#include <libubox/ulog.h>

#include "daemon.h"

#define PHONE_TTL_MS 45000
#define PHONE_MIN_MS 2000	/* one report of a phone in this time */
#define PHONE_MAX_BYTES 4096
#define PHONES_MAX 8

static json_object *phones;	/* phone_id -> {at, bound, explicit, view} */

/* ---- the contract ---- */

/* `level` changes only when something is renamed or taken away; what is new is a new word in `can` */
json_object *app_contract(void)
{
	static const char *const can[] = { "aim", "priority", "priority_who", "radio_confirm", "sim_watch", "channel_history",
					   "phone_report" };
	json_object *o = json_object_new_object(), *a = json_object_new_array();

	for (size_t i = 0; i < sizeof(can) / sizeof(can[0]); i++)
		json_object_array_add(a, json_object_new_string(can[i]));
	json_object_object_add(o, "level", json_object_new_int(1));
	json_object_object_add(o, "can", a);
	return o;
}

/* ---- a report's fields ---- */

static bool number(json_object *v, double lo, double hi)
{
	return (json_object_is_type(v, json_type_int) || json_object_is_type(v, json_type_double)) &&
	       json_object_get_double(v) >= lo && json_object_get_double(v) <= hi;
}

static void take_int(json_object *to, json_object *from, const char *key, long long lo, long long hi)
{
	json_object *v = json_object_object_get(from, key);

	/* a whole number only: 19.9 % is not 19 % */
	if (number(v, (double)lo, (double)hi) && json_object_get_double(v) == (double)json_object_get_int64(v))
		json_object_object_add(to, key, json_object_new_int64(json_object_get_int64(v)));
}

static void take_bool(json_object *to, json_object *from, const char *key)
{
	json_object *v = json_object_object_get(from, key);

	if (json_object_is_type(v, json_type_boolean))
		json_object_object_add(to, key, json_object_new_boolean(json_object_get_boolean(v)));
}

/* a short name in the phone's own words: no control characters; the pages set it as text */
static void take_text(json_object *to, json_object *from, const char *key, size_t max)
{
	const char *s = jstr(from, key);

	if (!s || !*s || strlen(s) > max)
		return;
	for (const char *c = s; *c; c++)
		if ((unsigned char)*c < 0x20 || *c == 0x7f)
			return;
	json_object_object_add(to, key, json_object_new_string(s));
}

static void take_word(json_object *to, json_object *from, const char *key, const char *const *words)
{
	const char *s = jstr(from, key);

	for (; s && *words; words++)
		if (!strcmp(s, *words))
			json_object_object_add(to, key, json_object_new_string(s));
}

static bool band_name(const char *s)
{
	return s && (*s == 'B' || *s == 'n') && s[1] && strlen(s) <= 4 && strspn(s + 1, "0123456789") == strlen(s + 1);
}

static json_object *network_view(json_object *n)
{
	static const char *const rats[] = { "GSM", "EDGE", "UMTS", "HSPA", "LTE", "LTE_CA", "NR_NSA", "NR", NULL };
	json_object *v = json_object_new_object(), *ca = json_object_object_get(n, "ca"), *bands;
	const char *plmn = jstr(n, "plmn");

	take_text(v, n, "operator", 48);
	if (plmn && (strlen(plmn) == 5 || strlen(plmn) == 6) && strspn(plmn, "0123456789") == strlen(plmn))
		json_object_object_add(v, "plmn", json_object_new_string(plmn));
	take_word(v, n, "rat", rats);
	take_int(v, n, "sim_slot", 1, 4);
	take_bool(v, n, "volte");
	take_int(v, n, "rsrp", -150, -30);
	take_int(v, n, "rsrq", -30, 0);
	take_int(v, n, "sinr", -20, 50);
	take_int(v, n, "rssi", -130, -20);
	take_int(v, n, "level", 0, 4);
	take_int(v, n, "pci", 0, 1007);
	take_int(v, n, "earfcn", 0, 262143);
	take_int(v, n, "nrarfcn", 0, 3279165);
	if (band_name(jstr(n, "band")))
		json_object_object_add(v, "band", json_object_new_string(jstr(n, "band")));
	take_int(v, n, "bw_mhz", 1, 400);
	take_int(v, n, "ci", 0, 68719476735LL);
	take_int(v, n, "tac", 0, 16777215);
	take_int(v, n, "enbid", 0, 4294967295LL);
	if (json_object_is_type(ca, json_type_object)) {
		json_object *c = json_object_new_object(), *from = json_object_object_get(ca, "bands");

		take_bool(c, ca, "active");
		take_int(c, ca, "carriers", 1, 16);
		take_int(c, ca, "total_bw_mhz", 1, 1600);
		bands = json_object_new_array();
		for (size_t i = 0; json_object_is_type(from, json_type_array) && i < json_object_array_length(from) && i < 16; i++) {
			json_object *b = json_object_array_get_idx(from, i);

			if (json_object_is_type(b, json_type_string) && band_name(json_object_get_string(b)))
				json_object_array_add(bands, json_object_get(b));
		}
		if (json_object_array_length(bands))
			json_object_object_add(c, "bands", bands);
		else
			json_object_put(bands);
		if (json_object_object_length(c))
			json_object_object_add(v, "ca", c);
		else
			json_object_put(c);
	}
	return v;
}

static json_object *battery_view(json_object *b)
{
	static const char *const status[] = { "charging", "discharging", "full", "not_charging", NULL };
	static const char *const plugged[] = { "none", "ac", "usb", "wireless", "dock", NULL };
	static const char *const health[] = { "good", "overheat", "dead", "over_voltage", "failure", "cold", NULL };
	json_object *v = json_object_new_object(), *t = json_object_object_get(b, "temp_c");

	take_int(v, b, "pct", 0, 100);
	take_bool(v, b, "charging");
	take_word(v, b, "status", status);
	take_word(v, b, "plugged", plugged);
	if (number(t, -20, 120))
		json_object_object_add(v, "temp_c", json_object_get(t));
	take_int(v, b, "voltage_mv", 2500, 5500);
	take_word(v, b, "health", health);
	return v;
}

static void put_group(json_object *view, const char *key, json_object *group)
{
	if (json_object_object_length(group))
		json_object_object_add(view, key, group);
	else
		json_object_put(group);
}

static json_object *report_view(json_object *r)
{
	static const char *const tether[] = { "usb", "wifi", "none", NULL };
	static const char *const heat[] = { "none", "light", "moderate", "severe", "critical", "emergency", "shutdown", NULL };
	json_object *v = json_object_new_object(), *t = json_object_new_object();

	json_object_object_add(v, "source", json_object_new_string("app"));
	take_text(v, r, "model", 64);
	take_text(v, r, "android_ver", 16);
	take_word(v, r, "tether", tether);
	put_group(v, "network", network_view(json_object_object_get(r, "network")));
	put_group(v, "battery", battery_view(json_object_object_get(r, "battery")));
	take_word(t, json_object_object_get(r, "thermal"), "status", heat);
	put_group(v, "thermal", t);
	return v;
}

/* ---- whose channel it is ---- */

/* 2: a phone by its USB maker; 1: a USB router of no known maker whose web told nothing, which a phone of another maker
 * looks like; 0: a modem, a known stick, an iPhone (its cell is closed to apps) */
static int phone_like(json_object *rec)
{
	json_object *s = json_object_get_boolean(json_object_object_get(rec, "present")) ? served(rec) : NULL;
	const char *prof = jstr(json_object_object_get(s, "profile"), "id");
	int like = 0;

	if (prof && !strncmp(prof, "phone-android-", 14))
		like = 2;
	else if (prof && !strcmp(prof, "generic-hilink") && !json_object_object_get(s, "modemmanager") &&
		 !web_model(jstr(rec, "device_id")) && !json_object_object_get(s, "sim_operator"))
		like = 1;
	json_object_put(s);
	return like;
}

/* the one device of that likeness, NULL when there are none or several */
static const char *only_usb(int want, int *count)
{
	const char *id = NULL;

	*count = 0;
	if (registry.devices) {
		json_object_object_foreach(registry.devices, k, rec)
			if (phone_like(rec) == want && ++*count == 1)
				id = k;
	}
	return *count == 1 ? id : NULL;
}

/* the one Wi-Fi uplink; a wired WAN is no phone's */
static const char *only_wifi(void)
{
	const char *key = NULL;
	int n = 0;

	if (uplinks) {
		json_object_object_foreach(uplinks, k, st) {
			char path[128];

			(void)st;
			if (strncmp(k, "dev:", 4))
				continue;
			snprintf(path, sizeof(path), "%s/%s/phy80211", SYS_NET, k + 4);
			if (!access(path, F_OK) && ++n == 1)
				key = k;
		}
	}
	return n == 1 ? key : NULL;
}

static const char *channel_of(json_object *r, bool *named)
{
	const char *id = jstr(r, "device_id"), *tether = jstr(r, "tether"), *found;
	int n;

	*named = id && *id;
	if (*named) {	/* the owner's choice in the app: this one or none, never another */
		json_object *rec = mm_registry_find(&registry, id);

		return rec && phone_like(rec) ? jstr(rec, "device_id") : NULL;
	}
	if (tether && !strcmp(tether, "none"))
		return NULL;
	if (!tether || strcmp(tether, "wifi")) {
		if ((found = only_usb(2, &n)) || n > 1)
			return found;
		if (tether && !strcmp(tether, "usb"))	/* a phone of a maker we do not know: only when it says it is on USB */
			return only_usb(1, &n);
	}
	return only_wifi();
}

/* ---- the reports kept ---- */

static long long ttl_ms(void)
{
	const char *e = getenv("MEDVEMODEM_PHONE_TTL_MS");	/* the tests' short life */

	return e && atoll(e) > 0 ? atoll(e) : PHONE_TTL_MS;
}

static bool fresh(json_object *p)
{
	return now_mono_ms() - json_object_get_int64(json_object_object_get(p, "at")) < ttl_ms();
}

static void drop_stale(void)
{
	json_object *gone = json_object_new_array();

	json_object_object_foreach(phones, k, p)
		if (!fresh(p))
			json_object_array_add(gone, json_object_new_string(k));
	for (size_t i = 0; i < json_object_array_length(gone); i++)
		json_object_object_del(phones, json_object_get_string(json_object_array_get_idx(gone, i)));
	json_object_put(gone);
}

/* another phone reports for this channel already: it keeps it, unless this one was given the channel by name */
static bool taken(const char *phone, const char *key, bool named)
{
	json_object_object_foreach(phones, k, p)
		if (strcmp(k, phone) && jstr(p, "bound") && !strcmp(jstr(p, "bound"), key)) {
			if (!named || json_object_get_boolean(json_object_object_get(p, "named")))
				return true;
			json_object_object_del(p, "bound");
		}
	return false;
}

json_object *phone_of(const char *key)
{
	if (!phones || !key)
		return NULL;
	json_object_object_foreach(phones, k, p) {
		json_object *v = NULL;

		(void)k;
		if (!jstr(p, "bound") || strcmp(jstr(p, "bound"), key) || !fresh(p) ||
		    json_object_deep_copy(json_object_object_get(p, "view"), &v, NULL))
			continue;
		json_object_object_add(v, "age_s", json_object_new_int64(
			(now_mono_ms() - json_object_get_int64(json_object_object_get(p, "at"))) / 1000));
		return v;
	}
	return NULL;
}

/* the signal's history of a USB phone; a Wi-Fi uplink is no device of the registry and has none */
static void to_history(const char *id, json_object *net)
{
	static const char *const keys[][2] = { { "rsrp", "rsrp_dbm" }, { "rsrq", "rsrq_db" }, { "sinr", "sinr_db" } };
	const char *rat = jstr(net, "rat");
	bool nr = rat && !strcmp(rat, "NR"), lte = rat && (!strncmp(rat, "LTE", 3) || !strcmp(rat, "NR_NSA"));
	json_object *m, *to;

	if (!nr && !lte)
		return;
	m = json_object_new_object();
	to = nr ? json_object_new_object() : m;
	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
		if (json_object_object_get(net, keys[i][0]))
			json_object_object_add(to, keys[i][1], json_object_get(json_object_object_get(net, keys[i][0])));
	if (nr)
		json_object_object_add(m, "nr", to);
	json_object_object_add(m, "access_technology", json_object_new_string(nr ? "5gnr" : "lte"));
	signal_sample_reading(id, m, (long long)time(NULL));
	json_object_put(m);
}

static const char *phone_take(json_object *r, char *bound, size_t size)
{
	const char *id = jstr(r, "phone_id"), *key;
	json_object *p, *view;
	bool named;

	if (!id || strlen(id) < 8 || strlen(id) > 64)
		return "invalid_phone_id";
	for (const char *c = id; *c; c++)
		if (!isalnum((unsigned char)*c) && *c != '-')
			return "invalid_phone_id";
	if (!phones)
		phones = json_object_new_object();
	drop_stale();
	p = json_object_object_get(phones, id);
	if (p && now_mono_ms() - json_object_get_int64(json_object_object_get(p, "at")) < PHONE_MIN_MS)
		return "rate_limited";
	if (!p && json_object_object_length(phones) >= PHONES_MAX)
		return "too_many_phones";
	key = channel_of(r, &named);
	if (key && !taken(id, key, named))
		snprintf(bound, size, "%s", key);
	view = report_view(r);
	if (*bound && strncmp(bound, "dev:", 4) && signal_history_on())
		to_history(bound, json_object_object_get(view, "network"));
	if (!p)
		ULOG_INFO("a phone's app reports its signal and battery%s%s\n", *bound ? " for " : ", no channel of its found", bound);
	p = json_object_new_object();
	json_object_object_add(p, "at", json_object_new_int64(now_mono_ms()));
	json_object_object_add(p, "named", json_object_new_boolean(named));
	if (*bound)
		json_object_object_add(p, "bound", json_object_new_string(bound));
	json_object_object_add(p, "view", view);
	json_object_object_add(phones, id, p);
	return NULL;
}

enum { PH_ID, __PH_MAX };
const struct blobmsg_policy phone_policy[1] = {
	[PH_ID] = { .name = "phone_id", .type = BLOBMSG_TYPE_STRING },
};

int m_phone_report(struct ubus_context *ctx, struct ubus_object *obj, struct ubus_request_data *req,
		   const char *method, struct blob_attr *msg)
{
	json_object *o = json_object_new_object(), *r = NULL;
	char bound[128] = "", *text;
	const char *error = "too_large";
	int rc;

	(void)obj; (void)method;
	text = blobmsg_format_json(msg, true);
	if (text && strlen(text) <= PHONE_MAX_BYTES) {
		r = json_tokener_parse(text);
		error = r ? phone_take(r, bound, sizeof(bound)) : "invalid";
	}
	free(text);
	json_object_put(r);
	json_object_object_add(o, "ok", json_object_new_boolean(!error));
	if (error) {
		json_object_object_add(o, "error", json_object_new_string(error));
	} else {
		json_object_object_add(o, "bound_to", *bound ? json_object_new_string(bound) : NULL);
		json_object_object_add(o, "ttl_s", json_object_new_int(PHONE_TTL_MS / 1000));
	}
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

void phone_mgr_stop(void)
{
	json_object_put(phones);
	phones = NULL;
}
