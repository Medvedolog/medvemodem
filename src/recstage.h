/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef MEDVEMODEM_RECSTAGE_H
#define MEDVEMODEM_RECSTAGE_H

#include <stdbool.h>
#include <json-c/json.h>

/*
 * How far a modem came back after a recovery step or a return to USB (the owner, 2026-12-25): its port, the SIM, the
 * network, the address, the internet, each with its time. Pure, and an observation only: it reads the served record,
 * the engine's last AT reading and the internet check, starts nothing and decides nothing.
 *
 * state: {kind, since, fresh, stages: {port, sim, network, ip, internet: ms since the start}, note?, state, at?}
 */
enum mm_recstage { MM_STAGE_PORT, MM_STAGE_SIM, MM_STAGE_NETWORK, MM_STAGE_IP, MM_STAGE_INTERNET, MM_STAGES };

const char *mm_recstage_name(int stage);

/* kind: the step's name or "return"; object, session_since: what ModemManager and the session were before a reset, so
 * the old modem's words are not taken for the new one's (NULL, 0: nothing to tell apart) */
json_object *mm_recstage_new(const char *kind, long long now_ms, const char *object, long long session_since);
/* the step is over: what is read from now on is the outcome, old or not */
void mm_recstage_settled(json_object *st);
/* One look. at, reach may be NULL; at is of this attachment. True once it ended: "ok" (the internet answers), "unused"
 * (the connection is off on purpose) or "stopped" with the stage it never reached (`at`), after limit_ms. */
bool mm_recstage_step(json_object *st, json_object *srv, json_object *at, long long now_ms, long long limit_ms);
/* {kind, state, at?, note?, stages: {name: seconds}, for_s} */
json_object *mm_recstage_view(json_object *st, long long now_ms);
/* "ok port=4 sim=9 …", "stopped:sim port=4", "stopped:sim:absent …": the journal's line */
void mm_recstage_line(json_object *st, char *out, size_t size);

#endif
