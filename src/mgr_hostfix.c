/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Host fixes (spec 15.2 stage 4): interface-scoped driver binding,
 * FCC unlock hooks, usb_modeswitch fixes, and ModemManager udev rules.
 * Extracted from medvemodemd.c (core split stage 6).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <json-c/json.h>
#include <libubox/blobmsg_json.h>
#include <libubox/ulog.h>
#include <libubox/uloop.h>
#include <libubus.h>

#include "classify.h"
#include "history.h"
#include "hostfix.h"
#include "mm_paths.h"
#include "profile.h"
#include "registry.h"
#include "roles.h"
#include "sysfs.h"
#include "daemon.h"

json_object *hostfixes;

/* ---- host fixes (spec 15.2 stage 4): interface-scoped driver binding ---- */

/*
 * A profile's "bind" block names the interfaces the stock serial driver does
 * not take by itself. Like the reference stacks' init scripts this writes a
 * dynamic new_id, but scoped: interfaces the new_id takes that the profile
 * did not ask for (an ADB port) are given back on every pass, a listed
 * interface another driver holds blocks the fix, and at most two attempts run
 * per attachment generation. The dynamic ID stays, so a re-enumeration binds
 * the same interfaces again. Only bench-validated bindings run; -F 0 (UCI
 * core.host_fixes 0) turns all of it off.
 */
#define MM_HOSTFIX_TRIES 2
#define MM_HOSTFIX_SETTLE_MS 3000
int host_fixes = 1;
/* hostfixes: device_id -> {generation, tries, result, ...}, declared above */
static struct uloop_timeout hostfix_timer;
static void hostfix_run(struct uloop_timeout *t);

static const char *driver_of(const char *iface, char *buf, size_t size)
{
	char link[PATH_MAX], real[PATH_MAX];
	const char *base;

	snprintf(link, sizeof(link), "%s/%s/driver", SYS_USB, iface);
	if (!realpath(link, real))
		return NULL;
	base = strrchr(real, '/');
	snprintf(buf, size, "%.*s", (int)(size ? size - 1 : 0), base ? base + 1 : real);
	return buf;
}

static void hostfix_note(const char *id, json_object *st, const char *result, const char *detail)
{
	json_object_object_add(st, "result", json_object_new_string(result));
	if (detail)
		json_object_object_add(st, "detail", json_object_new_string(detail));
	else
		json_object_object_del(st, "detail");
	json_object_object_add(st, "t", json_object_new_int64((long long)time(NULL)));
	ULOG_INFO("host fix %s: %s%s%s\n", id, result, detail ? ": " : "", detail ? detail : "");
}

/*
 * bind.net first (the owner, 2026-10-26: «максимально универсально»): the data driver's
 * new_id for an ID no kernel table names, what it took beyond the profile given back at once (the reference stacks'
 * qmi_wwan new_id then unbind of 1bc7:1910's 2-4), a data interface a serial driver holds rescued to it
 * (a field report). True while it acted or waits for the kernel: the serial step waits a pass.
 */
static bool hostfix_net(const char *id, json_object *rec, json_object *bind, json_object *st, const char *vidpid)
{
	json_object *net = json_object_object_get(bind, "net"), *plan, *extra, *list;
	const char *drv = jstr(net, "driver"), *act;
	char err[256], path[PATH_MAX], idstr[24], now_drv[64];
	bool acted = false;
	size_t i;

	if (!net || !drv || !*drv || strchr(drv, '/'))
		return false;
	snprintf(idstr, sizeof(idstr), "%.4s %.4s ff", vidpid, vidpid + 5);
	extra = mm_hostfix_net_extra(rec, bind);
	for (i = 0; i < json_object_array_length(extra); i++) {
		const char *sys = json_object_get_string(json_object_array_get_idx(extra, i));

		snprintf(path, sizeof(path), "%s/%s/unbind", SYS_USB_DRIVERS, drv);
		if (sysfs_put(path, sys, err, sizeof(err)))
			ULOG_INFO("host fix %s: gave %s back from %s (not a data interface of the profile)\n", id, sys, drv);
		acted = true;
	}
	json_object_put(extra);
	plan = mm_hostfix_net_plan(rec, bind);
	act = jstr(plan, "action");
	if (act && strcmp(act, "none")) {
		if (json_object_object_get(st, "net_pass") &&
		    (json_object_get_int64(json_object_object_get(st, "net_pass")) >= (long long)registry.passes ||
		     now_mono_ms() < json_object_get_int64(json_object_object_get(st, "net_settle")))) {
			hostfix_timer.cb = hostfix_run;
			uloop_timeout_set(&hostfix_timer, MM_HOSTFIX_SETTLE_MS);
			json_object_put(plan);
			return true;
		}
		if (json_object_get_int(json_object_object_get(st, "net_tries")) >= MM_HOSTFIX_TRIES) {
			if (strcmp(jstr(st, "result") ? jstr(st, "result") : "", "failed"))
				hostfix_note(id, st, "failed", "the data interface is still not on its driver after the new_id");
			json_object_put(plan);
			return false;
		}
		json_object_object_add(st, "net_tries", json_object_new_int(json_object_get_int(json_object_object_get(st, "net_tries")) + 1));
		json_object_object_add(st, "net_pass", json_object_new_int64((long long)registry.passes));
		json_object_object_add(st, "net_settle", json_object_new_int64(now_mono_ms() + MM_HOSTFIX_SETTLE_MS));
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "hostfix-start", idstr);
		/* the dynamic ID first: a rescue's bind needs the driver to match the device (EEXIST: there already) */
		snprintf(path, sizeof(path), "%s/%s/new_id", SYS_USB_DRIVERS, drv);
		if (!sysfs_put(path, idstr, err, sizeof(err)) && errno != EEXIST) {
			hostfix_note(id, st, "failed", err);
		} else {
			list = json_object_object_get(plan, "rescue");
			for (i = 0; i < json_object_array_length(list); i++) {
				json_object *r = json_object_array_get_idx(list, i);
				const char *sys = jstr(r, "sysfs"), *from = jstr(r, "driver");

				if (!sys || !from || strchr(from, '/'))
					continue;
				snprintf(path, sizeof(path), "%s/%s/unbind", SYS_USB_DRIVERS, from);
				sysfs_put(path, sys, err, sizeof(err));
				snprintf(path, sizeof(path), "%s/%s/bind", SYS_USB_DRIVERS, drv);
				if (sysfs_put(path, sys, err, sizeof(err)))
					ULOG_INFO("host fix %s: rescued data interface %s from %s to %s\n", id, sys, from, drv);
			}
			/* the kernel binds while the write runs: what it took beyond the data interfaces goes back */
			list = json_object_object_get(plan, "collateral");
			for (i = 0; i < json_object_array_length(list); i++) {
				const char *sys = json_object_get_string(json_object_array_get_idx(list, i)), *d = driver_of(sys, now_drv, sizeof(now_drv));

				snprintf(path, sizeof(path), "%s/%s/unbind", SYS_USB_DRIVERS, drv);
				if (d && !strcmp(d, drv))
					sysfs_put(path, sys, err, sizeof(err));
			}
			hostfix_note(id, st, "applied", idstr);
		}
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "hostfix-end", jstr(st, "result"));
		history_dirty = true;
		schedule_pass(false);
		acted = true;
	}
	json_object_put(plan);
	return acted;
}

