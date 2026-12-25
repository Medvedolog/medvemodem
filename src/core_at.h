/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Internal core-to-core interface for AT workers, metrics/cells/SIM polling,
 * and radio settings/probe handlers (spec 11.5, 11.6, 25.9.12).
 *
 * NOT for mgr_*.c modules (enforced by tests/test_structure.py).
 */
#ifndef MEDVEMODEM_CORE_AT_H
#define MEDVEMODEM_CORE_AT_H

#include <stdbool.h>
#include <stddef.h>

#include <json-c/json.h>
#include <libubox/blobmsg.h>
#include <libubox/uloop.h>
#include <libubus.h>

#define AT_STUCK_GRACE_MS 5000
#define CELLS_SHOWN_MS 120000		/* older cells are not served */
#define SIM_EVERY_MS (30 * 60 * 1000LL)
#define SIM_TICK_MS 60000
bool sim_known(json_object *srv);	/* the served record's SIM was read, by ModemManager or by the engine */
#define SIM_CRSM "AT+CRSM=176,12258,0,0,10"
/* EF_SPN and EF_GID1 (31.102): an MVNO on its host's network code is told by them alone. The GID1 file's length is the
 * card's own: the whole file asked, then its first four bytes for a card that wants a length */
#define SIM_CRSM_SPN "AT+CRSM=176,28486,0,0,17"
#define SIM_CRSM_GID1 "AT+CRSM=176,28478,0,0,0"
#define SIM_CRSM_GID1_4 "AT+CRSM=176,28478,0,0,4"

/* Owned by core_at.c (at_jobs and radio_cache are also in daemon.h) */
extern json_object *metrics_cache;
extern json_object *cells_cache;
extern json_object *probes;
extern json_object *cut_nodes;
extern json_object *stuck_nodes;

void core_at_init(void);
void core_at_stop(void);
int at_kill_signal(void);
void at_lease_ended(const char *lease_id, const char *reason);
void sim_mgr_start(void);

extern const struct blobmsg_policy at_policy[3];
extern const struct blobmsg_policy metrics_policy[3];
extern const struct blobmsg_policy cells_policy[2];
extern const struct blobmsg_policy radio_policy[2];

int m_at_command(struct ubus_context *ctx, struct ubus_object *obj,
		 struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_metrics(struct ubus_context *ctx, struct ubus_object *obj,
	      struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_cells(struct ubus_context *ctx, struct ubus_object *obj,
	    struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_radio(struct ubus_context *ctx, struct ubus_object *obj,
	    struct ubus_request_data *req, const char *method, struct blob_attr *msg);
int m_probe(struct ubus_context *ctx, struct ubus_object *obj,
	    struct ubus_request_data *req, const char *method, struct blob_attr *msg);

/* Provided by medvemodemd.c (until Stages 4-5 extract core_mm / core_session / core_recovery) */
enum rec_outcome { REC_STARTED, REC_DONE, REC_NOT };
extern char rec_source[16];
enum rec_outcome rec_start(json_object *rec, int level, const char *reason, bool automatic,
			   const char **result, char *buf, size_t size);

extern int settle_ms;
extern long long mm_last_done;
extern int cell_info_on;
extern json_object *mm_absent;
extern json_object *sessions;
extern json_object *dial_plmn;
extern json_object *dial_cold;
extern json_object *dial_last;
extern json_object *watches;
extern struct uloop_timeout sim_timer;
extern const struct blobmsg_policy device_policy[1];

bool tty_holder(const char *node, char *who, size_t size);
bool inhibited(const char *id);
bool rec_awaits_session(const char *id);
bool native_redo_waits(const char *id);
json_object *sim_entry(const char *id);
void sim_store(const char *id, long long gen, const char *source,
	       const char *imsi, const char *iccid, bool direct);
void sim_fail(const char *id, long long gen);
long long sim_wait(json_object *e);
void load_inc_at_job(void);
void load_add_at_killed(int n);

#endif
