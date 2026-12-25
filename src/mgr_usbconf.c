// SPDX-License-Identifier: GPL-3.0-only
/*
 * The operator's USB configuration of a modem (ALPHA1 3, FIELD-VERIFICATION H8): config device / option
 * usb_config <n>. A module with several configurations (the DW5821e: QMI or MBIM, no AT command for it)
 * is put into the one asked for by writing bConfigurationValue; the kernel then probes the drivers of the
 * new interfaces and the record follows by itself. Bounded: USBCONF_TRIES writes per device in
 * USBCONF_WINDOW_MS (the composition may change the generation, so not counted per generation), none while
 * a recovery or a bring-up of the modem runs, none while a usb-mode.json rule of its ID sets configuration 0
 * (they would take turns), and no second write before a discovery pass saw the first; after the tries, none
 * for that number until the option changes. Nothing is written to the modem itself: a replug gives the
 * kernel's choice back for as long as the option is unset.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <libubox/ulog.h>

#include "daemon.h"

#define USBCONF_TRIES 2
#ifndef USBCONF_WINDOW_MS
#define USBCONF_WINDOW_MS (10 * 60 * 1000)	/* the tests shorten it */
#endif
#define USBCONF_HOLD_MS 15000	/* the longest wait for another program to close the modem's port */

static json_object *usbconf;	/* device_id -> {"tries": [mono ms...], "pass", "state", "why"} (RAM) */

/*
 * A reset of ours lets the kernel choose the configuration anew, and one set outside MedveModem (a line in rc.local, run
 * at boot only) is lost: a tester's DW5821e, 2026-12-23, was in QMI before the watch's USB reset and in MBIM after it.
 * The one it had is put back, once per reset; the operator's usb_config goes first. RAM.
 */
#define USBCONF_KEEP_MS (10 * 60 * 1000)
static json_object *kept;	/* device_id -> {"value", "vidpid", "count", "att", "at", "own": the operator's usb_config} */

static const char *wanted_of(const char *id);

/* bConfigurationValue as the kernel has it now; 0: unconfigured or not there */
static int live_config(const char *usb)
{
	char path[512], buf[16] = "";
	ssize_t n;
	int fd;

	snprintf(path, sizeof(path), "%s/%s/bConfigurationValue", SYS_USB, usb);
	if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0)
		return 0;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	return n > 0 ? atoi(buf) : 0;
}

static bool config_put(const char *usb, long v)
{
	char path[512];
	bool ok;
	int fd, err;

	snprintf(path, sizeof(path), "%s/%s/bConfigurationValue", SYS_USB, usb);
	if ((fd = open(path, O_WRONLY | O_CLOEXEC)) < 0)
		return false;
	ok = dprintf(fd, "%ld\n", v) >= 0;
	err = errno;
	close(fd);
	errno = err;
	return ok;
}

void usbconf_keep(const char *id, json_object *rec)
{
	const char *att = jstr(rec, "attachment_id"), *want = wanted_of(id),
		   *conf = jstr(json_object_object_get(rec, "configuration"), "state");
	int count = json_object_get_int(json_object_object_get(rec, "usb_configurations")), v;
	json_object *k = kept ? json_object_object_get(kept, id) : NULL;

	/* a second reset before the first one's was put back: the modem is in the kernel's choice, not in its own */
	if (k && !want && !json_object_get_boolean(json_object_object_get(k, "own")) &&
	    now_mono_ms() - json_object_get_int64(json_object_object_get(k, "at")) <= USBCONF_KEEP_MS &&
	    jstr(rec, "vidpid") && !strcmp(jstr(rec, "vidpid"), jstr(k, "vidpid")) && att && !strncmp(att, "usb:", 4)) {
		json_object_object_add(k, "att", json_object_new_string(att + 4));
		json_object_object_add(k, "at", json_object_new_int64(now_mono_ms()));
		return;
	}
	if (kept)
		json_object_object_del(kept, id);
	if (count < 2 || !att || strncmp(att, "usb:", 4) || (conf && !strcmp(conf, "modeswitch-rule")))
		return;
	v = want ? atoi(want) : live_config(att + 4);
	if (v < 1 || v > count)
		return;
	if (!kept)
		kept = json_object_new_object();
	k = json_object_new_object();
	json_object_object_add(k, "value", json_object_new_int(v));
	json_object_object_add(k, "count", json_object_new_int(count));
	json_object_object_add(k, "vidpid", json_object_new_string(jstr(rec, "vidpid") ? jstr(rec, "vidpid") : ""));
	json_object_object_add(k, "att", json_object_new_string(att + 4));
	json_object_object_add(k, "at", json_object_new_int64(now_mono_ms()));
	json_object_object_add(k, "own", json_object_new_boolean(!!want));
	json_object_object_add(kept, id, k);
}