static void hostfix_device(const char *id, json_object *rec)
{
	json_object *srv = served(rec), *bind = json_object_object_get(json_object_object_get(srv, "profile"), "bind");
	json_object *serial = json_object_object_get(bind, "serial"), *plan, *extra, *st;
	const char *driver = jstr(serial, "driver"), *usd = jstr(serial, "usb_serial_driver"), *vidpid = jstr(rec, "vidpid");
	long long gen = json_object_get_int64(json_object_object_get(rec, "generation"));
	char err[256] = "", path[PATH_MAX], idstr[24], now_drv[64];
	const char *mp = jstr(json_object_object_get(srv, "profile"), "mm_ports");
	/* ModemManager ignores every serial port of such a modem (its own rule, r22): what the new_id took beyond
	 * the profile (ADB) stays bound. Unbinding a port usb-serial had created a few ms before, while
	 * ModemManager probed the next ones, is the suspect of the bench's kernel crashes (2026-10-09, F13) */
	bool keep = mp && !strcmp(mp, "control");
	size_t i;

	if (!bind || !driver || !usd || !vidpid || strlen(vidpid) != 9 || !mm_hostfix_automatic(bind)) {
		json_object_put(srv);
		return;
	}
	if (!hostfixes)
		hostfixes = json_object_new_object();
	if (!(st = json_object_object_get(hostfixes, id)) ||
	    json_object_get_int64(json_object_object_get(st, "generation")) != gen) {
		st = json_object_new_object();
		json_object_object_add(st, "generation", json_object_new_int64(gen));
		json_object_object_add(st, "tries", json_object_new_int(0));
		json_object_object_add(hostfixes, id, st);
	}

	if (hostfix_net(id, rec, bind, st, vidpid)) {
		json_object_put(srv);
		return;
	}
	/* what a new_id took beyond the profile goes back, on every pass (not for a control-only modem) */
	extra = mm_hostfix_extra(rec, bind);
	if (keep && json_object_array_length(extra) && !json_object_object_get(st, "kept")) {
		json_object_object_add(st, "kept", json_object_get(extra));
		ULOG_INFO("host fix %s: %zu interface(s) beyond the profile stay on %s (ModemManager ignores its serial ports)\n",
			  id, json_object_array_length(extra), driver);
	}
	for (i = 0; !keep && i < json_object_array_length(extra); i++) {
		const char *sys = json_object_get_string(json_object_array_get_idx(extra, i));
		json_object *done = json_object_object_get(st, "released");
		bool again = false;

		for (size_t k = 0; done && k < json_object_array_length(done); k++)
			again = again || !strcmp(json_object_get_string(json_object_array_get_idx(done, k)), sys);
		if (again)
			continue;	/* once per generation: the uevent of the unbind brings the next pass */
		if (!done) {
			done = json_object_new_array();
			json_object_object_add(st, "released", done);
		}
		json_object_array_add(done, json_object_new_string(sys));
		snprintf(path, sizeof(path), "%s/%s/unbind", SYS_USB_DRIVERS, driver);
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "hostfix-start", sys);
		if (!sysfs_put(path, sys, err, sizeof(err)))
			ULOG_WARN("host fix %s: could not give %s back: %s\n", id, sys, err);
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "hostfix-end", "released");
		history_dirty = true;
		ULOG_INFO("host fix %s: gave %s back from %s\n", id, sys, driver);
	}
	json_object_put(extra);

	plan = mm_hostfix_plan(rec, bind);
	if (!strcmp(jstr(plan, "action"), "none")) {
		const char *now_result = json_object_get_int(json_object_object_get(st, "tries")) ? "bound" : "not-needed";

		/* said once per change: every pass repeated "not-needed" in the log (bench 2026-10-07) */
		if (!jstr(st, "result") || strcmp(jstr(st, "result"), now_result))
			hostfix_note(id, st, now_result, NULL);
	} else if (!strcmp(jstr(plan, "action"), "blocked")) {
		if (!jstr(st, "result") || strcmp(jstr(st, "result"), "blocked"))
			hostfix_note(id, st, "blocked", jstr(plan, "reason"));
	} else if (json_object_object_get(st, "pass") &&
		   (json_object_get_int64(json_object_object_get(st, "pass")) >= (long long)registry.passes ||
		    now_mono_ms() < json_object_get_int64(json_object_object_get(st, "settle_until")))) {
		/* applied, and the kernel's binds (uevents ~0.1 s after the new_id) not yet seen by a discovery pass:
		 * the record still shows the interfaces unbound. A second new_id here took the ADB interface again
		 * (ttyUSB8 came and went twice, bench 2026-10-09). Look again once the binds have settled. */
		hostfix_timer.cb = hostfix_run;
		uloop_timeout_set(&hostfix_timer, MM_HOSTFIX_SETTLE_MS);
	} else if (json_object_get_int(json_object_object_get(st, "tries")) >= MM_HOSTFIX_TRIES) {
		if (strcmp(jstr(st, "result") ? jstr(st, "result") : "", "failed"))
			hostfix_note(id, st, "failed", "the interfaces are still unbound after the new_id");
	} else {
		/* "vid pid class": only vendor-class interfaces, never the storage or a CDC one */
		snprintf(idstr, sizeof(idstr), "%.4s %.4s %s", vidpid, vidpid + 5, jstr(plan, "class"));
		json_object_object_add(st, "tries", json_object_new_int(json_object_get_int(json_object_object_get(st, "tries")) + 1));
		json_object_object_add(st, "pass", json_object_new_int64((long long)registry.passes));
		json_object_object_add(st, "settle_until", json_object_new_int64(now_mono_ms() + MM_HOSTFIX_SETTLE_MS));
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "hostfix-start", idstr);
		snprintf(path, sizeof(path), "%s/%s/new_id", SYS_USBSERIAL_DRIVERS, usd);
		/* EEXIST: the dynamic ID is there already (an earlier run of the engine) */
		if (!sysfs_put(path, idstr, err, sizeof(err)) && errno != EEXIST) {
			char err2[256];

			snprintf(path, sizeof(path), "%s/%s/new_id", SYS_USB_DRIVERS, driver);
			if (!sysfs_put(path, idstr, err2, sizeof(err2)) && errno != EEXIST) {
				hostfix_note(id, st, "failed", err);
				goto out;
			}
		}
		/* the kernel binds while the write runs: give back what it took beyond the plan */
		json_object *coll = json_object_object_get(plan, "collateral");
		for (i = 0; !keep && i < json_object_array_length(coll); i++) {
			const char *sys = json_object_get_string(json_object_array_get_idx(coll, i)), *d = driver_of(sys, now_drv, sizeof(now_drv));

			snprintf(path, sizeof(path), "%s/%s/unbind", SYS_USB_DRIVERS, driver);
			if (d && !strcmp(d, driver))
				sysfs_put(path, sys, err, sizeof(err));
		}
		json_object_object_add(st, "bound", json_object_get(json_object_object_get(plan, "missing")));
		hostfix_note(id, st, "applied", idstr);
