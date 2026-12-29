#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "registry.h"

/* Absent records kept for history; the oldest go first. */
#define MM_REGISTRY_MAX_ABSENT 32
/* The generations of dropped records remembered (the r55 audit: one entry per distinct id for the life of the engine);
 * the oldest go first and raise the floor every new id starts above */
#ifndef MM_REGISTRY_MAX_DROPPED
#define MM_REGISTRY_MAX_DROPPED 256
#endif

static const char *str_of(json_object *o, const char *key)
{
	json_object *v = NULL;
	return json_object_object_get_ex(o, key, &v) ? json_object_get_string(v) : NULL;
}

static long long int_of(json_object *o, const char *key)
{
	json_object *v = NULL;
	return json_object_object_get_ex(o, key, &v) ? json_object_get_int64(v) : 0;
}

static bool bool_of(json_object *o, const char *key)
{
	json_object *v = NULL;
	return json_object_object_get_ex(o, key, &v) && json_object_get_boolean(v);
}

static bool same_json(json_object *a, json_object *b, const char *key)
{
	json_object *va = NULL, *vb = NULL;
	const char *sa, *sb;

	json_object_object_get_ex(a, key, &va);
	json_object_object_get_ex(b, key, &vb);
	sa = va ? json_object_to_json_string_ext(va, JSON_C_TO_STRING_PLAIN) : "";
	sb = vb ? json_object_to_json_string_ext(vb, JSON_C_TO_STRING_PLAIN) : "";
	return !strcmp(sa, sb);
}

static json_object *add_event(json_object *events, const char *what, const char *id, long long gen)
{
	json_object *e = json_object_new_object();

	json_object_object_add(e, "event", json_object_new_string(what));
	json_object_object_add(e, "device_id", json_object_new_string(id));
	json_object_object_add(e, "generation", json_object_new_int64(gen));
	json_object_array_add(events, e);
	return e;
}

/* "a,b": the fields that differ, for the event's detail. */
static void diff_fields(json_object *old, json_object *seen, const char *const *keys, char *out, size_t size)
{
	size_t used = 0;

	out[0] = '\0';
	for (; *keys; keys++) {
		if (same_json(old, seen, *keys))
			continue;
		used += (size_t)snprintf(out + used, used < size ? size - used : 0, "%s%s", used ? "," : "", *keys);
		if (used >= size) {
			out[size - 1] = '\0';
			return;
		}
	}
}

/* Copy discovery fields onto a record, then the registry's own fields. */
static json_object *make_record(json_object *seen, long long gen, long long first, long long change)
{
	json_object *rec = json_object_new_object();

	json_object_object_foreach(seen, key, val)
		json_object_object_add(rec, key, json_object_get(val));
	json_object_object_add(rec, "present", json_object_new_boolean(1));
	json_object_object_add(rec, "generation", json_object_new_int64(gen));
	json_object_object_add(rec, "first_seen", json_object_new_int64(first));
	json_object_object_add(rec, "last_change", json_object_new_int64(change));
	return rec;
}

/*
 * A modem first seen and gone again within MM_REGISTRY_EPHEMERAL_S is the shadow of a bus coming back, not a modem: the
 * owner's OPiZ3 (r26, 2026-11-27) reset its USB, the hub fell back to the companion USB 1.1 controller for 4 s
 * (5200400.usb in place of 5200000.usb, «not running at top speed») and its FM350 and HiLink stayed as two absent cards
 * «Модем не обнаружен» beside the real ones. Such a record is not listed among the absent modems; it stays in the
 * registry (a modem moved between ports at once is matched against it; so is one QModem took for a moment) and goes
 * with the oldest absent ones.
 */
#ifndef MM_REGISTRY_EPHEMERAL_S
#define MM_REGISTRY_EPHEMERAL_S 30
#endif

/* the record goes, its generation stays known (the r54 audit: a stick plugged into the port of a dropped one began at
 * generation 1 again, and the old one's key from its web, kept by id and generation, was read as the new one's) */
