/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef MEDVEMODEM_SIMSLOT_H
#define MEDVEMODEM_SIMSLOT_H

#include <stdbool.h>
#include <stddef.h>

/*
 * The SIM slot of a modem the engine itself holds (the owner, 2026-11-29: «важное по сути устранение нерабочего выбора
 * слотов в нативном режиме»): ModemManager's --set-primary-sim-slot serves only the modems it holds, so a modem under
 * MedveModem had no slot picker. The vendor's own AT command does it, named by the profile ("sim_slots": {"via": ...}):
 *
 *   "foxconn"       AT^SWITCH_SLOT? / AT^SWITCH_SLOT=<0|1>   T77W968, T99W175, T99W373 (answers «SIM1 ENABLE»)
 *   "foxconn-plus"  AT+SWITCH_SLOT? / AT+SWITCH_SLOT=<0|1>   T99W640 (SIM1=0, SIM2/eSIM=1)
 *   "quectel"       AT+QUIMSLOT?    / AT+QUIMSLOT=<1|2>      «+QUIMSLOT: 1»
 *   "fibocom"       AT+GTDUALSIM?   / AT+GTDUALSIM=<0|1>     «+GTDUALSIM: 0,"SUB1"»
 *   "none"          a modem whose second slot is not real: no picker
 * The behaviour follows field reports and the vendors' AT references (docs/HANDOFF-SIM-SLOTS-ESIM.md §1, the modem zoo);
 * no code is taken. Pure: an answer in, a slot out.
 *
 * mm_slot_read_cmd / mm_slot_set_cmd: the command, or NULL (or false) for an unknown dialect or slot (1 or 2 only).
 * mm_slot_parse: the active slot (1 or 2), 0 when the answer does not say it, -1 when the modem answered ERROR.
 * mm_slot_refused: the answer to a switch is an ERROR (the firmware refused it: the owner's GCF T77W968, 2026-11-27).
 */
const char *mm_slot_read_cmd(const char *via);
bool mm_slot_set_cmd(const char *via, int slot, char *buf, size_t size);
int mm_slot_parse(const char *via, const char *answer);
bool mm_slot_refused(const char *answer);
bool mm_slot_known(const char *via);

#endif