out:
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "hostfix-end", jstr(st, "result"));
		history_dirty = true;
		schedule_pass(false);
	}
	json_object_put(plan);
	json_object_put(srv);
}

static void hostfix_run(struct uloop_timeout *t)
{
	(void)t;
	if (!host_fixes || !registry.devices)
		return;
	json_object_object_foreach(registry.devices, id, rec) {
		/* a reset or rebind waiting for the modem to come back: bind its ports now, before ModemManager
		 * probes the ADB port as a modem port (bench 2026-10-07) */
		bool verifying = rec_verifying_reset(id);

		if (!json_object_get_boolean(json_object_object_get(rec, "present")) || (rec_busy(id) && !verifying) ||
		    esim_reserved(id) || frozen(id) || (job_for(id)))
			continue;
		hostfix_device(id, rec);
	}
}

/*
 * A usb-mode.json rule that sets configuration 0 for a working modem (Dell
 * DW5821e/DW5829e, HP lt4120; H7): usbmode unconfigures the device on every
 * hotplug while ModemManager holds its ports (field 2026-10-12: a dozen runs
 * on 413c:81e0, a kernel Oops 100 s later). Both reference stacks take the rule
 * out by themselves; here the operator asks for it (LuCI, ubus). The rule is
 * renamed, not deleted, so usbmode no longer matches it and it can be put
 * back; the file before the first change stays beside it as a backup.
 */