static void drop(struct mm_registry *r, const char *id)
{
	json_object *rec;

	if (!json_object_object_get_ex(r->devices, id, &rec))
		return;
	if (!r->dropped)
		r->dropped = json_object_new_object();
	json_object_object_del(r->dropped, id);
	json_object_object_add(r->dropped, id, json_object_new_int64(int_of(rec, "generation")));
	json_object_object_del(r->devices, id);
	/* json-c keeps the insertion order: the first entry is the oldest drop */
	while (json_object_object_length(r->dropped) > MM_REGISTRY_MAX_DROPPED) {
		char *oldest = NULL;

		json_object_object_foreach(r->dropped, did, g) {
			if (json_object_get_int64(g) > r->floor)
				r->floor = json_object_get_int64(g);
			oldest = strdup(did);
			break;
		}
		if (!oldest)
			break;
		json_object_object_del(r->dropped, oldest);
		free(oldest);
	}
}

static void prune_absent(struct mm_registry *r)
{
	for (;;) {
		const char *oldest = NULL;
		long long oldest_t = 0;
		int absent = 0;

		json_object_object_foreach(r->devices, id, rec) {
			if (bool_of(rec, "present"))
				continue;
			absent++;
			if (!oldest || int_of(rec, "last_change") < oldest_t) {
				oldest = id;
				oldest_t = int_of(rec, "last_change");
			}
		}
		if (absent <= MM_REGISTRY_MAX_ABSENT || !oldest)
			return;
		drop(r, oldest);
	}
}

void mm_registry_init(struct mm_registry *r)
{
	r->devices = json_object_new_object();
	r->dropped = NULL;
	r->floor = 0;
	r->passes = 0;
}

void mm_registry_free(struct mm_registry *r)
{
	json_object_put(r->devices);
	r->devices = NULL;
	json_object_put(r->dropped);
	r->dropped = NULL;
}

json_object *mm_registry_apply(struct mm_registry *r, json_object *scan, long long now)
{
	json_object *events = json_object_new_array();
	json_object *seen_ids = json_object_new_object();
	size_t i;

	r->passes++;
	for (i = 0; scan && i < json_object_array_length(scan); i++) {
		json_object *seen = json_object_array_get_idx(scan, i), *old = NULL;
		const char *id = str_of(seen, "device_id");
		/* a new id starts above every generation an id fallen out of `dropped` had: none repeats one */
		long long gen = r->floor + 1, first = now, change = now;
		const char *what = "added";
		char why[96] = "";

		if (!id)
			continue;
		json_object_object_add(seen_ids, id, NULL);
		if (!json_object_object_get_ex(r->devices, id, &old) && r->dropped &&
		    json_object_object_get_ex(r->dropped, id, &old)) {
			gen = json_object_get_int64(old) + 1;
			json_object_object_del(r->dropped, id);
			old = NULL;
		} else if (old) {
			static const char *const moved_keys[] = { "attachment_id", "ports", NULL };
			static const char *const changed_keys[] = { "detection_status", "configuration", "profile", NULL };
			bool was_present = bool_of(old, "present");

			gen = int_of(old, "generation");
			first = int_of(old, "first_seen");
			change = int_of(old, "last_change");
			what = NULL;
			diff_fields(old, seen, moved_keys, why, sizeof(why));
			if (!was_present || why[0]) {
				gen++;
				change = now;
				what = "reattached";
				if (!was_present)
					snprintf(why, sizeof(why), "returned");
			} else {
				diff_fields(old, seen, changed_keys, why, sizeof(why));
				if (why[0]) {
					change = now;
					what = "changed";
				}
			}
		}
		{
			/* the generation it was first seen at in this run of records: the ephemeral rule below asks for it (a new
			 * id no longer always starts at 1) */
			json_object *nrec = make_record(seen, gen, first, change);

			json_object_object_add(nrec, "born", json_object_new_int64(old ? int_of(old, "born") : gen));
			/* the port it came from, while it stays in this one: a pass must not wipe it before the bot has read it */
			if (old && bool_of(old, "present") && str_of(old, "moved_from"))
				json_object_object_add(nrec, "moved_from", json_object_new_string(str_of(old, "moved_from")));
			json_object_object_add(r->devices, id, nrec);
		}
		if (what) {
			json_object *e = add_event(events, what, id, gen);
			if (why[0])
				json_object_object_add(e, "cause", json_object_new_string(why));
		}
	}

	json_object_object_foreach(r->devices, id, rec) {
		if (!bool_of(rec, "present") || json_object_object_get_ex(seen_ids, id, NULL))
			continue;
		if (int_of(rec, "generation") == int_of(rec, "born") && now - int_of(rec, "first_seen") < MM_REGISTRY_EPHEMERAL_S)
			json_object_object_add(rec, "ephemeral", json_object_new_boolean(1));
		/* Old paths must never be reused: forget ports, keep identity. */
		json_object_object_add(rec, "present", json_object_new_boolean(0));
		json_object_object_add(rec, "last_change", json_object_new_int64(now));
		json_object_object_add(rec, "ports", json_object_new_object());
		add_event(events, "removed", id, int_of(rec, "generation"));
	}
	json_object_put(seen_ids);
	prune_absent(r);
	return events;
}