static void back_said(const char *id, const char *from, long v)
{
	char detail[64];

	ULOG_WARN("USB configuration of %s: %s -> %ld, as before the reset\n", id, from, v);
	snprintf(detail, sizeof(detail), "%s -> %ld", from, v);
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "usb-config-back", detail);
	history_dirty = true;
	schedule_pass(false);	/* the new interfaces: their drivers bind in a moment */
}

static json_object *slot(const char *id);

/* right after the bus has the modem again, nothing of ours on its ports yet. What does not go now stays for usbconf_one() */
bool usbconf_back(const char *id)
{
	json_object *k = kept ? json_object_object_get(kept, id) : NULL;
	int v = json_object_get_int(json_object_object_get(k, "value")), have;
	const char *want = wanted_of(id);
	char from[16];

	if (!k)
		return false;
	have = live_config(jstr(k, "att"));
	if (!have)
		return false;		/* not back yet */
	/* the operator chose another one meanwhile, or none any more: theirs (an outside audit, 2026-12-24) */
	if (want ? atoi(want) != v : json_object_get_boolean(json_object_object_get(k, "own"))) {
		json_object_object_del(kept, id);
		return false;
	}
	if (have != v && !config_put(jstr(k, "att"), v)) {
		ULOG_WARN("USB configuration %d of %s not put back yet: %s\n", v, id, strerror(errno));
		return false;
	}
	json_object_object_del(kept, id);
	if (have == v)
		return false;
	/* the record still names the old one: no second write before a pass has read the device */
	if (want)
		json_object_object_add(slot(id), "pass", json_object_new_int64((long long)registry.passes));
	snprintf(from, sizeof(from), "%d", have);
	back_said(id, from, v);
	return true;
}

/* the configuration a modem is still to get back after a reset, or NULL; it then goes the way of a chosen one, with the
 * same looks at who holds the ports and the same limit of tries */
static const char *kept_of(const char *id, json_object *rec, long long now)
{
	json_object *k = kept ? json_object_object_get(kept, id) : NULL;
	const char *usb_id = jstr(rec, "vidpid");

	if (!k || rec_busy(id) || bringup_busy(id) || !json_object_get_boolean(json_object_object_get(rec, "present")))
		return NULL;
	/* another composition of the firmware (its own ids and configurations): the number means something else there */
	if (now - json_object_get_int64(json_object_object_get(k, "at")) > USBCONF_KEEP_MS || frozen(id) || wanted_of(id) ||
	    json_object_get_boolean(json_object_object_get(k, "own")) || !usb_id || strcmp(usb_id, jstr(k, "vidpid")) ||
	    json_object_get_int(json_object_object_get(rec, "usb_configurations")) != json_object_get_int(json_object_object_get(k, "count"))) {
		json_object_object_del(kept, id);
		return NULL;
	}
	return json_object_get_string(json_object_object_get(k, "value"));
}

/* a modem that never came back, or was forgotten meanwhile */
static void kept_expire(long long now)
{
	json_object *gone = json_object_new_array();
	size_t i;

	if (kept) {
		json_object_object_foreach(kept, id, k)
			if (now - json_object_get_int64(json_object_object_get(k, "at")) > USBCONF_KEEP_MS)
				json_object_array_add(gone, json_object_new_string(id));
	}
	for (i = 0; i < json_object_array_length(gone); i++)
		json_object_object_del(kept, json_object_get_string(json_object_array_get_idx(gone, i)));
	json_object_put(gone);
}

static const char *wanted_of(const char *id)
{
	json_object *img = medvemodem_uci();

	json_object_object_foreach(img, sec, s) {
		(void)sec;
		if (jstr(s, ".type") && !strcmp(jstr(s, ".type"), "device") && jstr(s, "id") && !strcmp(jstr(s, "id"), id))
			return jstr(s, "usb_config") && *jstr(s, "usb_config") ? jstr(s, "usb_config") : NULL;
	}
	return NULL;
}