#define MM_MODESWITCH_DISABLED "_medvemodem_disabled"

static bool copy_file(const char *from, const char *to, char *err, size_t size)
{
	char buf[4096], tmp[PATH_MAX];
	FILE *in = fopen(from, "r"), *out;
	size_t n;
	bool ok = true;

	if (!in) {
		snprintf(err, size, "%s: %s", from, strerror(errno));
		return false;
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp", to);
	if (!(out = fopen(tmp, "w"))) {
		snprintf(err, size, "%s: %s", tmp, strerror(errno));
		fclose(in);
		return false;
	}
	while (ok && (n = fread(buf, 1, sizeof(buf), in)) > 0)
		ok = fwrite(buf, 1, n, out) == n;
	ok = ok && !ferror(in) && !fflush(out) && !fsync(fileno(out));
	fclose(in);
	if (fclose(out) || !ok || rename(tmp, to)) {
		snprintf(err, size, "%s: %s", to, strerror(errno));
		unlink(tmp);
		return false;
	}
	return true;
}

/*
 * The FCC unlock of a modem whose profile names one (T77W968 family, observation H6): the operator's button links
 * medvemodem's hook as ModemManager's fcc-unlock.d/<vid:pid> (enable) or removes that link (disable). Never at install,
 * never by itself, never over a hook it did not make. ModemManager reads the directory at every attempt to turn the
 * radio on: no restart; a modem already given up on is retried after a replug. HANDOFF 176.
 */
enum { FCC_ID, FCC_ENABLE, __FCC_MAX };
const struct blobmsg_policy fcc_policy[2] = {
	[FCC_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[FCC_ENABLE] = { .name = "enable", .type = BLOBMSG_TYPE_BOOL },
};

int m_fcc_unlock(struct ubus_context *ctx, struct ubus_object *obj,
			struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__FCC_MAX];
	json_object *rec, *srv, *o;
	const char *id, *how, *result = NULL, *why = NULL;
	char key[16], path[PATH_MAX], err[PATH_MAX + 64] = "";
	bool enable;
	int st, rc;

	(void)obj; (void)method;
	blobmsg_parse(fcc_policy, __FCC_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[FCC_ID] || !tb[FCC_ENABLE])
		return UBUS_STATUS_INVALID_ARGUMENT;
	if (!(rec = mm_registry_find(&registry, blobmsg_get_string(tb[FCC_ID]))))
		return UBUS_STATUS_NOT_FOUND;
	enable = blobmsg_get_bool(tb[FCC_ENABLE]);
	id = jstr(rec, "device_id");
	srv = served(rec);
	how = jstr(json_object_object_get(srv, "profile"), "fcc_unlock");
	o = json_object_new_object();
	json_object_object_add(o, "device_id", json_object_new_string(id));
	if (frozen(id)) {
		result = "refused";
		why = "the modem is frozen by the operator";
	} else if (!how) {
		result = "refused";
		why = "this modem's profile names no FCC unlock";
	} else if (!fcc_path(jstr(rec, "vidpid"), key, path)) {
		result = "refused";
		why = "not a USB device";
	} else if ((st = fcc_hook_state(path)) < 0) {
		result = "refused";
		why = "ModemManager already has another FCC unlock hook for this USB ID; it is left as it is";
	} else if (enable && st == 1) {
		result = "enabled";
	} else if (!enable && st == 0) {
		result = "disabled";
	} else if (enable && access(MM_FCC_UNLOCK_HOOK, X_OK)) {
		result = "failed";
		why = "medvemodem's FCC unlock hook is not installed";
	} else if (enable) {
		/* OpenWrt's ModemManager package ships no /etc/ModemManager (Mag's DW5821e, 2026-11-03: «cannot link
		 * …/fcc-unlock.d/413c:81d7: No such file or directory»): the parent first */
		char parent[PATH_MAX], *slash;

		snprintf(parent, sizeof(parent), "%s", MM_FCC_UNLOCK_DIR);
		if ((slash = strrchr(parent, '/')) && slash != parent) {
			*slash = 0;
			if (mkdir(parent, 0755) && errno != EEXIST)
				ULOG_WARN("cannot create %s: %s\n", parent, strerror(errno));
		}
		if ((mkdir(MM_FCC_UNLOCK_DIR, 0755) && errno != EEXIST) || symlink(MM_FCC_UNLOCK_HOOK, path)) {
			snprintf(err, sizeof(err), "cannot link %s: %s", path, strerror(errno));
			result = "failed";
			why = err;
		} else {
			result = "enabled";
			ULOG_WARN("FCC unlock hook for %s (%s) turned on by the operator\n", key, id);
			mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "fcc-unlock-on", key);
			history_dirty = true;
		}
	} else if (unlink(path)) {
		snprintf(err, sizeof(err), "cannot remove %s: %s", path, strerror(errno));
		result = "failed";
		why = err;
	} else {
		result = "disabled";
		ULOG_WARN("FCC unlock hook for %s (%s) turned off by the operator\n", key, id);
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "fcc-unlock-off", key);
		history_dirty = true;
	}
	json_object_object_add(o, "result", json_object_new_string(result));
	if (why)
		json_object_object_add(o, "reason", json_object_new_string(why));
	if (how)
		json_object_object_add(o, "fcc_unlock", fcc_served(how, jstr(rec, "vidpid")));
	json_object_put(srv);
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