bool mm_registry_drop_absent(struct mm_registry *r, const char *id)
{
	json_object *rec;

	if (!r->devices || !id || !json_object_object_get_ex(r->devices, id, &rec) || bool_of(rec, "present"))
		return false;
	drop(r, id);
	return true;
}

json_object *mm_registry_list(const struct mm_registry *r, bool include_absent)
{
	json_object *arr = json_object_new_array();

	json_object_object_foreach(r->devices, id, rec) {
		(void)id;
		if (bool_of(rec, "present") || (include_absent && !bool_of(rec, "ephemeral")))
			json_object_array_add(arr, json_object_get(rec));
	}
	return arr;
}

json_object *mm_registry_find(const struct mm_registry *r, const char *id)
{
	json_object *rec = NULL;

	if (!id)
		return NULL;
	if (json_object_object_get_ex(r->devices, id, &rec))
		return rec;
	json_object_object_foreach(r->devices, key, cand) {
		const char *att = str_of(cand, "attachment_id");
		(void)key;
		if (att && bool_of(cand, "present") && !strcmp(att, id))
			return cand;
	}
	return NULL;
}

json_object *mm_registry_by_attachment(const struct mm_registry *r, const char *attachment_id)
{
	json_object *best = NULL;

	if (!attachment_id)
		return NULL;
	json_object_object_foreach(r->devices, id, rec) {
		const char *att = str_of(rec, "attachment_id");
		(void)id;
		if (!att || strcmp(att, attachment_id))
			continue;
		if (bool_of(rec, "present"))
			return rec;
		if (!best || int_of(rec, "last_change") > int_of(best, "last_change"))
			best = rec;
	}
	return best;
}

static const char *node_name(const char *node)
{
	return strncmp(node, "/dev/", 5) ? node : node + 5;
}

json_object *mm_registry_lookup_node(const struct mm_registry *r, const char *node)
{
	static const char *const kinds[] = { "tty", "control", "net" };

	if (!node)
		return NULL;
	json_object_object_foreach(r->devices, id, rec) {
		json_object *ports = NULL;
		(void)id;
		if (!bool_of(rec, "present") || !json_object_object_get_ex(rec, "ports", &ports))
			continue;
		for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
			json_object *arr = NULL;
			if (!json_object_object_get_ex(ports, kinds[k], &arr))
				continue;
			for (size_t i = 0; i < json_object_array_length(arr); i++) {
				const char *s = json_object_get_string(json_object_array_get_idx(arr, i));
				if (s && !strcmp(node_name(s), node_name(node)))
					return rec;
			}
		}
	}
	return NULL;
}
