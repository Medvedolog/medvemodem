/* SPDX-License-Identifier: GPL-3.0-only */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>

#include "daemon.h"
#include "profile.h"

/*
 * The operator's profile (Alpha 2; the 2026-12-03 T99W175 report: a modem whose firmware names itself otherwise got a
 * generic profile, and its owner could not say «this is a T99W175»). UCI `config device` / `option profile_override`
 * names an installed profile; served() shows it in the automatic one's place when it is compatible with the modem
 * (its USB ID and drivers, profile.c mm_profile_compatible), and says both:
 *
 *   auto_profile       the profile the engine chose by itself (null: none)
 *   effective_profile  the one in force
 *   profile_source     "auto" or "override"
 *   profile_override_refused  the operator's choice that is not installed or does not fit this modem (then auto)
 *   profile_choices    [{id, title, fit}] the compatible installed profiles, for the page's list
 *
 * Choosing one does nothing to the hardware: no reset, no reconnect. The engine reads the modem by it from then on
 * (its AT ports, its dial recipe and radio commands at their next use). What a profile lets the engine do to the
 * hardware or to the modem's owner stays the automatic profile's (docs/ALPHA2-PLAN.md: the choice of identity is not
 * a permission): the driver binding, the recovery levels (USB reset, CFUN), the FCC unlock, the USB compositions,
 * ModemManager's ports and the owner order. `profile.hardware_from` names the profile they come from.
 */
static const char *const HARDWARE[] = { "bind", "recovery", "fcc_unlock", "usb_configurations", "mm_ports",
					"prefer_owner", "fallback_owner", "native_qmi", NULL };

#define CHOICES_MAX 32
static json_object *choices;		/* "<vidpid>|<interfaces>" -> the compatible list */
static unsigned long choices_gen;

static const char *override_of(const char *id)
{
	json_object *img = medvemodem_uci();

	if (!img || !id)
		return NULL;
	json_object_object_foreach(img, sec, s) {
		(void)sec;
		if (jstr(s, ".type") && !strcmp(jstr(s, ".type"), "device") && jstr(s, "id") && !strcmp(jstr(s, "id"), id))
			return jstr(s, "profile_override");
	}
	return NULL;
}

static json_object *choices_of(const char *vidpid, const char *vid, const char *pid, json_object *ifaces)
{
	char key[512];
	unsigned long gen = mm_profile_generation(PROFILE_GENERIC_DIR);
	json_object *hit;
	size_t n, i;

	/* what compatibility reads, and only that: VID:PID and the drivers. The interfaces' whole JSON outgrew the key on a
	 * 5G modem with many interfaces, and two cut keys could meet (audit r39) */
	n = (size_t)snprintf(key, sizeof(key), "%s|", vidpid);
	for (i = 0; ifaces && i < json_object_array_length(ifaces) && n < sizeof(key); i++) {
		const char *d = jstr(json_object_array_get_idx(ifaces, i), "driver");

		n += (size_t)snprintf(key + n, sizeof(key) - n, "%s,", d ? d : "");
	}
	if (n >= sizeof(key))
		return mm_profile_compatible_list(PROFILE_GENERIC_DIR, vid, pid, ifaces);	/* too long to key: not cached */
	if (gen != choices_gen || !choices || json_object_object_length(choices) >= CHOICES_MAX) {
		json_object_put(choices);
		choices = json_object_new_object();
		choices_gen = gen;
	}
	if (!(hit = json_object_object_get(choices, key))) {
		hit = mm_profile_compatible_list(PROFILE_GENERIC_DIR, vid, pid, ifaces);
		json_object_object_add(choices, key, hit);
	}
	return json_object_get(hit);
}

void profile_override_served(json_object *o, json_object *rec)
{
	const char *vidpid = jstr(rec, "vidpid"), *want = override_of(jstr(rec, "device_id"));
	const char *auto_id = jstr(json_object_object_get(o, "profile"), "id"), *source = "auto";
	json_object *ifaces = json_object_object_get(rec, "interfaces");
	char vid[5] = "", pid[5] = "";

	if (want && !*want)
		want = NULL;
	json_object_object_add(o, "auto_profile", auto_id ? json_object_new_string(auto_id) : NULL);
	if (vidpid && strlen(vidpid) == 9 && vidpid[4] == ':') {
		memcpy(vid, vidpid, 4);
		memcpy(pid, vidpid + 5, 4);
		json_object_object_add(o, "profile_choices", choices_of(vidpid, vid, pid, ifaces));
	}
	if (want) {
		struct mm_profile_match m;

		json_object_object_add(o, "profile_override", json_object_new_string(want));
		if (auto_id && !strcmp(want, auto_id)) {
			source = "override";
		} else if (*vid && !mm_profile_forced(PROFILE_GENERIC_DIR, want, vid, pid, ifaces, &m)) {
			json_object *d = mm_profile_decision(&m), *was = json_object_object_get(o, "profile");

			for (int i = 0; HARDWARE[i]; i++) {
				json_object_object_del(d, HARDWARE[i]);
				if (json_object_object_get(was, HARDWARE[i]))
					json_object_object_add(d, HARDWARE[i], json_object_get(json_object_object_get(was, HARDWARE[i])));
			}
			json_object_object_add(d, "hardware_from", auto_id ? json_object_new_string(auto_id) : NULL);
			json_object_object_add(d, "identity_source", json_object_new_string("operator"));
			json_object_object_add(o, "profile", d);
			source = "override";
			mm_profile_match_clear(&m);
		} else {
			json_object_object_add(o, "profile_override_refused", json_object_new_string(want));
		}
	}
	json_object_object_add(o, "profile_source", json_object_new_string(source));
	json_object_object_add(o, "effective_profile", jstr(json_object_object_get(o, "profile"), "id") ?
			       json_object_new_string(jstr(json_object_object_get(o, "profile"), "id")) : NULL);
}

void profile_override_stop(void)
{
	json_object_put(choices);
	choices = NULL;
}