const struct blobmsg_policy msw_policy[1] = {
	{ .name = "id", .type = BLOBMSG_TYPE_STRING },
};

int m_modeswitch_fix(struct ubus_context *ctx, struct ubus_object *obj,
			    struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[1];
	json_object *rec, *o = json_object_new_object(), *file = NULL, *devices = NULL, *entry = NULL;
	const char *vidpid, *id;
	char key[16], off[64], backup[PATH_MAX], tmp[PATH_MAX], err[PATH_MAX + 64] = "";
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(msw_policy, 1, tb, blob_data(msg), blob_len(msg));
	if (!tb[0]) {
		json_object_put(o);
		return UBUS_STATUS_INVALID_ARGUMENT;
	}
	if (!(rec = mm_registry_find(&registry, blobmsg_get_string(tb[0])))) {
		json_object_put(o);
		return UBUS_STATUS_NOT_FOUND;
	}
	id = jstr(rec, "device_id");
	vidpid = jstr(rec, "vidpid");
	json_object_object_add(o, "device_id", json_object_new_string(id));
	if (!vidpid || strlen(vidpid) != 9) {
		json_object_object_add(o, "result", json_object_new_string("refused"));
		json_object_object_add(o, "reason", json_object_new_string("not a USB device"));
		goto reply;
	}
	snprintf(key, sizeof(key), "%s", vidpid);
	for (char *c = key; *c; c++)
		if (*c >= 'A' && *c <= 'F')
			*c = (char)(*c - 'A' + 'a');
	json_object_object_add(o, "rule", json_object_new_string(key));
	file = json_object_from_file(USB_MODE_JSON);
	if (file && json_object_object_get_ex(file, "devices", &devices))
		json_object_object_get_ex(devices, key, &entry);
	if (!mm_modeswitch_unconfigures(entry)) {
		json_object_object_add(o, "result", json_object_new_string("not-needed"));
		json_object_object_add(o, "reason", json_object_new_string(file ? "usb-mode.json sets no configuration 0 for this device"
										   : "no readable usb-mode.json"));
		goto reply;
	}
	snprintf(backup, sizeof(backup), "%s.medvemodem-backup", USB_MODE_JSON);
	if (access(backup, F_OK) && !copy_file(USB_MODE_JSON, backup, err, sizeof(err))) {
		json_object_object_add(o, "result", json_object_new_string("failed"));
		json_object_object_add(o, "reason", json_object_new_string(err));
		goto reply;
	}
	snprintf(off, sizeof(off), "%s%s", key, MM_MODESWITCH_DISABLED);
	json_object_object_add(devices, off, json_object_get(entry));
	json_object_object_del(devices, key);
	snprintf(tmp, sizeof(tmp), "%s.medvemodem-tmp", USB_MODE_JSON);
	if (json_object_to_file_ext(tmp, file, JSON_C_TO_STRING_PRETTY | JSON_C_TO_STRING_PRETTY_TAB) || rename(tmp, USB_MODE_JSON)) {
		snprintf(err, sizeof(err), "cannot write %s: %s", USB_MODE_JSON, strerror(errno));
		unlink(tmp);
		json_object_object_add(o, "result", json_object_new_string("failed"));
		json_object_object_add(o, "reason", json_object_new_string(err));
		goto reply;
	}
	ULOG_WARN("usb-mode.json: the configuration 0 rule for %s renamed to %s by the operator (backup %s)\n", key, off, backup);
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "modeswitch-fix", key);
	history_dirty = true;
	json_object_object_add(o, "result", json_object_new_string("fixed"));
	json_object_object_add(o, "disabled_as", json_object_new_string(off));
	json_object_object_add(o, "backup", json_object_new_string(backup));
	/* a device the rule already unconfigured stays so until it enumerates again */
	{
		const char *att = jstr(rec, "attachment_id");
		char cv[16] = "";

		if (att && !strncmp(att, "usb:", 4)) {
			FILE *f;

			snprintf(tmp, sizeof(tmp), "%s/%s/bConfigurationValue", SYS_USB, att + 4);
			if ((f = fopen(tmp, "r"))) {
				if (!fgets(cv, sizeof(cv), f))
					cv[0] = '\0';
				fclose(f);
			}
		}
		json_object_object_add(o, "replug", json_object_new_boolean(!cv[0] || cv[0] == '\n' || cv[0] == '0'));
	}
	schedule_pass(true);
reply:
	json_object_put(file);
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/*
 * The operator's «Переключить в режим модема» (F19, field 2026-10-15: an E171 stayed a CD-ROM).
 * One run on the button, never on its own: the switch is one USB message to the stick, it
 * writes nothing to its NV (AT^U2DIAG / AT^SETPORT would, and stay out of this). With the
 * package: usbmode switches what its rules know; a Huawei ID its rules lack gets a one-entry
 * config of ours with the HuaweiNew message. The classic usb_modeswitch: -J (HuaweiNewMode),
 * Huawei only. The stick re-enumerates as the modem; the record follows by itself.
 */
