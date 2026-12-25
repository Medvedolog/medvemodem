/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Internal core-to-core interface for uplink reachability checks,
 * route-metric failover, DNS switching, proxy guard, and tunnel supervision.
 *
 * NOT for mgr_*.c modules (enforced by tests/test_structure.py).
 */
#ifndef MEDVEMODEM_CORE_UPLINK_H
#define MEDVEMODEM_CORE_UPLINK_H

#include <stdbool.h>
#include <stddef.h>

#include <json-c/json.h>
#include <libubox/blobmsg.h>
#include <libubus.h>
#include "history.h"

/* Owned by core_uplink.c (uplinks, core_opt, core_uci, slurp, reach_redirect_found,
 * reach_arbiter_done are in daemon.h; mm_installed is in core_config.h;
 * mm_returning is in core_mm.h; session_dev, metrics_note, priority_live_*,
 * mm_return_wait are in core_session.h; uplink_state is in core_recovery.h) */
extern json_object *mm_return_tried;
extern json_object *route_lost;

void core_uplink_start(void);
void core_uplink_stop_procs(void);
void core_uplink_stop_jobs(void);
void core_uplink_restore_and_free(void);

bool failover_active(void);
void proxy_guard_turn(void);
void tunnel_turn(const char *level);
bool uplinks_all_failing(void);
json_object *uplink_view_of(const char *id, json_object *sess);

extern const struct blobmsg_policy forgive_policy[1];
extern const struct blobmsg_policy pin_policy[3];
extern const struct blobmsg_policy manual_policy[2];

int m_failover_forgive(struct ubus_context *ctx, struct ubus_object *obj,
		       struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_pin(struct ubus_context *ctx, struct ubus_object *obj,
	  struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_failover_manual(struct ubus_context *ctx, struct ubus_object *obj,
		      struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_uplink(struct ubus_context *ctx, struct ubus_object *obj,
	     struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_check(struct ubus_context *ctx, struct ubus_object *obj,
	    struct ubus_request_data *req, const char *method, struct blob_attr *msg);

/* Provided by medvemodemd.c */
extern const char *route_helper;
extern const char *mm_init_path;
extern json_object *iface_checks;
extern const struct mm_stability_cfg stability_cfg;

json_object *session_from_mm(json_object *mm);
void usb_power_scan(void);

#endif
