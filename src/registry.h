#ifndef MEDVEMODEM_REGISTRY_H
#define MEDVEMODEM_REGISTRY_H

#include <stdbool.h>
#include <json-c/json.h>

/*
 * The authoritative device registry (spec section 7).
 *
 * Pure: every function works on the registry and its arguments only. The
 * daemon feeds it discovery passes; tests feed it fixtures.
 */
struct mm_registry {
	json_object *devices;	/* device_id -> record */
	json_object *dropped;	/* device_id -> its last generation, for a record dropped: a return goes on from it */
	long long floor;	/* the highest generation of the ids that fell out of `dropped` (bounded): new ids go on above it */
	unsigned long passes;
};

void mm_registry_init(struct mm_registry *r);
void mm_registry_free(struct mm_registry *r);

/*
 * Merge one discovery pass taken at time `now`. Returns a new array of change
 * events: {"event": "added"|"reattached"|"changed"|"removed", "device_id",
 * "generation", "cause"?}. A change of attachment or port set starts a new
 * generation. "cause" names what differed: "returned" (was absent), or the
 * changed fields ("attachment_id,ports", "detection_status", ...).
 */
json_object *mm_registry_apply(struct mm_registry *r, json_object *scan, long long now);

/* New array of records; absent devices only when asked for. */
/* drops the record of an absent modem (the operator forgot it); a present one is kept. True when dropped. Its id seen
 * again goes on from its last generation: what is kept by id and generation (a stick's key from its web, its SIM's
 * reading, a recovery's count) never takes a new modem for the dropped one */
bool mm_registry_drop_absent(struct mm_registry *r, const char *id);
json_object *mm_registry_list(const struct mm_registry *r, bool include_absent);

/* Borrowed record by device_id or attachment_id, or NULL. */
json_object *mm_registry_find(const struct mm_registry *r, const char *id);

/*
 * Borrowed record holding this attachment ("usb:3-1.2"): the present one, else
 * the most recently changed absent one (a device that just left), or NULL.
 */
json_object *mm_registry_by_attachment(const struct mm_registry *r, const char *attachment_id);

/* Borrowed record of the present device owning a tty/WDM/netdev, or NULL. */
json_object *mm_registry_lookup_node(const struct mm_registry *r, const char *node);

#endif