#define MSW_RUN_TIMEOUT_MS 20000
#define MSW_RUN_GAP_MS 30000
static struct {
	bool running;
	struct uloop_process proc;
	struct uloop_timeout kill;
	long long started;
	char id[200];
} mswr = { .started = -1 };

static void mswr_kill(struct uloop_timeout *t)
{
	(void)t;
	if (mswr.running && mswr.proc.pid > 0)
		kill(-mswr.proc.pid, SIGKILL);
}

static void mswr_exited(struct uloop_process *p, int ret)
{
	char detail[48];

	(void)p;
	uloop_timeout_cancel(&mswr.kill);
	mswr.running = false;
	snprintf(detail, sizeof(detail), WIFEXITED(ret) ? "exit %d" : "killed", WIFEXITED(ret) ? WEXITSTATUS(ret) : 0);
	mm_history_add(&history, mswr.id, (long long)time(NULL), now_mono_ms(), "modeswitch-done", detail);
	history_dirty = true;
	ULOG_INFO("mode switch for %s: %s\n", mswr.id, detail);
	schedule_pass(true);
}

int m_modeswitch_run(struct ubus_context *ctx, struct ubus_object *obj,
			    struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[1];
	json_object *rec, *o = json_object_new_object(), *msw;
	const char *id, *vidpid, *tool, *why = NULL;
	char vid[8] = "", pid[8] = "", conf[PATH_MAX] = "", key[16];
	bool rule, huawei;
	long long now = now_mono_ms();
	pid_t child;
	int rc, fd;

	(void)obj; (void)method;
	blobmsg_parse(msw_policy, 1, tb, blob_data(msg), blob_len(msg));
	if (!tb[0]) {
		json_object_put(o);
		return UBUS_STATUS_INVALID_ARGUMENT;
	}
	if (!(rec = mm_registry_find(&registry, blobmsg_get_string(tb[0])))) {
		json_object_put(o);
		return UBUS_STATUS_NOT_FOUND;
	}
	id = jstr(rec, "device_id");
	vidpid = jstr(rec, "vidpid");
	msw = json_object_object_get(rec, "modeswitch");
	tool = jstr(msw, "tool");
	rule = json_object_get_boolean(json_object_object_get(msw, "rule"));
	json_object_object_add(o, "device_id", json_object_new_string(id));
	if (vidpid && strlen(vidpid) == 9) {
		snprintf(vid, sizeof(vid), "%.4s", vidpid);
		snprintf(pid, sizeof(pid), "%.4s", vidpid + 5);
	}
	huawei = !strcasecmp(vid, "12d1");
	if (frozen(id))
		why = "the modem is frozen by the operator";	/* a switch re-enumerates it (Gemini, after r20) */
	else if (!json_object_get_boolean(json_object_object_get(rec, "present")) || !jstr(rec, "detection_status") ||
	    strcmp(jstr(rec, "detection_status"), "modeswitch-pending") || !*pid)
		why = "the device is not waiting for a mode switch";
	else if (!tool)
		why = "usb-modeswitch is not installed";
	else if (!strcmp(tool, "usb_modeswitch") && !huawei)
		why = "the classic usb_modeswitch is run for Huawei sticks only";
	else if (!strcmp(tool, "usbmode") && !rule && !huawei)
		why = "usb-mode.json has no rule for this device";
	else if (mswr.running)
		why = "a mode switch is running";
	else if (mswr.started >= 0 && now - mswr.started < MSW_RUN_GAP_MS)
		why = "a mode switch ran less than 30 s ago";
	if (why) {
		json_object_object_add(o, "result", json_object_new_string("refused"));
		json_object_object_add(o, "reason", json_object_new_string(why));
		goto reply;
	}
	if (!strcmp(tool, "usbmode") && !rule) {
		/* the rules lack this Huawei ID: one entry of ours, the HuaweiNew message usbmode builds itself */
		FILE *f;

		snprintf(key, sizeof(key), "%s:%s", vid, pid);
		for (char *c = key; *c; c++)
			*c = (char)tolower((unsigned char)*c);
		snprintf(conf, sizeof(conf), "%s/usbmode-huawei.json", run_dir);
		mkdir(run_dir, 0755);
		if (!(f = fopen(conf, "w")) || fprintf(f, "{ \"messages\": [], \"devices\": { \"%s\": { \"*\": { \"mode\": \"HuaweiNew\" } } } }\n", key) < 0 ||
		    fclose(f)) {
			json_object_object_add(o, "result", json_object_new_string("failed"));
			json_object_object_add(o, "reason", json_object_new_string("cannot write the one-entry usbmode config"));
			goto reply;
		}
	}
	child = fork();
	if (child < 0) {
		json_object_object_add(o, "result", json_object_new_string("failed"));
		json_object_object_add(o, "reason", json_object_new_string("cannot start the tool"));
		goto reply;
	}
	if (child == 0) {
		setpgid(0, 0);
		fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			dup2(fd, 2);
			if (fd > 2)
				close(fd);
		}
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		if (!strcmp(tool, "usbmode") && *conf)
			execl(USBMODE_BIN, "usbmode", "-c", conf, "-s", (char *)NULL);
		else if (!strcmp(tool, "usbmode"))
			execl(USBMODE_BIN, "usbmode", "-s", (char *)NULL);
		else
			execl(USB_MODESWITCH_BIN, "usb_modeswitch", "-v", vid, "-p", pid, "-J", (char *)NULL);
		_exit(127);
	}
	mswr.running = true;
	mswr.started = now;
	snprintf(mswr.id, sizeof(mswr.id), "%s", id);
	mswr.proc.pid = child;
	mswr.proc.cb = mswr_exited;
	uloop_process_add(&mswr.proc);
	mswr.kill.cb = mswr_kill;
	uloop_timeout_set(&mswr.kill, MSW_RUN_TIMEOUT_MS);
	{
		char detail[80];
		snprintf(detail, sizeof(detail), "%s %s%s", tool, vidpid, *conf ? " (HuaweiNew, no rule)" : "");
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "modeswitch-run", detail);
		history_dirty = true;
		ULOG_WARN("mode switch by the operator: %s for %s\n", detail, id);
	}
	json_object_object_add(o, "result", json_object_new_string("started"));
	json_object_object_add(o, "tool", json_object_new_string(tool));
