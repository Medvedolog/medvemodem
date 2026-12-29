/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Internal core-to-core interface for data sessions, bring-up jobs,
 * netifd event tracking, connect/freeze/forget/priority, and native AT dial.
 *
 * NOT for mgr_*.c modules (enforced by tests/test_structure.py).
 */
#ifndef MEDVEMODEM_CORE_SESSION_H
#define MEDVEMODEM_CORE_SESSION_H

#include <stdbool.h>
#include <stddef.h>

#include <json-c/json.h>
#include <libubox/blobmsg.h>
#include <libubus.h>

#define MM_DENIED_RETRY_MS 1800000LL

/* Owned by core_session.c (sessions is also in core_at.h; proto_dir, job_is_active, job_in_reload,
 * job_after_reload, netifd_call are in core_config.h; bringup_busy, bringup_qmodem_section,
 * budget_override_ms, jstr, stale_helpers_stop, netifd_do, state_file_put, metrics_cached,
 * frozen are in daemon.h) */
extern json_object *iface_retries;
extern json_object *reg_denied;
void iface_raise(const char *id, const char *iface);		/* the engine's own retry of a given-up interface */
bool iface_raising(const char *id, const char *iface);	/* it is still at it: no recovery over it */
void iface_retry_soon(const char *id);

void core_session_init(void);
void core_session_connect(struct ubus_context *ctx);
void core_session_stop(void);
bool job_for(const char *id);
bool job_qmodem_for(const char *id);

void ubus_json_cb(struct ubus_request *req, int type, struct blob_attr *msg);
json_object *assess(const char *iface);
void session_set(const char *id, const char *state, const char *iface, const char *proto,
		 const char *reason, json_object *detail);
bool bringup_go(json_object *rec, json_object *o);
void iface_moved(const char *from, const char *to);	/* a modem proved to be in another port: its interface goes along */
bool deactivated_save(void);
void deactivated_load(void);
bool frozen_save(void);
void frozen_load(void);
void gone_down_event(const char *id, const char *event);

extern const struct blobmsg_policy bringup_policy[2];
extern const struct blobmsg_policy connect_policy[3];
extern const struct blobmsg_policy freeze_policy[3];
extern const struct blobmsg_policy forget_policy[3];
extern const struct blobmsg_policy priority_policy[3];
extern const struct blobmsg_policy dial_policy[4];

int m_bringup(struct ubus_context *ctx, struct ubus_object *obj,
	      struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_connect(struct ubus_context *ctx, struct ubus_object *obj,
	      struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_freeze(struct ubus_context *ctx, struct ubus_object *obj,
	     struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_forget(struct ubus_context *ctx, struct ubus_object *obj,
	     struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_priority(struct ubus_context *ctx, struct ubus_object *obj,
	       struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_dial(struct ubus_context *ctx, struct ubus_object *obj,
	   struct ubus_request_data *req, const char *method, struct blob_attr *msg);

/* Provided by medvemodemd.c (until remaining stages) */
extern struct ubus_auto_conn conn;
extern bool ubus_up;

void frozen_list_sync(void);
const char *iface_proto_unknown(const char *iface, char *buf, size_t size);
bool proto_unknown_say(const char *id, const char *iface);
json_object *connection_of(const char *id, json_object *srv);
json_object *deep_copy_or_null(json_object *src);
void metrics_note(json_object *net);
const char *session_dev(json_object *sess);
bool priority_live_busy(void);
bool priority_live_moving(void);
void priority_live_done(int rc);
void priority_live_kill(void);
void priority_live_start(struct ubus_context *ctx, struct ubus_request_data *req,
			 json_object *reply, json_object *moved, const char *top0);
void mm_return_wait(const char *id, long long generation);

#endif
