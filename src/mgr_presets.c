/* SPDX-License-Identifier: GPL-3.0-only */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "daemon.h"
#include "presets.h"

/* ---- presets for the AT console and USSD (spec 11.5, 38) ---- */

enum { PRE_ID, __PRE_MAX };
const struct blobmsg_policy presets_policy[1] = {
	[PRE_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
};

static json_object *preset_file(const char *name)
{
	char path[512], *text;
	json_object *o;

	snprintf(path, sizeof(path), "%s/%s", PRESET_DIR, name);
	if (!(text = slurp(path)))
		return NULL;
	o = json_tokener_parse(text);
	free(text);
	return o;
}

/* the AT presets that fit the modem, marked by hazard, and the USSD codes of its SIM's operator */
int m_presets(struct ubus_context *ctx, struct ubus_object *obj, struct ubus_request_data *req,
		     const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__PRE_MAX];
	json_object *rec, *srv, *mm, *card, *at, *ussd, *o, *codes;
	const char *id, *vidpid, *plmn, *imsi;
	char vid[8] = "", imsi_plmn[8] = "";
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(presets_policy, __PRE_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[PRE_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = mm_registry_find(&registry, blobmsg_get_string(tb[PRE_ID]))))
		return UBUS_STATUS_NOT_FOUND;
	id = jstr(rec, "device_id");
	srv = served(rec);
	mm = json_object_object_get(srv, "modemmanager");
	card = json_object_object_get(mm, "sim_card");
	imsi = sim_imsi_of(id);
	vidpid = jstr(rec, "vidpid");
	if (vidpid)
		snprintf(vid, sizeof(vid), "%.4s", vidpid);
	/* the SIM's own operator; its IMSI (Russia: a two-digit MNC); the network it is on */
	if (imsi && strlen(imsi) >= 5)
		snprintf(imsi_plmn, sizeof(imsi_plmn), "%.5s", imsi);
	plmn = jstr(card, "operator_code") ? jstr(card, "operator_code") : imsi_plmn[0] ? imsi_plmn : jstr(mm, "operator_code");
	at = preset_file("at-presets.json");
	ussd = preset_file("ussd-codes.json");
	o = json_object_new_object();
	json_object_object_add(o, "device_id", json_object_new_string(id));
	json_object_object_add(o, "at", mm_at_presets(at, jstr(json_object_object_get(srv, "profile"), "id"),
						      jstr(mm, "manufacturer") ? jstr(mm, "manufacturer") : jstr(rec, "manufacturer"),
						      jstr(mm, "model") ? jstr(mm, "model") : jstr(rec, "product"), vid));
	json_object_object_add(o, "at_owner", json_object_get(json_object_object_get(json_object_object_get(srv, "owner"), "at")));
	if (plmn)
		json_object_object_add(o, "plmn", json_object_new_string(plmn));
	codes = mm_ussd_codes(ussd, plmn);
	json_object_object_add(o, "ussd", codes);
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	json_object_put(at);
	json_object_put(ussd);
	json_object_put(srv);
	return rc;
}