static json_object *slot(const char *id)
{
	json_object *e;

	if (!usbconf)
		usbconf = json_object_new_object();
	if (!(e = json_object_object_get(usbconf, id))) {
		e = json_object_new_object();
		json_object_object_add(e, "tries", json_object_new_array());
		json_object_object_add(usbconf, id, e);
	}
	return e;
}

static void say(json_object *e, const char *state, const char *why)
{
	json_object_object_add(e, "state", json_object_new_string(state));
	json_object_object_add(e, "why", why ? json_object_new_string(why) : NULL);
}

/* the tries still inside the window */
static int recent(json_object *e, long long now)
{
	json_object *t = json_object_object_get(e, "tries"), *keep = json_object_new_array();
	size_t i;

	for (i = 0; i < json_object_array_length(t); i++) {
		long long at = json_object_get_int64(json_object_array_get_idx(t, i));
		if (now - at < USBCONF_WINDOW_MS)
			json_object_array_add(keep, json_object_new_int64(at));
	}
	json_object_object_add(e, "tries", keep);
	return (int)json_object_array_length(keep);
}

static void usbconf_one(const char *id, json_object *rec, long long now)
{
	const char *own = wanted_of(id), *want = own ? own : kept_of(id, rec, now), *have = jstr(rec, "usb_configuration"),
		   *att = jstr(rec, "attachment_id");
	int count = json_object_get_int(json_object_object_get(rec, "usb_configurations")), n;
	json_object *e;
	char path[512], *end;
	long v;
	int fd;

	if (!want) {
		if (usbconf)
			json_object_object_del(usbconf, id);
		return;
	}
	e = slot(id);
	v = strtol(want, &end, 10);
	if (*end || v < 1 || (count > 0 && v > count)) {
		say(e, "refused", "no such configuration");
		return;
	}
	if (have && strtol(have, NULL, 10) == v) {
		say(e, "kept", NULL);
		json_object_object_del(e, "failed_for");
		if (!own)
			json_object_object_del(kept, id);
		return;
	}
	if (!json_object_get_boolean(json_object_object_get(rec, "present")) || !att || strncmp(att, "usb:", 4))
		return;
	if (jstr(json_object_object_get(rec, "configuration"), "state") &&
	    !strcmp(jstr(json_object_object_get(rec, "configuration"), "state"), "modeswitch-rule")) {
		say(e, "refused", "a usb-mode.json rule sets configuration 0 for this ID");
		return;
	}
	/* «Заморозить»: nobody touches the modem on USB, a configuration write re-enumerates it (an external audit of r18) */
	if (frozen(id)) {
		say(e, "waiting", "the modem is frozen by the operator");
		return;
	}
	if (rec_busy(id) || bringup_busy(id)) {
		say(e, "waiting", "a recovery or a connection of the modem runs");
		return;
	}
	/* the last write is not seen until a discovery pass read the device again */
	if (json_object_object_get(e, "pass") &&
	    (long long)registry.passes <= json_object_get_int64(json_object_object_get(e, "pass")))
		return;
	/* a configuration that did not stay is not tried again for the same wish, or the window alone would
	 * re-enumerate the modem twice every 10 minutes for good; «Автоматически» (the option unset) or another
	 * number starts over */
	if (jstr(e, "failed_for") && !strcmp(jstr(e, "failed_for"), want))
		return;
	if ((n = recent(e, now)) >= USBCONF_TRIES) {
		say(e, "failed", "the configuration did not stay after the tries");
		json_object_object_add(e, "failed_for", json_object_new_string(want));
		if (!own)
			json_object_object_del(kept, id);
		return;
	}
	/* nothing of ours on the old ports while they go: an AT job finishes first, the leases end, a helper hung on the
	 * control port stops (the r54 audit: the write pulled the ports from under them) */
	for (size_t j = 0; j < MM_AT_JOBS; j++)
		if (at_jobs[j].active && !strcmp(at_jobs[j].device_id, id)) {
			say(e, "waiting", "an AT command of the modem runs");
			return;
		}
	{
		json_object *gone = mm_lease_invalidate(&leases, id, -1);

		leases_revoked(gone, "usb-config");
		json_object_put(gone);
	}
	stale_helpers_stop(id);
	/* a port of the modem another program still has open (a uqmi just signalled, one too young for the signal): the
	 * write waits for it to let go, at most USBCONF_HOLD_MS, so its call is not cut under it (the r54 audit) */
	{
		json_object *held = port_holders_now(), *ports = json_object_object_get(rec, "ports");
		char why[160] = "";

		json_object_object_foreach(ports, kind, list) {
			(void)kind;
			for (size_t j = 0; !why[0] && json_object_is_type(list, json_type_array) && j < json_object_array_length(list); j++) {
				const char *node = json_object_get_string(json_object_array_get_idx(list, j)), *b;

				b = node ? strrchr(node, '/') : NULL;
				b = b ? b + 1 : node;
				if (b && jstr(held, b))
					snprintf(why, sizeof(why), "%.24s is open by %.100s", b, jstr(held, b));
			}
		}
		json_object_put(held);
		if (why[0]) {
			long long since = json_object_get_int64(json_object_object_get(e, "held_since"));

			if (!since) {
				since = now;
				json_object_object_add(e, "held_since", json_object_new_int64(now));
			}
			if (now - since < USBCONF_HOLD_MS) {
				say(e, "waiting", why);
				return;
			}
			ULOG_WARN("USB configuration of %s: %s for %d s, set all the same\n", id, why, USBCONF_HOLD_MS / 1000);
		}
		json_object_object_del(e, "held_since");
	}
	snprintf(path, sizeof(path), "%s/%s/bConfigurationValue", SYS_USB, att + 4);
	fd = open(path, O_WRONLY | O_CLOEXEC);
	json_object_array_add(json_object_object_get(e, "tries"), json_object_new_int64(now));
	if (fd < 0 || dprintf(fd, "%ld\n", v) < 0) {
		int err = errno;

		if (fd >= 0)
			close(fd);
		/* not again before a discovery pass read the device: a refused write is not repeated each tick */
		json_object_object_add(e, "pass", json_object_new_int64((long long)registry.passes));
		ULOG_ERR("USB configuration %ld of %s not set: %s\n", v, id, strerror(err));
		say(e, "failed", strerror(err));
		return;
	}
	close(fd);
	json_object_object_add(e, "pass", json_object_new_int64((long long)registry.passes));
	if (!own) {
		back_said(id, have ? have : "none", v);
		say(e, "set", NULL);
		return;
	}
	ULOG_WARN("USB configuration of %s: %s -> %ld (the operator's usb_config, try %d)\n", id, have ? have : "none", v, n + 1);
	{
		char detail[64];

		snprintf(detail, sizeof(detail), "%s -> %ld", have ? have : "none", v);
		mm_history_add(&history, id, (long long)time(NULL), now, "usb-config", detail);
		history_dirty = true;
	}
	say(e, "set", NULL);
	schedule_pass(false);	/* the new interfaces: their drivers bind in a moment */
}

