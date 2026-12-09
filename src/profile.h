#ifndef MEDVEMODEM_PROFILE_H
#define MEDVEMODEM_PROFILE_H

#include <stdbool.h>
#include <json-c/json.h>

struct mm_profile_match {
	char id[96];
	int score;
	bool operational;
	bool ambiguous;
	json_object *candidates;
	json_object *reasons;
	json_object *profile;
	json_object *rejected;	/* [{id, by}]: profiles of this USB ID that a later condition turned away (the 2026-12-03 T99W175 report) */
};

bool mm_catalog_known_usb(const char *vid, const char *pid);
int mm_profile_resolve_usb(const char *dir, const char *vid, const char *pid,
			   const char *manufacturer, const char *product,
			   json_object *interfaces,
			   struct mm_profile_match *out);
int mm_profile_resolve_usb_enriched(const char *dir, const char *vid, const char *pid,
				    const char *manufacturer, const char *product,
				    const char *mm_manufacturer, const char *mm_model, const char *mm_revision,
				    json_object *interfaces,
				    struct mm_profile_match *out);
void mm_profile_match_clear(struct mm_profile_match *m);
/* how well the match knows the model: "exact" (its own profile), "family" (a vendor's), "generic" (by driver only),
 * "ambiguous" (two profiles tie); the profile's own "fit", never inherited */
const char *mm_profile_fit(const struct mm_profile_match *m);

/* the profile cache's generation for dir: it changes whenever the files are read again (a file added, removed,
 * replaced or edited in place); a cache of decisions made from them keeps it and drops what it has when it moves */
unsigned long mm_profile_generation(const char *dir);

/* the served decision of a match: id, status, candidates, dial, radio, hints... (a new object) */
json_object *mm_profile_decision(const struct mm_profile_match *m);

/*
 * The operator's profile (Alpha 2, «выбрать профиль вручную»): a profile is offered for a modem when its USB ID and its
 * drivers fit (vid, pid and drivers_any where it names them); the name conditions (manufacturer, product, the
 * ModemManager model and firmware) are what the operator overrides. A bus-only profile is offered to none.
 */
bool mm_profile_compatible(json_object *profile, const char *vid, const char *pid, json_object *interfaces);
/* [{id, title, fit}] of the installed profiles compatible with this modem, by id */
json_object *mm_profile_compatible_list(const char *dir, const char *vid, const char *pid, json_object *interfaces);
/* the match as if the resolver had chosen profile `id`: 0, or -1 when it is not installed or not compatible */
int mm_profile_forced(const char *dir, const char *id, const char *vid, const char *pid, json_object *interfaces,
		      struct mm_profile_match *out);

#endif