reply:
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/* after a discovery pass or a ModemManager read: profiles may have changed */
/*
 * R3: the USB paths whose serial ports ModemManager must not probe (profile
 * policy mm_ports "control"), one per line in the run directory. The tty
 * hotplug script that runs after ModemManager's own (26-medvemodem-mm-ports)
 * withdraws such a port from ModemManager at once, so it probes only the
 * QMI/MBIM control port: no AT probe of a booting modem's diagnostic ports.
 *
 * That withdrawal races ModemManager's start: its wrapper replays the event
 * cache and MM took ttyUSB9 of the T99 anyway (bench 2026-10-09, HANDOFF 79,
 * 83). So the same modems also get a rule ModemManager reads itself: without
 * udev (OpenWrt) it loads /lib/udev/rules.d once, before its first device, and
 * honours ENV{ID_MM_PORT_IGNORE} (its own Cinterion and Dell rules do). One
 * rule per modem, keyed by its USB serial (ATTRS{serial} is looked up from the
 * tty up to the USB device), so other modems with the same VID:PID are not
 * touched. The file is on flash: it is there before ModemManager at the next
 * boot. Modems not present now keep their rule; a present modem whose profile
 * no longer says "control" loses it. Takes effect when ModemManager starts.
 */
static char withheld[1024];
const char *mm_rules_path = "/lib/udev/rules.d/78-mm-medvemodem.rules";
static char *mm_rules_text;

static bool rule_safe(const char *s)
{
	if (!s || !*s || strlen(s) > 64)
		return false;
	for (; *s; s++)
		if (!isalnum((unsigned char)*s) && *s != '.' && *s != '_' && *s != '-')
			return false;
	return true;
}

static void mm_rules_sync(void)
{
	static const char head[] = "# Written by medvemodemd: serial ports ModemManager must not take (profile mm_ports \"control\").\n"
				   "# One rule per modem, keyed by its USB serial; read by ModemManager when it starts.\n";
	char *old = NULL, *out, line[512], dir[PATH_MAX], tmp[PATH_MAX + 8], *slash;
	size_t cap = 4096, len = 0;
	FILE *f;

	snprintf(dir, sizeof(dir), "%s", mm_rules_path);
	slash = strrchr(dir, '/');
	if (!slash)
		return;
	*slash = 0;
	if (access(dir, W_OK))
		return;		/* no ModemManager rules directory: nothing reads it */
	if (!(out = malloc(cap)))
		return;
	len = (size_t)snprintf(out, cap, "%s", head);
	/* keep the rules of modems that are not here now */
	if ((f = fopen(mm_rules_path, "r"))) {
		char id[200] = "";

		while (fgets(line, sizeof(line), f)) {
			if (!strncmp(line, "# device ", 9)) {
				snprintf(id, sizeof(id), "%.*s", (int)strcspn(line + 9, "\n"), line + 9);
				continue;
			}
			if (line[0] == '#' || !*id)
				continue;
			{
				json_object *rec = mm_registry_find(&registry, id);

				if (!(rec && json_object_get_boolean(json_object_object_get(rec, "present"))) &&
				    len + strlen(id) + strlen(line) + 16 < cap)
					len += (size_t)snprintf(out + len, cap - len, "# device %s\n%s", id, line);
			}
			id[0] = 0;
		}
		fclose(f);
	}
	if (registry.devices) {
		json_object_object_foreach(registry.devices, id, rec) {
			const char *serial = jstr(rec, "serial"), *vp = jstr(rec, "vidpid"), *mp;
			json_object *srv;
			char vid[8] = "", pid[8] = "";

			if (!json_object_get_boolean(json_object_object_get(rec, "present")) || (serial && *serial && !rule_safe(serial)) ||
			    !vp || sscanf(vp, "%4[0-9a-f]:%4[0-9a-f]", vid, pid) != 2)
				continue;
			srv = served(rec);
			mp = jstr(json_object_object_get(srv, "profile"), "mm_ports");
			/* a modem with no USB serial (the bench's DW5821e) by its VID:PID alone: the same profile, so the same
			 * policy, holds for every modem of that ID (bench 2026-10-26: no rule, ModemManager took its AT port) */
			if (mp && !strcmp(mp, "control") && len + 400 < cap)
				len += (size_t)snprintf(out + len, cap - len,
					"# device %s\nSUBSYSTEM==\"tty\", ATTRS{idVendor}==\"%s\", ATTRS{idProduct}==\"%s\", "
					"%s%s%sENV{ID_MM_PORT_IGNORE}=\"1\"\n", id, vid, pid, serial && *serial ? "ATTRS{serial}==\"" : "",
					serial && *serial ? serial : "", serial && *serial ? "\", " : "");
			json_object_put(srv);
		}
	}
	if (len == strlen(head))
		out[0] = 0, len = 0;
	if (mm_rules_text && !strcmp(mm_rules_text, out)) {
		free(out);
		return;
	}
	/* what is on flash may already say this (a restart of the engine) */
	if ((f = fopen(mm_rules_path, "r"))) {
		old = calloc(1, cap + 1);
		if (old)
			if (fread(old, 1, cap, f)) {}
		fclose(f);
	}
	if ((old && !strcmp(old, out)) || (!old && !len)) {
		free(old);
		free(mm_rules_text);
		mm_rules_text = out;
		return;
	}
	free(old);
	snprintf(tmp, sizeof(tmp), "%s.tmp", mm_rules_path);
	if (!len) {
		unlink(mm_rules_path);
	} else {
		bool ok = (f = fopen(tmp, "w")) != NULL;

		ok = ok && fputs(out, f) >= 0;
		if (f && fclose(f))
			ok = false;
		if (!ok || rename(tmp, mm_rules_path)) {
			/* said once for this text: not rewritten and warned about on every sync (a full overlay) */
			ULOG_WARN("cannot write %s: %s\n", mm_rules_path, strerror(errno));
			unlink(tmp);
			free(mm_rules_text);
			mm_rules_text = out;
			return;
		}
	}
	ULOG_INFO("ModemManager port rules updated (%s); they apply from its next start\n", mm_rules_path);
	free(mm_rules_text);
	mm_rules_text = out;
}

