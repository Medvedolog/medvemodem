/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef MEDVEMODEM_CORE_CONFIG_H
#define MEDVEMODEM_CORE_CONFIG_H

/*
 * Internal core interface for configuration transactions (spec 17), UCI reload
 * hook supervision, ledger access, and QModem global auto-probe synchronization.
 * Not for mgr_*.c (enforced by tests/test_structure.py).
 */

#include <stdbool.h>
#include <json-c/json.h>
#include <libubox/blobmsg.h>
#include <libubus.h>

#include "cfgtxn.h"

/* Owned by core_config.c */
extern struct mm_cfgtxn cfg;
extern bool auto_connecting;

void core_config_recover(void);
void core_config_stop(void);

bool reload_is_running(void);
bool reload_start(json_object *packages);
bool pending_release_active(void);
bool pending_release_for(const char *id);

json_object *desire(void *arg, json_object *current, json_object *ledgers);
json_object *desire_arg(json_object *rec);
const char *status_of(json_object *r);
void config_note(json_object *r, const char *what);
json_object *config_served(json_object *r);
void qmodem_global_sync(void);

extern const struct blobmsg_policy config_policy[2];
int m_config_plan(struct ubus_context *ctx, struct ubus_object *obj,
		  struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_config_apply(struct ubus_context *ctx, struct ubus_object *obj,
		   struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_config_release(struct ubus_context *ctx, struct ubus_object *obj,
		     struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_config_rollback(struct ubus_context *ctx, struct ubus_object *obj,
		      struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_config_state(struct ubus_context *ctx, struct ubus_object *obj,
		   struct ubus_request_data *req, const char *method, struct blob_attr *msg);

/* Provided by medvemodemd.c (core-to-core) */
extern const char *proto_dir;
bool mm_installed(void);
void inhibits_sync(void);
bool job_is_active(void);
bool job_in_reload(void);
void job_after_reload(void);
json_object *wired_now(json_object *net);
json_object *netifd_call(const char *iface, const char *method);

#endif