void usbconf_sync(void)
{
	long long now = now_mono_ms();

	kept_expire(now);
	json_object_object_foreach(registry.devices, id, rec)
		usbconf_one(id, rec, now);
}

/*
 * What each configuration carries, from the device's raw descriptors (the kernel keeps all of them in
 * <device>/descriptors, the inactive ones too): the data channel and how many serial (COM) ports, so the
 * choice reads «2 — MBIM, 4 COM» rather than a bare number (the owner, 2026-10-19). Alternate settings
 * other than 0 are not counted; ADB (ff/42/01), CDC data (0a) and storage are neither.
 */
static const char *data_kind(int cls, int sub, int proto, const char *now)
{
	if (cls == 0x02 && sub == 0x0e)
		return "MBIM";
	if (cls == 0x02 && sub == 0x0d)
		return "NCM";
	if (cls == 0x02 && sub == 0x06)
		return "ECM";
	if ((cls == 0xe0 && sub == 0x01 && proto == 0x03) || (cls == 0x02 && sub == 0x02 && proto == 0xff) ||
	    (cls == 0xef && sub == 0x04 && proto == 0x01))
		return "RNDIS";
	if (cls == 0xff && sub == 0xff && proto == 0x50)
		return "QMI";
	return now;
}

static json_object *configs_of(json_object *rec)
{
	const char *att = jstr(rec, "attachment_id");
	unsigned char buf[8192];
	char path[600];
	json_object *list, *cur = NULL;
	const char *data = NULL;
	int serial = 0, cfg = 0;
	ssize_t n;
	size_t i;
	int fd;

	if (!att || strncmp(att, "usb:", 4))
		return NULL;
	snprintf(path, sizeof(path), "%s/%s/descriptors", SYS_USB, att + 4);
	if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0)
		return NULL;
	n = read(fd, buf, sizeof(buf));
	close(fd);
	if (n < 18)
		return NULL;
	list = json_object_new_array();
	for (i = buf[0] ? buf[0] : 18; i + 2 <= (size_t)n && buf[i] >= 2; i += buf[i]) {
		if (i + buf[i] > (size_t)n)
			break;
		if (buf[i + 1] == 2 && buf[i] >= 9) {		/* a configuration */
			if (cur) {
				json_object_object_add(cur, "data", data ? json_object_new_string(data) : NULL);
				json_object_object_add(cur, "serial", json_object_new_int(serial));
			}
			cur = json_object_new_object();
			cfg = buf[i + 5];
			json_object_object_add(cur, "value", json_object_new_int(cfg));
			json_object_array_add(list, cur);
			data = NULL;
			serial = 0;
		} else if (buf[i + 1] == 4 && buf[i] >= 9 && cur && buf[i + 3] == 0) {	/* an interface, setting 0 */
			int cls = buf[i + 5], sub = buf[i + 6], proto = buf[i + 7];

			data = data_kind(cls, sub, proto, data);
			if ((cls == 0xff && !(sub == 0x42 && proto == 0x01) && !(sub == 0xff && proto == 0x50)) ||
			    (cls == 0x02 && sub == 0x02 && proto >= 0x01 && proto <= 0x06))
				serial++;
		}
	}
	if (cur) {
		json_object_object_add(cur, "data", data ? json_object_new_string(data) : NULL);
		json_object_object_add(cur, "serial", json_object_new_int(serial));
	}
	(void)cfg;
	if (!json_object_array_length(list)) {
		json_object_put(list);
		return NULL;
	}
	return list;
}

