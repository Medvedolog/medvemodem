// SPDX-License-Identifier: GPL-3.0-only
/*
 * «Убрать из списка» on the card of a modem pulled out of USB (r55): its card leaves the list, its name and settings stay
 * for its return. Its own method since the r54 audit (`forget` with `card` before).
 */
#include <libubox/ulog.h>

#include "daemon.h"

/*
 * «Убрать из списка» on an unplugged modem's card: its card only, its name and settings kept for its return (the owner's
 * OPIZ3, 2026-12-14: the button hid the card in that browser alone, the table and the overview kept it). Not while a
 * recovery or an eSIM operation holds the modem: a USB reset takes it off the bus for a while, and a record dropped under
 * the step came back as a new generation the step did not count (the r54 audit).
 */
void card_drop(const char *id, json_object *o)
{
	json_object *rec = mm_registry_find(&registry, id);
	const char *busy = NULL;

	if (rec && json_object_get_boolean(json_object_object_get(rec, "present")))
		busy = "the modem is connected";
	else if (rec_busy(id))
		busy = "a recovery is running on this modem";
	else if (esim_reserved(id))
		busy = "an eSIM operation holds this modem";
	if (busy) {
		json_object_object_add(o, "result", json_object_new_string("refused"));
		json_object_object_add(o, "reason", json_object_new_string(busy));
		return;
	}
	if (mm_registry_drop_absent(&registry, id)) {
		json_object_object_add(o, "card_removed", json_object_new_boolean(1));
		ULOG_INFO("%s: its card taken off the list by the operator (unplugged; its settings kept)\n", id);
		schedule_pass(true);
	}
	chanhist_forget(id);	/* asked for one the list no longer has too: its history is what is left of it */
	json_object_object_add(o, "result", json_object_new_string("done"));
}

/* its own method: `forget` with `card`, sent to an engine older than r54, was that engine's full «Забыть» (blobmsg skips a
 * field its policy lacks), the interface, the pause, the name and settings gone (the r54 audit). An older engine answers
 * this one «method not found» */
enum { DC_ID, __DC_MAX };
const struct blobmsg_policy drop_card_policy[1] = {
	[DC_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
};

int m_drop_card(struct ubus_context *ctx, struct ubus_object *obj,
		       struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__DC_MAX];
	json_object *o;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(drop_card_policy, __DC_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[DC_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	o = json_object_new_object();
	json_object_object_add(o, "device_id", json_object_new_string(blobmsg_get_string(tb[DC_ID])));
	card_drop(blobmsg_get_string(tb[DC_ID]), o);
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

