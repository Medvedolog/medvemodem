/* SPDX-License-Identifier: GPL-3.0-only */
#include <stdbool.h>
#include <string.h>

#include "simwatch.h"

static const char *s(json_object *o, const char *k)
{
	json_object *v = NULL;

	return o && json_object_object_get_ex(o, k, &v) && json_object_is_type(v, json_type_string) ? json_object_get_string(v) : NULL;
}

static bool is(const char *v, const char *a)
{
	return v && !strcmp(v, a);
}

static bool registered(const char *v)
{
	return is(v, "home") || is(v, "roaming") || is(v, "sms-only");
}

/* ModemManager's access technologies or the AT reading's: the highest generation said in words */
static const char *tech_of(json_object *list, const char *one)
{
	static const char *const map[][2] = { { "5gnr", "5G" }, { "nr", "5G" }, { "nr-nsa", "5G" }, { "lte-5gc", "LTE" },
					      { "lte", "LTE" }, { "umts", "3G" }, { "hspa", "3G" }, { "hsdpa", "3G" }, { "hsupa", "3G" },
					      { "hspa-plus", "3G" }, { "evdo0", "3G" }, { "gsm", "2G" }, { "gprs", "2G" }, { "edge", "2G" },
					      { "gsm-compact", "2G" } };
	size_t i, k, n = json_object_is_type(list, json_type_array) ? json_object_array_length(list) : 0;

	for (i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
		for (k = 0; k < n; k++)
			if (is(json_object_get_string(json_object_array_get_idx(list, k)), map[i][0]))
				return map[i][1];
		if (is(one, map[i][0]))
			return map[i][1];
	}
	return NULL;
}

json_object *mm_simwatch_verdict(json_object *srv, json_object *at)
{
	json_object *o = json_object_new_object(), *mm = NULL, *sess = NULL, *reg = NULL;
	const char *state = "unknown", *tech = NULL, *op = NULL, *sst;

	json_object_object_get_ex(srv, "modemmanager", &mm);
	json_object_object_get_ex(srv, "session", &sess);
	json_object_object_get_ex(at, "registration", &reg);
	sst = s(sess, "state");
	if (mm && (s(mm, "registration") || s(mm, "failed_reason") || s(mm, "state"))) {
		const char *r = s(mm, "registration"), *f = s(mm, "failed_reason");

		tech = tech_of(json_object_object_get(mm, "access_tech"), NULL);
		op = s(mm, "operator") ? s(mm, "operator") : s(mm, "operator_code");
		state = f && strstr(f, "sim") ? "no-sim" : is(r, "denied") ? "denied" : registered(r) ? "no-data" :
			r || s(mm, "state") ? "searching" : "unknown";
	} else if (at) {
		const char *cs = s(reg, "cs"), *ps = s(reg, "ps"), *eps = s(reg, "eps"), *nr = s(reg, "nr");

		tech = tech_of(NULL, s(at, "access_technology"));
		op = s(at, "operator_code") ? s(at, "operator_code") : s(at, "operator");
		state = is(cs, "denied") || is(ps, "denied") || is(eps, "denied") || is(nr, "denied") ? "denied" :
			registered(ps) || registered(eps) || registered(nr) ? "online-able" :
			registered(cs) ? "no-data" : cs || ps || eps || nr ? "searching" : "unknown";
		if (!strcmp(state, "online-able"))
			state = "no-data";	/* registered for packets; online only with its session up */
	}
	if (is(sst, "connected"))
		state = "online";
	json_object_object_add(o, "state", json_object_new_string(state));
	if (tech)
		json_object_object_add(o, "tech", json_object_new_string(tech));
	if (op && *op)
		json_object_object_add(o, "operator", json_object_new_string(op));
	return o;
}
