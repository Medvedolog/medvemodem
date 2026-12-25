/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Internal core-to-core interface for the recovery controller (spec 22.1)
 * and automatic recovery watch (spec 22.1.4, 22.1.5, 23).
 *
 * NOT for mgr_*.c modules (enforced by tests/test_structure.py).
 */
#ifndef MEDVEMODEM_CORE_RECOVERY_H
#define MEDVEMODEM_CORE_RECOVERY_H

#include <stdbool.h>
#include <stddef.h>

#include <json-c/json.h>
#include <libubox/blobmsg.h>
#include <libubus.h>

#define IFACE_REBUILD_EVERY_MS 600000

/* Owned by core_recovery.c (rec_busy, netifd_do, watch_poke are in daemon.h;
 * rec_awaits_session, rec_start, rec_source, watches are in core_at.h;
 * watch_sync is in core_mm.h; iface_proto_unknown, proto_unknown_say are in core_session.h) */
extern json_object *rec_states;
extern json_object *proto_told;
extern int auto_recovery;
extern int watch_override_ms;

void core_recovery_stop(void);
bool rec_is_active(void);
bool rec_verifying_reset(const char *id);
json_object *rec_state(const char *id);
const char *rec_owner(json_object *rec, json_object *srv);
json_object *recovery_view_of(const char *id, json_object *profile, const char *owner);
bool mm_state_usable(const char *s);
bool sysfs_put(const char *path, const char *value, char *err, size_t err_size);
void port_off_restore(void);
bool netifd_set_available(const char *iface);
bool iface_rebuild_if_unusable(json_object *rec, const char *id, const char *iface, long long now);
json_object *watch_view_of(const char *id);

extern const struct blobmsg_policy recover_policy[5];
int m_recover(struct ubus_context *ctx, struct ubus_object *obj,
	      struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_recovery(struct ubus_context *ctx, struct ubus_object *obj,
	       struct ubus_request_data *req, const char *method, struct blob_attr *msg);

/* Provided by medvemodemd.c / core_uplink.c */
extern char usb_left[160];
extern char usb_unbound[160];

bool mm_probing(json_object *rec);
bool mm_should_hold(const char *id, json_object *rec);
bool usb_port_dir(const char *usb, char *out, size_t size);
bool mmr_quiet(long long now);
long long mmr_quiet_until(long long now);
json_object *uplink_state(const char *key);

void load_inc_recovery(void);
void load_inc_power_cycle(void);
void load_inc_usb_reset(void);

#endif