json_object *usbconf_view(const char *id, json_object *rec)
{
	json_object *o, *e = usbconf && id ? json_object_object_get(usbconf, id) : NULL;
	int count = json_object_get_int(json_object_object_get(rec, "usb_configurations"));
	const char *want = id ? wanted_of(id) : NULL;

	if (count < 2 && !want)
		return NULL;
	o = json_object_new_object();
	json_object_object_add(o, "count", json_object_new_int(count));
	if (jstr(rec, "usb_configuration"))
		json_object_object_add(o, "current", json_object_new_int(atoi(jstr(rec, "usb_configuration"))));
	if (want)
		json_object_object_add(o, "wanted", json_object_new_int(atoi(want)));
	if (e && jstr(e, "state"))
		json_object_object_add(o, "state", json_object_new_string(jstr(e, "state")));
	if (e && jstr(e, "why"))
		json_object_object_add(o, "why", json_object_new_string(jstr(e, "why")));
	if (jstr(rec, "vidpid"))
		json_object_object_add(o, "usb_id", json_object_new_string(jstr(rec, "vidpid")));
	{
		json_object *cf = configs_of(rec), *names = json_object_object_get(json_object_object_get(rec, "profile"), "usb_configurations");
		size_t i;

		/* the profile's name of each one (QMI, MBIM: the descriptors alone do not always tell, a DW5821e's QMI is ff/ff/ff) */
		for (i = 0; cf && names && i < json_object_array_length(cf); i++) {
			json_object *c = json_object_array_get_idx(cf, i);
			char k[8];

			snprintf(k, sizeof(k), "%d", json_object_get_int(json_object_object_get(c, "value")));
			if (jstr(names, k))
				json_object_object_add(c, "name", json_object_new_string(jstr(names, k)));
		}
		if (cf)
			json_object_object_add(o, "configs", cf);
	}
	return o;
}

void usbconf_stop(void)
{
	json_object_put(usbconf);
	usbconf = NULL;
	json_object_put(kept);
	kept = NULL;
}