/*
 * The frozen modems' USB paths (run_dir/mm-frozen) for the hotplug hook 26-medvemodem-mm-frozen: a port of one that
 * appears again (a USB reset, a replug) is withdrawn from ModemManager at once, before ModemManager probes it with AT
 * (the owner, 2026-10-21: «ModemManager продолжает трогать» a frozen modem).
 */
static char frozen_listed[1024];
static bool frozen_listed_once;

void frozen_list_sync(void)
{
	char text[1024] = "", path[PATH_MAX], tmp[PATH_MAX + 8];
	size_t len = 0;
	FILE *f;

	if (frozen_map) {
		json_object_object_foreach(frozen_map, id, v) {
			json_object *rec = mm_registry_find(&registry, id);
			const char *att = jstr(rec, "attachment_id");

			(void)v;
			if (att && !strncmp(att, "usb:", 4) && len + strlen(att + 4) + 2 < sizeof(text))
				len += (size_t)snprintf(text + len, sizeof(text) - len, "%s\n", att + 4);
		}
	}
	if (frozen_listed_once && !strcmp(text, frozen_listed))
		return;
	snprintf(path, sizeof(path), "%s/mm-frozen", run_dir);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	mkdir(run_dir, 0755);
	if (!(f = fopen(tmp, "w")))
		return;
	fputs(text, f);
	if (fclose(f) || rename(tmp, path))
		return;
	snprintf(frozen_listed, sizeof(frozen_listed), "%s", text);
	frozen_listed_once = true;
}

static void withhold_sync(void)
{
	char text[1024] = "", path[PATH_MAX], tmp[PATH_MAX + 8];
	size_t len = 0;
	FILE *f;

	if (registry.devices) {
		json_object_object_foreach(registry.devices, id, rec) {
			const char *att = jstr(rec, "attachment_id"), *mp;
			json_object *srv;

			(void)id;
			if (!att || strncmp(att, "usb:", 4))
				continue;
			srv = served(rec);
			mp = jstr(json_object_object_get(srv, "profile"), "mm_ports");
			if (mp && !strcmp(mp, "control") && len + strlen(att + 4) + 2 < sizeof(text))
				len += (size_t)snprintf(text + len, sizeof(text) - len, "%s\n", att + 4);
			json_object_put(srv);
		}
	}
	mm_rules_sync();
	frozen_list_sync();
	if (!strcmp(text, withheld))
		return;
	snprintf(path, sizeof(path), "%s/mm-withhold", run_dir);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	mkdir(run_dir, 0755);
	if (!(f = fopen(tmp, "w")))
		return;
	fputs(text, f);
	if (fclose(f) || rename(tmp, path))
		return;
	snprintf(withheld, sizeof(withheld), "%s", text);
	if (*text)
		ULOG_INFO("serial ports kept from ModemManager on USB %.*s\n", (int)strcspn(text, "\n"), text);
}

void hostfix_sync(void)
{
	withhold_sync();
	hostfix_timer.cb = hostfix_run;
	uloop_timeout_set(&hostfix_timer, 0);
}


void hostfix_stop(void)
{
	free(mm_rules_text);
	mm_rules_text = NULL;
	json_object_put(hostfixes);
	hostfixes = NULL;
}
