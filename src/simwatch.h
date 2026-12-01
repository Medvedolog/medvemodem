/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef MEDVEMODEM_SIMWATCH_H
#define MEDVEMODEM_SIMWATCH_H

#include <json-c/json.h>

/*
 * What a modem does after its SIM changed (an eSIM profile switched, a SIM slot switched; the owner, 2026-11-30: «модем
 * впадает в 2г если профиль мертв но не понятно в какой он сети»). Pure: the modem's served record in, a verdict out:
 *   {state, tech, operator}
 *   state  "online"      its session is up
 *          "no-data"     registered for calls and SMS (2G/3G or LTE's CS only) but no packet service and no session
 *          "denied"      the network refuses the SIM (a profile the operator has not activated, a blocked SIM)
 *          "searching"   not registered yet, or looking for a network
 *          "no-sim"      the modem sees no SIM
 *          "unknown"     nothing read yet
 *   tech   "2G" "3G" "LTE" "5G" or absent;  operator: the network's name or code, or absent
 * From ModemManager's reading (modemmanager: registration, access_tech, operator, failed_reason) when it holds the modem,
 * else from the engine's AT reading (at: registration {cs, ps, eps, nr}, access_technology, operator).
 */
json_object *mm_simwatch_verdict(json_object *srv, json_object *at);

#endif
