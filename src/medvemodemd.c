/*
 * medvemodemd: the MedveModem engine daemon (spec section 4.1).
 *
 * Discovery runs once at start, on request, and after kernel uevents settle:
 * a relevant uevent (re)arms a quiet-window timer of settle_ms, bounded so a
 * flapping device still gets a pass every MM_SETTLE_MAX_FACTOR windows. A lost
 * uevent (ENOBUFS) forces a pass. Idle means idle: no timer runs while nothing
 * changes and nobody asks.
 *
 * Every registry change and every kernel event that names a known USB device
 * goes into a bounded per-device history (spec 25.5); stability is computed
 * from it when asked, so it costs nothing while idle.
 *
 * ModemManager is read through `mmcli -J` in a supervised worker process with
 * a hard timeout (spec 4.1): after registry changes (with follow-ups while MM
 * probes a new modem), on rescan, and when a client asks with stale data.
 * Changes are broadcast as ubus events (medvemodem.device, medvemodem.stability).
 *
 * Configuration changes (spec 17) run as transactions on request only
 * (config_apply/release/rollback); after a commit a supervised reload hook
 * tells netifd and the firewall, and the request is answered when it ends.
 *
 * A bring-up job (spec 16, 19) configures the modem's interface, reloads,
 * asks netifd to bring it up and waits, within the protocol's budget, for an
 * address and a default route; on failure it rolls back what it committed.
 * Afterwards netifd's ifup/ifdown events keep the session state current.
 *
 * AT traffic (spec 11.5, 11.6) runs in worker processes, each under a tty
 * lease: the operator console (hazard policy of spec 14.1.4), read-only
 * metrics polls on request with a short cache, and bounded probing of unknown
 * ttys. A revoked lease kills its worker. ModemManager's ports are not used.
 *
 * Control backends are chosen per modem (MULTI-BACKEND-REFERENCE-MODEL): a
 * modem given to native netifd or to QModem is kept away from a running
 * ModemManager by a supervised `mmcli --inhibit-device`; QModem gets only the
 * modems it is handed (its auto-probe is switched off by the engine) and its
 * AT ports are QModem's, not ours.
 *
 * eSIM (docs/ESIM-INTEGRATION.md): the engine resolves the modem, its
 * generation and the APDU transport its owner leaves free, reserves the
 * operation and runs the managed lpac backend as a supervised child. This
 * stage is read-only (version, probe, chip, profiles).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <time.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/klog.h>
#include <unistd.h>

#include <linux/netlink.h>

#include <json-c/json.h>
#include <libubox/blobmsg_json.h>
#include <libubox/uloop.h>
#include <libubox/ulog.h>
#include <libubus.h>

#include "hwstat.h"
#include "at.h"
#include "dial.h"
#include "dial_at.h"
#include "atport.h"
#include "cfgplan.h"
#include "classify.h"
#include "cfgtxn.h"
#include "esim.h"
#include "discovery.h"
#include "history.h"
#include "identity.h"
#include "lease.h"
#include "simid.h"
#include "mm_paths.h"
#include "mmgr.h"
#include "netcfg.h"
#include "profile.h"
#include "recovery.h"
#include "hostfix.h"
#include "watch.h"
#include "uplink.h"
#include "apn.h"
#include "sysfs.h"
#include "session.h"
#include "subnet.h"
#include "sms.h"
#include "pdu.h"
#include "sms_at.h"
#include "presets.h"
#include "ucistore.h"
#include "failover.h"
#include "quota.h"
#include "sighist.h"
#include "chain.h"
#include "radio.h"
#include "registry.h"
#include "roles.h"
#include "uevent.h"
#include "daemon.h"
#include "core_config.h"
#include "core_at.h"
#include "core_mm.h"
#include "core_session.h"
#include "core_recovery.h"
#include "core_uplink.h"
#include "version.h"

#define MM_SETTLE_DEFAULT_MS 2500
#define MM_SETTLE_MAX_FACTOR 4
#define MM_UEVENT_RCVBUF (512 * 1024)
#define MM_UEVENT_MSG 8192
#define MM_HISTORY_CAP 200	/* per modem, RAM (/tmp): a busy day of events (the owner, 2026-10-31: «ушедшие за сутки события») */
#define MM_HISTORY_PATH "/tmp/medvemodem/history.json"

struct ubus_auto_conn conn;
static struct blob_buf b, eb;
bool ubus_up;
struct mm_registry registry;
static time_t started;
static time_t last_pass;

int settle_ms = MM_SETTLE_DEFAULT_MS;
static const char *uevent_test_socket;	/* tests feed uevents on a unix socket */
static struct uloop_fd uevent_fd;
static struct uloop_timeout settle_timer;
static struct timespec pending_since;
static bool pending;
static unsigned long uevents_seen, uevents_relevant, uevent_overflows;

struct mm_history history;
const struct mm_stability_cfg stability_cfg = MM_STABILITY_DEFAULTS;
static const char *history_path = MM_HISTORY_PATH;
static char boot_id[64];
bool history_dirty;

/* ModemManager backend: worker and inhibition state owned by core_mm.c */
const char *route_helper = "/usr/libexec/medvemodem/route-metric";	/* -T */

void helper_path(const char *name, char *buf, size_t size)
{
	const char *slash = strrchr(route_helper, '/');

	snprintf(buf, size, "%.*s%s", slash ? (int)(slash - route_helper + 1) : 0, route_helper, name);
}

/*
 * Load counters (status "load", the diagnostic report): how often the engine asked ModemManager and the
 * ports, how long that took and what was killed, and the USB churn. For the crash reports (bench 2026-10-15,
 * F18): what the router was doing in the minutes before a hang.
 */
#define LOAD_RING 128
static struct {
	unsigned long mm_runs, mm_cells_runs, mm_killed, at_jobs, at_killed;
	unsigned long usb_adds, usb_removes, usb_resets, power_cycles, recoveries;
	long long mm_last_ms, mm_max_ms, mm_total_ms;
	long long starts[LOAD_RING];	/* monotonic ms of the last mmcli worker starts */
} load;

void load_inc_at_job(void) { load.at_jobs++; }
void load_add_at_killed(int n) { load.at_killed += (unsigned long)n; }
void load_note_mm_start(long long start_ms, bool cells_run)
{
	load.starts[load.mm_runs % LOAD_RING] = start_ms;
	load.mm_runs++;
	load.mm_cells_runs += cells_run;
}
void load_note_mm_done(long long elapsed_ms, bool killed)
{
	load.mm_last_ms = elapsed_ms;
	if (load.mm_last_ms > load.mm_max_ms)
		load.mm_max_ms = load.mm_last_ms;
	if (killed)
		load.mm_killed++;
	else
		load.mm_total_ms += load.mm_last_ms;
}
void load_inc_recovery(void) { load.recoveries++; }
void load_inc_power_cycle(void) { load.power_cycles++; }
void load_inc_usb_reset(void) { load.usb_resets++; }

/*
 * The service's own footprint for «Служба MedveModem» (the owner, 2026-10-19: PID, RSS and the CPU load at least
 * over a day). CPU is the daemon and the helpers it ran (mmcli, qmicli, the hooks): their forks are its load. Samples
 * are taken when the status is asked, at most hourly; the day's figure is from the oldest one inside 25 h.
 */
#define SELF_RING 26
static struct { long long at[SELF_RING], cpu[SELF_RING]; unsigned n; } self_cpu;

static long long cpu_used_ms(void)
{
	struct rusage me, kids;

	if (getrusage(RUSAGE_SELF, &me) || getrusage(RUSAGE_CHILDREN, &kids))
		return -1;
	return (me.ru_utime.tv_sec + me.ru_stime.tv_sec + kids.ru_utime.tv_sec + kids.ru_stime.tv_sec) * 1000LL +
	       (me.ru_utime.tv_usec + me.ru_stime.tv_usec + kids.ru_utime.tv_usec + kids.ru_stime.tv_usec) / 1000;
}

static json_object *self_status(void)
{
	json_object *o = json_object_new_object();
	long long now = now_mono_ms(), cpu = cpu_used_ms(), up = (long long)(time(NULL) - started) * 1000;
	unsigned last = (self_cpu.n + SELF_RING - 1) % SELF_RING, i, best = SELF_RING;
	char line[128];
	FILE *f;

	json_object_object_add(o, "pid", json_object_new_int((int)getpid()));
	if ((f = fopen("/proc/self/status", "r"))) {
		while (fgets(line, sizeof(line), f))
			if (!strncmp(line, "VmRSS:", 6)) {
				json_object_object_add(o, "rss_kb", json_object_new_int64(atoll(line + 6)));
				break;
			}
		fclose(f);
	}
	if (cpu < 0)
		return o;
	if (!self_cpu.n || now - self_cpu.at[last] >= 3600000) {
		self_cpu.at[self_cpu.n % SELF_RING] = now;
		self_cpu.cpu[self_cpu.n % SELF_RING] = cpu;
		self_cpu.n++;
	}
	for (i = 0; i < SELF_RING && i < self_cpu.n; i++)
		if (now - self_cpu.at[i] <= 25 * 3600000LL && now - self_cpu.at[i] >= 60000 &&
		    (best == SELF_RING || self_cpu.at[i] < self_cpu.at[best]))
			best = i;
	if (up > 0)
		json_object_object_add(o, "cpu_pct_since_start", json_object_new_double((double)((cpu * 1000 / up) / 10.0)));
	if (best < SELF_RING) {
		long long span = now - self_cpu.at[best];

		json_object_object_add(o, "cpu_pct", json_object_new_double((double)(((cpu - self_cpu.cpu[best]) * 1000 / span) / 10.0)));
		json_object_object_add(o, "cpu_window_s", json_object_new_int64(span / 1000));
	}
	json_object_object_add(o, "cpu_s", json_object_new_int64(cpu / 1000));
	return o;
}

static json_object *load_status(void)
{
	json_object *o = json_object_new_object(), *mm = json_object_new_object(), *at = json_object_new_object(),
		    *usb = json_object_new_object();
	long long now = now_mono_ms();
	unsigned long n = load.mm_runs < LOAD_RING ? load.mm_runs : LOAD_RING, i;
	int m1 = 0, m10 = 0;

	for (i = 0; i < n; i++) {
		long long age = now - load.starts[i];
		m1 += age < 60000;
		m10 += age < 600000;
	}
	json_object_object_add(mm, "runs", json_object_new_int64((long long)load.mm_runs));
	json_object_object_add(mm, "runs_1m", json_object_new_int(m1));
	json_object_object_add(mm, "runs_10m", json_object_new_int(m10));
	json_object_object_add(mm, "cells_runs", json_object_new_int64((long long)load.mm_cells_runs));
	json_object_object_add(mm, "killed", json_object_new_int64((long long)load.mm_killed));
	json_object_object_add(mm, "last_ms", json_object_new_int64(load.mm_last_ms));
	json_object_object_add(mm, "max_ms", json_object_new_int64(load.mm_max_ms));
	json_object_object_add(mm, "avg_ms", json_object_new_int64(load.mm_runs > load.mm_killed ?
		load.mm_total_ms / (long long)(load.mm_runs - load.mm_killed) : 0));
	json_object_object_add(mm, "running", json_object_new_boolean(mm_running));
	json_object_object_add(at, "jobs", json_object_new_int64((long long)load.at_jobs));
	json_object_object_add(at, "killed", json_object_new_int64((long long)load.at_killed));
	json_object_object_add(usb, "adds", json_object_new_int64((long long)load.usb_adds));
	json_object_object_add(usb, "removes", json_object_new_int64((long long)load.usb_removes));
	json_object_object_add(usb, "resets", json_object_new_int64((long long)load.usb_resets));
	json_object_object_add(usb, "power_cycles", json_object_new_int64((long long)load.power_cycles));
	json_object_object_add(o, "modemmanager", mm);
	json_object_object_add(o, "at", at);
	json_object_object_add(o, "usb", usb);
	json_object_object_add(o, "recoveries", json_object_new_int64((long long)load.recoveries));
	return o;
}
/*
 * -g <ms> (UCI core.mm_poll_s, 0 = off): the gentle poll for a router that a modem's
 * driver hangs (bench 2026-10-15, F18). A page looking, or the signal history's tick,
 * reads ModemManager at most once in this period instead of every MM_FRESH_MS; the
 * reads that follow an event (a modem added, a bring-up, a recovery) are not held.
 */
/* clients waiting for a fresh ModemManager read (bounded by MM_WAIT_MS) */
#define MM_WAITERS 8
#define MM_WAIT_MS 2000
#define MM_WAIT_OLD_MS 120000	/* a view this young answers at once, read again behind the answer */
static struct mm_waiter {
	bool used, all, absent;
	char id[160];
	struct ubus_context *ctx;
	struct ubus_request_data req;
} mm_waiters[MM_WAITERS];
static struct uloop_timeout mm_wait_timer;
void mm_waiters_answer(void);
static bool iface_twin_up(const char *iface, char *buf, size_t size);
/* modems ModemManager should hold and does not: device_id -> {generation, since, kicks, last, probing, probing_since} */
#define MM_KICK_MS 30000
#define MM_KICKS 3
#define MM_KICK_RESETS 3	/* new ports in one generation that start the reports anew */
/* ModemManager probing a device (a port of it open) holds the reports off for at most this long */
#define MM_PROBE_MAX_MS 300000
#define MM_PROBE_LOOK_MS 5000
json_object *mm_absent;
/* device_id -> monotonic ms of the last report of its ports to ModemManager */
json_object *mm_reported;
const char *proc_dir = "/proc", *mm_process = "ModemManager";
void mm_kick_check(void);
static int mm_kick_restart(const char *id);
bool mm_probing(json_object *rec);
bool mm_should_hold(const char *id, json_object *rec);
static bool mm_hold_due(const char *id, json_object *rec);
bool frozen(const char *id);
json_object *frozen_map;	/* device id -> {who, at, was_down}: «Заморозить» below */
void ifup_after_take(const char *id);
static json_object *mmr_status(void);
void identity_sync(void);
static json_object *usb_power;		/* device_id -> {"events", "last"}: R11, from the kernel log */
static json_object *usb_txstall;	/* device_id -> {"events", "last"}: the driver's NETDEV WATCHDOG, from the kernel log */
static bool mm_wait(struct ubus_context *ctx, struct ubus_request_data *req, bool all, bool absent, const char *id);

static json_object *stab_state;		/* device_id -> last broadcast stability state */
struct mm_leases leases;
static struct uloop_timeout lease_timer;
static struct uloop_timeout stab_timer;

/* configuration transactions */
#define MM_RELOAD_TIMEOUT_MS 30000
const char *run_dir = MM_RUN_DIR;
const char *conf_dir = UCI_CONFDIR;
const char *state_dir = MM_STATE_DIR;
const char *reload_hook = MM_RELOAD_HOOK;
/* data sessions: state owned by core_session.c */

/* AT workers: state owned by core_at.c */
const char *dev_dir = DEV_DIR;
static json_object *user_ifaces;	/* device_id -> the interface set up outside MedveModem for it (any match netcfg knows) */
static json_object *holders_known;	/* "ttyUSB7" -> {who, repeats}: the holders already told about */
static json_object *tty_holders;	/* "ttyUSB2" -> "smsd (pid 812)": other programs with a modem port open */
bool tty_holder(const char *node, char *who, size_t size);


json_object *frozen_withdrawn;	/* device id -> the generation its ports were withdrawn from ModemManager in */

/* the kernel registers this USB driver (its module is loaded or built in) */
bool kernel_has_driver(const char *driver)
{
	char path[PATH_MAX];

	snprintf(path, sizeof(path), "%s/%s", SYS_USB_DRIVERS, driver);
	return access(path, F_OK) == 0;
}
bool mm_returning(const char *id);
bool inhibited(const char *id);
void watch_sync(void);
void iface_sync(void);
void apn_auto_sync(void);
void auto_connect_sync(void);
json_object *iface_checks;
/* netifd interface -> its "metric" option, from the last read of the network package (the modems' priority) */
/* native AT dials (HANDOFF 171), RAM: device_id -> the network of its last session; device_id -> true when a recovery
 * asked for a new session (the next dial does not reuse the one the modem holds) */
json_object *dial_plmn, *dial_cold;
json_object *dial_last;	/* device_id -> the last AT dial: {t, result, steps, pdp?, reused?, error?} (RAM) */
static json_object *iface_metrics;
/*
 * device_id -> {"model", "manufacturer", "revision"} ModemManager named last. Kept in the
 * state directory (identity.json): a model is no secret, and the device_id is
 * the modem's own serial. While ModemManager does not hold the modem (boot,
 * a reset, a failed probe) the profile is matched from it, so the host fix
 * and the profile's policy apply before ModemManager probes (bench
 * 2026-10-07: the T99 profile matched only after ModemManager, and the late
 * host fix made it probe everything again).
 */
json_object *known_models;
bool rec_awaits_session(const char *id);
bool known_dirty;

static void known_load(void)
{
	char path[PATH_MAX];
	json_object *o;

	snprintf(path, sizeof(path), "%s/identity.json", state_dir);
	o = json_object_from_file(path);
	if (o && json_object_is_type(o, json_type_object)) {
		json_object_put(known_models);
		known_models = o;
	} else {
		json_object_put(o);
	}
}

void known_save(void)
{
	char path[PATH_MAX], tmp[PATH_MAX + 8];

	if (!known_dirty || !known_models)
		return;
	snprintf(path, sizeof(path), "%s/identity.json", state_dir);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	mkdir(state_dir, 0755);
	if (!json_object_to_file_ext(tmp, known_models, JSON_C_TO_STRING_PLAIN) && !rename(tmp, path))
		known_dirty = false;
}
json_object *sim_secret;		/* device_id -> {imsi, iccid}: only for the APN pick */
const char *sim_imsi_of(const char *id)
{
	return sim_secret && id ? jstr(json_object_object_get(sim_secret, id), "imsi") : NULL;
}

/*
 * The SIM's identity (r64) for a modem ModemManager does not hold: QModem's sim_info or the AT port (AT+CIMI for the
 * IMSI, AT+CRSM for the ICCID), once after each attach and again every SIM_EVERY_MS. QModem's answer without an ICCID
 * is followed by the AT port at once. RAM only: never logged, never written to flash (the traffic counters take a hash).
 */
static json_object *sim_ident;		/* device_id -> {generation, at, source, imsi?, iccid?, direct?} */
struct uloop_timeout sim_timer;

json_object *sim_entry(const char *id)
{
	return id && sim_ident ? json_object_object_get(sim_ident, id) : NULL;
}

/* the ICCID of a device: ModemManager's card, else the engine's reading of this very attachment */
static const char *sim_iccid_of(const char *id, json_object *mm)
{
	json_object *card = mm ? json_object_object_get(mm, "sim_card") : NULL, *e = sim_entry(id), *rec;
	const char *c = jstr(card, "iccid");

	if (c && *c && strcmp(c, "--"))
		return c;
	rec = id ? mm_registry_find(&registry, id) : NULL;
	if (!e || !rec || json_object_get_int64(json_object_object_get(e, "generation")) !=
			   json_object_get_int64(json_object_object_get(rec, "generation")))
		return NULL;
	return jstr(e, "iccid");
}

static void caches_retain(void);
const char *iface_proto_unknown(const char *iface, char *buf, size_t size);
bool proto_unknown_say(const char *id, const char *iface);
void sim_store(const char *id, long long gen, const char *source, const char *imsi, const char *iccid, bool direct)
{
	json_object *e = json_object_new_object(), *sec;

	if (!sim_ident)
		sim_ident = json_object_new_object();
	json_object_object_add(e, "generation", json_object_new_int64(gen));
	json_object_object_add(e, "at", json_object_new_int64(now_mono_ms()));
	json_object_object_add(e, "source", json_object_new_string(source));
	if (imsi && *imsi)
		json_object_object_add(e, "imsi", json_object_new_string(imsi));
	if (iccid && *iccid)
		json_object_object_add(e, "iccid", json_object_new_string(iccid));
	if (direct)
		json_object_object_add(e, "direct", json_object_new_boolean(1));
	json_object_object_add(sim_ident, id, e);
	/* the APN pick's copy, as the modems ModemManager holds keep it (the identifiers are never logged) */
	if (!sim_secret)
		sim_secret = json_object_new_object();
	sec = json_object_new_object();
	if (imsi && *imsi)
		json_object_object_add(sec, "imsi", json_object_new_string(imsi));
	if (iccid && *iccid)
		json_object_object_add(sec, "iccid", json_object_new_string(iccid));
	json_object_object_add(sim_secret, id, sec);
}

/* an eSIM profile switch: the reading of the old profile goes, the next tick reads the new one (the owner, 2026-11-16:
 * YESIM enabled on a 9eSIM card, the card said «Билайн в сети T2» for half an hour) */
void daemon_sim_reread(const char *id)
{
	if (!id)
		return;
	if (sim_ident)
		json_object_object_del(sim_ident, id);
	if (sim_secret)
		json_object_object_del(sim_secret, id);
	/* read in a moment, not at the next minute's tick: the card says the new operator as the modem comes back */
	if (sim_timer.cb)
		uloop_timeout_set(&sim_timer, 2000);
}

/* a read that gave nothing (killed, refused, no answer): tried again after 2, 4, 8 ... min, at most SIM_EVERY_MS; a
 * reading of this attachment is kept (audit 2026-10-20: a dead helper was asked every 18 s, a busy port every minute) */
void sim_fail(const char *id, long long gen)
{
	json_object *e = sim_entry(id);

	if (!e || json_object_get_int64(json_object_object_get(e, "generation")) != gen) {
		sim_store(id, gen, "", NULL, NULL, false);
		e = sim_entry(id);
	}
	json_object_object_del(e, "direct");
	json_object_object_add(e, "fails", json_object_new_int(json_object_get_int(json_object_object_get(e, "fails")) + 1));
	json_object_object_add(e, "at", json_object_new_int64(now_mono_ms()));
}

/* how long a reading (or a failure) stands before the next try */
long long sim_wait(json_object *e)
{
	int fails = json_object_get_int(json_object_object_get(e, "fails"));
	long long w = 60000LL << (fails < 5 ? fails : 5);

	return fails && w < SIM_EVERY_MS ? w : SIM_EVERY_MS;
}

/* the histories of the ids the registry no longer has go (audit M06) */
static void sim_retain(json_object *devices)
{
	json_object *gone = json_object_new_array();
	size_t i;

	if (sim_ident) {
		json_object_object_foreach(sim_ident, id, e) {
			(void)e;
			if (!json_object_object_get(devices, id))
				json_object_array_add(gone, json_object_new_string(id));
		}
	}
	for (i = 0; i < json_object_array_length(gone); i++) {
		const char *id = json_object_get_string(json_object_array_get_idx(gone, i));

		json_object_object_del(sim_ident, id);
		json_object_object_del(sim_secret, id);
	}
	json_object_put(gone);
}
json_object *connection_of(const char *id, json_object *srv);
static const char *modem_name(const char *id);
/* the operator's name of a modem, for the other managers (SMS forwarding) */
const char *daemon_modem_name(const char *id) { return modem_name(id); }
static const char *name_follows(const char *id, json_object *rec);
static json_object *sim_label(const char *iccid);
#define MM_AT_SETTLE_MS 1000

void note_stability(const char *id);

long long now_mono_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void read_boot_id(void)
{
	FILE *f = fopen("/proc/sys/kernel/random/boot_id", "r");

	if (f) {
		if (fgets(boot_id, sizeof(boot_id), f))
			boot_id[strcspn(boot_id, "\n")] = '\0';
		fclose(f);
	}
}

/* Atomic write into tmpfs: RAM only, so frequent snapshots cost no flash. */
void history_save(void)
{
	json_object *snap;
	char dir[256], tmp[300];
	const char *slash = strrchr(history_path, '/');
	int fd;

	if (!history_dirty || !*boot_id)
		return;
	history_dirty = false;
	if (slash && (size_t)(slash - history_path) < sizeof(dir)) {
		memcpy(dir, history_path, (size_t)(slash - history_path));
		dir[slash - history_path] = '\0';
		mkdir(dir, 0755);
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp", history_path);
	snap = mm_history_snapshot(&history, boot_id);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd >= 0) {
		const char *text = json_object_to_json_string_ext(snap, JSON_C_TO_STRING_PLAIN);
		bool ok = write(fd, text, strlen(text)) == (ssize_t)strlen(text);

		close(fd);
		if (!ok || rename(tmp, history_path))
			unlink(tmp);
	}
	json_object_put(snap);
}

static bool history_load(void)
{
	json_object *snap = *boot_id ? json_object_from_file(history_path) : NULL;
	bool restored = snap && mm_history_restore(&history, snap, boot_id);

	if (restored)
		ULOG_INFO("event history restored from %s\n", history_path);
	json_object_put(snap);
	return restored;
}

/* How the previous engine ended, beside the history: "crash N" from the fatal signal handler, "stop N" from a
 * clean stop. Nothing there after a restored history means it was killed outright (SIGKILL, the OOM killer); the
 * owner's bench (2026-10-20) had an engine replaced during a USB swap and no word of why. */
static char last_exit_path[300];

static void last_exit_write(const char *what, int sig)
{
	char line[32];
	size_t n = strlen(what);
	int fd;

	if (!*last_exit_path || n > sizeof(line) - 5)
		return;
	if (sig < 0 || sig > 99)
		sig = 0;	/* a signal number or a status; never a stray sign or a third digit */
	memcpy(line, what, n);
	line[n++] = ' ';
	if (sig >= 10)
		line[n++] = (char)('0' + sig / 10 % 10);
	line[n++] = (char)('0' + sig % 10);
	line[n++] = '\n';
	fd = open(last_exit_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd >= 0) {
		if (write(fd, line, n) < 0) {}
		close(fd);
	}
}

static struct uloop_signal term_sig, int_sig;
static int term_signo;

static void on_term(struct uloop_signal *s)
{
	term_signo = s->signo;
	uloop_end();
}

static void fatal_signal(int sig)
{
	last_exit_write("crash", sig);	/* async-signal-safe: open, write, close only */
	signal(sig, SIG_DFL);
	raise(sig);
}

static void last_exit_report(bool restored)
{
	static const int fatal[] = { SIGSEGV, SIGBUS, SIGABRT, SIGFPE, SIGILL };
	const char *slash = strrchr(history_path, '/');
	char what[16] = "";
	int sig = 0;
	size_t i;
	FILE *f;

	if (!slash || (size_t)(slash - history_path) + sizeof("/last-exit") > sizeof(last_exit_path))
		return;
	snprintf(last_exit_path, sizeof(last_exit_path), "%.*s/last-exit", (int)(slash - history_path), history_path);
	/* its directory made now, before any signal can come: a stop's mark was lost while no history was saved yet (the
	 * external audit of fb354160) */
	{
		char dir[sizeof(last_exit_path)];

		snprintf(dir, sizeof(dir), "%.*s", (int)(slash - history_path), history_path);
		if (*dir && mkdir(dir, 0755) && errno != EEXIST)
			ULOG_WARN("%s: %s: the cause of the next exit cannot be kept\n", dir, strerror(errno));
	}
	f = fopen(last_exit_path, "r");
	if (f) {
		if (fscanf(f, "%15s %d", what, &sig) != 2)
			*what = '\0';
		fclose(f);
		unlink(last_exit_path);
	}
	if (!strcmp(what, "crash"))
		ULOG_ERR("the previous engine died by signal %d (%s); procd started this one\n", sig, strsignal(sig));
	else if (!strcmp(what, "stop"))
		ULOG_INFO("the previous engine was stopped (signal %d)\n", sig);
	else if (restored)
		ULOG_WARN("the previous engine ended without a word: killed outright (SIGKILL or the OOM killer)\n");
	for (i = 0; i < sizeof(fatal) / sizeof(fatal[0]); i++)
		signal(fatal[i], fatal_signal);
}

/*
 * ---- the operator's hooks (field request 2026-10-23; mwan3's /etc/mwan3.user, OpenWrt's hotplug.d) ----
 * Every script in /etc/hotplug.d/medvemodem/ runs (OpenWrt's hotplug-call sources each in a subshell) on a
 * modem's arrival and departure, a session up or down, a recovery step, a failover move and a switch of the
 * channel that carries the traffic, with the event in the environment: ACTION=device|session|recovery|
 * failover|switch and the event's fields in capitals (DEVICE_ID, STATE, INTERFACE, DEVICE, WHY...). One run at
 * a time in the events' order, at most 30 s each; 32 waiting at most, the newest dropped beyond.
 */
#ifndef MM_HOOK_DIR
#define MM_HOOK_DIR "/etc/hotplug.d/medvemodem"
#endif
#define HOOK_QUEUE 32
#define HOOK_TIMEOUT_MS 30000
static json_object *hook_queue;
static struct uloop_process hook_proc;
static struct uloop_timeout hook_kill;
static bool hook_running;
static void hook_next(void);

static const char *hook_dir(void)
{
	const char *d = getenv("MEDVEMODEM_HOOK_DIR");

	return d && *d ? d : MM_HOOK_DIR;
}

/* a script there: no fork for nobody */
static bool hooks_present(void)
{
	DIR *d = opendir(hook_dir());
	struct dirent *e;
	bool any = false;

	while (d && !any && (e = readdir(d)))
		any = e->d_name[0] != '.';
	if (d)
		closedir(d);
	return any;
}

static void ophook_exited(struct uloop_process *p, int ret)
{
	(void)p;
	hook_running = false;
	uloop_timeout_cancel(&hook_kill);
	if (ret)
		ULOG_WARN("hooks: the scripts of %s ended with status %d\n", hook_dir(), WIFEXITED(ret) ? WEXITSTATUS(ret) : 128 + WTERMSIG(ret));
	hook_next();
}

static void ophook_timeout(struct uloop_timeout *t)
{
	(void)t;
	if (hook_running && hook_proc.pid > 0) {
		ULOG_WARN("hooks: the scripts of %s ran over %d s, stopped\n", hook_dir(), HOOK_TIMEOUT_MS / 1000);
		kill(-hook_proc.pid, SIGKILL);
	}
}

static void hook_next(void)
{
	const char *hp = getenv("MEDVEMODEM_HOTPLUG");
	json_object *ev;
	pid_t pid;

	if (hook_running || !hook_queue || !json_object_array_length(hook_queue))
		return;
	ev = json_object_get(json_object_array_get_idx(hook_queue, 0));
	json_object_array_del_idx(hook_queue, 0, 1);
	pid = fork();
	if (pid == 0) {
		const char *argv[] = { hp && *hp ? hp : "/sbin/hotplug-call", "medvemodem", NULL };
		int fd = open("/dev/null", O_RDWR);

		setpgid(0, 0);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			if (fd > 2)
				close(fd);
		}
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		/* the event and a path, nothing of the engine's own environment */
		clearenv();
		setenv("PATH", "/usr/sbin:/usr/bin:/sbin:/bin", 1);
		json_object_object_foreach(ev, k, v)
			setenv(k, json_object_get_string(v), 1);
		execv(argv[0], (char *const *)argv);
		_exit(127);
	}
	json_object_put(ev);
	if (pid < 0) {
		ULOG_WARN("hooks: cannot start %s: %s\n", hp && *hp ? hp : "/sbin/hotplug-call", strerror(errno));
		return;
	}
	hook_running = true;
	hook_proc.pid = pid;
	hook_proc.cb = ophook_exited;
	uloop_process_add(&hook_proc);
	hook_kill.cb = ophook_timeout;
	uloop_timeout_set(&hook_kill, HOOK_TIMEOUT_MS);
}

/* an event for the hooks: its plain fields as NAME=value (dev is DEVICE), control characters as spaces */
static void hook_event(const char *action, json_object *o)
{
	json_object *ev;

	if (!hooks_present())
		return;
	if (!hook_queue)
		hook_queue = json_object_new_array();
	if (json_object_array_length(hook_queue) >= HOOK_QUEUE) {
		ULOG_WARN("hooks: %d events wait already, the %s event is dropped\n", HOOK_QUEUE, action);
		return;
	}
	ev = json_object_new_object();
	json_object_object_add(ev, "ACTION", json_object_new_string(action));
	if (o && json_object_is_type(o, json_type_object)) {
		json_object_object_foreach(o, k, v) {
			char name[40], val[256];
			size_t i;

			if (!v || json_object_is_type(v, json_type_object) || json_object_is_type(v, json_type_array) ||
			    !strcmp(k, "action") || strlen(k) >= sizeof(name))
				continue;
			snprintf(name, sizeof(name), "%s", !strcmp(k, "dev") ? "device" : k);
			for (i = 0; name[i]; i++)
				name[i] = isalnum((unsigned char)name[i]) ? (char)toupper((unsigned char)name[i]) : '_';
			snprintf(val, sizeof(val), "%s", json_object_is_type(v, json_type_boolean) ? (json_object_get_boolean(v) ? "1" : "0") :
							json_object_get_string(v));
			for (i = 0; val[i]; i++)
				if ((unsigned char)val[i] < 0x20 || val[i] == 0x7f)
					val[i] = ' ';
			json_object_object_add(ev, name, json_object_new_string(val));
		}
	}
	json_object_array_add(hook_queue, ev);
	hook_next();
}

/* ubus broadcast; nobody listening costs nothing. The modem's, session, recovery, failover and switch events
 * also reach the operator's hooks */
void broadcast(const char *type, json_object *o)
{
	static const char *const hooked[] = { "medvemodem.device", "medvemodem.session", "medvemodem.recovery",
					      "medvemodem.failover", "medvemodem.switch", "medvemodem.ready", NULL };

	for (int i = 0; hooked[i]; i++)
		if (!strcmp(type, hooked[i]))
			hook_event(type + strlen("medvemodem."), o);
	if (!ubus_up)
		return;
	blob_buf_init(&eb, 0);
	if (blobmsg_add_object(&eb, o))
		ubus_send_event(&conn.ctx, type, eb.head);
}

void gone_down_sync(void);

void discovery_pass(const char *why)
{
	json_object *scan;

	modem_class_sync();	/* the operator's «модем / не модем» (mgr_modemclass.c) */
	scan = mm_discover_all();
	json_object *events = mm_registry_apply(&registry, scan, (long long)time(NULL));
	long long mono = now_mono_ms();
	size_t i;

	last_pass = time(NULL);
	for (i = 0; i < json_object_array_length(events); i++) {
		json_object *e = json_object_array_get_idx(events, i), *v = NULL, *d = NULL, *g = NULL, *c = NULL;
		json_object_object_get_ex(e, "event", &v);
		json_object_object_get_ex(e, "device_id", &d);
		json_object_object_get_ex(e, "generation", &g);
		json_object_object_get_ex(e, "cause", &c);
		ULOG_INFO("%s %s generation %lld (%s)%s%s\n", json_object_get_string(v),
			  json_object_get_string(d), (long long)json_object_get_int64(g), why,
			  c ? " cause=" : "", c ? json_object_get_string(c) : "");
		/* why it was found, in the journal too (the owner, 2026-10-28: «писать причину пере-детекта модема»): the
		 * registry's cause, else what started the pass (the engine's start, a USB event, a rescan) */
		mm_history_add(&history, json_object_get_string(d), (long long)last_pass, mono,
			       json_object_get_string(v), c ? json_object_get_string(c) :
			       strcmp(json_object_get_string(v), "removed") ? why : NULL);
		history_dirty = true;
		broadcast("medvemodem.device", e);
		note_stability(json_object_get_string(d));
		gone_down_event(json_object_get_string(d), json_object_get_string(v));
		/* spec 11.6: a new attachment generation ends every lease of the old one */
		if (!strcmp(json_object_get_string(v), "reattached") || !strcmp(json_object_get_string(v), "removed")) {
			json_object *gone = mm_lease_invalidate(&leases, json_object_get_string(d),
								!strcmp(json_object_get_string(v), "removed") ? -1 : json_object_get_int64(g));
			leases_revoked(gone, "generation");
			json_object_put(gone);
		}
	}
	if (json_object_array_length(events)) {
		/* ModemManager needs a while to probe a new modem: look again later */
		mm_followups = 2;
		mm_schedule(3000);
	}
	mm_history_retain(&history, registry.devices);
	signal_retain(registry.devices);	/* audit M06: the same policy for the signal and AT histories */
	downtime_retain(registry.devices);
	traffic_retain(registry.devices);
	mmlog_retain(registry.devices);
	web_retain(registry.devices);
	sim_retain(registry.devices);
	at_hist_retain(registry.devices);
	caches_retain();
	orphans_sync();
	history_save();
	json_object_put(events);
	json_object_put(scan);
	/* the names, settings, interfaces and freezes follow their modems before anything acts on them (Gemini's review of
	 * r15: a foreign modem in a port was driven by the old bindings until the next ModemManager read) */
	identity_sync();
	gone_down_sync();	/* an interface taken down with its modem: up again once its modem is back */
	inhibits_sync();	/* a modem handed to another backend came back */
	hostfix_sync();
	usbconf_sync();		/* the operator's USB configuration (a T77 in QMI) */
	usbtree_sync();		/* «Порты и устройства»: what came and went */
	watch_sync();
	iface_sync();
	auto_connect_sync();	/* a new modem a native backend drives */
}

/* the last modem whose USB device the kernel removed: a USB-level reset left the bus (R25) */
char usb_left[160];
/* the last modem whose drivers the kernel unbound: authorized=0 detaches every interface without the device leaving the
 * bus (Mag's DW5821e, r141: the rebind cleared a NETDEV WATCHDOG hang and the reset was still called failed) */
char usb_unbound[160];

/* A kernel event naming a USB device the registry knows goes into its history. */
static void history_from_uevent(const struct mm_uevent *ev)
{
	const char *kind = mm_uevent_kind(ev), *base, *what;
	char name[64], att[72], detail[128];
	json_object *rec, *idv = NULL;

	/* tty/wdm/netdev churn repeats what the registry records as "reattached
	 * ... ports"; it stays in the debug log and out of the bounded history */
	if (!kind || !strncmp(kind, "node-", 5) || !mm_uevent_usb_name(ev->devpath, name, sizeof(name)))
		return;
	snprintf(att, sizeof(att), "usb:%s", name);
	rec = mm_registry_by_attachment(&registry, att);
	if (!rec || !json_object_object_get_ex(rec, "device_id", &idv))
		return;
	base = strrchr(ev->devpath, '/');
	base = base ? base + 1 : ev->devpath;
	what = ev->interface ? ev->interface : base;
	if (ev->driver)
		snprintf(detail, sizeof(detail), "%s %s", what, ev->driver);
	else
		snprintf(detail, sizeof(detail), "%s", what);
	mm_history_add(&history, json_object_get_string(idv), (long long)time(NULL), now_mono_ms(), kind, detail);
	history_dirty = true;
	if (!strcmp(kind, "usb-remove"))
		snprintf(usb_left, sizeof(usb_left), "%s", json_object_get_string(idv));
	if (!strcmp(kind, "driver-unbind"))
		snprintf(usb_unbound, sizeof(usb_unbound), "%s", json_object_get_string(idv));
	note_stability(json_object_get_string(idv));
}

/* ---- stability transitions, broadcast when evidence changes them ---- */
void note_stability(const char *id)
{
	json_object *st = mm_history_stability(&history, id, now_mono_ms(), &stability_cfg), *v = NULL, *old = NULL, *e;
	const char *now, *before;

	json_object_object_get_ex(st, "state", &v);
	now = json_object_get_string(v);
	before = json_object_object_get_ex(stab_state, id, &old) ? json_object_get_string(old) : "stable";
	if (strcmp(now, before)) {
		e = json_object_new_object();
		json_object_object_add(e, "device_id", json_object_new_string(id));
		json_object_object_add(e, "state", json_object_new_string(now));
		json_object_object_add(e, "previous", json_object_new_string(before));
		json_object_object_get_ex(st, "probable_cause", &v);
		json_object_object_add(e, "probable_cause", json_object_get(v));
		broadcast("medvemodem.stability", e);
		ULOG_INFO("%s stability %s -> %s\n", id, before, now);
		json_object_put(e);
		json_object_object_add(stab_state, id, json_object_new_string(now));
	}
	/* an unstable state decays without new events: look once when the window ends */
	if (strcmp(now, "stable"))
		uloop_timeout_set(&stab_timer, stability_cfg.window_s * 1000 + 1000);
	json_object_put(st);
}

static void stability_recheck(struct uloop_timeout *t)
{
	json_object *ids = json_object_new_array();
	size_t i;

	(void)t;
	{
		json_object_object_foreach(stab_state, id, state) {
			if (strcmp(json_object_get_string(state), "stable"))
				json_object_array_add(ids, json_object_new_string(id));
		}
	}
	for (i = 0; i < json_object_array_length(ids); i++)
		note_stability(json_object_get_string(json_object_array_get_idx(ids, i)));
	json_object_put(ids);
}


static long long ms_since(const struct timespec *t)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (now.tv_sec - t->tv_sec) * 1000LL + (now.tv_nsec - t->tv_nsec) / 1000000;
}

static void settle_fired(struct uloop_timeout *t)
{
	(void)t;
	pending = false;
	discovery_pass("uevent");
}

/* Quiet window after the last hint, but never later than the bound. */
void schedule_pass(bool now)
{
	long long left;

	if (!pending) {
		pending = true;
		clock_gettime(CLOCK_MONOTONIC, &pending_since);
	}
	left = (long long)settle_ms * MM_SETTLE_MAX_FACTOR - ms_since(&pending_since);
	if (now || left <= 0)
		left = 0;
	else if (left > settle_ms)
		left = settle_ms;
	uloop_timeout_set(&settle_timer, (int)left);
}

static void uevent_readable(struct uloop_fd *u, unsigned int events)
{
	char buf[MM_UEVENT_MSG];
	struct mm_uevent ev;
	ssize_t len;

	(void)events;
	for (;;) {
		len = recv(u->fd, buf, sizeof(buf) - 1, MSG_DONTWAIT);
		if (len < 0) {
			if (errno == EINTR)
				continue;
			if (errno == ENOBUFS) {
				/* Hints were lost; sysfs still knows. */
				uevent_overflows++;
				ULOG_WARN("uevent buffer overflow, full rescan\n");
				schedule_pass(true);
				continue;
			}
			return;
		}
		buf[len] = '\0';
		uevents_seen++;
		if (!mm_uevent_parse(buf, (size_t)len + 1, &ev) || !mm_uevent_relevant(&ev))
			continue;
		uevents_relevant++;
		if (ev.action && ev.subsystem && !strcmp(ev.subsystem, "usb") && ev.devtype && !strcmp(ev.devtype, "usb_device")) {
			load.usb_adds += !strcmp(ev.action, "add");
			load.usb_removes += !strcmp(ev.action, "remove");
		}
		history_from_uevent(&ev);
		ulog(LOG_DEBUG, "uevent %s %s %s\n", ev.action, ev.subsystem, ev.devpath);
		schedule_pass(false);
	}
}

static int uevent_open(void)
{
	int fd, size = MM_UEVENT_RCVBUF;

	if (uevent_test_socket) {
		struct sockaddr_un sun = { .sun_family = AF_UNIX };

		fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
		if (fd < 0)
			return -1;
		strncpy(sun.sun_path, uevent_test_socket, sizeof(sun.sun_path) - 1);
		unlink(sun.sun_path);
		if (bind(fd, (struct sockaddr *)&sun, sizeof(sun))) {
			close(fd);
			return -1;
		}
	} else {
		struct sockaddr_nl snl = { .nl_family = AF_NETLINK, .nl_groups = 1 };

		fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK,
			    NETLINK_KOBJECT_UEVENT);
		if (fd < 0)
			return -1;
		/* FORCE needs CAP_NET_ADMIN; the plain size is the fallback. */
		if (setsockopt(fd, SOL_SOCKET, SO_RCVBUFFORCE, &size, sizeof(size)))
			setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof(size));
		if (bind(fd, (struct sockaddr *)&snl, sizeof(snl))) {
			close(fd);
			return -1;
		}
	}
	uevent_fd.fd = fd;
	uevent_fd.cb = uevent_readable;
	uloop_fd_add(&uevent_fd, ULOOP_READ);
	return 0;
}

int reply_json(struct ubus_context *ctx, struct ubus_request_data *req,
		      const char *key, json_object *value)
{
	blob_buf_init(&b, 0);
	if (key)
		blobmsg_add_json_element(&b, key, value);
	else
		blobmsg_add_object(&b, value);
	return ubus_send_reply(ctx, req, b.head);
}

static const char *objstr(json_object *o, const char *key)
{
	json_object *v = NULL;
	return o && json_object_object_get_ex(o, key, &v) && json_object_is_type(v, json_type_string) ?
		json_object_get_string(v) : NULL;
}

static json_object *profile_from_mm_read(json_object *rec, json_object *mm);

json_object *deep_copy_or_null(json_object *src)
{
	json_object *dst = NULL;

	return json_object_deep_copy(src, &dst, NULL) ? NULL : dst;
}

/*
 * Bench 2026-10-19 (r56, strace): medvemodemd at 57 % of a core, 19 000 openat in 10 s — every served() of a modem
 * ModemManager holds read and parsed all the profile files again, and served() runs many times a second (timers,
 * pages, checks). The decision depends only on the identity read here: kept per identity until the profile
 * cache reads the files again (a package upgrade, a file edited in place). NULL answers are kept too.
 */
#define PROFILE_MEMO_MAX 64
static json_object *profile_memo;		/* identity key -> {"d": decision or null} */
static unsigned long profile_memo_gen;		/* audit M04: the profile cache's generation the memo was made at */

json_object *profile_from_mm(json_object *rec, json_object *mm)
{
	json_object *ifaces = json_object_object_get(rec, "interfaces"), *hit, *d;
	const char *parts[] = { objstr(rec, "vidpid"), objstr(rec, "manufacturer"), objstr(rec, "product"),
				objstr(mm, "manufacturer"), objstr(mm, "model"), objstr(mm, "revision"),
				ifaces ? json_object_to_json_string_ext(ifaces, JSON_C_TO_STRING_PLAIN) : NULL };
	char key[2048];
	size_t n = 0, i;
	unsigned long gen;

	for (i = 0; i < sizeof(parts) / sizeof(parts[0]) && n < sizeof(key); i++)
		n += snprintf(key + n, sizeof(key) - n, "%s\x1f", parts[i] ? parts[i] : "");
	if (n >= sizeof(key))
		return profile_from_mm_read(rec, mm);	/* an identity too long to key: read, as before */
	/* one generation with the profile cache (audit M04): a file edited in place leaves the directory's time as it
	 * was, the cache sees it at its once-a-minute look and so does the memo */
	if ((gen = mm_profile_generation(PROFILE_GENERIC_DIR)) != profile_memo_gen) {
		json_object_put(profile_memo);
		profile_memo = NULL;
		profile_memo_gen = gen;
	}
	if (!profile_memo || json_object_object_length(profile_memo) >= PROFILE_MEMO_MAX) {
		json_object_put(profile_memo);
		profile_memo = json_object_new_object();
	}
	if ((hit = json_object_object_get(profile_memo, key))) {
		d = json_object_object_get(hit, "d");
		return d ? deep_copy_or_null(d) : NULL;
	}
	d = profile_from_mm_read(rec, mm);
	hit = json_object_new_object();
	json_object_object_add(hit, "d", d ? deep_copy_or_null(d) : NULL);
	json_object_object_add(profile_memo, key, hit);
	return d;
}

static json_object *profile_from_mm_read(json_object *rec, json_object *mm)
{
	const char *vidpid = objstr(rec, "vidpid"), *usb_mfr = objstr(rec, "manufacturer");
	const char *usb_prod = objstr(rec, "product"), *mm_mfr = objstr(mm, "manufacturer");
	const char *mm_model = objstr(mm, "model"), *mm_revision = objstr(mm, "revision");
	json_object *ifaces = json_object_object_get(rec, "interfaces");
	struct mm_profile_match match;
	char vid[5] = "", pid[5] = "";

	if (!vidpid || strlen(vidpid) != 9 || vidpid[4] != ':')
		return NULL;
	memcpy(vid, vidpid, 4);
	memcpy(pid, vidpid + 5, 4);
	if (mm_profile_resolve_usb_enriched(PROFILE_GENERIC_DIR, vid, pid, usb_mfr, usb_prod,
					   mm_mfr, mm_model, mm_revision, ifaces, &match) < 0)
		return NULL;
	{
		/* the decision as profile.c builds it from the match (mm_profile_decision) */
		json_object *decision = mm_profile_decision(&match);

		json_object_object_add(decision, "identity_source", json_object_new_string("usb+modemmanager"));
		mm_profile_match_clear(&match);
		return decision;
	}
}

json_object *session_from_mm(json_object *mm)
{
	const char *state = objstr(mm, "state"), *primary = objstr(mm, "primary_port");
	json_object *types = json_object_object_get(mm, "port_types"), *bearer = json_object_object_get(mm, "bearer");
	json_object *s, *net = NULL;
	const char *iface = bearer ? objstr(bearer, "interface") : NULL, *proto = NULL, *normalized;

	if (!state)
		return NULL;
	if (types && json_object_is_type(types, json_type_object)) {
		json_object_object_foreach(types, port, type) {
			const char *t = json_object_get_string(type);
			if (!iface && t && !strcmp(t, "net"))
				iface = port;
		}
		if (primary) {
			json_object *t = json_object_object_get(types, primary);
			const char *p = t ? json_object_get_string(t) : NULL;
			if (p && (!strcmp(p, "qmi") || !strcmp(p, "mbim")))
				proto = p;
		}
	}
	if (!strcmp(state, "connected"))
		normalized = "connected";
	else if (!strcmp(state, "connecting") || !strcmp(state, "registering") || !strcmp(state, "searching"))
		normalized = "connecting";
	else if (!strcmp(state, "failed"))
		normalized = "failed";
	else
		normalized = "idle";

	s = json_object_new_object();
	json_object_object_add(s, "state", json_object_new_string(normalized));
	if (iface)
		json_object_object_add(s, "interface", json_object_new_string(iface));
	if (proto)
		json_object_object_add(s, "proto", json_object_new_string(proto));
	json_object_object_add(s, "source", json_object_new_string("modemmanager"));
	if (bearer) {
		json_object *v4 = json_object_object_get(bearer, "ipv4");
		json_object *v6 = json_object_object_get(bearer, "ipv6");
		json_object *stats = json_object_object_get(bearer, "stats");
		json_object *dns = json_object_new_array();
		net = json_object_new_object();
		if (objstr(v4, "address"))
			json_object_object_add(net, "ipv4", json_object_new_string(objstr(v4, "address")));
		if (objstr(v6, "address"))
			json_object_object_add(net, "ipv6", json_object_new_string(objstr(v6, "address")));
		if (objstr(v4, "gateway"))
			json_object_object_add(net, "gateway4", json_object_new_string(objstr(v4, "gateway")));
		if (objstr(v6, "gateway"))
			json_object_object_add(net, "gateway6", json_object_new_string(objstr(v6, "gateway")));
		for (int family = 0; family < 2; family++) {
			json_object *ip = family ? v6 : v4, *servers = ip ? json_object_object_get(ip, "dns") : NULL;
			for (size_t i = 0; servers && json_object_is_type(servers, json_type_array) && i < json_object_array_length(servers); i++) {
				const char *server = json_object_get_string(json_object_array_get_idx(servers, i));
				bool seen = false;
				for (size_t j = 0; j < json_object_array_length(dns); j++)
					seen = seen || !strcmp(server, json_object_get_string(json_object_array_get_idx(dns, j)));
				if (server && *server && !seen)
					json_object_array_add(dns, json_object_new_string(server));
			}
		}
		json_object_object_add(net, "dns", dns);
		if (stats) {
			json_object *duration = json_object_object_get(stats, "duration");
			json_object *rx = json_object_object_get(stats, "rx_bytes");
			json_object *tx = json_object_object_get(stats, "tx_bytes");
			if (duration)
				json_object_object_add(net, "uptime", json_object_get(duration));
			if (rx)
				json_object_object_add(net, "rx_bytes", json_object_get(rx));
			if (tx)
				json_object_object_add(net, "tx_bytes", json_object_get(tx));
		}
		json_object_object_add(net, "bearer", json_object_get(json_object_object_get(bearer, "object")));
		json_object_object_add(s, "netifd", net);
	}
	return s;
}

/* A record as served: registry fields plus stability, as a new object. */
/*
 * The hub port a USB modem hangs on, as the kernel's port device
 * ("1-1.4" -> SYS_USB/1-1/1-1:1.0/1-1-port4, "1-1" -> SYS_USB/usb1/1-0:1.0/usb1-port1).
 * Its "disable" file switches the port off and on: on hubs with per-port
 * power switching that cuts VBUS (recovery study R9). False when there is none.
 */
bool usb_port_dir(const char *usb, char *out, size_t size)
{
	const char *dot = strrchr(usb, '.'), *dash = strchr(usb, '-');
	char file[PATH_MAX + 16];

	if (dot)
		snprintf(out, size, "%s/%.*s/%.*s:1.0/%.*s-port%s", SYS_USB, (int)(dot - usb), usb, (int)(dot - usb), usb,
			 (int)(dot - usb), usb, dot + 1);
	else if (dash)
		snprintf(out, size, "%s/usb%.*s/%.*s-0:1.0/usb%.*s-port%s", SYS_USB, (int)(dash - usb), usb, (int)(dash - usb),
			 usb, (int)(dash - usb), usb, dash + 1);
	else
		return false;
	snprintf(file, sizeof(file), "%s/disable", out);
	return access(file, W_OK) == 0;
}

/*
 * What the engine repaired by itself lately (the owner, 2026-10-16: «можно на главной странице об этом
 * сообщать»): the newest self-repair of the last hour from the journal — {kind, at, detail} — for the card.
 */
static json_object *autofix_of(const char *id)
{
	static const char *const kinds[] = { "interface-retry", "sms-draft-dropped", "sms-stuck-dropped", "iface-repair", "ifup",
					     "mm-kick", "recovery-end", "recovery-no-internet", NULL };
	json_object *ev = mm_history_events(&history, id, 60), *out = NULL;
	long long now = (long long)time(NULL);
	size_t i;
	int k, count = 0;

	for (i = 0; ev && i < json_object_array_length(ev); i++) {
		json_object *e = json_object_array_get_idx(ev, i);
		const char *kind = jstr(e, "kind"), *detail = jstr(e, "detail");
		long long t = json_object_get_int64(json_object_object_get(e, "t"));

		if (!kind || now - t > 3600)
			continue;
		for (k = 0; kinds[k] && strcmp(kinds[k], kind); k++)
			;
		/* a recovery only when it ended well (the failed ones are the card's problem line) */
		if (!kinds[k] || (!strcmp(kind, "recovery-end") && (!detail || !strstr(detail, "succeeded"))))
			continue;
		count++;
		if (out)
			continue;
		out = json_object_new_object();
		json_object_object_add(out, "kind", json_object_new_string(kind));
		json_object_object_add(out, "at", json_object_new_int64(t));
		if (detail)
			json_object_object_add(out, "detail", json_object_new_string(detail));
	}
	json_object_put(ev);
	if (out)
		json_object_object_add(out, "count", json_object_new_int(count));	/* the base level shows «! N» */
	return out;
}

/*
 * ModemManager's FCC unlock hook for a USB ID (HANDOFF 176): <MM_FCC_UNLOCK_DIR>/<vid:pid>. Ours is a link to
 * MM_FCC_UNLOCK_HOOK the operator made with the button; anything else there (ModemManager's own hook, the user's) is
 * left alone. false for an ID that is not vvvv:pppp hex.
 */
bool fcc_path(const char *vidpid, char key[16], char path[PATH_MAX])
{
	size_t i;

	if (!vidpid || strlen(vidpid) != 9 || vidpid[4] != ':')
		return false;
	for (i = 0; i < 9; i++) {
		char c = vidpid[i];

		if (i != 4 && !isxdigit((unsigned char)c))
			return false;
		key[i] = (char)tolower((unsigned char)c);
	}
	key[9] = '\0';
	snprintf(path, PATH_MAX, "%s/%s", MM_FCC_UNLOCK_DIR, key);
	return true;
}

/* 1 our link, 0 nothing there, -1 another hook */
int fcc_hook_state(const char *path)
{
	char target[PATH_MAX];
	struct stat st;
	ssize_t n;

	if (lstat(path, &st))
		return 0;
	if (!S_ISLNK(st.st_mode) || (n = readlink(path, target, sizeof(target) - 1)) < 0)
		return -1;
	target[n] = '\0';
	return strcmp(target, MM_FCC_UNLOCK_HOOK) ? -1 : 1;
}

/* {"method", "hook", "enabled", "foreign", "installed"} for a modem whose profile names an FCC unlock */
json_object *fcc_served(const char *method, const char *vidpid)
{
	json_object *o = json_object_new_object();
	char key[16], path[PATH_MAX];
	int st = fcc_path(vidpid, key, path) ? fcc_hook_state(path) : 0;

	json_object_object_add(o, "method", json_object_new_string(method));
	json_object_object_add(o, "enabled", json_object_new_boolean(st == 1));
	if (st < 0)
		json_object_object_add(o, "foreign", json_object_new_boolean(true));
	json_object_object_add(o, "installed", json_object_new_boolean(access(MM_FCC_UNLOCK_HOOK, X_OK) == 0));
	return o;
}

/*
 * What only the operator can fix on this modem now (HANDOFF 176): the dashboard's «Нужно ваше действие» and the modem
 * page's alert lead to the card for it. Kinds, in the order shown: drivers, modemmanager (missing packages),
 * modeswitch-rule, modeswitch-pending, sim-pin, sim-puk, fcc-unlock (a model with an FCC lock, the hook off, the
 * radio off by ModemManager's power state). Nothing here runs by itself. NULL when there is nothing.
 */
static json_object *actions_of(json_object *o)
{
	json_object *a = json_object_new_array(), *mm = json_object_object_get(o, "modemmanager");
	json_object *prof = json_object_object_get(o, "profile"), *fcc = json_object_object_get(o, "fcc_unlock");
	const char *cfg = jstr(json_object_object_get(o, "configuration"), "state"), *det = jstr(o, "detection_status");
	const char *unlock = jstr(mm, "unlock_required"), *power = jstr(mm, "power_state"), *prefer = jstr(prof, "prefer_owner");

#define ACT(k) json_object_array_add(a, json_object_new_string(k))
	if (!json_object_get_boolean(json_object_object_get(o, "present"))) {
		json_object_put(a);
		return NULL;
	}
	if (json_object_is_type(json_object_object_get(o, "drivers_missing"), json_type_array) &&
	    json_object_array_length(json_object_object_get(o, "drivers_missing")))
		ACT("drivers");
	if (!mm_installed() && strcmp(mm_backend, "disabled") && (!prefer || !strcmp(prefer, "modemmanager")))
		ACT("modemmanager");
	if (cfg && !strcmp(cfg, "modeswitch-rule"))
		ACT("modeswitch-rule");
	if (det && !strcmp(det, "modeswitch-pending"))
		ACT("modeswitch-pending");
	if (unlock && !strcmp(unlock, "sim-pin"))
		ACT("sim-pin");
	else if (unlock && !strcmp(unlock, "sim-puk"))
		ACT("sim-puk");
	if (foreign_holds(jstr(o, "device_id")))
		ACT("foreign-interface");
	if (fcc && !json_object_get_boolean(json_object_object_get(fcc, "enabled")) &&
	    !json_object_get_boolean(json_object_object_get(fcc, "foreign")) && power &&
	    (!strcmp(power, "low") || !strcmp(power, "off")))
		ACT("fcc-unlock");
#undef ACT
	if (!json_object_array_length(a)) {
		json_object_put(a);
		return NULL;
	}
	return a;
}

/*
 * The identity ModemManager named for this device_id, if it was named for the modem now there: the same VID:PID.
 * A record from before r39 names none and stands only for a serial-keyed id (the serial is the modem's own); a port-
 * or path-keyed one is dropped, the next modem in the port being another one as often as not.
 */
static json_object *known_here(json_object *rec, const char *id)
{
	json_object *k = known_models && id ? json_object_object_get(known_models, id) : NULL;
	const char *vp = jstr(rec, "vidpid"), *was = jstr(k, "vidpid");

	if (!k)
		return NULL;
	if (was)
		return vp && !strcmp(vp, was) ? k : NULL;
	return !strncmp(id, "usb-serial:", 11) ? k : NULL;
}
json_object *daemon_known_model(json_object *rec, const char *id) { return known_here(rec, id); }

json_object *served(json_object *rec)
{
	json_object *o = json_object_new_object(), *idv = NULL;

	json_object_object_foreach(rec, key, val)
		json_object_object_add(o, key, json_object_get(val));
	if (json_object_object_get_ex(rec, "device_id", &idv)) {
		json_object *mm = NULL, *conf = NULL, *st = NULL, *finding;

		json_object_object_add(o, "stability", mm_history_stability(&history, json_object_get_string(idv),
									     now_mono_ms(), &stability_cfg));
		if (!(mm_devices && json_object_object_get_ex(mm_devices, json_object_get_string(idv), &mm)) &&
		    known_here(rec, json_object_get_string(idv))) {
			/* ModemManager does not hold it now: the profile from the identity it named before */
			json_object *enriched = profile_from_mm(rec, known_here(rec, json_object_get_string(idv)));

			if (enriched) {
				json_object_object_add(enriched, "identity_source", json_object_new_string("usb+remembered"));
				json_object_object_add(o, "profile", enriched);
			}
			mm = NULL;
		}
		if (mm_devices && json_object_object_get_ex(mm_devices, json_object_get_string(idv), &mm)) {
			json_object *enriched = profile_from_mm(rec, mm);
			json_object *cc = cells_cache && !cell_info_on ? json_object_object_get(cells_cache, json_object_get_string(idv)) : NULL;

			if (cc && json_object_get_int64(json_object_object_get(cc, "generation")) ==
				  json_object_get_int64(json_object_object_get(rec, "generation")) &&
			    now_mono_ms() - json_object_get_int64(json_object_object_get(cc, "at")) <= CELLS_SHOWN_MS) {
				/* the cells over AT in ModemManager's place (r34): the page shows them as it showed MM's */
				json_object *copy = NULL;

				json_object_deep_copy(mm, &copy, NULL);
				json_object_object_add(copy, "cells", json_object_get(json_object_object_get(cc, "cells")));
				json_object_object_add(copy, "cells_source", json_object_new_string("at"));
				json_object_object_add(o, "modemmanager", copy);
			} else {
				json_object_object_add(o, "modemmanager", json_object_get(mm));
			}
			if (enriched)
				json_object_object_add(o, "profile", enriched);
			/* a lock or radio-off finding replaces "unknown", never a structural one */
			finding = mm_mmgr_health(mm);
			if (finding && json_object_object_get_ex(rec, "configuration", &conf) &&
			    json_object_object_get_ex(conf, "state", &st) && !strcmp(json_object_get_string(st), "unknown"))
				json_object_object_add(o, "configuration", finding);
			else
				json_object_put(finding);
		}
		profile_override_served(o, rec);	/* mgr_profile.c: the operator's profile, if one fits */
		/* the FCC unlock the operator may turn on: whether ModemManager has our hook for this ID (HANDOFF 176) */
		if (jstr(json_object_object_get(o, "profile"), "fcc_unlock"))
			json_object_object_add(o, "fcc_unlock", fcc_served(jstr(json_object_object_get(o, "profile"), "fcc_unlock"),
									   jstr(rec, "vidpid")));
		{
			json_object *probed = probes ? json_object_object_get(probes, json_object_get_string(idv)) : NULL;
			json_object *input = rec, *roles, *held, *own = NULL;
			const char *op_at = jstr(decision_of(json_object_get_string(idv)), "at_interface");
			bool fresh = probed && json_object_get_int64(json_object_object_get(probed, "generation")) ==
						json_object_get_int64(json_object_object_get(rec, "generation"));

			/* probe verdicts of this attachment generation, and the operator's AT interface (UCI
			 * device option at_interface), are evidence for the roles; so is the profile ModemManager's
			 * identity picked (the T99's at_interfaces were lost when the roles read the bare record) */
			if (fresh || (op_at && *op_at) || json_object_object_get(o, "profile") != json_object_object_get(rec, "profile")) {
				input = json_object_new_object();
				json_object_object_foreach(rec, k2, v2)
					json_object_object_add(input, k2, json_object_get(v2));
				json_object_object_add(input, "profile", json_object_get(json_object_object_get(o, "profile")));
				if (fresh)
					json_object_object_add(input, "probes", json_object_get(json_object_object_get(probed, "results")));
				if (op_at && *op_at)
					json_object_object_add(input, "operator_at", json_object_new_string(op_at));
			}
			roles = mm_roles_resolve(input, mm, mm_backend);
			held = mm_lease_list(&leases, json_object_get_string(idv));
			if (input != rec)
				json_object_put(input);
			size_t i;

			for (i = 0; i < json_object_array_length(held); i++) {
				json_object *l = json_object_array_get_idx(held, i), *port = NULL, *c, *info;

				json_object_object_get_ex(l, "port", &port);
				c = mm_roles_candidate(roles, json_object_get_string(port));
				if (!c)
					continue;
				info = json_object_new_object();
				json_object_object_foreach(l, key, val)
					if (!strcmp(key, "lease_id") || !strcmp(key, "holder") || !strcmp(key, "purpose") || !strcmp(key, "mode"))
						json_object_object_add(info, key, json_object_get(val));
				json_object_object_add(c, "lease", info);
			}
			json_object_put(held);
			/* another program has the port open: shown, and the engine does not talk over it */
			{
				json_object *cands = json_object_object_get(roles, "candidates");

				for (i = 0; tty_holders && cands && i < json_object_array_length(cands); i++) {
					json_object *c = json_object_array_get_idx(cands, i);
					const char *node = jstr(c, "node"), *b = node ? strrchr(node, '/') : NULL;

					if (node && jstr(tty_holders, b ? b + 1 : node))
						json_object_object_add(c, "held_by", json_object_new_string(jstr(tty_holders, b ? b + 1 : node)));
				}
			}
			/* the owner below replaces discovery's "unresolved" placeholder */
			if (json_object_object_get_ex(roles, "owner", &own)) {
				json_object *led = mm_cfgtxn_ledger(&cfg, json_object_get_string(idv)), *ctl = NULL;
				const char *proto = mm_netcfg_ledger_proto(led), *qsec = qmodem_section_of(rec);
				const char *backend = ledger_backend(json_object_get_string(idv));
				bool native = proto && (!strcmp(proto, "qmi") || !strcmp(proto, "mbim") || !strcmp(proto, "medvemodem"));
				/* the engine dials it itself: a QModem section is what QModem's own scan made again after the
				 * hand-back, not QModem's modem (bench 2026-10-21: the FM350 on «MedveModem» had no SMS and AT tabs,
				 * every path refused as QModem's) */
				bool ours = native && backend && !strcmp(backend, "native");

				own = json_object_get(own);
				json_object_object_get_ex(own, "control", &ctl);
				if (qsec && !ours) {
					/* A real QModem modem-device section is the evidence of ownership. */
					bool mm_too = !strcmp(json_object_get_string(ctl), "modemmanager");
					json_object *q = json_object_new_object(), *qs = json_object_get(qmodem_section_obj(qsec));

					json_object_put(own);
					own = json_object_new_object();
					json_object_object_add(own, "control", json_object_new_string("qmodem"));
					json_object_object_add(own, "session", json_object_new_string("qmodem"));
					json_object_object_add(own, "at", json_object_new_string("qmodem"));
					if (mm_too)
						json_object_object_add(own, "conflict", json_object_new_string(
							"ModemManager still holds a modem handed to QModem"));
					json_object_object_add(q, "section", json_object_new_string(qsec));
					json_object_object_add(q, "state", json_object_get(json_object_object_get(qs, "state")));
					json_object_object_add(q, "at_port", json_object_get(json_object_object_get(qs, "at_port")));
					json_object_object_add(q, "network", json_object_get(json_object_object_get(qs, "network")));
					json_object_object_add(q, "managed_by_engine", json_object_new_boolean(backend && !strcmp(backend, "qmodem")));
					if (qmodem_foreign_port(rec, qsec)) {
						json_object_object_add(q, "foreign_at_port", json_object_new_boolean(1));
						json_object_object_add(own, "conflict", json_object_new_string(
							"QModem's section names an AT port that is not this modem's (another modem's port)"));
					}
					json_object_object_add(o, "qmodem", q);
				} else if (backend && !strcmp(backend, "qmodem")) {
					/* A selected backend is not an owner until QModem's scanner creates its section. */
					bool pending = job_qmodem_for(json_object_get_string(idv));
					json_object *q = json_object_new_object();

					json_object_put(own);
					own = json_object_new_object();
					json_object_object_add(own, "control", json_object_new_string("unresolved"));
					json_object_object_add(own, "session", json_object_new_string("unresolved"));
					json_object_object_add(own, "at", json_object_new_string("qmodem"));
					json_object_object_add(q, "section", NULL);
					json_object_object_add(q, "state", json_object_new_string(pending ? "adopting" : "not-adopted"));
					json_object_object_add(q, "managed_by_engine", json_object_new_boolean(true));
					json_object_object_add(q, "adoption_pending", json_object_new_boolean(pending));
					json_object_object_add(q, "adoption_failed", json_object_new_boolean(!pending));
					json_object_object_add(o, "qmodem", q);
				} else if (native && !strcmp(json_object_get_string(ctl), "unresolved")) {
					/* spec 13: the native owner is the configuration we wrote */
					json_object_put(own);
					own = json_object_new_object();
					json_object_object_add(own, "control", json_object_new_string(!strcmp(proto, "qmi") ? "netifd-qmi" :
										       !strcmp(proto, "mbim") ? "netifd-mbim" : "medvemodem-at"));
					json_object_object_add(own, "session", json_object_new_string("netifd"));
					json_object_object_add(own, "at", json_object_get(json_object_object_get(json_object_object_get(roles, "owner"), "at")));
				} else if (native && !strcmp(json_object_get_string(ctl), "modemmanager")) {
					/* spec 12.2: ModemManager came up beside a native session */
					json_object_object_add(own, "conflict", json_object_new_string(
						"ModemManager took a modem configured for native netifd; two owners of one control port"));
				}
				if (ours && qsec) {
					json_object *qs = qmodem_section_obj(qsec);
					const char *dial = jstr(qs, "enable_dial");
					char note[200];

					snprintf(note, sizeof(note), "QModem has a section for this modem again (%s)%s", qsec,
						 dial && !strcmp(dial, "0") ? "" : "; its dial may run beside the engine's");
					json_object_object_add(own, "conflict", json_object_new_string(note));
				}
				json_object_object_add(o, "owner", own);
				if (backend)
					json_object_object_add(o, "backend", json_object_new_string(backend));
				if (inhibited(json_object_get_string(idv)))
					json_object_object_add(o, "modemmanager_inhibited", json_object_new_boolean(true));
				json_object_put(led);
			}
			if (sessions && json_object_object_get(sessions, json_object_get_string(idv))) {
				json_object *sess = json_object_object_get(sessions, json_object_get_string(idv)), *copy;
				json_object *led = mm_cfgtxn_ledger(&cfg, json_object_get_string(idv));

				/* managed: the engine's configuration still owns the session's interface */
				copy = json_object_new_object();
				json_object_object_foreach(sess, sk, sv) {
					if (!strcmp(sk, "netifd") && json_object_is_type(sv, json_type_object) &&
					    json_object_object_get(sess, "up_at")) {
						/* the uptime now, from the moment the interface came up */
						json_object *n = json_object_new_object();
						long long up = (long long)time(NULL) - json_object_get_int64(json_object_object_get(sess, "up_at"));
						json_object_object_foreach(sv, nk, nv)
							json_object_object_add(n, nk, json_object_get(nv));
						json_object_object_add(n, "uptime", json_object_new_int64(up > 0 ? up : 0));
						json_object_object_add(copy, sk, n);
					} else if (strcmp(sk, "up_at")) {
						json_object_object_add(copy, sk, json_object_get(sv));
					}
				}
				json_object_object_add(copy, "managed", json_object_new_boolean(
					jstr(led, "interface") && jstr(sess, "interface") && !strcmp(jstr(led, "interface"), jstr(sess, "interface"))));
				{
					/* netifd's handler for the session's protocol (dhcp and static are built in) */
					const char *pr = jstr(sess, "proto");
					char path[300];

					if (pr && *pr && strcmp(pr, "dhcp") && strcmp(pr, "static") && !strchr(pr, '/')) {
						snprintf(path, sizeof(path), "%s/%s.sh", proto_dir, pr);
						if (access(path, F_OK))
							json_object_object_add(copy, "proto_missing", json_object_new_string(pr));
					}
				}
				{
					/* another interface of the modem's port up or connecting: it holds the one connection */
					char twin[64];

					if (jstr(sess, "interface") && iface_twin_up(jstr(sess, "interface"), twin, sizeof(twin)))
						json_object_object_add(copy, "twin", json_object_new_string(twin));
				}
				json_object_put(led);
				json_object_object_add(o, "session", copy);
			}
			else if (mm) {
				json_object *mms = session_from_mm(mm);
				if (mms)
					json_object_object_add(o, "session", mms);
			}
			json_object_object_add(o, "port_roles", roles);
		}
		if (hostfixes && json_object_object_get(hostfixes, json_object_get_string(idv)))
			json_object_object_add(o, "host_fix", json_object_get(json_object_object_get(hostfixes, json_object_get_string(idv))));
		{
			/* interfaces waiting for a kernel driver the router lacks: the page names the package */
			json_object *miss = mm_hostfix_missing_drivers(rec, kernel_has_driver);

			if (json_object_array_length(miss))
				json_object_object_add(o, "drivers_missing", miss);
			else
				json_object_put(miss);
		}
		if (mm_hold_due(json_object_get_string(idv), rec))
			json_object_object_add(o, "mm_expected", json_object_new_boolean(1));
		mm_kicks_mark(o, mm_absent, json_object_get_string(idv));
		{
			/* ModemManager found the control port of this attachment answering neither QMI nor MBIM (mmlog's
			 * «control-silent»): the module is hung, a power cycle is the cure, not a report of its ports */
			json_object *h = mmlog_of(json_object_get_string(idv));
			long long since = json_object_get_int64(json_object_object_get(rec, "last_change"));

			for (size_t k = 0; h && k < json_object_array_length(h); k++) {
				json_object *x = json_object_array_get_idx(h, k);

				/* only while ModemManager holds no object for the modem and should hold it (the audit of r49: a
				 * second control port it refuses, or one it took after a report, is no hang) */
				if (!strcmp(jstr(x, "kind") ? jstr(x, "kind") : "", "control-silent") &&
				    json_object_get_int64(json_object_object_get(x, "at")) >= since &&
				    !(mm_devices && json_object_object_get(mm_devices, json_object_get_string(idv))) &&
				    mm_should_hold(json_object_get_string(idv), rec))
					json_object_object_add(o, "mm_control_silent", json_object_new_string(jstr(x, "port") ? jstr(x, "port") : ""));
			}
			json_object_put(h);
		}
		if (frozen(json_object_get_string(idv)))
			json_object_object_add(o, "frozen", json_object_get(json_object_object_get(frozen_map, json_object_get_string(idv))));
		/* ModemManager let go of it for its eSIM: the card says the eSIM work, not a lost connection (the owner, 2026-12-15) */
		if (esim_hold_on(json_object_get_string(idv)))
			json_object_object_add(o, "esim_work", json_object_new_boolean(1));
		{
			json_object *e = mm_absent ? json_object_object_get(mm_absent, json_object_get_string(idv)) : NULL;

			if (e && json_object_get_boolean(json_object_object_get(e, "probing")))
				json_object_object_add(o, "mm_probing", json_object_new_boolean(1));
		}
		json_object_object_add(o, "health", watch_view_of(json_object_get_string(idv)));
		{
			const char *att = jstr(rec, "attachment_id");
			char port[PATH_MAX];
			json_object *prof = json_object_object_get(o, "profile"), *copy = NULL;

			/* a switchable hub port makes the power level possible by the button (R9) */
			if (att && !strncmp(att, "usb:", 4) && usb_port_dir(att + 4, port, sizeof(port))) {
				if (!prof)
					copy = json_object_new_object();
				else if (json_object_deep_copy(prof, &copy, NULL))
					copy = NULL;
				if (copy) {
					json_object_object_add(copy, "port_power", json_object_new_boolean(1));
					json_object_object_add(o, "profile", copy);
				}
			}
		}
		if (iface_checks && json_object_object_get(iface_checks, json_object_get_string(idv)))
			json_object_object_add(o, "netif", json_object_get(json_object_object_get(iface_checks, json_object_get_string(idv))));
		if (modem_name(json_object_get_string(idv)))
			json_object_object_add(o, "name", json_object_new_string(modem_name(json_object_get_string(idv))));
		json_object_object_add(o, "name_follows", json_object_new_string(name_follows(json_object_get_string(idv), rec)));
		{
			const char *ic = sim_iccid_of(json_object_get_string(idv), json_object_object_get(o, "modemmanager"));
			json_object *lab = sim_label(ic);
			char lk[MM_IMEI_KEY_SIZE];

			if (lab)
				json_object_object_add(o, "sim_label", lab);
			/* the key a page or the bot saves the label under: the ICCID itself is never written (r12) */
			if (sim_label_key_of(ic, lk))
				json_object_object_add(o, "sim_label_key", json_object_new_string(lk));
			/* the SIM as the engine read it, for a modem ModemManager does not hold (LuCI: «SIM-карта») */
			{
				json_object *e = sim_entry(json_object_get_string(idv)), *s;

				if (e && json_object_get_int64(json_object_object_get(e, "generation")) == json_object_get_int64(json_object_object_get(rec, "generation")) &&
				    (jstr(e, "imsi") || jstr(e, "iccid"))) {
					s = json_object_new_object();
					json_object_object_add(s, "source", json_object_new_string(jstr(e, "source") ? jstr(e, "source") : ""));
					if (jstr(e, "imsi"))
						json_object_object_add(s, "imsi", json_object_new_string(jstr(e, "imsi")));
					if (jstr(e, "iccid"))
						json_object_object_add(s, "iccid", json_object_new_string(jstr(e, "iccid")));
					json_object_object_add(o, "sim", s);
				}
			}
		}
		/* the SIM's own operator (MCC+MNC), apart from the network it is on: Yota's SIM registers on MegaFon's network
		 * and the modem names the network (the owner, 2026-11-05). ModemManager's SIM card, else the IMSI the engine
		 * read (only its first digits leave), else a router-mode stick's own web */
		{
			json_object *mmo = json_object_object_get(o, "modemmanager"), *sec, *so;
			const char *code = jstr(json_object_object_get(mmo, "sim_card"), "operator_code"), *src = "sim";
			char buf[8];

			if (!code || strlen(code) < 5 || strlen(code) > 6 || strspn(code, "0123456789") != strlen(code)) {
				/* ModemManager's own copy, or the engine's reading of this very attachment (a SIM changes on a replug) */
				sec = mmo ? (sim_secret ? json_object_object_get(sim_secret, json_object_get_string(idv)) : NULL) :
				      sim_entry(json_object_get_string(idv));
				if (!mmo && sec && json_object_get_int64(json_object_object_get(sec, "generation")) !=
						   json_object_get_int64(json_object_object_get(rec, "generation")))
					sec = NULL;
				code = jstr(sec, "imsi") && simid_plmn_of_imsi(jstr(sec, "imsi"), buf, sizeof(buf)) ? buf : NULL;
				src = "imsi";
			}
			if (!code && (code = web_sim_plmn(rec)))
				src = "web";
			if (code && strlen(code) >= 5 && strlen(code) <= 6 && strspn(code, "0123456789") == strlen(code)) {
				so = json_object_new_object();
				json_object_object_add(so, "code", json_object_new_string(code));
				json_object_object_add(so, "source", json_object_new_string(src));
				json_object_object_add(o, "sim_operator", so);
			}
		}
		json_object_object_add(o, "uplink", uplink_view_of(json_object_get_string(idv), json_object_object_get(o, "session")));
		if (uplinks_all_failing())
			json_object_object_add(o, "uplinks_all_failing", json_object_new_boolean(1));
		if (usb_power && json_object_object_get(usb_power, json_object_get_string(idv)))
			json_object_object_add(o, "usb_power", json_object_get(json_object_object_get(usb_power, json_object_get_string(idv))));
		if (usb_txstall && json_object_object_get(usb_txstall, json_object_get_string(idv)))
			json_object_object_add(o, "tx_stall", json_object_get(json_object_object_get(usb_txstall, json_object_get_string(idv))));
		json_object_object_add(o, "connection", connection_of(json_object_get_string(idv), o));
		{
			json_object *act = actions_of(o);

			if (act)
				json_object_object_add(o, "action_needed", act);
		}
		/* the first broken link (alpha): read from the record built so far, the same for LuCI, TUI and CLI */
		json_object_object_add(o, "diagnosis", mm_chain(o));
		{
			static const struct { const char *key; json_object *(*of)(const char *id); } more[] = {
				{ "quota", quota_of }, { "sms", sms_badge }, { "downtime", downtime_of }, { "mm_log", mmlog_of },
				{ "port_holders", neighbours_of }, { "ttl_foreign", neighbours_ttl_of }, { "autofix", autofix_of },
				{ "phone", phone_of },	/* mgr_phonetel.c: a tethering phone's own words */
			};

			for (size_t i = 0; i < sizeof(more) / sizeof(more[0]); i++) {
				json_object *v = more[i].of(json_object_get_string(idv));

				if (v)
					json_object_object_add(o, more[i].key, v);
			}
		}
		{
			/* the newest journal line, for the dashboard's «Событие» (the owner, 2026-10-17); the rest by `events` */
			json_object *ev = mm_history_events(&history, json_object_get_string(idv), 1);

			if (ev && json_object_array_length(ev))
				json_object_object_add(o, "last_event", json_object_get(json_object_array_get_idx(ev, 0)));
			json_object_put(ev);
		}
		if (jstr(known_here(rec, json_object_get_string(idv)), "model"))
			json_object_object_add(o, "model", json_object_new_string(
				jstr(known_here(rec, json_object_get_string(idv)), "model")));
		else if (web_model(json_object_get_string(idv)))
			json_object_object_add(o, "model", json_object_new_string(web_model(json_object_get_string(idv))));
		json_object_object_add(o, "recovery", recovery_view_of(json_object_get_string(idv),
			json_object_object_get(o, "profile"), rec_owner(mm_registry_find(&registry, json_object_get_string(idv)), o)));
		{
			/* the modem's reset needs ModemManager's object, the modem's web or the engine's AT port: with none of
			 * them the step is not offered (the audit of r49: the button refused in English) */
			const char *ro = rec_owner(mm_registry_find(&registry, json_object_get_string(idv)), o), *aw = NULL;
			json_object *lv = json_object_object_get(json_object_object_get(o, "recovery"), "levels"),
				    *l4 = lv ? json_object_array_get_idx(lv, MM_REC_SOFT_RESET) : NULL;

			if (l4 && json_object_get_boolean(json_object_object_get(l4, "supported")) &&
			    !json_object_object_get(o, "modemmanager") && strncmp(ro ? ro : "", "web", 3) &&
			    !engine_at_port(o, &aw)) {
				json_object_object_add(l4, "supported", json_object_new_boolean(0));
				json_object_object_add(l4, "automatic", json_object_new_boolean(0));
				json_object_object_add(l4, "why", json_object_new_string(
					"ModemManager does not own this modem and no AT port of it is known"));
			}
		}
		json_object_object_add(o, "radio_settings", radio_view(o));
		{
			/* what the operator can do with this modem now (field 2026-10-13): a page hides what is not there */
			json_object *cap = json_object_new_object(), *c;
			const char *why = NULL;

			c = json_object_new_object();
			if (frozen(json_object_get_string(idv)))
				why = "the modem is frozen by the operator";
			json_object_object_add(c, "ok", json_object_new_boolean(!why && sms_capable(json_object_get_string(idv), o, &why)));
			if (why)
				json_object_object_add(c, "why", json_object_new_string(why));
			{
				/* r94: a HiLink's SMS go through its web: no USSD, storage or SMS centre there */
				const char *w2 = NULL;
				json_object *r2 = mm_registry_find(&registry, json_object_get_string(idv));

				if (!why && r2 && !json_object_object_get(o, "modemmanager") && !engine_at_port(o, &w2) && web_sms_capable(r2, o)) {
					json_object_object_add(c, "via", json_object_new_string("web"));
					/* r117: a HiLink's web sends USSD and gives its own data too */
					if (web_huawei(r2, o) || web_mark(r2, o) || web_zte(r2, o))
						json_object_object_add(c, "ussd", json_object_new_string("web"));
				}
				else if (!why && r2 && !json_object_object_get(o, "modemmanager") && !engine_at_port(o, &w2) &&
					 sms_qmodem_section(r2))
					json_object_object_add(c, "via", json_object_new_string("qmodem"));	/* r95: no USSD here */
			}
			json_object_object_add(cap, "sms", c);
			why = NULL;
			c = json_object_new_object();
			json_object_object_add(c, "ok", json_object_new_boolean(engine_at_port(o, &why) != NULL));
			if (why)
				json_object_object_add(c, "why", json_object_new_string(why));
			json_object_object_add(cap, "at", c);
			if (jstr(json_object_object_get(o, "profile"), "ussd") && !strcmp(jstr(json_object_object_get(o, "profile"), "ussd"), "unsupported")) {
				c = json_object_new_object();
				json_object_object_add(c, "ok", json_object_new_boolean(0));
				json_object_object_add(c, "why", json_object_new_string(MM_USSD_UNSUPPORTED));
				json_object_object_add(cap, "ussd", c);
			}
			json_object_object_add(o, "capabilities", cap);
		}
	}
	return o;
}

/* ---- tty leases (spec 11.6) ---- */

/* The node still hangs below this USB device in sysfs: proves it is the same modem. */
bool node_still_owned(const char *node, const char *attachment)
{
	const char *bare = strncmp(node, "/dev/", 5) ? node : node + 5;
	char link[PATH_MAX], real[PATH_MAX], name[64];

	if (!attachment || strncmp(attachment, "usb:", 4))
		return false;
	snprintf(link, sizeof(link), "%s/%s/device", SYS_TTY, bare);
	return realpath(link, real) && mm_uevent_usb_name(real, name, sizeof(name)) && !strcmp(name, attachment + 4);
}

void lease_rearm(void)
{
	long long next = mm_lease_next_deadline(&leases), wait;

	if (next < 0) {
		uloop_timeout_cancel(&lease_timer);
		return;
	}
	wait = next - now_mono_ms();
	uloop_timeout_set(&lease_timer, wait > 0 ? (int)wait : 0);
}

void leases_revoked(json_object *list, const char *reason)
{
	size_t i;

	for (i = 0; list && i < json_object_array_length(list); i++) {
		json_object *l = json_object_array_get_idx(list, i), *e = json_object_new_object(), *id = NULL, *h = NULL;

		json_object_object_get_ex(l, "lease_id", &id);
		json_object_object_get_ex(l, "holder", &h);
		ULOG_INFO("lease %s of %s ended: %s\n", json_object_get_string(id), json_object_get_string(h), reason);
		at_lease_ended(json_object_get_string(id), reason);
		json_object_object_add(e, "event", json_object_new_string("ended"));
		json_object_object_add(e, "reason", json_object_new_string(reason));
		json_object_object_add(e, "lease", json_object_get(l));
		broadcast("medvemodem.lease", e);
		json_object_put(e);
	}
	lease_rearm();
}

static void lease_timeout(struct uloop_timeout *t)
{
	json_object *gone;

	(void)t;
	gone = mm_lease_expire(&leases, now_mono_ms());
	leases_revoked(gone, "expired");
	json_object_put(gone);
}

static int reply_record(struct ubus_context *ctx, struct ubus_request_data *req, json_object *rec)
{
	json_object *o = served(rec);
	int rc = reply_json(ctx, req, NULL, o);

	json_object_put(o);
	return rc;
}

/* ---- status ---- */
static int m_status(struct ubus_context *ctx, struct ubus_object *obj,
		    struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	json_object *o = json_object_new_object();
	json_object *list = mm_registry_list(&registry, false);
	int rc;

	(void)obj; (void)method; (void)msg;
	json_object_object_add(o, "version", json_object_new_string(MEDVEMODEM_VERSION));
	json_object_object_add(o, "app", app_contract());
	json_object_object_add(o, "uptime", json_object_new_int64((long long)(time(NULL) - started)));
	json_object_object_add(o, "usb_class", modem_class_view());	/* mgr_modemclass.c: the suspects, the operator's word */
	json_object_object_add(o, "devices", json_object_new_int((int)json_object_array_length(list)));
	json_object_object_add(o, "passes", json_object_new_int64((long long)registry.passes));
	json_object_object_add(o, "last_pass", json_object_new_int64((long long)last_pass));
	json_object_object_add(o, "settle_ms", json_object_new_int(settle_ms));
	json_object_object_add(o, "pass_pending", json_object_new_boolean(pending));
	json_object_object_add(o, "uevents", json_object_new_int64((long long)uevents_seen));
	json_object_object_add(o, "uevents_relevant", json_object_new_int64((long long)uevents_relevant));
	json_object_object_add(o, "uevent_overflows", json_object_new_int64((long long)uevent_overflows));
	json_object_object_add(o, "history_devices", json_object_new_int(json_object_object_length(history.devices)));
	json_object_object_add(o, "leases", json_object_new_int((int)json_object_array_length(leases.list)));
	json_object_object_add(o, "load", load_status());
	json_object_object_add(o, "self", self_status());
	json_object_object_add(o, "services", procs_status());
	json_object_object_add(o, "kernel", kfault_status());
	{
		json_object *mm = json_object_new_object();

		json_object_object_add(mm, "backend", json_object_new_string(mm_backend));
		json_object_object_add(mm, "installed", json_object_new_boolean(mm_installed()));
		json_object_object_add(mm, "age_s", mm_last_done < 0 ? NULL : json_object_new_int64((now_mono_ms() - mm_last_done) / 1000));
		json_object_object_add(mm, "modems", json_object_new_int(mm_modems));
		json_object_object_add(mm, "unmapped", mm_unmapped ? json_object_get(mm_unmapped) : json_object_new_array());
		json_object_object_add(mm, "conflicts", mm_conflicts ? json_object_get(mm_conflicts) : json_object_new_array());
		json_object_object_add(mm, "restart", mmr_status());
		json_object_object_add(o, "modemmanager", mm);
	}
	mm_maybe_refresh();
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(list);
	json_object_put(o);
	return rc;
}

/* ---- devices ---- */
enum { DEVICES_ABSENT, __DEVICES_MAX };
static const struct blobmsg_policy devices_policy[] = {
	[DEVICES_ABSENT] = { .name = "absent", .type = BLOBMSG_TYPE_BOOL },
};

static int m_devices(struct ubus_context *ctx, struct ubus_object *obj,
		     struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__DEVICES_MAX];
	json_object *list, *out;
	size_t i;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(devices_policy, __DEVICES_MAX, tb, blob_data(msg), blob_len(msg));
	/* a stale ModemManager view would show a fallback profile: read it first (bounded) */
	if (mm_wait(ctx, req, true, tb[DEVICES_ABSENT] && blobmsg_get_bool(tb[DEVICES_ABSENT]), NULL))
		return UBUS_STATUS_OK;
	list = mm_registry_list(&registry, tb[DEVICES_ABSENT] && blobmsg_get_bool(tb[DEVICES_ABSENT]));
	out = json_object_new_array();
	for (i = 0; i < json_object_array_length(list); i++)
		json_object_array_add(out, served(json_object_array_get_idx(list, i)));
	rc = reply_json(ctx, req, "devices", out);
	json_object_put(out);
	json_object_put(list);
	return rc;
}

/* ---- device ---- */
enum { DEVICE_ID, __DEVICE_MAX };
const struct blobmsg_policy device_policy[1] = {
	[DEVICE_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
};

static int m_device(struct ubus_context *ctx, struct ubus_object *obj,
		    struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__DEVICE_MAX];
	json_object *rec;

	(void)obj; (void)method;
	mm_maybe_refresh();
	blobmsg_parse(device_policy, __DEVICE_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[DEVICE_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	rec = mm_registry_find(&registry, blobmsg_get_string(tb[DEVICE_ID]));
	if (!rec)
		return UBUS_STATUS_NOT_FOUND;
	if (mm_wait(ctx, req, false, false, jstr(rec, "device_id")))
		return UBUS_STATUS_OK;
	return reply_record(ctx, req, rec);
}

/* ---- lookup ---- */
enum { LOOKUP_NODE, __LOOKUP_MAX };
static const struct blobmsg_policy lookup_policy[] = {
	[LOOKUP_NODE] = { .name = "node", .type = BLOBMSG_TYPE_STRING },
};

static int m_lookup(struct ubus_context *ctx, struct ubus_object *obj,
		    struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__LOOKUP_MAX];
	json_object *rec;

	(void)obj; (void)method;
	mm_maybe_refresh();
	blobmsg_parse(lookup_policy, __LOOKUP_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[LOOKUP_NODE])
		return UBUS_STATUS_INVALID_ARGUMENT;
	rec = mm_registry_lookup_node(&registry, blobmsg_get_string(tb[LOOKUP_NODE]));
	if (!rec)
		return UBUS_STATUS_NOT_FOUND;
	return reply_record(ctx, req, rec);
}

/* ---- events ---- */
enum { EVENTS_ID, EVENTS_LIMIT, __EVENTS_MAX };
static const struct blobmsg_policy events_policy[] = {
	[EVENTS_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[EVENTS_LIMIT] = { .name = "limit", .type = BLOBMSG_TYPE_INT32 },
};

static int m_events(struct ubus_context *ctx, struct ubus_object *obj,
		    struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__EVENTS_MAX];
	json_object *rec, *idv = NULL, *list;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(events_policy, __EVENTS_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[EVENTS_ID])
		return UBUS_STATUS_INVALID_ARGUMENT;
	rec = mm_registry_find(&registry, blobmsg_get_string(tb[EVENTS_ID]));
	if (!rec || !json_object_object_get_ex(rec, "device_id", &idv))
		return UBUS_STATUS_NOT_FOUND;
	list = mm_history_events(&history, json_object_get_string(idv), tb[EVENTS_LIMIT] ? (int)blobmsg_get_u32(tb[EVENTS_LIMIT]) : 0);
	if (!list)
		list = json_object_new_array();
	rc = reply_json(ctx, req, "events", list);
	json_object_put(list);
	return rc;
}

/* ---- leases ---- */
enum { LA_ID, LA_PORT, LA_HOLDER, LA_PURPOSE, LA_MODE, LA_TTL, __LA_MAX };
static const struct blobmsg_policy lease_acquire_policy[] = {
	[LA_ID] = { .name = "id", .type = BLOBMSG_TYPE_STRING },
	[LA_PORT] = { .name = "port", .type = BLOBMSG_TYPE_STRING },
	[LA_HOLDER] = { .name = "holder", .type = BLOBMSG_TYPE_STRING },
	[LA_PURPOSE] = { .name = "purpose", .type = BLOBMSG_TYPE_STRING },
	[LA_MODE] = { .name = "mode", .type = BLOBMSG_TYPE_STRING },
	[LA_TTL] = { .name = "ttl_ms", .type = BLOBMSG_TYPE_INT32 },
};

static int refuse(struct ubus_context *ctx, struct ubus_request_data *req, const char *why, const char *detail)
{
	json_object *o = json_object_new_object();
	int rc;

	json_object_object_add(o, "granted", json_object_new_boolean(0));
	json_object_object_add(o, "reason", json_object_new_string(why));
	if (detail && *detail)
		json_object_object_add(o, "detail", json_object_new_string(detail));
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

static int m_lease_acquire(struct ubus_context *ctx, struct ubus_object *obj,
			   struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__LA_MAX];
	json_object *rec, *idv = NULL, *att = NULL, *srv, *roles = NULL, *r, *lease, *revoked = NULL, *gone, *node = NULL, *o;
	const char *why, *port;
	char detail[160];
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(lease_acquire_policy, __LA_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[LA_ID] || !tb[LA_PORT] || !tb[LA_HOLDER] || !tb[LA_PURPOSE])
		return UBUS_STATUS_INVALID_ARGUMENT;
	rec = mm_registry_find(&registry, blobmsg_get_string(tb[LA_ID]));
	if (!rec || !json_object_get_boolean(json_object_object_get(rec, "present")))
		return refuse(ctx, req, "device not present", NULL);
	json_object_object_get_ex(rec, "device_id", &idv);
	json_object_object_get_ex(rec, "attachment_id", &att);
	gone = mm_lease_expire(&leases, now_mono_ms());
	leases_revoked(gone, "expired");
	json_object_put(gone);

	if (frozen(json_object_get_string(idv)))
		return refuse(ctx, req, "the modem is frozen by the operator", "«Разморозить» on its card first");
	srv = served(rec);
	json_object_object_get_ex(srv, "port_roles", &roles);
	port = blobmsg_get_string(tb[LA_PORT]);
	if (!strcmp(port, "at"))
		json_object_object_get_ex(json_object_object_get(roles, "at"), "node", &node);
	/* revalidate against sysfs right now (spec 11.6), not against the last pass */
	if ((node || strcmp(port, "at")) && !node_still_owned(node ? json_object_get_string(node) : port, json_object_get_string(att))) {
		json_object_put(srv);
		schedule_pass(true);
		return refuse(ctx, req, "port is not on this device any more", "rescanning; retry after the pass");
	}
	r = json_object_new_object();
	json_object_object_add(r, "device_id", json_object_get(idv));
	json_object_object_add(r, "port", json_object_new_string(port));
	json_object_object_add(r, "holder", json_object_new_string(blobmsg_get_string(tb[LA_HOLDER])));
	json_object_object_add(r, "purpose", json_object_new_string(blobmsg_get_string(tb[LA_PURPOSE])));
	if (tb[LA_MODE])
		json_object_object_add(r, "mode", json_object_new_string(blobmsg_get_string(tb[LA_MODE])));
	if (tb[LA_TTL])
		json_object_object_add(r, "ttl_ms", json_object_new_int((int)blobmsg_get_u32(tb[LA_TTL])));
	lease = mm_lease_acquire(&leases, r, roles, now_mono_ms(), &why, detail, sizeof(detail), &revoked);
	json_object_put(r);
	json_object_put(srv);
	leases_revoked(revoked, "preempted");
	json_object_put(revoked);
	if (!lease)
		return refuse(ctx, req, why, detail);
	o = json_object_new_object();
	json_object_object_add(o, "granted", json_object_new_boolean(1));
	json_object_object_add(o, "lease", lease);
	lease_rearm();
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

enum { LR_LEASE, LR_TTL, __LR_MAX };
static const struct blobmsg_policy lease_policy[] = {
	[LR_LEASE] = { .name = "lease_id", .type = BLOBMSG_TYPE_STRING },
	[LR_TTL] = { .name = "ttl_ms", .type = BLOBMSG_TYPE_INT32 },
};

static int m_lease_release(struct ubus_context *ctx, struct ubus_object *obj,
			   struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__LR_MAX];
	json_object *o = json_object_new_object();
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(lease_policy, __LR_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[LR_LEASE]) {
		json_object_put(o);
		return UBUS_STATUS_INVALID_ARGUMENT;
	}
	json_object_object_add(o, "released", json_object_new_boolean(mm_lease_release(&leases, blobmsg_get_string(tb[LR_LEASE]))));
	lease_rearm();
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

static int m_lease_renew(struct ubus_context *ctx, struct ubus_object *obj,
			 struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[__LR_MAX];
	json_object *list, *lease = NULL, *rec, *gen = NULL, *o;
	size_t i;
	int rc;

	(void)obj; (void)method;
	blobmsg_parse(lease_policy, __LR_MAX, tb, blob_data(msg), blob_len(msg));
	if (!tb[LR_LEASE])
		return UBUS_STATUS_INVALID_ARGUMENT;
	list = mm_lease_list(&leases, NULL);
	for (i = 0; i < json_object_array_length(list); i++) {
		json_object *l = json_object_array_get_idx(list, i);
		if (!strcmp(json_object_get_string(json_object_object_get(l, "lease_id")), blobmsg_get_string(tb[LR_LEASE]))) {
			/* renew only within the device's current generation */
			rec = mm_registry_find(&registry, json_object_get_string(json_object_object_get(l, "device_id")));
			if (rec && json_object_object_get_ex(rec, "generation", &gen))
				lease = mm_lease_renew(&leases, blobmsg_get_string(tb[LR_LEASE]),
						       tb[LR_TTL] ? (int)blobmsg_get_u32(tb[LR_TTL]) : 0, now_mono_ms(),
						       json_object_get_int64(gen));
			break;
		}
	}
	json_object_put(list);
	o = json_object_new_object();
	json_object_object_add(o, "renewed", json_object_new_boolean(lease != NULL));
	if (lease)
		json_object_object_add(o, "lease", lease);
	lease_rearm();
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

static int m_leases(struct ubus_context *ctx, struct ubus_object *obj,
		    struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	json_object *list;
	int rc;

	(void)obj; (void)method; (void)msg;
	list = mm_lease_list(&leases, NULL);
	rc = reply_json(ctx, req, "leases", list);
	json_object_put(list);
	return rc;
}

/* ---- rescan ---- */
static int m_rescan(struct ubus_context *ctx, struct ubus_object *obj,
		    struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	json_object *o = json_object_new_object();
	unsigned long before = registry.passes;
	int rc;

	(void)obj; (void)method; (void)msg;
	if (pending) {
		/* This pass covers whatever the pending one would have seen. */
		uloop_timeout_cancel(&settle_timer);
		pending = false;
	}
	discovery_pass("rescan request");
	mm_schedule(0);
	json_object_object_add(o, "passes", json_object_new_int64((long long)(registry.passes - before)));
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

/* ---- fresh owner view for clients, and a modem ModemManager did not take ---- */

static void answer_devices(struct ubus_context *ctx, struct ubus_request_data *req, bool absent)
{
	json_object *list = mm_registry_list(&registry, absent), *out = json_object_new_array();
	size_t i;

	for (i = 0; i < json_object_array_length(list); i++)
		json_object_array_add(out, served(json_object_array_get_idx(list, i)));
	reply_json(ctx, req, "devices", out);
	json_object_put(out);
	json_object_put(list);
}

/* answer everyone who waited for the ModemManager read: it finished, or MM_WAIT_MS passed */
void mm_waiters_answer(void)
{
	int i;

	uloop_timeout_cancel(&mm_wait_timer);
	for (i = 0; i < MM_WAITERS; i++) {
		struct mm_waiter *w = &mm_waiters[i];
		json_object *rec;

		if (!w->used)
			continue;
		w->used = false;
		if (w->all) {
			answer_devices(w->ctx, &w->req, w->absent);
			ubus_complete_deferred_request(w->ctx, &w->req, UBUS_STATUS_OK);
		} else if ((rec = mm_registry_find(&registry, w->id))) {
			reply_record(w->ctx, &w->req, rec);
			ubus_complete_deferred_request(w->ctx, &w->req, UBUS_STATUS_OK);
		} else {
			ubus_complete_deferred_request(w->ctx, &w->req, UBUS_STATUS_NOT_FOUND);
		}
	}
}

static void mm_wait_expired(struct uloop_timeout *t)
{
	(void)t;
	mm_waiters_answer();
}

/* hold a device/devices answer until ModemManager was read again; false when it is fresh or no slot is free */
static bool mm_wait(struct ubus_context *ctx, struct ubus_request_data *req, bool all, bool absent, const char *id)
{
	int i;

	if (!mm_stale())
		return false;
	/*
	 * A page opened after a quiet minute waited up to MM_WAIT_MS for every mmcli read (the owner, 2026-10-19: «главная
	 * MedveModem, страница модем явно имеют задержки»). A view read within MM_WAIT_OLD_MS answers now and is read
	 * again behind it (the page's next poll shows it); only an older one, or none yet, holds the answer.
	 */
	if (mm_last_done >= 0 && !strcmp(mm_backend, "available") && now_mono_ms() - mm_last_done < MM_WAIT_OLD_MS) {
		mm_maybe_refresh();
		return false;
	}
	for (i = 0; i < MM_WAITERS && mm_waiters[i].used; i++)
		;
	if (i == MM_WAITERS)
		return false;
	mm_maybe_refresh();
	mm_waiters[i].used = true;
	mm_waiters[i].all = all;
	mm_waiters[i].absent = absent;
	snprintf(mm_waiters[i].id, sizeof(mm_waiters[i].id), "%s", id ? id : "");
	mm_waiters[i].ctx = ctx;
	ubus_defer_request(ctx, req, &mm_waiters[i].req);
	if (!mm_wait_timer.pending) {
		mm_wait_timer.cb = mm_wait_expired;
		uloop_timeout_set(&mm_wait_timer, MM_WAIT_MS);
	}
	return true;
}

/*
 * A present modem ModemManager should hold but has no object for: after a
 * reset MM may have probed it while it was still booting, given up ("Failed to
 * find primary AT port") and, without udev on OpenWrt, never looks again
 * (bench 2026-10-02). After MM_KICK_MS report its ports; up to MM_KICKS times
 * per generation, each wait twice the one before: a report that arrives while
 * MM is still probing the booting modem is dropped ("port context already
 * being processed", bench 2026-10-07), the next one after MM gave up works.
 *
 * A report starts with a remove, which ends what MM was doing with the device.
 * While MM probes or initialises it (a port of it is open in ModemManager or
 * its QMI/MBIM proxy) nothing is reported and the wait starts again; the FM350
 * takes about a minute (bench 2026-10-09: reports after 31 s and the
 * mm_not_holding control step destroyed two modem objects MM had just built).
 * Waits count from the last report, whoever made it (H19).
 */
/* ports of the device by their node name (ttyUSB2, cdc-wdm0) */
static bool mm_port_of(json_object *rec, const char *node)
{
	static const char *const kinds[] = { "tty", "control", NULL };
	json_object *ports = json_object_object_get(rec, "ports");
	int k;

	for (k = 0; ports && kinds[k]; k++) {
		json_object *list = json_object_object_get(ports, kinds[k]);
		size_t j;

		for (j = 0; list && j < json_object_array_length(list); j++) {
			const char *p = json_object_get_string(json_object_array_get_idx(list, j)), *b;

			if (!p)
				continue;
			b = strrchr(p, '/');
			if (!strcmp(b ? b + 1 : p, node))
				return true;
		}
	}
	return false;
}

/*
 * A pppd netifd runs for an interface the engine manages: OpenWrt's proto modemmanager dials PPP itself for a modem
 * whose bearer asks for it («IPv4 connection setup required in interface mm0: ppp», pppd with «ifname ppp-mm0» and no
 * ModemManager plugin). A ZTE MF100 under r163 still read «ttyUSB2 is held by another program, pppd» (a tester's Nokia,
 * 2026-11-06). A pppd of an interface the engine did not make (a 3g/ppp one by hand) stays another program.
 */
static bool ppp_of_our_interface(const char *cmd)
{
	/* «ifname ppp-mm0» (netifd's ppp.sh, ModemManager 1.24 on a snapshot) or «ipparam mm0» alone: OpenWrt 24.10's proto
	 * modemmanager (ModemManager 1.22) starts pppd with no ifname, its link is ppp0 (a tester's MF100 under r186,
	 * 2026-11-12, still read «another program holds a modem port: pppd») */
	const char *p = strstr(cmd, "ifname ppp-"), *key = "ifname ppp-";
	char name[32];
	size_t n;
	json_object *devs = json_object_object_get(cfg.ledger, "devices");

	if (!p) {
		p = strstr(cmd, " ipparam ");
		key = " ipparam ";
	}
	if (!p || !devs)
		return false;
	p += strlen(key);
	n = strcspn(p, " ");
	if (!n || n >= sizeof(name))
		return false;
	memcpy(name, p, n);
	name[n] = 0;
	json_object_object_foreach(devs, id, led) {
		(void)id;
		if (jstr(led, "interface") && !strcmp(jstr(led, "interface"), name))
			return true;
	}
	return false;
}

/* Processes other than the engine (its workers keep its name), ModemManager and its proxies that have a
 * tty or cdc-wdm open: {node: "comm (pid N)"}. */
static json_object *scan_tty_holders(void);
json_object *port_holders_now(void)
{
	return scan_tty_holders();
}

static json_object *scan_tty_holders(void)
{
	json_object *out = json_object_new_object();
	DIR *d = opendir(proc_dir), *f;
	struct dirent *de, *fe;
	char self[16];

	snprintf(self, sizeof(self), "%d", (int)getpid());
	while (d && (de = readdir(d))) {
		char path[PATH_MAX], comm[64] = "", link[PATH_MAX];
		FILE *fp;
		ssize_t n;

		if (!isdigit((unsigned char)de->d_name[0]) || !strcmp(de->d_name, self))
			continue;
		snprintf(path, sizeof(path), "%s/%s/comm", proc_dir, de->d_name);
		if (!(fp = fopen(path, "r")))
			continue;
		if (!fgets(comm, sizeof(comm), fp))
			comm[0] = 0;
		fclose(fp);
		comm[strcspn(comm, "\n")] = 0;
		if (!strcmp(comm, "medvemodemd") || !strncmp(comm, mm_process, 15) || !strcmp(comm, "qmi-proxy") ||
		    !strcmp(comm, "mbim-proxy"))
			continue;
		/* ModemManager's own PPP: the pppd it starts carries its plugin (mm-pppd-plugin.so). A ZTE MF100 dialling
		 * under ModemManager read «Порт модема занят другой программой: ttyUSB2: pppd» (2026-11-04); a pppd of
		 * netifd's 3g/ppp protocol on a ModemManager modem is still another program */
		if (!strcmp(comm, "pppd")) {
			char cmd[1024] = "";
			size_t got;

			snprintf(path, sizeof(path), "%s/%s/cmdline", proc_dir, de->d_name);
			if ((fp = fopen(path, "r"))) {
				got = fread(cmd, 1, sizeof(cmd) - 1, fp);
				fclose(fp);
				for (size_t i = 0; i < got; i++)
					if (!cmd[i])
						cmd[i] = ' ';
				cmd[got] = 0;
				if (strstr(cmd, "mm-pppd-plugin") || ppp_of_our_interface(cmd))
					continue;
			}
		}
		snprintf(path, sizeof(path), "%s/%s/fd", proc_dir, de->d_name);
		if (!(f = opendir(path)))
			continue;
		while ((fe = readdir(f))) {
			char fd[PATH_MAX + 300], who[96], *del;
			const char *b;
			bool gone;

			if (fe->d_name[0] == '.')
				continue;
			snprintf(fd, sizeof(fd), "%s/%s", path, fe->d_name);
			n = readlink(fd, link, sizeof(link) - 1);
			if (n <= 0)
				continue;
			link[n] = 0;
			/* a port whose device went away reads "/dev/ttyUSB4 (deleted)": still held, its number not reusable */
			gone = (del = strstr(link, " (deleted)")) != NULL;
			if (gone)
				*del = 0;
			if (strncmp(link, "/dev/", 5))
				continue;
			b = strrchr(link, '/') + 1;
			if (strncmp(b, "ttyUSB", 6) && strncmp(b, "ttyACM", 6) && strncmp(b, "cdc-wdm", 7) && strncmp(b, "wwan", 4))
				continue;
			/* a deleted node whose name the kernel gave again to a new port holds a different device: not the
			 * holder of that new port (the owner's EP06-E, 2026-12-07: a uqmi stuck on the cdc-wdm2 of before the
			 * modem was plugged again was named the holder of today's cdc-wdm2, while ModemManager drove it) */
			if (gone) {
				struct stat held, now;
				char dev[PATH_MAX];

				snprintf(dev, sizeof(dev), "%s/%s", dev_dir, b);
				if (!stat(fd, &held) && !stat(dev, &now) && (held.st_rdev != now.st_rdev || held.st_ino != now.st_ino))
					continue;
			}
			snprintf(who, sizeof(who), "%.40s (pid %.12s)%s", comm, de->d_name, gone ? ", the port is gone" : "");
			json_object_object_add(out, b, json_object_new_string(who));
		}
		closedir(f);
	}
	if (d)
		closedir(d);
	return out;
}

static void holders_note(json_object *before, json_object *after);

bool tty_holder(const char *node, char *who, size_t size)
{
	json_object *all = scan_tty_holders();
	const char *w = jstr(all, node);

	if (w)
		snprintf(who, size, "%s", w);
	holders_note(tty_holders, all);	/* the fresh look serves the pages and the journal too */
	json_object_put(tty_holders);
	tty_holders = all;
	return w != NULL;
}

static struct uloop_timeout holders_timer;

/* the device a node ("ttyUSB2") belongs to */
static const char *device_of_node(const char *node)
{
	json_object_object_foreach(registry.devices, id, rec) {
		static const char *const kinds[] = { "tty", "control" };
		size_t k, i;

		for (k = 0; k < 2; k++) {
			json_object *list = json_object_object_get(json_object_object_get(rec, "ports"), kinds[k]);

			for (i = 0; list && i < json_object_array_length(list); i++) {
				const char *p = json_object_get_string(json_object_array_get_idx(list, i)), *b = strrchr(p, '/');

				if (!strcmp(b ? b + 1 : p, node))
					return id;
			}
		}
	}
	return NULL;
}

/* a process started by netifd (its proto handler's shell in between): its parents up to netifd, under proc_dir */
static bool netifd_child(long pid)
{
	for (int depth = 0; pid > 1 && depth < 8; depth++) {
		char path[PATH_MAX], buf[512], *p;
		FILE *f;
		long ppid;

		snprintf(path, sizeof(path), "%s/%ld/stat", proc_dir, pid);
		if (!(f = fopen(path, "r")))
			return false;
		if (!fgets(buf, sizeof(buf), f)) {
			fclose(f);
			return false;
		}
		fclose(f);
		/* «pid (comm) state ppid …»: the comm may hold spaces and parentheses, the last ')' ends it */
		if (!(p = strrchr(buf, ')')) || sscanf(p + 1, " %*c %ld", &ppid) != 1)
			return false;
		snprintf(path, sizeof(path), "%s/%ld/comm", proc_dir, ppid);
		if ((f = fopen(path, "r"))) {
			char comm[64] = "";

			if (fgets(comm, sizeof(comm), f))
				comm[strcspn(comm, "\n")] = '\0';
			fclose(f);
			if (!strcmp(comm, "netifd"))
				return true;
		}
		pid = ppid;
	}
	return false;
}

/* netifd's uqmi/umbim of the interface the engine wrote: the protocol of the ledger's interface, and a child of netifd
 * (the r54 audit: a uqmi run by hand on the port was hidden as ours); pid 0: not known, not ours */
bool own_helper(const char *id, const char *who, long pid)
{
	const char *proto;
	bool qmi = who && !strncmp(who, "uqmi", 4) && (!who[4] || who[4] == ' ' || who[4] == '(');
	bool mbim = who && !strncmp(who, "umbim", 5) && (!who[5] || who[5] == ' ' || who[5] == '(');
	const char *pp = who ? strstr(who, "(pid ") : NULL;

	/* the engine's own eSIM bridge (esim-apdu, run for an eSIM read or switch on the page): the owner's FM350 journal
	 * said «held by another program: esim-apdu» and «released» around each read (2026-12-15) */
	if (who && !strncmp(who, "esim-apdu", 9) && (!who[9] || who[9] == ' ' || who[9] == '('))
		return true;
	if (!id || (!qmi && !mbim))
		return false;
	if (!pid && pp)
		pid = strtol(pp + 5, NULL, 10);
	proto = mm_netcfg_ledger_proto(mm_cfgtxn_ledger(&cfg, id));
	return proto && !strcmp(proto, qmi ? "qmi" : "mbim") && pid > 0 && netifd_child(pid);
}

/* "tom_modem (pid 812)" and "tom_modem (pid 940)": one program */
static bool holder_program_is(const char *a, const char *b)
{
	size_t n;

	if (!a || !b)
		return false;
	n = strcspn(a, "(");
	return n == strcspn(b, "(") && !strncmp(a, b, n);
}

/* a modem port another program takes or lets go: one journal line each way (the operator's question
 * «why does the console say busy» is answered in the modem's history) */
static void holders_note(json_object *before, json_object *after)
{
	const char *id;
	char detail[160];

	if (!after)
		return;
	if (!before) {		/* the first look: what is held already is news too */
		json_object *none = json_object_new_object();

		holders_note(none, after);
		json_object_put(none);
		return;
	}
	if (!holders_known)
		holders_known = json_object_new_object();
	json_object_object_foreach(after, node, who) {
		const char *w = json_object_get_string(who);
		json_object *k = json_object_object_get(holders_known, node);
		int repeats;

		if (jstr(before, node) && !strcmp(jstr(before, node), w))
			continue;
		if (!registry.devices || !(id = device_of_node(node)))
			continue;
		/*
		 * QModem's tom_modem legitimately owns the AT node of a modem handed
		 * to QModem. Keep it in tty_holders for port safety, but do not record
		 * a foreign-program conflict in the journal or syslog.
		 */
		if (!strncmp(w, "tom_modem (", 11)) {
			json_object *rec = mm_registry_find(&registry, id);
			json_object *srv = rec ? served(rec) : NULL;
			json_object *owner = srv ? json_object_object_get(srv, "owner") : NULL;
			bool managed = owner && jstr(owner, "control") && !strcmp(jstr(owner, "control"), "qmodem");
			json_object_put(srv);
			if (managed)
				continue;
		}
		/* netifd's uqmi/umbim of the interface the engine wrote: the owner's T77 journal said «held by another
		 * program, uqmi» of its own QMI interface (2026-12-12); a hung one is stale_helpers_stop's */
		if (own_helper(id, w, 0))
			continue;
		/*
		 * bench 2026-10-20 (FM350 handed to QModem): "ttyUSB7 is held by another program, tom_modem (pid N)" every
		 * 15..45 s, a new pid each time: QModem runs its AT tool anew for every look. The same program taking the
		 * same port again is no news: the journal and the log say so once.
		 */
		if (k && holder_program_is(jstr(k, "who"), w)) {
			repeats = json_object_get_int(json_object_object_get(k, "repeats")) + 1;
			json_object_object_add(k, "repeats", json_object_new_int(repeats));
			if (repeats == 1)
				ULOG_INFO("%s: %s is taken by the same program again and again; said once\n", id, node);
			continue;
		}
		k = json_object_new_object();
		json_object_object_add(k, "who", json_object_new_string(w));
		json_object_object_add(holders_known, node, k);
		snprintf(detail, sizeof(detail), "%s: %s", node, w);
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "port-held", detail);
		history_dirty = true;
		ULOG_WARN("%s: %s is held by another program, %s; the engine leaves it alone\n", id, node, w);
	}
	json_object_object_foreach(before, node2, who2) {
		if (jstr(after, node2) || !registry.devices || !(id = device_of_node(node2)))
			continue;
		/* a repeating holder's comings and goings: its first release only */
		if (json_object_get_int(json_object_object_get(json_object_object_get(holders_known, node2), "repeats")))
			continue;
		/* the release of a holder never said held (netifd's uqmi, the engine's esim-apdu, QModem's own tom_modem) */
		if (!holder_program_is(jstr(json_object_object_get(holders_known, node2), "who"), json_object_get_string(who2)))
			continue;
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "port-released", node2);
		history_dirty = true;
	}
}

/* a present modem with a serial port: only then is there a port anyone could hold */
static bool any_tty_present(void)
{
	if (registry.devices) {
		json_object_object_foreach(registry.devices, id, rec) {
			json_object *tty = json_object_object_get(json_object_object_get(rec, "ports"), "tty");

			(void)id;
			if (json_object_get_boolean(json_object_object_get(rec, "present")) &&
			    json_object_is_type(tty, json_type_array) && json_object_array_length(tty))
				return true;
		}
	}
	return false;
}

static void holders_scan(struct uloop_timeout *t)
{
	json_object *fresh;

	/* the whole of /proc, every fd of every process: not without a serial port to look for (audit 2026-10-20) */
	if (!any_tty_present()) {
		json_object_put(tty_holders);
		tty_holders = NULL;
		uloop_timeout_set(t, budget_override_ms ? 500 : 15000);
		return;
	}
	fresh = scan_tty_holders();

	holders_note(tty_holders, fresh);
	json_object_put(tty_holders);
	tty_holders = fresh;
	uloop_timeout_set(t, budget_override_ms ? 500 : 15000);
}

/* ModemManager (or the QMI/MBIM proxy it talks through) has a port of the device open: it is probing it */
bool mm_probing(json_object *rec)
{
	DIR *d = opendir(proc_dir), *f;
	struct dirent *de, *fe;
	bool busy = false;

	if (!d)
		return false;
	while (!busy && (de = readdir(d))) {
		char path[PATH_MAX], comm[64] = "", link[PATH_MAX];
		FILE *fp;
		ssize_t n;

		if (!isdigit((unsigned char)de->d_name[0]))
			continue;
		snprintf(path, sizeof(path), "%s/%s/comm", proc_dir, de->d_name);
		if (!(fp = fopen(path, "r")))
			continue;
		if (!fgets(comm, sizeof(comm), fp))
			comm[0] = 0;
		fclose(fp);
		comm[strcspn(comm, "\n")] = 0;
		/* comm is cut at 15 characters */
		if (strncmp(comm, mm_process, 15) && strcmp(comm, "qmi-proxy") && strcmp(comm, "mbim-proxy"))
			continue;
		snprintf(path, sizeof(path), "%s/%s/fd", proc_dir, de->d_name);
		if (!(f = opendir(path)))
			continue;
		while (!busy && (fe = readdir(f))) {
			char fd[PATH_MAX + 300];
			const char *b;

			if (fe->d_name[0] == '.')
				continue;
			snprintf(fd, sizeof(fd), "%s/%s", path, fe->d_name);
			n = readlink(fd, link, sizeof(link) - 1);
			if (n <= 0)
				continue;
			link[n] = 0;
			if (strncmp(link, "/dev/", 5))
				continue;
			b = strrchr(link, '/') + 1;
			busy = mm_port_of(rec, b);
		}
		closedir(f);
	}
	closedir(d);
	return busy;
}

static long long mm_kick_wait(void)
{
	return budget_override_ms ? 1000 : MM_KICK_MS;
}

/* the last report of the device's ports to ModemManager, -1 without one */
static long long mm_reported_at(const char *id)
{
	json_object *t = mm_reported ? json_object_object_get(mm_reported, id) : NULL;

	return t ? json_object_get_int64(t) : -1;
}

/* a port ModemManager could hold: a serial or a QMI/MBIM one (a router-mode modem or a phone's tether has neither) */
static bool mm_ports_present(json_object *rec)
{
	json_object *ports = json_object_object_get(rec, "ports"), *tty = json_object_object_get(ports, "tty");
	json_object *ctl = json_object_object_get(ports, "control");

	/* a removed modem keeps an empty "ports" object: no list to count */
	return (json_object_is_type(tty, json_type_array) && json_object_array_length(tty) > 0) ||
	       (json_object_is_type(ctl, json_type_array) && json_object_array_length(ctl) > 0);
}

/* ModemManager runs and this modem is its to hold: not inhibited, not native, not QModem's, not a router */
bool mm_should_hold(const char *id, json_object *rec)
{
	const char *b = ledger_backend(id), *prefer = jstr(json_object_object_get(rec, "profile"), "prefer_owner");

	/* bench 2026-10-19: an Android RNDIS tether (generic HiLink) got the mm_not_holding control step every
	 * 2-3 minutes; ModemManager has nothing to take on a router-mode device */
	if (!mm_ports_present(rec) || (prefer && !strcmp(prefer, "hilink")) || (b && !strcmp(b, "device")) || frozen(id) ||
	    foreign_holds(id))
		return false;
	return !strcmp(mm_backend, "available") && json_object_get_boolean(json_object_object_get(rec, "present")) &&
	       !(mm_devices && json_object_object_get(mm_devices, id)) && !inhibited(id) && !qmodem_section_of(rec) &&
	       !(b && (!strcmp(b, "native") || !strcmp(b, "qmodem")));
}

/* ... and is late: not probing it, and no report of its ports is still being worked through */
static bool mm_hold_due(const char *id, json_object *rec)
{
	json_object *e = mm_absent ? json_object_object_get(mm_absent, id) : NULL;
	long long r = mm_reported_at(id);

	if (!mm_should_hold(id, rec))
		return false;
	if (e && json_object_get_boolean(json_object_object_get(e, "probing")))
		return false;
	/* the reports are spent: another only stirs it (bench 2026-10-19, the T99), the USB reset is next (mm_kicks_spent) */
	if (e && json_object_get_int(json_object_object_get(e, "kicks")) >= MM_KICKS)
		return json_object_get_boolean(json_object_object_get(e, "spent"));
	return r < 0 || now_mono_ms() - r >= mm_kick_wait();
}

void mm_kick_check(void)
{
	long long now = now_mono_ms(), next_kick = -1;

	if (!mm_absent)
		mm_absent = json_object_new_object();
	if (!registry.devices || strcmp(mm_backend, "available")) {
		/* ModemManager stopped or gone mid-probe: nothing probes the modem any more (the audit of r49: the fragile
		 * modem's AT reads and the rebind stayed held for ever) */
		json_object_object_foreach(mm_absent, aid, ae) {
			(void)aid;
			json_object_object_del(ae, "probing");
			json_object_object_del(ae, "probing_since");
		}
		return;
	}
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *e = json_object_object_get(mm_absent, id);
		long long gen = json_object_get_int64(json_object_object_get(rec, "generation"));
		const char *b = ledger_backend(id);

		const char *prefer = jstr(json_object_object_get(rec, "profile"), "prefer_owner");

		/* a router-mode modem or tether has nothing ModemManager takes (bench 2026-10-19); a frozen one is let be */
		if (!json_object_get_boolean(json_object_object_get(rec, "present")) ||
		    (mm_devices && json_object_object_get(mm_devices, id)) || inhibited(id) || qmodem_section_of(rec) ||
		    (b && (!strcmp(b, "native") || !strcmp(b, "qmodem") || !strcmp(b, "device"))) || !mm_ports_present(rec) ||
		    (prefer && !strcmp(prefer, "hilink")) || frozen(id) || foreign_holds(id)) {
			if (e)
				json_object_object_del(mm_absent, id);
			continue;
		}
		/* the USB configuration and the drivers of its interfaces with the generation: a switch of the composition or
		 * a rebind makes new ports without a new generation, and ModemManager probes them afresh, too early again
		 * (the owner's DW5821e-eSIM, 2026-12-07: MBIM after a switch, its probe gave up in 45 s, «Failed to find primary
		 * AT port», and the reports were spent on the composition before) */
		char sig[256];
		size_t used = (size_t)snprintf(sig, sizeof(sig), "%s", jstr(rec, "usb_configuration") ? jstr(rec, "usb_configuration") : "");
		json_object *ifs = json_object_object_get(rec, "interfaces");

		/* by interface number, whatever order sysfs listed them in */
		for (int num = 0; num < 32 && used < sizeof(sig); num++)
			for (size_t k = 0; ifs && k < json_object_array_length(ifs); k++) {
				json_object *it = json_object_array_get_idx(ifs, k);

				if (!jstr(it, "number") || strtol(jstr(it, "number"), NULL, 16) != num)
					continue;
				used += (size_t)snprintf(sig + used, sizeof(sig) - used, " %d=%s", num,
							 jstr(it, "driver") ? jstr(it, "driver") : "");
				break;
			}
		/* a driver that keeps coming and going (cdc_mbim, none, cdc_mbim) starts the reports anew only a few times in
		 * one generation; after that its ports count as the same and the reports and the restart keep their count (the
		 * external audit of fb354160, the second report: else the reports never ended) */
		if (e && json_object_get_int64(json_object_object_get(e, "generation")) == gen && jstr(e, "sig") &&
		    strcmp(jstr(e, "sig"), sig) && json_object_get_int(json_object_object_get(e, "resets")) >= MM_KICK_RESETS) {
			json_object_object_add(e, "sig", json_object_new_string(sig));
		} else if (!e || json_object_get_int64(json_object_object_get(e, "generation")) != gen ||
		    !jstr(e, "sig") || strcmp(jstr(e, "sig"), sig)) {
			int resets = e && json_object_get_int64(json_object_object_get(e, "generation")) == gen ?
				     json_object_get_int(json_object_object_get(e, "resets")) + 1 : 0;

			e = json_object_new_object();
			json_object_object_add(e, "generation", json_object_new_int64(gen));
			json_object_object_add(e, "sig", json_object_new_string(sig));
			json_object_object_add(e, "since", json_object_new_int64(now));
			if (resets)
				json_object_object_add(e, "resets", json_object_new_int(resets));
			json_object_object_add(mm_absent, id, e);
		}
		if (rec_busy(id))
			continue;	/* a recovery step works on it; its end reads ModemManager again */
		{
			int kicks = json_object_get_int(json_object_object_get(e, "kicks"));
			long long wait = mm_kick_wait() << kicks;	/* 30, 60, 120 s */
			long long from = kicks ? json_object_get_int64(json_object_object_get(e, "last")) :
					 json_object_get_int64(json_object_object_get(e, "since"));
			json_object *ps = json_object_object_get(e, "probing_since");
			bool probing;
			char detail[64];

			if (kicks >= MM_KICKS) {
				/* the reports spent: ModemManager itself started again once (a tester's Cudy with an EP06-E, 2026-12-07:
				 * its drivers came after ModemManager, three reports changed nothing, «mmcli -L» empty until a restart) */
				if (now - json_object_get_int64(json_object_object_get(e, "last")) >= wait &&
				    !json_object_get_boolean(json_object_object_get(e, "restarted"))) {
					/* spent only by a restart that started, or one this run can never make; a «not now» (another modem
					 * held, a recovery, the gap since the last restart, a failed start) waits and asks again (the external
					 * audit of fb354160, MM-01: the mark came before the guard, so a held neighbour spent it for good) */
					int r = mm_kick_restart(id);

					if (r) {
						json_object_object_add(e, "restarted", json_object_new_boolean(1));
					} else {
						json_object_object_add(e, "last", json_object_new_int64(now));
						if (next_kick < 0 || now + wait < next_kick)
							next_kick = now + wait;
					}
					if (r > 0) {
						mm_history_add(&history, id, (long long)time(NULL), now, "mm-kick", "ModemManager restarted");
						history_dirty = true;
					}
				} else if (!json_object_get_boolean(json_object_object_get(e, "restarted")) &&
					   (next_kick < 0 || json_object_get_int64(json_object_object_get(e, "last")) + wait < next_kick))
					next_kick = json_object_get_int64(json_object_object_get(e, "last")) + wait;
				if (mm_kicks_spent(e, now, wait, mm_kick_wait(), &next_kick))
					watch_sync();
				continue;
			}
			probing = mm_probing(rec);
			if (probing && (!ps || now - json_object_get_int64(ps) < MM_PROBE_MAX_MS)) {
				if (!ps) {
					ULOG_INFO("ModemManager is probing %s; its ports are not reported meanwhile\n", id);
					json_object_object_add(e, "probing_since", json_object_new_int64(now));
				}
				json_object_object_add(e, "probing", json_object_new_boolean(1));
				/* the wait starts again once MM lets go of the ports */
				json_object_object_add(e, kicks ? "last" : "since", json_object_new_int64(now));
				if (next_kick < 0 || now + (budget_override_ms ? 200 : MM_PROBE_LOOK_MS) < next_kick)
					next_kick = now + (budget_override_ms ? 200 : MM_PROBE_LOOK_MS);
				continue;
			}
			json_object_object_del(e, "probing");
			if (!probing)
				json_object_object_del(e, "probing_since");
			if (mm_reported_at(id) > from)
				from = mm_reported_at(id);
			if (now - from < wait) {
				/* no event may come to look again: MM reads on its own when the next report is due */
				if (next_kick < 0 || from + wait < next_kick)
					next_kick = from + wait;
				continue;
			}
			ULOG_WARN("ModemManager has not taken %s for %lld s; reporting its ports again (%d of %d)\n", id,
				  (now - json_object_get_int64(json_object_object_get(e, "since"))) / 1000, kicks + 1, MM_KICKS);
			mm_kicks_reported(e, kicks + 1, now);
			snprintf(detail, sizeof(detail), "ports reported again (%d of %d)", kicks + 1, MM_KICKS);
			mm_history_add(&history, id, (long long)time(NULL), now, "mm-kick", detail);
			history_dirty = true;
			mm_report_ports(id);
			mm_followups = 2;
			mm_schedule(5000);
			if (next_kick < 0 || now + (wait << 1) < next_kick)
				next_kick = now + (wait << 1);
		}
	}
	if (next_kick >= 0)
		mm_schedule((int)(next_kick - now + (budget_override_ms ? 100 : 500)));	/* an earlier read stays earlier */
}

/*
 * H18: netifd's proto modemmanager gives up when
 * ModemManager is late or loses the modem, and the interface stays down until
 * someone runs ifup. When MM takes a modem (again), interfaces with proto
 * modemmanager for that modem that netifd should run (autostart) but has down
 * are brought up. Interfaces the engine manages are left to the engine.
 */
/*
 * netifd gives up on an interface whose connect failed (proto modemmanager:
 * MM_CONNECT_FAILED, then proto_block_restart): autostart off, down until
 * someone runs ifup (bench 2026-10-16: the T99 lost its cell during a USSD and
 * stayed down, a backup channel gone for good). An interface the engine
 * manages, not taken down by the operator, is brought up again once the modem
 * is registered (one ModemManager does not hold: at once): after 30 s, then 1, 2, 5 and every 10 min; journalled.
 */
static struct uloop_timeout iface_retry_timer;

/*
 * Down by an operator's hand, not by netifd (the owner's bench, 2026-11-30: «ubus call network.interface.mm7 down», and
 * the engine raised mm7 again within 30 s, its dial holding the FM350's AT port every time). The engine's own proto turns
 * autostart off only for a configuration error (MISSING_OPTIONS, DIAL_REFUSED: proto_block_restart); off with any other
 * error, or none, is an ifdown, and the engine leaves it so. The other protos block a restart on their own errors.
 */
static bool operator_down(json_object *st)
{
	json_object *errs = json_object_object_get(st, "errors"), *as = json_object_object_get(st, "autostart");
	size_t n = errs && json_object_is_type(errs, json_type_array) ? json_object_array_length(errs) : 0;
	const char *e = n ? json_object_get_string(json_object_array_get_idx(errs, n - 1)) : NULL;

	return jstr(st, "proto") && !strcmp(jstr(st, "proto"), "medvemodem") && as && !json_object_get_boolean(as) &&
	       !json_object_get_boolean(json_object_object_get(st, "up")) &&
	       !json_object_get_boolean(json_object_object_get(st, "pending")) &&
	       !(e && (strstr(e, "MISSING_OPTIONS") || strstr(e, "DIAL_REFUSED")));
}

/* a dial of this modem stopped at once: its interface was taken down while it waited for the network */
static void dial_stop(const char *id, const char *why)
{
	int i;

	for (i = 0; i < MM_AT_JOBS; i++) {
		struct at_job *j = &at_jobs[i];

		if (!j->active || j->kind != AT_DIAL || strcmp(j->device_id, id) || j->proc.pid <= 0 || j->killed)
			continue;
		ULOG_INFO("dial %s: stopped: %s\n", id, why);
		j->killed = true;
		snprintf(j->why, sizeof(j->why), "%s", why);
		kill(-j->proc.pid, at_kill_signal());
		uloop_timeout_set(&j->kill, AT_STUCK_GRACE_MS);
	}
}

/*
 * ModemManager's interface names a USB port, not a modem: one in a port another modem left keeps the old modem's
 * interface, and both come up on it, each with its own APN (a tester's T99W175 in an EP06-E's port, 2026-12-07: mm0
 * of the gone EP06 took the T99 with the MTS APN on a Beeline SIM, mm1 lost its route, the speed test fell). The gone
 * modem's interface is taken down while another modem sits in its port; a down keeps netifd from raising it on
 * ModemManager's «available», and its own modem back in the port is raised by the retry below.
 */
static json_object *twin_parked;	/* absent device_id -> the present one in its port */
static json_object *twin_net;		/* /etc/config/network as last read, kept while its mtime and size are */
static struct stat twin_net_st;

/* the network config for port_twin_park: read again only when the file changed (the external audit of fb354160, the
 * second report: a long-gone modem in the ledger had it parsed from flash every 15 s) */
static json_object *twin_network(void)
{
	static const char *const pkgs[] = { "network", NULL };
	char path[300], err[160];
	struct stat st;

	snprintf(path, sizeof(path), "%s/network", conf_dir);
	if (stat(path, &st)) {
		json_object_put(twin_net);
		twin_net = NULL;
		return NULL;
	}
	if (!twin_net || st.st_mtim.tv_sec != twin_net_st.st_mtim.tv_sec || st.st_mtim.tv_nsec != twin_net_st.st_mtim.tv_nsec ||
	    st.st_size != twin_net_st.st_size || st.st_ino != twin_net_st.st_ino) {
		json_object *img = mm_uci_read(conf_dir, pkgs, err, sizeof(err));

		json_object_put(twin_net);
		twin_net = img ? json_object_get(json_object_object_get(img, "network")) : NULL;
		json_object_put(img);
		twin_net_st = st;
	}
	return twin_net;
}

/*
 * The present modem a gone modem's interface lands on, or NULL. ModemManager's interface names the USB port: the
 * modem now in that port with its own interface on the same device. A qmi or mbim interface names the control node:
 * the modem whose control port it is now (the owner's OPIZ3, 2026-12-14: mm7, proto qmi on /dev/cdc-wdm0, of a
 * T77 no longer plugged in, ran uqmi on the T99W175 that got cdc-wdm0 every 70 s; ModemManager lost the modem
 * each time, Modem/15 to /29 in eight minutes, and the T99 never registered). A frozen modem is not a victim.
 */
static const char *twin_victim(json_object *devs, const char *id, const char *iface, const char *proto, const char *dev,
			       json_object *net)
{
	bool node = !strcmp(proto, "qmi") || !strcmp(proto, "mbim");

	if (strcmp(proto, "modemmanager") && !node)
		return NULL;
	if (node && strncmp(dev, "/dev/", 5))
		return NULL;
	if (node) {
		json_object *brec = mm_registry_lookup_node(&registry, dev), *ctl;
		const char *bid = jstr(brec, "device_id");

		if (!bid || !strcmp(bid, id) || frozen(bid))
			return NULL;
		/* the control port only: a tty or a netdev of the same name is not what uqmi/umbim open */
		ctl = json_object_object_get(json_object_object_get(brec, "ports"), "control");
		for (size_t i = 0; ctl && i < json_object_array_length(ctl); i++) {
			const char *c = json_object_get_string(json_object_array_get_idx(ctl, i));

			if (c && !strcmp(c, dev))
				return bid;
		}
		return NULL;
	}
	json_object_object_foreach(devs, bid, bled) {
		const char *bif = jstr(bled, "interface");
		json_object *brec, *bsec;

		if (!strcmp(bid, id) || (bif && !strcmp(bif, iface)) || frozen(bid) ||
		    !(brec = mm_registry_find(&registry, bid)) || !json_object_get_boolean(json_object_object_get(brec, "present")))
			continue;
		if (bif && (bsec = json_object_object_get(net, bif)) && jstr(bsec, "device") && !strcmp(jstr(bsec, "device"), dev))
			return bid;
	}
	return NULL;
}

static void port_twin_park(json_object *devs)
{
	json_object *net;
	bool absent = false, present = false;

	if (!twin_parked)
		twin_parked = json_object_new_object();
	json_object_object_foreach(devs, aid, aled) {
		json_object *r = jstr(aled, "interface") ? mm_registry_find(&registry, aid) : NULL;

		if (jstr(aled, "interface") && !(r && json_object_get_boolean(json_object_object_get(r, "present")))) {
			if (!frozen(aid))
				absent = true;
		} else if (jstr(aled, "interface") && !frozen(aid))
			present = true;
		if (r && json_object_get_boolean(json_object_object_get(r, "present")) && json_object_object_get(twin_parked, aid))
			json_object_object_del(twin_parked, aid);	/* back: the next park is news again */
	}
	/* a modem forgotten: no ledger, nothing kept of it (the external audit of fb354160, STATE-01) */
	{
		json_object *gone = json_object_new_array();

		json_object_object_foreach(twin_parked, pid, pv) {
			(void)pv;
			if (!json_object_object_get(devs, pid))
				json_object_array_add(gone, json_object_new_string(pid));
		}
		for (size_t g = 0; g < json_object_array_length(gone); g++)
			json_object_object_del(twin_parked, json_object_get_string(json_object_array_get_idx(gone, g)));
		json_object_put(gone);
	}
	/* a modem not configured yet can be the one a gone modem's qmi/mbim interface drives: any present one counts */
	if (absent && !present) {
		json_object_object_foreach(registry.devices, rid, rrec) {
			if (json_object_get_boolean(json_object_object_get(rrec, "present")) && !frozen(rid)) {
				present = true;
				break;
			}
		}
	}
	/* a frozen modem is touched by no one: its interface is not parked, and it parks no other one */
	if (!absent || !present || !(net = twin_network()))
		return;
	json_object_object_foreach(devs, id, led) {
		const char *iface = jstr(led, "interface"), *dev, *proto, *bid;
		json_object *rec = iface ? mm_registry_find(&registry, id) : NULL, *sec, *st;
		char bidbuf[192];
		bool live;

		if (!iface || (rec && json_object_get_boolean(json_object_object_get(rec, "present"))) || frozen(id) ||
		    !(sec = json_object_object_get(net, iface)) || !(proto = jstr(sec, "proto")) || !(dev = jstr(sec, "device")))
			continue;
		if (!(bid = twin_victim(devs, id, iface, proto, dev, net)))
			continue;
		snprintf(bidbuf, sizeof(bidbuf), "%s", bid);
		bid = bidbuf;
		if (!(st = netifd_call(iface, "status")))
			continue;
		live = json_object_get_boolean(json_object_object_get(st, "up")) ||
		       json_object_get_boolean(json_object_object_get(st, "pending")) ||
		       json_object_get_boolean(json_object_object_get(st, "autostart"));
		json_object_put(st);
		if (live) {
			/* said and kept only once netifd took it down (the external audit of fb354160, IF-01: the event came before
			 * the call, whatever it answered); a refused down is tried again on the next tick */
			if (!netifd_do(iface, "down")) {
				ULOG_WARN("interface %s of %s: netifd did not take it down (%s sits in its port now); tried again\n",
					  iface, id, bid);
				continue;
			}
			ULOG_INFO("interface %s of %s taken down: %s sits in its port now (%s)\n", iface, id, bid, dev);
			if (!json_object_object_get(twin_parked, id)) {
				mm_history_add(&history, bid, (long long)time(NULL), now_mono_ms(), "iface-parked", iface);
				history_dirty = true;
			}
			json_object_object_add(twin_parked, id, json_object_new_string(bid));
		}
		/* and out of the config: taken down only, netifd started it again at the next boot before the engine ran,
		 * and it took the modem in its port first (a tester's T99W175 mm1 on an EP06-E, 2026-12-08: «сами уже будем
		 * чистить такие интерфейсы?»). The gone modem's name and settings stay; back, it gets an interface again.
		 * Busy (another change applied): the next tick */
		{
			/* the release frees the ledger's strings and changes the devices being walked: copied, and the walk
			 * ends here (one a tick) */
			char did[192], dif[64];
			json_object *r;
			const char *rs;

			snprintf(did, sizeof(did), "%s", id);
			snprintf(dif, sizeof(dif), "%s", iface);
			r = iface_drop(did, dif, false);
			rs = jstr(r, "status");
			id = did; iface = dif;

			if (rs && (!strcmp(rs, "committed") || !strcmp(rs, "unchanged"))) {
				char detail[96];

				ULOG_INFO("interface %s of %s removed: %s sits in its port now\n", iface, id, bid);
				snprintf(detail, sizeof(detail), "%s: another modem in its port", iface);
				mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "iface-removed", detail);
				history_dirty = true;
			} else if (rs && strcmp(rs, "busy")) {
				ULOG_WARN("interface %s of %s: not removed (%s: %s)\n", iface, id, rs,
					  jstr(r, "reason") ? jstr(r, "reason") : jstr(r, "error") ? jstr(r, "error") : "-");
			}
			/* the transaction refused (no «interface» in the answer): the ledger is as it was, so the walk goes on
			 * to the next modem, one stuck interface does not hold the others back (the external audit of a7e08d2b);
			 * anything else may have changed the ledger: the walk ends here */
			if (rs && strcmp(rs, "busy") && !json_object_object_get(r, "interface")) {
				json_object_put(r);
				continue;
			}
			json_object_put(r);
			return;
		}
	}
}

/*
 * Another proto modemmanager interface naming the same modem as iface and up or connecting in netifd: its name in buf.
 * ModemManager gives a modem one connection, so the first interface to connect holds it and every other one fails
 * (a tester's EP06-E, 2026-12-08). Only when the network config has such a section (netifd is asked then).
 */
static bool iface_twin_up(const char *iface, char *buf, size_t size)
{
	json_object *net = twin_network(), *me = net ? json_object_object_get(net, iface) : NULL;
	const char *dev = me ? jstr(me, "device") : NULL;

	if (!dev || !*dev || !jstr(me, "proto") || strcmp(jstr(me, "proto"), "modemmanager"))
		return false;
	json_object_object_foreach(net, name, sec) {
		json_object *st;
		bool live;

		if (!strcmp(name, iface) || !jstr(sec, ".type") || strcmp(jstr(sec, ".type"), "interface") ||
		    !jstr(sec, "proto") || strcmp(jstr(sec, "proto"), "modemmanager") || !jstr(sec, "device") ||
		    strcmp(jstr(sec, "device"), dev) || !uci_plain_name(name) || !(st = netifd_call(name, "status")))
			continue;
		live = json_object_get_boolean(json_object_object_get(st, "up")) ||
		       json_object_get_boolean(json_object_object_get(st, "pending"));
		json_object_put(st);
		if (live) {
			snprintf(buf, size, "%s", name);
			return true;
		}
	}
	return false;
}

static void iface_retry_fired(struct uloop_timeout *t)
{
	static const int wait_s[] = { 30, 60, 120, 300, 600 };
	json_object *devs = json_object_object_get(cfg.ledger, "devices");
	long long now = now_mono_ms();
	int tick = budget_override_ms ? 300 : 15000;

	if (!iface_retries)
		iface_retries = json_object_new_object();
	if (!reg_denied)
		reg_denied = json_object_new_object();
	if (!devs) {	/* the external audit of r33, #3: never a foreach on NULL */
		uloop_timeout_set(t, tick);
		return;
	}
	port_twin_park(devs);
	json_object_object_foreach(devs, id, led) {
		const char *iface = jstr(led, "interface");
		json_object *st, *rs = json_object_object_get(iface_retries, id), *mm, *dn;
		const char *reg;
		int step;
		bool blocked, unavailable, opdown, down;

		/* the operator's «Деактивировать» is over once the connection is up again (raised another way), and it was
		 * another modem's when another model sits in the port now: the record of a stick deactivated on 03.11 named a
		 * FM350 put in its port on 16.11 «отключён пользователем в LuCI» and kept the engine from raising it (the owner,
		 * 2026-11-16: «почему модем выключился в luci якобы пользователем хотя я этого не делал») */
		{
			json_object *dd = deactivated ? json_object_object_get(deactivated, id) : NULL, *dr;
			json_object *ss = sessions ? json_object_object_get(sessions, id) : NULL;
			const char *sst = jstr(ss, "state");
			/* connected after the deactivation, not the session the press is taking down this very moment */
			bool upnow = sst && !strcmp(sst, "connected") &&
				     json_object_get_int64(json_object_object_get(ss, "since")) > json_object_get_int64(json_object_object_get(dd, "at")) + 5;

			if (dd && (upnow ||
				   (jstr(dd, "vidpid") && (dr = mm_registry_find(&registry, id)) && jstr(dr, "vidpid") &&
				    strcmp(jstr(dd, "vidpid"), jstr(dr, "vidpid"))))) {
				ULOG_INFO("%s: the operator's deactivation is over (%s)\n", id,
					  upnow ? "connected again" : "another modem in the port");
				json_object_object_del(deactivated, id);
				deactivated_save();
			}
		}
		/* the network's «no» outlives the modem's disabling: after a failed connect ModemManager disables the modem,
		 * a disabled modem reports no registration, and the retry below enabled it again every ten minutes, for
		 * good (a tester's ZTE MF192, 2026-11-11: registration denied, «не поднимает», no status on the card) */
		mm = mm_devices ? json_object_object_get(mm_devices, id) : NULL;
		reg = jstr(mm, "registration");
		dn = json_object_object_get(reg_denied, id);
		if (!mm || (reg && (!strcmp(reg, "home") || !strcmp(reg, "roaming")))) {
			if (dn)
				ULOG_INFO("%s: %s, the network's refusal is over\n", id, mm ? "registered" : "gone");
			json_object_object_del(reg_denied, id);
			dn = NULL;
		} else if (reg && !strcmp(reg, "denied") && !(jstr(mm, "power_state") && !strcmp(jstr(mm, "power_state"), "low"))) {
			if (!dn) {
				dn = json_object_new_object();
				json_object_object_add(dn, "since", json_object_new_int64((long long)time(NULL)));
				json_object_object_add(reg_denied, id, dn);
				ULOG_INFO("%s: the network denied registration; connects wait %lld min between tries\n", id,
					  MM_DENIED_RETRY_MS / 60000);
				mm_history_add(&history, id, (long long)time(NULL), now, "registration-denied", NULL);
				history_dirty = true;
			}
			json_object_object_add(dn, "at", json_object_new_int64((long long)time(NULL)));
			json_object_object_add(dn, "mono", json_object_new_int64(now));
		}
		/* ModemManager let go of the modem for its eSIM (mgr_esim.c): every up meanwhile finds no modem and only climbs the
		 * steps, so the first try after the hold came 5-10 min later (the owner's DW5821e-eSIM, 2026-12-14: «после ручной
		 * проверки eSIM модем автоматом не вернулся»); the steps start afresh once ModemManager has it again */
		if (iface && esim_holds && json_object_object_get(esim_holds, id)) {
			json_object_object_del(iface_retries, id);
			continue;
		}
		/* «Приостановить управление» takes the interface down; that down is not netifd's give-up to repair (the external
		 * audit of r33, #1: a frozen modem was raised again 30 s later) */
		if (iface && frozen(id)) {
			json_object_object_del(iface_retries, id);
			continue;
		}
		/* a modem not in the router: nothing to raise, and ModemManager's interface of its port would take another
		 * modem sitting there now (port_twin_park) */
		{
			json_object *pr = iface ? mm_registry_find(&registry, id) : NULL;

			if (iface && !(pr && json_object_get_boolean(json_object_object_get(pr, "present")))) {
				json_object_object_del(iface_retries, id);
				continue;
			}
		}
		if (!iface || (deactivated && json_object_object_get(deactivated, id)) || rec_busy(id) || job_is_active() ||
		    reload_is_running() || !(st = netifd_call(iface, "status"))) {
			if (iface && deactivated && json_object_object_get(deactivated, id))
				json_object_object_del(iface_retries, id);
			continue;
		}
		/* down and not trying: netifd turned autostart off after a failed connect; or kept it on but gave up while
		 * ModemManager was not running yet, and ModemManager, holding the modem now, keeps it disabled until a
		 * connect (2026-11-04, a ZTE MF100 on a Nokia: «Подключение…» for good, autostart still on) */
		opdown = operator_down(st);
		blocked = !json_object_get_boolean(json_object_object_get(st, "up")) &&
			  !json_object_get_boolean(json_object_object_get(st, "pending")) &&
			  ((json_object_object_get(st, "autostart") && !json_object_get_boolean(json_object_object_get(st, "autostart"))) ||
			   (jstr(mm, "state") && !strcmp(jstr(mm, "state"), "disabled")));
		/* unavailable to netifd while ModemManager holds the modem: the monitor that would make it available again
		 * cannot find a modem it gave no physdev, and misses one it took again (a tester's EP06-E, 2026-12-08: a setup
		 * during its reprobe after a reset found no modem, marked mm0 unavailable, and NO_DEVICE answered every up
		 * with the modem registered); a modem in ModemManager's «failed» state is left as it is */
		unavailable = json_object_object_get(st, "available") &&
			      !json_object_get_boolean(json_object_object_get(st, "available")) &&
			      mm && !(jstr(mm, "state") && !strcmp(jstr(mm, "state"), "failed")) &&
			      !strcmp(jstr(st, "proto") ? jstr(st, "proto") : "", "modemmanager");
		/* autostart kept on, the modem registered: still nothing comes up while netifd holds it unavailable */
		if (unavailable && !json_object_get_boolean(json_object_object_get(st, "up")) &&
		    !json_object_get_boolean(json_object_object_get(st, "pending")))
			blocked = true;
		down = !json_object_get_boolean(json_object_object_get(st, "up"));
		json_object_put(st);
		/* written for the other composition (r50, the owner's DW5821e: mm7 proto mbim on a QMI port, netifd's umbim
		 * pending on it for good, never «given up»): written again whether netifd still tries or not */
		if (down && !opdown && !job_is_active() && !rec_busy(id) && registry.devices &&
		    iface_rebuild_if_unusable(json_object_object_get(registry.devices, id), id, iface, now)) {
			json_object_object_del(iface_retries, id);
			continue;
		}
		if (opdown) {
			dial_stop(id, "its interface was taken down");
			json_object_object_del(iface_retries, id);
			continue;
		}
		if (!blocked) {
			json_object_object_del(iface_retries, id);
			continue;
		}
		step = rs ? json_object_get_int(json_object_object_get(rs, "step")) : 0;
		if (!rs) {
			rs = json_object_new_object();
			json_object_object_add(rs, "step", json_object_new_int(0));
			json_object_object_add(rs, "next", json_object_new_int64(now + (budget_override_ms ? 500 : wait_s[0] * 1000)));
			json_object_object_add(iface_retries, id, rs);
			continue;
		}
		/* registered, or held by ModemManager and disabled: it enables a modem only on a connect, so a registration
		 * would never come (2026-11-04, a ZTE MF100 on a Nokia: netifd started mm0 before ModemManager ran and gave
		 * up; ModemManager took the modem two minutes later and kept it disabled: «Подключение…» for good) */
		/* a modem ModemManager does not hold (the engine's own AT dial, a router-mode stick) has no registration of its
		 * to wait for: its dial asks the network itself, so it is brought up again on the same steps (the owner's FM350,
		 * r26 2026-11-27: refused once at the engine's start, its mm7 was never retried: «единожды сломавшись не чинится») */
		if (now < json_object_get_int64(json_object_object_get(rs, "next")) ||
		    (mm && (!reg || (strcmp(reg, "home") && strcmp(reg, "roaming"))) &&
		     !(jstr(mm, "state") && !strcmp(jstr(mm, "state"), "disabled"))))
			continue;
		/* refused by the network: a try every half an hour (a SIM unblocked, roaming allowed), not every ten minutes */
		if (dn && now - json_object_get_int64(json_object_object_get(dn, "mono")) <
			  (budget_override_ms ? 3000 : MM_DENIED_RETRY_MS))
			continue;
		/* a protocol netifd has not loaded: every up is NO_DEVICE until the router restarts */
		if (proto_unknown_say(id, iface)) {
			json_object_object_add(rs, "next", json_object_new_int64(now + IFACE_REBUILD_EVERY_MS));
			continue;
		}
		/* broken as configured (no device: netifd's NO_DEVICE every time): written again, not brought up again as it is */
		if (!job_is_active() && !rec_busy(id) && registry.devices &&
		    iface_rebuild_if_unusable(json_object_object_get(registry.devices, id), id, iface, now)) {
			json_object_object_add(rs, "next", json_object_new_int64(now + IFACE_REBUILD_EVERY_MS));
			continue;
		}
		{
			char detail[64];

			snprintf(detail, sizeof(detail), "%s, try %d", iface, step + 1);
			ULOG_INFO("interface %s of %s: netifd gave up after a failed connect; up again (try %d)\n", iface, id, step + 1);
			mm_history_add(&history, id, (long long)time(NULL), now, "interface-retry", detail);
			history_dirty = true;
			if (unavailable && netifd_set_available(iface))
				ULOG_INFO("interface %s of %s: marked available for netifd (ModemManager holds the modem)\n",
					  iface, id);
			iface_raise(id, iface);
		}
		step++;
		json_object_object_add(rs, "step", json_object_new_int(step));
		json_object_object_add(rs, "next", json_object_new_int64(now + (budget_override_ms ? 1000 :
					wait_s[step < 5 ? step : 4] * 1000LL)));
	}
	uloop_timeout_set(t, tick);
}

static json_object *ifup_pending;	/* device_id -> true */
static struct uloop_timeout ifup_timer;

static void ifup_run(struct uloop_timeout *t)
{
	static const char *const pkgs[] = { "network", NULL };
	json_object *img, *net, *ledgers = json_object_object_get(cfg.ledger, "devices");
	char err[160];

	(void)t;
	if (!ifup_pending)
		return;
	img = mm_uci_read(conf_dir, pkgs, err, sizeof(err));
	net = json_object_object_get(img, "network");
	json_object_object_foreach(ifup_pending, id, v) {
		json_object *mm = mm_devices ? json_object_object_get(mm_devices, id) : NULL;
		const char *dev = jstr(mm, "device");
		(void)v;

		if (!dev || !net)
			continue;
		json_object_object_foreach(net, name, sec) {
			char key[128];
			json_object *st, *up, *autostart;
			bool engine = false;

			if (!jstr(sec, ".type") || strcmp(jstr(sec, ".type"), "interface") || !jstr(sec, "proto") ||
			    strcmp(jstr(sec, "proto"), "modemmanager") || !jstr(sec, "device") ||
			    (strcmp(jstr(sec, "device"), dev) && (!jstr(mm, "lookup") || strcmp(jstr(sec, "device"), jstr(mm, "lookup")))))
				continue;
			snprintf(key, sizeof(key), "network.%s", name);
			json_object_object_foreach(ledgers, lid, led) {
				(void)lid;
				engine = engine || json_object_object_get(json_object_object_get(led, "sections"), key);
			}
			if (engine || !(st = netifd_call(name, "status")))
				continue;
			up = json_object_object_get(st, "up");
			autostart = json_object_object_get(st, "autostart");
			if (!json_object_get_boolean(up) && autostart && json_object_get_boolean(autostart) &&
			    !json_object_get_boolean(json_object_object_get(st, "pending"))) {
				ULOG_INFO("ModemManager holds %s again; netifd had given up on %s, bringing it up\n", id, name);
				mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "ifup", name);
				history_dirty = true;
				netifd_do(name, "up");
			}
			json_object_put(st);
		}
	}
	json_object_put(img);
	json_object_put(ifup_pending);
	ifup_pending = NULL;
}

void ifup_after_take(const char *id)
{
	if (!ifup_pending)
		ifup_pending = json_object_new_object();
	json_object_object_add(ifup_pending, id, json_object_new_boolean(1));
	ifup_timer.cb = ifup_run;
	uloop_timeout_set(&ifup_timer, budget_override_ms ? 500 : 3000);	/* let netifd see MM first */
}

/* ---- the modem's network interface: checked and repaired (spec 17, F9, F10) ----
 *
 * Every proto modemmanager interface that serves a present modem is checked
 * after discovery passes and ModemManager reads: its device must be the
 * modem's current sysfs path (H618 numbers its USB buses in boot order, so a
 * path written on one boot names nothing on the next: F9), and it must be in
 * a firewall zone (an interface outside every zone gets no NAT: the router
 * reaches the internet, its clients do not: F10). A user's interface (the
 * image's "modem", another package's, one made by hand) is repaired with single
 * UCI ops that apply only while the old value is still there; it joins "wan"
 * only when it is in no zone (never moved out of another one). The engine's
 * own interface is repaired by its transaction (ledger kept). Then the
 * changed packages are reloaded and the interface brought up. Findings are
 * served per device as "netif"; -L 0 (UCI core.repair_interfaces 0)
 * keeps them reported only.
 */
static int repair_ifaces = 1;
/* iface_checks: device_id -> [{name, engine, zone, findings, repaired}], declared above */
static json_object *iface_tried;	/* "<id>|<generation>|<iface>" -> true: one repair try each */
static struct uloop_timeout iface_timer;

static bool path_exists(const char *path)
{
	struct stat st;

	return !stat(path, &st);
}

/* the modem's sysfs device path now: ModemManager's, else the registry's USB device */
static const char *current_path(const char *id, json_object *rec, char *buf, size_t size)
{
	json_object *mm = mm_devices ? json_object_object_get(mm_devices, id) : NULL;
	const char *att = jstr(rec, "attachment_id");
	char link[PATH_MAX];

	if (jstr(mm, "lookup"))		/* no physdev from ModemManager: netifd finds it by its object (mmgr.c) */
		return jstr(mm, "lookup");
	if (jstr(mm, "device"))
		return jstr(mm, "device");
	if (!att || strncmp(att, "usb:", 4))
		return NULL;
	snprintf(link, sizeof(link), "%s/%s", SYS_USB, att + 4);
	if (size < PATH_MAX || !realpath(link, buf))
		return NULL;
	/* the form netifd and ModemManager use (a no-op on the router; tests have their sysfs elsewhere) */
	if (realpath(SYS_DEVICES, link) && strcmp(link, "/sys/devices") && !strncmp(buf, link, strlen(link)) &&
	    buf[strlen(link)] == '/') {
		char rest[PATH_MAX];

		snprintf(rest, sizeof(rest), "%s", buf + strlen(link));
		snprintf(buf, size, "/sys/devices%s", rest);
	}
	return buf;
}

void metrics_note(json_object *net)
{
	json_object *m = json_object_new_object();

	json_object_object_foreach(net, sec, val) {
		const char *t = jstr(val, ".type"), *v = jstr(val, "metric");

		/* no metric is netifd's 0: such an interface beats every 10, 20, 30 the priority gives (bench 2026-10-20: a
		 * cdc_ether dongle on its own interface carried the traffic, and «Сделать основным» never showed elsewhere) */
		if (t && !strcmp(t, "interface"))
			json_object_object_add(m, sec, json_object_new_int(v && *v ? atoi(v) : 0));
	}
	json_object_put(iface_metrics);
	iface_metrics = m;
}

/* the router's own uplinks (a wired WAN) of the network config, the modems' interfaces left out */
json_object *wired_now(json_object *net)
{
	json_object *skip = json_object_new_array(), *w, *leds = json_object_object_get(cfg.ledger, "devices");

	if (leds) {
		json_object_object_foreach(leds, id, led) {
			(void)id;
			if (jstr(led, "interface"))
				json_object_array_add(skip, json_object_new_string(jstr(led, "interface")));
		}
	}
	if (iface_checks) {
		json_object_object_foreach(iface_checks, id2, list) {
			(void)id2;
			for (size_t i = 0; json_object_is_type(list, json_type_array) && i < json_object_array_length(list); i++)
				if (jstr(json_object_array_get_idx(list, i), "name"))
					json_object_array_add(skip, json_object_new_string(jstr(json_object_array_get_idx(list, i), "name")));
		}
	}
	if (!net) {
		/* read now: the operator's own edit of the network (a wan6 added) shows at once */
		static const char *const pkgs[] = { "network", NULL };
		char err[160];
		json_object *img = mm_uci_read(conf_dir, pkgs, err, sizeof(err));

		w = mm_netcfg_wired(json_object_object_get(img, "network"), skip);
		json_object_put(img);
	} else {
		w = mm_netcfg_wired(net, skip);
	}
	json_object_put(skip);
	return w;
}

static void add_package(json_object *pk, const char *name)
{
	size_t i;

	for (i = 0; i < json_object_array_length(pk); i++)
		if (!strcmp(json_object_get_string(json_object_array_get_idx(pk, i)), name))
			return;
	json_object_array_add(pk, json_object_new_string(name));
}

/*
 * A router-mode modem's DHCP interface names the kernel's network device (usb0, usb1), and the kernel names them in the
 * order the sticks come up (bench 2026-10-20: a UFI moved to another port came up after the E3372; the two swapped
 * usb0 and usb1, each modem's interface carried the other one's traffic, the E3372's recovery restarted the UFI's
 * session, and a leftover interface of the UFI's old port held the E3372's device). The interface follows its
 * modem's device now: an absent modem's interface naming this one's device is released first, then this modem's own
 * is rewritten by its transaction. Once per modem and generation and device, as the other repairs.
 */
#define MM_SQUAT_GRACE_S 180
static long long squat_wait_ms;	/* a release put off by the grace: iface_run looks again then */

/* a hand-set device that is provably wrong: a netdev that does not exist or is another present modem's, any /dev node
 * (it is not this modem's: the planner names another). A bridge or a VLAN the operator put there stays theirs */
static bool device_provably_wrong(const char *id, const char *was)
{
	char path[PATH_MAX];

	if (!was || !*was)
		return false;
	if (!strncmp(was, "/dev/", 5))
		return true;
	snprintf(path, sizeof(path), "%s/%s", SYS_NET, was);
	if (access(path, F_OK))
		return true;
	json_object_object_foreach(registry.devices, oid, orec) {
		json_object *nets = json_object_object_get(json_object_object_get(orec, "ports"), "net");
		size_t n;

		if (!strcmp(oid, id) || !json_object_get_boolean(json_object_object_get(orec, "present")))
			continue;
		for (n = 0; nets && n < json_object_array_length(nets); n++)
			if (!strcmp(json_object_get_string(json_object_array_get_idx(nets, n)), was))
				return true;
	}
	return false;
}

/*
 * A repair is tried once per modem, attachment and device (HANDOFF 200 item 11: a refused one ran again on every pass),
 * but a transaction that failed for a passing reason (the configuration lock taken, a write that did not go) is tried
 * again a minute later, at most MM_REPAIR_TRIES times (an audit of r181, D-03: it waited for the next replug). A refusal
 * of the planner (nothing to write, the operator's field) stays final.
 */
#define MM_REPAIR_TRIES 5
#define MM_REPAIR_BACKOFF_MS 60000LL

static bool repair_due(const char *key)
{
	json_object *v = json_object_object_get(iface_tried, key);

	if (!v)
		return true;
	if (json_object_is_type(v, json_type_boolean))
		return false;
	return now_mono_ms() >= json_object_get_int64(json_object_object_get(v, "at"));
}

static void repair_done(const char *key, json_object *r)
{
	json_object *v = json_object_object_get(iface_tried, key), *n;
	int tries = v && json_object_is_type(v, json_type_object) ? json_object_get_int(json_object_object_get(v, "tries")) : 0;

	if (strcmp(status_of(r), "failed") || tries + 1 >= MM_REPAIR_TRIES) {
		json_object_object_add(iface_tried, key, json_object_new_boolean(1));
		return;
	}
	{
		long long backoff = getenv("MEDVEMODEM_REPAIR_BACKOFF_MS") ? atoll(getenv("MEDVEMODEM_REPAIR_BACKOFF_MS")) : MM_REPAIR_BACKOFF_MS;

		n = json_object_new_object();
		json_object_object_add(n, "tries", json_object_new_int(tries + 1));
		json_object_object_add(n, "at", json_object_new_int64(now_mono_ms() + backoff));
		json_object_object_add(iface_tried, key, n);
		if (!squat_wait_ms || backoff + 1000 < squat_wait_ms)
			squat_wait_ms = backoff + 1000;	/* iface_run looks again then */
	}
}

static void netdev_repair(json_object *img, const char *id, json_object *rec, json_object *pk, json_object *ups)
{
	json_object *nets = json_object_object_get(json_object_object_get(rec, "ports"), "net"), *chk, *sq;
	json_object *ledgers = json_object_object_get(cfg.ledger, "devices");
	const char *net = nets && json_object_array_length(nets) ? json_object_get_string(json_object_array_get_idx(nets, 0)) : NULL;
	char key[240];
	size_t i, k;

	if (!net || !repair_ifaces)
		return;
	{
		/* the device the planner would write now (the netdev, the AT dial's netdev, a control node, a tty): whatever
		 * the kernel numbered anew is compared with it (the owner, 2026-11-09: «не только на fm350 случай») */
		json_object *arg = desire_arg(rec), *plan = desire(arg, img, ledgers), *secs, *f = NULL;
		const char *mine = ledgers ? jstr(json_object_object_get(ledgers, id), "interface") : NULL;

		if (mine && (secs = json_object_object_get(json_object_object_get(plan, "desired"), "sections"))) {
			char key[64];

			snprintf(key, sizeof(key), "network.%s", mine);
			f = json_object_object_get(json_object_object_get(secs, key), "fields");
		}
		chk = mm_netcfg_netdev_check(img, ledgers, id, net, jstr(f, "device"));
		json_object_put(plan);
		json_object_put(arg);
	}
	sq = json_object_object_get(chk, "squatters");
	for (i = 0; i < json_object_array_length(sq); i++) {
		const char *other = json_object_get_string(json_object_array_get_idx(sq, i));
		json_object *orec = json_object_object_get(registry.devices, other), *r, *rp;
		char detail[200];

		/* a present modem naming this device is stale itself and gets its own device on its own turn */
		if (orec && json_object_get_boolean(json_object_object_get(orec, "present")))
			continue;
		/* not in the first minutes after a start, while the sticks are still coming up: a later pass releases it (a
		 * tester's OPiZ3, 2026-11-09, r175: the M150-4 came up seconds after the FM350, its mm5 named the FM350's new
		 * eth3 and was released while the stick was on its way; mm5 kept only its hand-set fields) */
		{
			/* by the monotonic clock (a router without an RTC jumps years at its first NTP answer), and a look is
			 * asked for when the wait is over: nothing else may bring one (regression review 2026-11-11). Each
			 * collision of an absent modem and a device has its own wait from when it was first seen, at a start or
			 * hours later at a replug (an audit of r181, D-02: one wait for the engine's whole life) */
			static json_object *seen;
			char sk[300];
			long long grace = (getenv("MEDVEMODEM_SQUAT_GRACE_S") ? atoll(getenv("MEDVEMODEM_SQUAT_GRACE_S")) : MM_SQUAT_GRACE_S) * 1000LL;
			long long first, now = now_mono_ms();

			if (!seen)
				seen = json_object_new_object();
			snprintf(sk, sizeof(sk), "%s|%s", other, net);
			if (!json_object_object_get(seen, sk)) {
				/* a day's old ones go: the map stays small */
				json_object *drop = json_object_new_array();
				size_t q;

				json_object_object_foreach(seen, ok, ov)
					if (now - json_object_get_int64(ov) > 86400000LL)
						json_object_array_add(drop, json_object_new_string(ok));
				for (q = 0; q < json_object_array_length(drop); q++)
					json_object_object_del(seen, json_object_get_string(json_object_array_get_idx(drop, q)));
				json_object_put(drop);
				json_object_object_add(seen, sk, json_object_new_int64(now));
			}
			first = json_object_get_int64(json_object_object_get(seen, sk));
			if (now - first < grace) {
				long long left = first + grace - now + 1000;

				if (!squat_wait_ms || left < squat_wait_ms)
					squat_wait_ms = left;
				continue;
			}
		}
		/* "<id>|<generation>|…": map_retain keeps a key while its modem's attachment lasts (HANDOFF 200 item 11:
		 * "squat|…" read as a device id was wiped each pass, so a refused repair ran again on every one) */
		snprintf(key, sizeof(key), "%s|%lld|squat|%s|%s", id, (long long)json_object_get_int64(json_object_object_get(rec, "generation")),
			 other, net);
		if (!repair_due(key))
			continue;
		r = mm_cfgtxn_run(&cfg, other, NULL, NULL, false, now_mono_ms());
		repair_done(key, r);
		snprintf(detail, sizeof(detail), "the interface of an absent modem named %s, now this modem's: released (%s)", net, status_of(r));
		ULOG_WARN("%s: %s\n", other, detail);
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "iface-repair", detail);
		history_dirty = true;
		config_note(r, "release");
		if (!strcmp(status_of(r), "committed"))
			for (k = 0; (rp = json_object_object_get(r, "packages")) && k < json_object_array_length(rp); k++)
				add_package(pk, json_object_get_string(json_object_array_get_idx(rp, k)));
		json_object_put(r);
	}
	if (jstr(chk, "stale")) {
		snprintf(key, sizeof(key), "%s|%lld|netdev|%s", id, (long long)json_object_get_int64(json_object_object_get(rec, "generation")), net);
		if (repair_due(key)) {
			json_object *arg = desire_arg(rec), *r, *rp;
			char detail[200];

			/* the stale value is taken back whoever wrote it (a tester's OPiZ3, 2026-11-09: mm3's device set to eth2 by
			 * hand, the next boot named the FM350 eth3, and the repair said «unchanged»: the field was the user's) */
			{
				const char *was = jstr(json_object_object_get(json_object_object_get(img, "network"), jstr(chk, "stale")), "device");
				json_object *env = json_object_object_get(arg, "env");

				if (!env) {
					env = json_object_new_object();
					json_object_object_add(arg, "env", env);
				}
				if (device_provably_wrong(id, was))
					json_object_object_add(env, "stale_device", json_object_new_string(was));
			}
			r = mm_cfgtxn_run(&cfg, id, desire, arg, false, now_mono_ms());
			repair_done(key, r);
			snprintf(detail, sizeof(detail), "%s: network device %s (the kernel names the sticks in the order they come up): %s",
				 jstr(chk, "stale"), net, status_of(r));
			ULOG_WARN("interface of %s repaired: %s\n", id, detail);
			mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "iface-repair", detail);
			history_dirty = true;
			config_note(r, "repair");
			if (!strcmp(status_of(r), "committed")) {
				for (k = 0; (rp = json_object_object_get(r, "packages")) && k < json_object_array_length(rp); k++)
					add_package(pk, json_object_get_string(json_object_array_get_idx(rp, k)));
				json_object_array_add(ups, json_object_new_string(id));
			}
			json_object_put(arg);
			json_object_put(r);
		}
	}
	json_object_put(chk);
}

static void iface_run(struct uloop_timeout *t)
{
	static const char *const pkgs[] = { "network", "firewall", NULL };
	json_object *img, *pk, *ups, *paths;
	char err[160];

	(void)t;
	if (!registry.devices)
		return;
	if (reload_is_running() || job_is_active() || pending_release_active() || rec_is_active()) {
		uloop_timeout_set(&iface_timer, 2000);	/* someone else is changing things: look after */
		return;
	}
	if (!(img = mm_uci_read(conf_dir, pkgs, err, sizeof(err))))
		return;
	metrics_note(json_object_object_get(img, "network"));
	pk = json_object_new_array();
	ups = json_object_new_array();
	if (!iface_checks)
		iface_checks = json_object_new_object();
	if (!iface_tried)
		iface_tried = json_object_new_object();
	foreign_retain(registry.devices);
	/* the present modems' paths: an interface left on a hub is moved only to the one modem behind it */
	paths = json_object_new_array();
	json_object_object_foreach(registry.devices, pid, prec) {
		char pbuf[PATH_MAX];
		const char *pp;

		if (json_object_get_boolean(json_object_object_get(prec, "present")) && (pp = current_path(pid, prec, pbuf, sizeof(pbuf))))
			json_object_array_add(paths, json_object_new_string(pp));
	}
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *res, *ledgers = json_object_object_get(cfg.ledger, "devices");
		char buf[PATH_MAX];
		const char *path;
		size_t i, k;

		if (!json_object_get_boolean(json_object_object_get(rec, "present")) ||
		    !(path = current_path(id, rec, buf, sizeof(buf)))) {
			json_object_object_del(iface_checks, id);
			continue;
		}
		foreign_note(id, rec, json_object_object_get(img, "network"), ledgers);
		/* the user's own interface by any match config_plan uses (its netdev too: a router-mode stick's `device usb0`,
		 * a tester's MF833V 2026-11-08, read «no interface» on its card while config_plan named mm1) */
		{
			json_object *sv = served(rec);
			const char *ui = mm_netcfg_user_interface(sv, json_object_object_get(img, "network"), ledgers);

			if (!user_ifaces)
				user_ifaces = json_object_new_object();
			if (ui)
				json_object_object_add(user_ifaces, id, json_object_new_string(ui));
			else
				json_object_object_del(user_ifaces, id);
			json_object_put(sv);
		}
		{
			json_object *mmr = mm_devices ? json_object_object_get(mm_devices, id) : NULL;

			res = mm_netcfg_repair(img, ledgers, path, path_exists, paths, jstr(mmr, "lookup") ? jstr(mmr, "device") : NULL);
		}
		for (i = 0; i < json_object_array_length(res); i++) {
			json_object *it = json_object_array_get_idx(res, i), *ops = json_object_object_get(it, "ops");
			json_object *repaired = json_object_new_array(), *prev;
			const char *name = jstr(it, "name");
			char key[200], *prev_why;

			snprintf(key, sizeof(key), "%s|%lld|%s", id,
				 (long long)json_object_get_int64(json_object_object_get(rec, "generation")), name);
			/* true: tried; a string: refused for that reason, tried again after the next read */
			prev = json_object_object_get(iface_tried, key);
			if (!repair_ifaces || !json_object_array_length(json_object_object_get(it, "findings")) ||
			    json_object_is_type(prev, json_type_boolean)) {
				json_object_object_add(it, "repaired", repaired);
				json_object_object_del(it, "ops");
				continue;
			}
			prev_why = prev ? strdup(json_object_get_string(prev)) : NULL;	/* prev goes with the next line */
			json_object_object_add(iface_tried, key, json_object_new_boolean(1));
			if (!json_object_get_boolean(json_object_object_get(it, "engine"))) {
				free(prev_why);
				prev_why = NULL;
			}
			if (json_object_get_boolean(json_object_object_get(it, "engine"))) {
				char sk[128];

				/* another modem's interface (its ledger, not this one's) is not this modem's to rewrite: a transaction
				 * for this id would only build this modem a new interface (the owner's r23 bench: a HiLink moved behind
				 * the hub of an absent modem's port read that modem's mm1 as a «hub-device» repair; its run gave the
				 * stick a new mm14 before its IMEI was read, and reloaded the network) */
				snprintf(sk, sizeof(sk), "network.%s", name);
				if (!json_object_object_get(json_object_object_get(json_object_object_get(ledgers, id), "sections"), sk)) {
					json_object_object_add(iface_tried, key, json_object_new_string("another modem's interface"));
					free(prev_why);
					json_object_object_add(it, "repaired", repaired);
					json_object_object_del(it, "ops");
					continue;
				}
				/* our own interface: the transaction rewrites it and keeps the ledger; a stale device is taken back
				 * even when someone else wrote it (env stale_device) */
				json_object *arg = desire_arg(rec), *r;

				if (jstr(it, "stale_device"))
					json_object_object_add(json_object_object_get(arg, "env"), "stale_device",
							       json_object_new_string(jstr(it, "stale_device")));
				r = mm_cfgtxn_run(&cfg, id, desire, arg, false, now_mono_ms());
				json_object *rp = json_object_object_get(r, "packages");

				if (!strcmp(status_of(r), "refused")) {
					/* not yet (bench 2026-10-09: the bus number changed and ModemManager had not
					 * built the modem at the first passes): tried again after the next read */
					const char *why = jstr(r, "reason") ? jstr(r, "reason") : "not yet";

					if (!prev_why || strcmp(prev_why, why))
						ULOG_INFO("interface %s of %s: repair waits: %s\n", name, id, why);
					json_object_object_add(iface_tried, key, json_object_new_string(why));
					free(prev_why);
					json_object_put(arg);
					json_object_put(r);
					json_object_object_add(it, "repaired", repaired);
					json_object_object_del(it, "ops");
					continue;
				}
				free(prev_why);
				/* what was wrong, said with it: each repair costs a network reload, Wi-Fi included (the owner's boot,
				 * 2026-10-21: mm1 and mm0 repaired at every start, the log did not say why) */
				ULOG_WARN("interface %s of %s: repaired by a transaction (%s): %s\n", name, id,
					  json_object_to_json_string_ext(json_object_object_get(it, "findings"), JSON_C_TO_STRING_PLAIN),
					  status_of(r));
				config_note(r, "repair");
				if (!strcmp(status_of(r), "committed")) {
					for (k = 0; rp && k < json_object_array_length(rp); k++)
						add_package(pk, json_object_get_string(json_object_array_get_idx(rp, k)));
					json_object_array_add(repaired, json_object_new_string("transaction"));
					json_object_array_add(ups, json_object_new_string(id));
				}
				json_object_put(arg);
				json_object_put(r);
			} else if (ops && json_object_array_length(ops)) {
				json_object *checked = mm_cfg_check(img, ops), *apply = json_object_object_get(checked, "apply");

				if (apply && json_object_array_length(apply) &&
				    !mm_uci_apply(conf_dir, cfg.savedir, apply, err, sizeof(err))) {
					for (k = 0; k < json_object_array_length(apply); k++) {
						json_object *op = json_object_array_get_idx(apply, k);
						const char *what = !strcmp(jstr(op, "package"), "network") ? "device" : "wan-zone";
						char detail[160];

						mm_cfg_simulate(img, op);
						add_package(pk, jstr(op, "package"));
						json_object_array_add(repaired, json_object_new_string(what));
						snprintf(detail, sizeof(detail), "%s: %s", name, !strcmp(what, "device") ?
							 "device path of this boot" : "joined the wan zone");
						ULOG_WARN("interface %s of %s repaired: %s\n", name, id, detail);
						mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "iface-repair", detail);
						history_dirty = true;
					}
					json_object_array_add(ups, json_object_new_string(id));
				} else if (apply && json_object_array_length(apply)) {
					ULOG_ERR("interface %s of %s: repair failed: %s\n", name, id, err);
				}
				json_object_put(checked);
			}
			json_object_object_add(it, "repaired", repaired);
			json_object_object_del(it, "ops");
		}
		netdev_repair(img, id, rec, pk, ups);
		json_object_object_add(iface_checks, id, res);
	}
	if (json_object_array_length(pk)) {
		size_t i;

		reload_start(pk);
		for (i = 0; i < json_object_array_length(ups); i++)
			ifup_after_take(json_object_get_string(json_object_array_get_idx(ups, i)));
	}
	json_object_put(pk);
	json_object_put(ups);
	json_object_put(paths);
	json_object_put(img);
	if (squat_wait_ms > 0) {	/* a release the start's grace put off (netdev_repair) */
		uloop_timeout_set(&iface_timer, (int)squat_wait_ms);
		squat_wait_ms = 0;
	}
	auto_connect_sync();	/* it waits for this read: an operator's own interface is known now */
}

void iface_sync(void)
{
	/* a pending look stays: reads in a row (the signal history's, every minute) must not push it away for good */
	if (iface_timer.pending)
		return;
	iface_timer.cb = iface_run;
	uloop_timeout_set(&iface_timer, budget_override_ms ? 200 : 2000);	/* MM's read settles first */
}

/* ---- emergency ModemManager restart: by the operator only (H16 revised 2026-10-09) ----
 *
 * The engine never restarts ModemManager on its own: it disturbs every modem on the
 * router. The operator may, when ModemManager hangs. `restart` of the init script starts
 * the new daemon while the old one still holds its D-Bus name, and ModemManager then
 * stays away for about 95 s (H16); so: stop, wait until the old
 * process is gone, start. Once in 5 min at most; automatic recovery waits 3 min after it.
 */
#define MM_RESTART_MIN_GAP_MS (5 * 60000)
#define MM_EMPTY_FRESH_MS 30000		/* how old the read that found ModemManager empty may be for its restart */
#define MM_RESTART_QUIET_MS 180000
#define MM_RESTART_TIMEOUT_MS 90000
const char *mm_init_path = "/etc/init.d/modemmanager";
static struct {
	bool running;
	struct uloop_process proc;
	struct uloop_timeout kill;
	long long started, finished;	/* monotonic ms, -1: never */
	long long at, done_at;		/* wall clock */
	int status;			/* exit status of the init script's start, -1: killed */
} mmr = { .started = -1, .finished = -1 };

static const char mmr_script[] =
	"i=$1; p=$2\n"
	"\"$i\" stop >/dev/null 2>&1\n"
	"n=0; while pidof \"$p\" >/dev/null 2>&1 && [ $n -lt 30 ]; do sleep 1; n=$((n+1)); done\n"
	"if pidof \"$p\" >/dev/null 2>&1; then kill -9 $(pidof \"$p\") 2>/dev/null; sleep 1; fi\n"
	"\"$i\" start >/dev/null 2>&1\n";

static json_object *mmr_status(void)
{
	json_object *o;

	if (mmr.started < 0)
		return NULL;
	o = json_object_new_object();
	json_object_object_add(o, "state", json_object_new_string(mmr.running ? "running" : mmr.status == 0 ? "done" : "failed"));
	json_object_object_add(o, "at", json_object_new_int64(mmr.at));
	json_object_object_add(o, "finished_at", mmr.running ? NULL : json_object_new_int64(mmr.done_at));
	json_object_object_add(o, "next_allowed_s", json_object_new_int64(
		now_mono_ms() - mmr.started >= MM_RESTART_MIN_GAP_MS ? 0 : (MM_RESTART_MIN_GAP_MS - (now_mono_ms() - mmr.started)) / 1000));
	return o;
}

/* automatic recovery holds off while ModemManager restarts and settles */
bool mmr_quiet(long long now)
{
	return mmr.running || (mmr.finished >= 0 && now - mmr.finished < MM_RESTART_QUIET_MS);
}
long long mmr_quiet_until(long long now)
{
	return mmr.running ? now + 10000 : mmr.finished + MM_RESTART_QUIET_MS;
}

static void mmr_journal(const char *kind, const char *detail)
{
	if (!registry.devices)
		return;
	json_object_object_foreach(registry.devices, id, rec) {
		if (json_object_get_boolean(json_object_object_get(rec, "present")))
			mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), kind, detail);
	}
	history_dirty = true;
}

static void mmr_kill(struct uloop_timeout *t)
{
	(void)t;
	if (mmr.running && mmr.proc.pid > 0)
		kill(-mmr.proc.pid, SIGKILL);
}

static void mmr_exited(struct uloop_process *p, int ret)
{
	char detail[64];

	(void)p;
	uloop_timeout_cancel(&mmr.kill);
	mmr.running = false;
	mmr.finished = now_mono_ms();
	mmr.done_at = (long long)time(NULL);
	mmr.status = WIFEXITED(ret) ? WEXITSTATUS(ret) : -1;
	snprintf(detail, sizeof(detail), mmr.status == 0 ? "started again" : "init script status %d", mmr.status);
	ULOG_WARN("ModemManager restart: %s\n", detail);
	mmr_journal("mm-restart-end", detail);
	/* inhibitions ended with the old daemon: take them up again at once, without the back-off */
	inhibits_rearm_after_mm_restart();
	/* the modems come back through mm-add, which also brings their interfaces up (H18) */
	mm_followups = 2;
	mm_schedule(5000);
}

static const struct blobmsg_policy mmr_policy[] = {
	{ .name = "confirm", .type = BLOBMSG_TYPE_BOOL },
	{ .name = "reason", .type = BLOBMSG_TYPE_STRING },
};

static int mmr_reply(struct ubus_context *ctx, struct ubus_request_data *req, const char *result, const char *why, long long retry_s)
{
	json_object *o = json_object_new_object();
	int rc;

	json_object_object_add(o, "result", json_object_new_string(result));
	if (why)
		json_object_object_add(o, "why", json_object_new_string(why));
	if (retry_s > 0)
		json_object_object_add(o, "retry_s", json_object_new_int64(retry_s));
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

static int mmr_start(const char *detail);

static int m_mm_restart(struct ubus_context *ctx, struct ubus_object *obj,
			struct ubus_request_data *req, const char *method, struct blob_attr *msg)
{
	struct blob_attr *tb[2];
	char reason[80] = "", detail[120];
	long long now = now_mono_ms();

	(void)obj; (void)method;
	blobmsg_parse(mmr_policy, 2, tb, blob_data(msg), blob_len(msg));
	if (!tb[0] || !blobmsg_get_bool(tb[0]))
		return mmr_reply(ctx, req, "refused", "confirm is required: every modem on the router loses ModemManager for a while", 0);
	if (tb[1]) {
		size_t k, j = 0;
		const char *r = blobmsg_get_string(tb[1]);
		for (k = 0; r[k] && j < sizeof(reason) - 1; k++)
			if (isprint((unsigned char)r[k]))
				reason[j++] = r[k];
		reason[j] = '\0';
	}
	if (!strcmp(mm_backend, "disabled") || !strcmp(mmcli_path, "none"))
		return mmr_reply(ctx, req, "refused", "ModemManager is not used on this router", 0);
	if (!mm_installed())
		return mmr_reply(ctx, req, "refused", "ModemManager is not installed", 0);
	if (mmr.running)
		return mmr_reply(ctx, req, "running", NULL, 0);
	if (mmr.started >= 0 && now - mmr.started < MM_RESTART_MIN_GAP_MS)
		return mmr_reply(ctx, req, "refused", "restarted less than 5 min ago",
				 (MM_RESTART_MIN_GAP_MS - (now - mmr.started)) / 1000 + 1);
	if (rec_is_active())
		return mmr_reply(ctx, req, "refused", "a recovery step is running", 0);
	snprintf(detail, sizeof(detail), "operator%s%s", *reason ? ": " : "", reason);
	if (mmr_start(detail))
		return mmr_reply(ctx, req, "failed", "cannot start the init script", 0);
	return mmr_reply(ctx, req, "started", NULL, 0);
}

/* the restart itself, the operator's or the engine's own (mm_kick_check): 0 started, -1 not */
static int mmr_start(const char *detail)
{
	long long now = now_mono_ms();
	pid_t pid;
	int fd;

	pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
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
		execl("/bin/sh", "sh", "-c", mmr_script, "mm-restart", mm_init_path, mm_process, (char *)NULL);
		_exit(127);
	}
	procs_expect("modemmanager");
	mmr.running = true;
	mmr.started = now;
	mmr.at = (long long)time(NULL);
	mmr.proc.pid = pid;
	mmr.proc.cb = mmr_exited;
	uloop_process_add(&mmr.proc);
	mmr.kill.cb = mmr_kill;
	uloop_timeout_set(&mmr.kill, MM_RESTART_TIMEOUT_MS);
	ULOG_WARN("ModemManager restart requested by the %s\n", detail);
	mmr_journal("mm-restart", detail);
	return 0;
}

/*
 * The engine's own restart of ModemManager, after the reports of a modem it never took were spent (mm_kick_check):
 * once in an engine's run, and only while ModemManager holds no modem at all, so no other modem's session drops
 */
/* 1 started; 0 not now (another modem held, a recovery or a restart running, too soon after the last, the start failed):
 * asked again later; -1 never in this run (made once already, no ModemManager to restart) */
static int mm_kick_restart(const char *id)
{
	static bool done;
	static int failed;
	char detail[160];

	if (done || !strcmp(mm_backend, "disabled") || !strcmp(mmcli_path, "none") || !mm_installed())
		return -1;
	if (mmr.running || rec_is_active() || (mmr.started >= 0 && now_mono_ms() - mmr.started < MM_RESTART_MIN_GAP_MS) ||
	    (mm_devices && json_object_object_length(mm_devices) > 0) ||
	    mm_empty_at < 0 || now_mono_ms() - mm_empty_at > MM_EMPTY_FRESH_MS)
		return 0;
	ULOG_WARN("ModemManager has not taken %s after %d reports: it is started again\n", id, MM_KICKS);
	snprintf(detail, sizeof(detail), "engine: no modem taken after %d reports", MM_KICKS);
	if (mmr_start(detail) != 0)
		return ++failed >= MM_KICKS ? -1 : 0;	/* a start that fails every time is not asked for ever */
	done = true;
	return 1;
}


/* ---- uplinks for the dashboard (spec 25.9.10) ----
 *
 * Every sample period the engine reads the counters of each connected modem's
 * network device (traffic, rates, day and month totals; never a modem poll)
 * and the main table's default route. Each path is checked through its own
 * device: a TCP connect bound to it (SO_BINDTODEVICE) to the reach targets
 * (UCI core.reach_target, default 1.1.1.1:443 then 8.8.8.8:443); a connection
 * proves the path, a refusal does not: under an operator's whitelist the DPI
 * refuses for every server outside it within milliseconds (bench 2026-10-27, a
 * Beeline T99: Telegram, Google, 1.1.1.1 all «connection refused» in 30 ms,
 * Yandex and VK open), and the path looked fine. When none answers, the restricted
 * targets are tried (UCI core.reach_restricted, default Russian sites that
 * stay reachable under an operator's whitelist; "none" turns them off): an
 * answer there makes the path "limited", which is no fault of the modem. A
 * verdict changes only after repeated results (mm_reach_judge); an unconfirmed
 * change is checked again after 10 s. The default path is checked every
 * minute, backups every five; a non-modem default (WAN) is checked too, so
 * the summary can say whether the router is online. -N <ms> sets all periods
 * (tests).
 */
/* a serial PPP link (ppp0, ppp-mm0: a 2G/3G stick dialled by pppd) wakes its radio first: on EDGE the first SYN takes
 * one to three seconds, and the 3 s budget read a working link as «no answer» (a tester's ZTE MF100 under r188, 2026-11-14:
 * 1110 ms on the card, «no answer through ppp0» in the log, the session restarted until it stayed down) */
/* the same for any modem ModemManager reports on 2G or 3G only, a modern one fallen back from LTE too (the owner,
 * 2026-11-14: «полезно и для других модемов»); LTE and 5G keep 3 s, a dead link is told as fast as before */
static json_object *mmuci_img;		/* the medvemodem package, re-read when the file changes */
static struct timespec mmuci_mtime;
static off_t mmuci_size;	/* two writes inside one tick of the file system's clock keep the mtime: the size tells */
static ino_t mmuci_ino;		/* and the inode: uci commit renames a new file in (jffs2 keeps seconds, Gemini's review of r15) */

json_object *medvemodem_uci(void)
{
	static const char *const pk[] = { "medvemodem", NULL };
	char path[300], err[160];
	struct stat st;

	snprintf(path, sizeof(path), "%s/medvemodem", conf_dir);
	if (stat(path, &st)) {
		json_object_put(mmuci_img);
		mmuci_img = NULL;
		return NULL;
	}
	if (!mmuci_img || st.st_mtim.tv_sec != mmuci_mtime.tv_sec || st.st_mtim.tv_nsec != mmuci_mtime.tv_nsec || st.st_size != mmuci_size ||
	    st.st_ino != mmuci_ino) {
		json_object *all = mm_uci_read(conf_dir, pk, err, sizeof(err));
		json_object_put(mmuci_img);
		mmuci_img = all ? json_object_get(json_object_object_get(all, "medvemodem")) : NULL;
		json_object_put(all);
		mmuci_mtime = st.st_mtim;
		mmuci_ino = st.st_ino;
		mmuci_size = st.st_size;
	}
	return mmuci_img;
}

/* the operator's name of a modem: config modem / option device_id / option name */
static const char *modem_name(const char *id)
{
	json_object *img = medvemodem_uci();

	if (!img || !id)
		return NULL;
	json_object_object_foreach(img, sec, s) {
		(void)sec;
		if (!strcmp(jstr(s, ".type") ? jstr(s, ".type") : "", "modem") && jstr(s, "device_id") &&
		    !strcmp(jstr(s, "device_id"), id) && jstr(s, "name") && *jstr(s, "name"))
			return jstr(s, "name");
	}
	return NULL;
}

/*
 * What a short text names a modem by (an SMS forwarded by SMS, an alert): the operator's name, else the model
 * ModemManager or the stick's web gave, else the USB product, else «USB 1.2» for a port id. Field 2026-11-06: an
 * unnamed HiLink forwarded «↪ usb-port:platform/fcc00000.usb/xhci-hcd.auto@1.2 · T-Mob: Чтобы поль…», the raw
 * id ate the 70 characters of the SMS.
 */
const char *daemon_modem_label(const char *id, char *buf, size_t size)
{
	const char *n = modem_name(id), *at;
	json_object *rec;

	if (!id)
		return NULL;
	if (n && *n)
		return n;
	if ((n = jstr(known_here(mm_registry_find(&registry, id), id), "model")) && *n)
		return n;
	if ((n = web_model(id)) && *n)
		return n;
	if ((rec = mm_registry_find(&registry, id)) && (n = jstr(rec, "product")) && *n)
		return n;
	if (!strncmp(id, "usb-port:", 9) && (at = strrchr(id, '@')) && at[1]) {
		snprintf(buf, size, "USB %s", at + 1);
		return buf;
	}
	return id;
}

/*
 * The IMEI key (HANDOFF 167): a modem's name and settings (config modem, device, esim) are found by its
 * device_id, which is the USB port for a modem with no serial of its own or with a serial its clone shares.
 * After each read of ModemManager they follow the modem by a salted hash of its IMEI: into the port it
 * moved to, or parked while another modem sits where it was. The IMEI is never written down or logged.
 */
static int id_salt_state;		/* 0 not read yet, 1 read, -1 no randomness */
static json_object *web_id_keys;	/* device id -> {generation, key}: a router-mode stick's salted IMEI key from its web */
static json_object *id_shared;		/* IMEI keys seen on two modems at once (<state>/imei-shared.json): no follow by them */

static json_object *id_shared_keys(void)
{
	char path[PATH_MAX];

	if (!id_shared) {
		snprintf(path, sizeof(path), "%s/imei-shared.json", state_dir);
		id_shared = json_object_from_file(path);
		if (!json_object_is_type(id_shared, json_type_object)) {
			json_object_put(id_shared);
			id_shared = json_object_new_object();
		}
	}
	return id_shared;
}

static void id_shared_save(void)
{
	char path[PATH_MAX], tmp[PATH_MAX + 8];

	snprintf(path, sizeof(path), "%s/imei-shared.json", state_dir);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	if (json_object_to_file_ext(tmp, id_shared, JSON_C_TO_STRING_PLAIN) || rename(tmp, path))
		ULOG_WARN("the IMEI keys shared by two modems could not be saved\n");
}

static char id_salt[80];
static bool id_salt_ready(void)
{
	char path[PATH_MAX];

	if (!id_salt_state) {
		bool kept = false;

		snprintf(path, sizeof(path), "%s/id-salt", state_dir);
		/* a salt the next start would not have makes keys that point nowhere then: none is better (review 2026-11-15) */
		id_salt_state = mm_salt_load(path, id_salt, sizeof(id_salt), &kept) && kept ? 1 : -1;
		if (id_salt_state < 0)
			ULOG_WARN("no IMEI key salt (no randomness, or it could not be saved): names follow the USB port only\n");
	}
	return id_salt_state > 0;
}

/* the IMEI a HiLink's web gave (the owner, 2026-11-01: «привязка HiLink по IMEI как доп — да»): only its salted key
 * stays, for this attachment (generation) of the stick */
void identity_web_imei(const char *id, long long generation, const char *imei)
{
	char key[MM_IMEI_KEY_SIZE];
	json_object *e;

	if (!id || !mm_valid_imei(imei) || !id_salt_ready())
		return;
	mm_imei_key(id_salt, imei, key);
	if (!web_id_keys)
		web_id_keys = json_object_new_object();
	e = json_object_new_object();
	json_object_object_add(e, "generation", json_object_new_int64(generation));
	json_object_object_add(e, "key", json_object_new_string(key));
	json_object_object_add(web_id_keys, id, e);
	explicit_bzero(key, sizeof(key));
}

/* the web's key of a present record of this generation, or NULL */
static const char *web_id_key(const char *id, json_object *rec)
{
	json_object *e = web_id_keys ? json_object_object_get(web_id_keys, id) : NULL;

	return e && json_object_get_int64(json_object_object_get(e, "generation")) ==
		    json_object_get_int64(json_object_object_get(rec, "generation")) ? jstr(e, "key") : NULL;
}
static char id_follow_err[160];		/* said once until it changes: the next read tries again */

/*
 * A freeze follows its modem like the names (HANDOFF 200 item 9: the UFI, port-identified, moved ports on a replug
 * and came back unfrozen under another id). The freeze keeps the modem's identity key (salted, never the IMEI) once
 * it is seen; the modem in another port takes the freeze along, and another modem in the frozen port is not frozen
 * by it (the entry is parked under its key until the modem comes back).
 */
static void frozen_follow(json_object *present)
{
	json_object *moves;
	bool changed = false;
	size_t i;

	if (!frozen_map)
		return;
	moves = json_object_new_array();
	json_object_object_foreach(frozen_map, fid, fv) {
		const char *key = jstr(fv, "key"), *here = jstr(present, fid), *holder = NULL;
		bool parked = !strncmp(fid, "parked:", 7);
		json_object *mv;
		char to[80];
		int n = 0;

		if (!key) {
			if (here && !parked) {
				json_object_object_add(fv, "key", json_object_new_string(here));
				changed = true;
			}
			continue;
		}
		json_object_object_foreach(present, pid, pk) {
			if (strcmp(json_object_get_string(pk), key))
				continue;
			holder = pid;
			n++;
		}
		if (n == 1 && strcmp(holder, fid))
			snprintf(to, sizeof(to), "%s", holder);
		else if (!n && here && !parked)
			snprintf(to, sizeof(to), "parked:%s", key);
		else
			continue;
		mv = json_object_new_array();
		json_object_array_add(mv, json_object_new_string(fid));
		json_object_array_add(mv, json_object_new_string(to));
		json_object_array_add(moves, mv);
	}
	/* the parks first, then the moves: a frozen modem back in its port where another frozen one sat found the place
	 * taken and its freeze was thrown away (found by the r16 test of two frozen modems swapped in one port) */
	for (int phase = 0; phase < 2; phase++)
	for (i = 0; i < json_object_array_length(moves); i++) {
		json_object *mv = json_object_array_get_idx(moves, i);
		const char *from = json_object_get_string(json_object_array_get_idx(mv, 0));
		const char *to = json_object_get_string(json_object_array_get_idx(mv, 1));
		json_object *entry;
		bool park = !strncmp(to, "parked:", 7);

		if (park != (phase == 0) || !json_object_object_get(frozen_map, from))
			continue;
		entry = json_object_get(json_object_object_get(frozen_map, from));
		json_object_object_del(frozen_map, from);
		if (frozen_withdrawn)
			json_object_object_del(frozen_withdrawn, from);
		if (!frozen(to))
			json_object_object_add(frozen_map, to, entry);
		else
			json_object_put(entry);
		changed = true;
		if (park) {
			ULOG_INFO("the freeze of %s parked: another modem is in its port\n", from);
			mm_history_add(&history, from, (long long)time(NULL), now_mono_ms(), "settings-follow", "freeze: parked, another modem is in this port");
		} else {
			char detail[200];

			snprintf(detail, sizeof(detail), "freeze: from %.160s", strncmp(from, "parked:", 7) ? from : "parked");
			ULOG_INFO("the freeze followed its modem to %s (from %s)\n", to, strncmp(from, "parked:", 7) ? from : "parked");
			mm_history_add(&history, to, (long long)time(NULL), now_mono_ms(), "settings-follow", detail);
		}
		history_dirty = true;
	}
	json_object_put(moves);
	if (!changed)
		return;
	frozen_save();
	inhibits_sync();
	frozen_list_sync();
}

/*
 * A modem that only its port named (no USB serial) gets a new id in another port. When its IMEI (or a router-mode
 * stick's USB identity) proves it is the one that left `from`, its name and settings move (mm_identity_follow), and
 * the old record goes too: the dashboard showed it twice, the absent one asking for a fix (the owner, 2026-10-31:
 * «переткнул ep-06 из хаба … напрямую в порт r3s — он размножился»).
 */
static void forget_moved(const char *from, const char *to)
{
	json_object *rec = from && registry.devices ? json_object_object_get(registry.devices, from) : NULL;

	if (!from || !to || !strncmp(from, "parked:", 7) || !strcmp(from, to) || json_object_get_boolean(json_object_object_get(rec, "present")))
		return;
	iface_moved(from, to);	/* a card the operator took off the list has an interface all the same */
	if (rec && mm_registry_drop_absent(&registry, from))
		ULOG_INFO("%s moved to %s: its old record is dropped\n", from, to);
}

/*
 * The same with no settings to move (the owner's T77, 2026-12-14: no name of its own, its interface removed when another
 * modem took its port; put in the next port it was shown twice, the absent one «отключён от USB» until removed by hand).
 * The keys that tell a unit apart are kept for every port- or path-keyed record while it is here (id-keys.json):
 * its IMEI from ModemManager or from its web (a HiLink's, a router-mode stick's), and its SIM key (its IMEI or USB
 * identity with its SIM's IMSI, for a stick whose web gives no IMEI). An absent record goes when one of its keys is on
 * exactly one present modem of the same VID:PID in another port. A model's USB identity alone is no key: two sticks of
 * one model share it. As another modem manager does with a profile found in another port (serial, then IMEI): moved, the old
 * one deleted.
 */
static json_object *id_keys;
static bool id_keys_loaded;
static bool id_keys_unsaved;		/* a write failed (a full flash): tried again, at most every 10 s */
static long long id_keys_tried;

/* the r54 audit: no state dir made, the file left at the umask's 0644, a failed rename taken for saved and never tried
 * again until a key changed (the phantom cards back after a reboot) */
static void id_keys_save(void)
{
	id_keys_tried = now_mono_ms();
	/* 0600 from its creation: no moment the salted keys are readable by others (the r55 audit) */
	if (!state_file_put(state_dir, "id-keys.json", id_keys, 0600)) {
		if (!id_keys_unsaved)
			ULOG_WARN("the keys that tell modems apart could not be saved (%s): tried again\n", strerror(errno));
		id_keys_unsaved = true;
		return;
	}
	id_keys_unsaved = false;
}

/* `kind` "hw" (its IMEI, from ModemManager or its web) or "sim" (its SIM key) */
static void id_keys_add(json_object *strong, const char *id, const char *kind, const char *key)
{
	json_object *e, *a;

	if (!id || !key || !*key || (id_shared_keys() && json_object_object_get(id_shared_keys(), key)))
		return;
	if (!json_object_object_get_ex(strong, id, &e)) {
		e = json_object_new_object();
		json_object_object_add(strong, id, e);
	}
	if (!json_object_object_get_ex(e, kind, &a)) {
		a = json_object_new_array();
		json_object_object_add(e, kind, a);
	}
	json_object_array_add(a, json_object_new_string(key));
}

/* the keys of `kind` in `now`, else (the same attachment) those kept: a source silent for a pass (ModemManager's IMEI
 * read again, a web not answering) wipes no evidence (the r54 audit), and a SIM taken out leaves the last one known */
static json_object *id_keys_kind(json_object *was, json_object *now, const char *kind, bool same, json_object *shared)
{
	json_object *out = json_object_new_array(), *src[2] = { json_object_object_get(now, kind), same ? json_object_object_get(was, kind) : NULL };
	int s;

	for (s = 0; s < 2; s++) {
		size_t i, j;

		if (s && json_object_array_length(out) && strcmp(kind, "hw"))
			break;
		for (i = 0; json_object_is_type(src[s], json_type_array) && i < json_object_array_length(src[s]); i++) {
			const char *k = json_object_get_string(json_object_array_get_idx(src[s], i));
			bool dup = false;

			if (!k || !*k || (shared && json_object_object_get(shared, k)))
				continue;
			for (j = 0; j < json_object_array_length(out); j++)
				dup = dup || !strcmp(json_object_get_string(json_object_array_get_idx(out, j)), k);
			if (!dup)
				json_object_array_add(out, json_object_new_string(k));
		}
	}
	return out;
}

/* this run of the engine: generations restart with it, so a kept generation means the same unit in this run only */
static const char *id_keys_run(void)
{
	static char run[40];

	if (!run[0])
		snprintf(run, sizeof(run), "%lld-%ld", (long long)time(NULL), (long)getpid());
	return run;
}

static void forget_moved_by_key(json_object *strong)
{
	json_object *absent, *present, *drop, *shared = id_shared_keys();
	bool dirty = false;
	size_t i;

	if (!id_keys_loaded) {
		char path[PATH_MAX];

		snprintf(path, sizeof(path), "%s/id-keys.json", state_dir);
		id_keys = json_object_from_file(path);
		if (!id_keys || !json_object_is_type(id_keys, json_type_object)) {
			json_object_put(id_keys);
			id_keys = json_object_new_object();
		}
		id_keys_loaded = true;
	}
	if (!registry.devices)
		return;
	absent = json_object_new_array();
	present = json_object_new_array();
	/* what is kept of each port-keyed record here now, for when it is gone: its keys of this attachment, and the records
	 * of its VID:PID beside it (never the same unit) */
	json_object_object_foreach(registry.devices, sid, rec) {
		json_object *was = json_object_object_get(id_keys, sid), *now = json_object_object_get(strong, sid), *e, *with;
		const char *att = jstr(rec, "attachment_id") ? jstr(rec, "attachment_id") : "";
		bool same;

		if (!json_object_get_boolean(json_object_object_get(rec, "present"))) {
			if (!frozen(sid))
				json_object_array_add(absent, json_object_new_string(sid));
			continue;
		}
		json_object_array_add(present, json_object_new_string(sid));
		if ((strncmp(sid, "usb-port:", 9) && strncmp(sid, "usb-path:", 9)) || !jstr(rec, "vidpid"))
			continue;
		/* the keys kept are of this unit only: the same attachment and VID:PID, seen without a break by this run of
		 * the engine. Another modem of the model in the port (a new generation), or the port after a restart, starts
		 * from what it says itself, so two units' IMEIs never merge into one record (the r55 audit) */
		same = was && jstr(was, "attachment") && !strcmp(jstr(was, "attachment"), att) && jstr(was, "vidpid") &&
		       !strcmp(jstr(was, "vidpid"), jstr(rec, "vidpid")) && jstr(was, "run") && !strcmp(jstr(was, "run"), id_keys_run()) &&
		       json_object_get_int64(json_object_object_get(was, "generation")) == json_object_get_int64(json_object_object_get(rec, "generation"));
		e = json_object_new_object();
		json_object_object_add(e, "vidpid", json_object_new_string(jstr(rec, "vidpid")));
		json_object_object_add(e, "attachment", json_object_new_string(att));
		json_object_object_add(e, "run", json_object_new_string(id_keys_run()));
		json_object_object_add(e, "generation", json_object_new_int64(json_object_get_int64(json_object_object_get(rec, "generation"))));
		json_object_object_add(e, "hw", id_keys_kind(was, now, "hw", same, shared));
		json_object_object_add(e, "sim", id_keys_kind(was, now, "sim", same, shared));
		with = json_object_new_array();
		if (same) {
			json_object *old = json_object_object_get(was, "with");

			for (i = 0; json_object_is_type(old, json_type_array) && i < json_object_array_length(old); i++)
				json_object_array_add(with, json_object_get(json_object_array_get_idx(old, i)));
		}
		json_object_object_foreach(registry.devices, oid, other) {
			bool seen = false;

			if (!strcmp(oid, sid) || !json_object_get_boolean(json_object_object_get(other, "present")) ||
			    !jstr(other, "vidpid") || strcmp(jstr(other, "vidpid"), jstr(rec, "vidpid")))
				continue;
			for (i = 0; i < json_object_array_length(with); i++)
				seen = seen || !strcmp(json_object_get_string(json_object_array_get_idx(with, i)), oid);
			if (!seen)
				json_object_array_add(with, json_object_new_string(oid));
		}
		json_object_object_add(e, "with", with);
		if (!json_object_array_length(json_object_object_get(e, "hw")) && !json_object_array_length(json_object_object_get(e, "sim")) &&
		    !json_object_array_length(with)) {
			json_object_put(e);
			if (was) {
				json_object_object_del(id_keys, sid);
				dirty = true;
			}
			continue;
		}
		if (was && !strcmp(json_object_to_json_string(was), json_object_to_json_string(e))) {
			json_object_put(e);
			continue;
		}
		json_object_object_add(id_keys, sid, e);
		dirty = true;
	}
	drop = mm_identity_moved(id_keys, absent, present, shared);
	for (i = 0; i < json_object_array_length(drop); i++) {
		json_object *m = json_object_array_get_idx(drop, i), *rec = json_object_object_get(registry.devices, jstr(m, "from"));
		char detail[200];

		snprintf(detail, sizeof(detail), "%.160s", jstr(rec, "attachment_id") ? jstr(rec, "attachment_id") : jstr(m, "from"));
		ULOG_INFO("%s is the modem that left %s: the absent record goes\n", jstr(m, "to"), jstr(m, "from"));
		mm_history_add(&history, jstr(m, "to"), (long long)time(NULL), now_mono_ms(), "moved", detail);
		history_dirty = true;
		forget_moved(jstr(m, "from"), jstr(m, "to"));
		json_object_object_del(id_keys, jstr(m, "from"));
		dirty = true;
	}
	json_object_put(drop);
	json_object_put(absent);
	json_object_put(present);
	/* a record forgotten by the operator, or pruned, takes its keys along */
	{
		json_object *gone = json_object_new_array();

		json_object_object_foreach(id_keys, kid, kv) {
			(void)kv;
			if (!json_object_object_get(registry.devices, kid))
				json_object_array_add(gone, json_object_new_string(kid));
		}
		for (i = 0; i < json_object_array_length(gone); i++) {
			json_object_object_del(id_keys, json_object_get_string(json_object_array_get_idx(gone, i)));
			dirty = true;
		}
		json_object_put(gone);
	}
	if (dirty || (id_keys_unsaved && now_mono_ms() - id_keys_tried >= 10000))
		id_keys_save();
}

/*
 * The SIM keys of the modems present ({device_id: key}) and every present id: the modem's IMEI, else its USB identity,
 * with its SIM's IMSI, salted (the owner, 2026-11-05: «пусть будет соль»). The IMSI is ModemManager's card's, or the
 * engine's reading of this very attachment; neither is written down, only the key.
 */
static json_object *sim_keys_now(json_object **ids)
{
	json_object *sims = json_object_new_object();

	*ids = json_object_new_object();
	if (!registry.devices)
		return sims;
	json_object_object_foreach(registry.devices, rid, rec) {
		json_object *mm = mm_devices ? json_object_object_get(mm_devices, rid) : NULL, *e;
		const char *imsi = NULL;
		char who[260], key[MM_IMEI_KEY_SIZE];

		if (!json_object_get_boolean(json_object_object_get(rec, "present")))
			continue;
		json_object_object_add(*ids, rid, json_object_new_boolean(1));
		if (mm)
			imsi = jstr(sim_secret ? json_object_object_get(sim_secret, rid) : NULL, "imsi");
		else if ((e = sim_entry(rid)) && json_object_get_int64(json_object_object_get(e, "generation")) ==
						    json_object_get_int64(json_object_object_get(rec, "generation")))
			imsi = jstr(e, "imsi");
		if (!imsi || strlen(imsi) < 14 || strspn(imsi, "0123456789") != strlen(imsi))
			continue;
		if (mm && mm_valid_imei(jstr(mm, "imei")))
			snprintf(who, sizeof(who), "sim|imei:%s|%s", jstr(mm, "imei"), imsi);
		else if (jstr(rec, "vidpid"))
			snprintf(who, sizeof(who), "sim|usb:%s:%.60s:%.60s|%s", jstr(rec, "vidpid"),
				 jstr(rec, "manufacturer") ? jstr(rec, "manufacturer") : "", jstr(rec, "product") ? jstr(rec, "product") : "", imsi);
		else
			continue;
		mm_imei_key(id_salt, who, key);
		explicit_bzero(who, sizeof(who));
		json_object_object_add(sims, rid, json_object_new_string(key));
	}
	return sims;
}

/* the SIM key of one present modem (sim_keys_now's): false when its IMSI or identity is not known */
bool sim_key_now(const char *id, char out[MM_IMEI_KEY_SIZE])
{
	json_object *ids, *sims;
	const char *k;

	out[0] = '\0';
	/* a key kept on flash needs the salt kept there too (the r36 audit: without it the key is unsalted or lost at the
	 * next start) */
	if (!id || !id_salt_ready())
		return false;
	sims = sim_keys_now(&ids);
	k = jstr(sims, id);
	if (k)
		snprintf(out, MM_IMEI_KEY_SIZE, "%s", k);
	json_object_put(ids);
	json_object_put(sims);
	return out[0] != '\0';
}

/* the label key of a SIM by its ICCID (salted, as the IMEI key): false with no salt or no ICCID */
bool salted_key_of(const char *text, char out[MM_IMEI_KEY_SIZE])
{
	out[0] = '\0';
	if (!text || !*text || !id_salt_ready())
		return false;
	mm_imei_key(id_salt, text, out);
	return true;
}

bool sim_label_key_of(const char *iccid, char out[MM_IMEI_KEY_SIZE])
{
	out[0] = '\0';
	return iccid && *iccid && id_salt_ready() && mm_sim_label_key(id_salt, iccid, out);
}

/*
 * The SIM labels kept by their ICCID (before r12) are keyed by its salted hash and the ICCID goes (the owner,
 * 2026-11-20): every one at once, no SIM needs to be present. Applied as the identity's own ops, before anything reads
 * the labels.
 */
static bool sim_labels_rekey(json_object *img)
{
	json_object *ops = mm_identity_sim_rekey(img, id_salt), *cur, *checked, *apply;
	char err[160];
	bool done = false;

	if (json_object_array_length(ops)) {
		cur = json_object_new_object();
		json_object_object_add(cur, "medvemodem", json_object_get(img));
		checked = mm_cfg_check(cur, ops);
		apply = json_object_object_get(checked, "apply");
		if (apply && json_object_array_length(apply)) {
			if (mm_uci_apply(conf_dir, cfg.savedir, apply, err, sizeof(err)))
				ULOG_ERR("the SIM labels could not be keyed by their salted ICCID: %s\n", err);
			else {
				ULOG_INFO("SIM labels keyed by a salted hash, their ICCID removed from the config\n");
				done = true;
			}
		}
		json_object_put(checked);
		json_object_put(cur);
	}
	json_object_put(ops);
	return done;
}

/*
 * {device_id: VID} of the modems present that only their USB port names (no serial of their own) and that the engine
 * has recognised: a device between two modes (no profile yet) says nothing of its maker.
 */
static json_object *port_vids_now(void)
{
	json_object *vids = json_object_new_object();

	if (!registry.devices)
		return vids;
	json_object_object_foreach(registry.devices, rid, rec) {
		const char *strength = jstr(rec, "identity_strength"), *vp = jstr(rec, "vidpid");
		char vid[8];

		if (!json_object_get_boolean(json_object_object_get(rec, "present")) || !vp || strlen(vp) < 4 ||
		    (strncmp(rid, "usb-port:", 9) && strncmp(rid, "usb-path:", 9)) || (strength && !strcmp(strength, "serial")) ||
		    !jstr(json_object_object_get(rec, "profile"), "id"))
			continue;
		snprintf(vid, sizeof(vid), "%.4s", vp);
		json_object_object_add(vids, rid, json_object_new_string(vid));
	}
	return vids;
}

static void note_vid_move(const char *what, const char *from, const char *to)
{
	char vid[16], port[300], detail[200];

	if (!strncmp(to, "parked:", 7)) {
		if (!mm_identity_vid_parked(to, vid, sizeof(vid), port, sizeof(port)))
			snprintf(vid, sizeof(vid), "its key");	/* parked:key: another modem of the same maker */
		/* the journal's words are the IMEI follow's (LuCI and the bot read them) */
		snprintf(detail, sizeof(detail), "%s: parked, another modem is in this port", what);
		ULOG_INFO("%s of %s parked: a modem of another maker (not %s) is in its port\n", what, from, vid);
		/* the port's new modem does not inherit the recovery state of the one that left it (its manual-only lock, its
		 * cooldown: Gemini's review of r15) */
		if (rec_states)
			json_object_object_del(rec_states, from);
		mm_history_add(&history, from, (long long)time(NULL), now_mono_ms(), "settings-follow", detail);
	} else {
		snprintf(detail, sizeof(detail), "%s: from parked", what);
		ULOG_INFO("%s of %s back: its modem is in the port again\n", what, to);
		mm_history_add(&history, to, (long long)time(NULL), now_mono_ms(), "settings-follow", detail);
	}
	history_dirty = true;
}

/* one pass of the freeze's maker guard: parks (back false) or brings back (back true); true when frozen_map changed */
static bool frozen_vid_pass(json_object *vids, json_object *present, bool back)
{
	json_object *moves = json_object_new_array();
	bool changed = false;
	size_t i;

	json_object_object_foreach(frozen_map, fid, fv) {
		const char *now, *had = jstr(fv, "usb_vid"), *key = jstr(fv, "key"), *here;
		char vid[16], port[300], to[320];
		json_object *mv;

		if (mm_identity_vid_parked(fid, vid, sizeof(vid), port, sizeof(port))) {
			here = jstr(present, port);
			/* keyed: back to its own modem by the key only, a key not read yet waits (Gemini's review of r16) */
			if (!back || !(now = jstr(vids, port)) || strcasecmp(now, vid) || frozen(port) || (key && here && strcmp(here, key)))
				continue;
			snprintf(to, sizeof(to), "%s", port);
		} else if (back || !(now = jstr(vids, fid))) {
			continue;
		} else if ((here = jstr(present, fid)) && !*here && key) {
			continue;	/* its key not read yet: the key decides once read, no park by the maker meanwhile */
		} else if (here && key) {
			/* the IMEI key outranks the maker (as mm_identity_vid_guard): its own modem stamps its VID, another's is
			 * left to frozen_follow */
			if (!strcmp(here, key) && (!had || strcasecmp(had, now))) {
				json_object_object_add(fv, "usb_vid", json_object_new_string(now));
				changed = true;
			}
			continue;
		} else if (!had) {
			/* keyed, and the port's modem not yet: no maker stamped on a guess (as mm_identity_vid_guard) */
			if (!key) {
				json_object_object_add(fv, "usb_vid", json_object_new_string(now));
				changed = true;
			}
			continue;
		} else if (strcasecmp(had, now)) {
			snprintf(to, sizeof(to), "parked:vid:%s@%s", had, fid);
		} else {
			continue;
		}
		mv = json_object_new_array();
		json_object_array_add(mv, json_object_new_string(fid));
		json_object_array_add(mv, json_object_new_string(to));
		json_object_array_add(moves, mv);
	}
	for (i = 0; i < json_object_array_length(moves); i++) {
		json_object *mv = json_object_array_get_idx(moves, i);
		const char *from = json_object_get_string(json_object_array_get_idx(mv, 0));
		const char *to = json_object_get_string(json_object_array_get_idx(mv, 1));
		json_object *entry = json_object_get(json_object_object_get(frozen_map, from));

		json_object_object_del(frozen_map, from);
		if (frozen_withdrawn)
			json_object_object_del(frozen_withdrawn, from);
		if (!frozen(to))
			json_object_object_add(frozen_map, to, entry);
		else
			json_object_put(entry);
		note_vid_move("freeze", from, to);
		changed = true;
	}
	json_object_put(moves);
	return changed;
}

/*
 * The freeze of a modem only its port names stays with its maker, as its name and interface (mm_identity_vid_guard).
 * Two passes, the parking first: a modem back in its port where another maker's frozen one sat finds its place free in
 * this same call, and the inhibitions are synced once, so no frozen modem is let go for a pass (Gemini's review of r15).
 */
static void frozen_vid_guard(json_object *vids, json_object *present)
{
	bool changed;

	if (!frozen_map)
		return;
	changed = frozen_vid_pass(vids, present, false);
	changed = frozen_vid_pass(vids, present, true) || changed;
	if (!changed)
		return;
	frozen_save();
	inhibits_sync();
	frozen_list_sync();
}

/*
 * A modem only its USB port names, and another maker's modem in that port (the owner, 2026-11-16: «Подставлять чужое
 * имя по порту … запретить — да»): the first one's name, settings, interface and freeze are parked until a modem of
 * its maker is in that port again. `present`: the IMEI keys of the modems present, which outrank the maker. True when
 * the config changed: the rest of identity_sync waits for the next pass.
 */
/*
 * The IMEI key of the modem in this port is still to come: ModemManager is installed and not switched off here, and the
 * modem is its to hold (mm_should_hold's terms: its ports are there, no other owner, not frozen, not inhibited: an
 * inhibited modem's IMEI is never read; a freeze or a ledger of another maker's modem is not this one's), whatever ModemManager's state now ("unknown" until the first poll, "unavailable"
 * while it starts after us at boot, "timeout" when mmcli hangs once: Gemini's review of r17), and its IMEI is not read
 * yet (one read and dropped as two modems' is no key to wait for). Not the profile's word alone: a profile matched by
 * ModemManager's model (the T99W175) is not known before ModemManager answers.
 */
static bool mm_key_coming(const char *id, json_object *rec)
{
	const char *b = ledger_backend(id), *prefer = jstr(json_object_object_get(rec, "profile"), "prefer_owner");
	const char *vp = jstr(rec, "vidpid"), *fvid = jstr(frozen_map ? json_object_object_get(frozen_map, id) : NULL, "usb_vid");
	json_object *lv = cfg.ledger ? json_object_object_get(json_object_object_get(cfg.ledger, "vids"), id) : NULL;
	const char *lvid = json_object_is_type(lv, json_type_string) ? json_object_get_string(lv) : jstr(lv, "vid");
	/*
	 * The freeze, the hold and the ledger in this port may be the modem's that left it: another maker's, parked in this
	 * same pass. They say nothing of the modem here (Gemini's review of r18: a frozen or native modem replaced by a
	 * same-maker one of a parked keyed freeze: the key was not awaited and that freeze came back to the new modem).
	 */
	bool other_freeze = vp && strlen(vp) >= 4 && fvid && strncasecmp(fvid, vp, 4);
	bool other_ledger = vp && strlen(vp) >= 4 && lvid && strncasecmp(lvid, vp, 4);

	if (!mm_installed() || !strcmp(mm_backend, "disabled") || !strcmp(mmcli_path, "none") || !rec ||
	    !mm_ports_present(rec) || (prefer && strcmp(prefer, "modemmanager")) ||
	    (!other_freeze && (frozen(id) || inhibited(id))) || foreign_holds(id) || qmodem_section_of(rec) ||
	    (!other_ledger && b && (!strcmp(b, "device") || !strcmp(b, "native") || !strcmp(b, "qmodem"))))
		return false;
	return !mm_valid_imei(jstr(mm_devices ? json_object_object_get(mm_devices, id) : NULL, "imei"));
}

/*
 * A router-mode modem (HiLink, UFI, a ZTE web) has its IMEI key from its own web, read some ten seconds to a minute
 * after it comes up, or never (its login refused). Until then its keyed records are not decided by the maker either,
 * for at most WEB_KEY_WAIT_MS of this attachment (the owner's r23 bench: a ZTE put back in its own port read as «a
 * modem of another maker», its mm12 parked, a new interface built for it, then its IMEI came: two interfaces).
 */
#define WEB_KEY_WAIT_MS (120 * 1000)
static bool web_key_coming(const char *id, json_object *rec)
{
	static json_object *since;	/* "id|generation" -> the monotonic ms it was first asked */
	const char *prefer = jstr(json_object_object_get(rec, "profile"), "prefer_owner"), *strength = jstr(rec, "identity_strength");
	char k[200];
	long long now = now_mono_ms();

	const char *vp = jstr(rec, "vidpid");
	json_object *lv = cfg.ledger ? json_object_object_get(json_object_object_get(cfg.ledger, "vids"), id) : NULL;
	const char *lvid = json_object_is_type(lv, json_type_string) ? json_object_get_string(lv) : jstr(lv, "vid");

	if (!rec || !json_object_get_boolean(json_object_object_get(rec, "present")) || !prefer || strcmp(prefer, "hilink") ||
	    (strength && !strcmp(strength, "serial")) || web_id_key(id, rec) || frozen(id))
		return false;
	/* another maker's record in this port: the maker decides it, no key need come (as mm_key_coming, r19) */
	if (vp && strlen(vp) >= 4 && lvid && strncasecmp(lvid, vp, 4))
		return false;
	if (!since)
		since = json_object_new_object();
	snprintf(k, sizeof(k), "%s|%lld", id, (long long)json_object_get_int64(json_object_object_get(rec, "generation")));
	if (!json_object_object_get(since, k)) {
		if (json_object_object_length(since) > 64) {	/* old attachments go: the map stays small */
			json_object_put(since);
			since = json_object_new_object();
		}
		json_object_object_add(since, k, json_object_new_int64(now));
	}
	return now - json_object_get_int64(json_object_object_get(since, k)) < WEB_KEY_WAIT_MS;
}

static bool vid_guard(json_object *img, json_object *present_keys)
{
	json_object *vids = port_vids_now(), *moves, *ops, *cur, *checked, *apply, *present = json_object_new_object();
	char err[160];
	bool done = false;
	size_t i;

	/*
	 * The keys of the modems present, and "" for one whose key is still to come (mm_key_coming). Until it comes,
	 * nothing keyed is decided by the maker (Gemini's review of r16: at the discovery pass, before ModemManager read the
	 * IMEIs, one modem under two VIDs lost its interface and a same-maker modem took a parked freeze).
	 */
	json_object_object_foreach(present_keys, pk, pv)
		json_object_object_add(present, pk, json_object_get(pv));
	json_object_object_foreach(vids, vk, vv) {
		(void)vv;
		if (!json_object_object_get(present, vk) &&
		    (mm_key_coming(vk, registry.devices ? json_object_object_get(registry.devices, vk) : NULL) ||
		     web_key_coming(vk, registry.devices ? json_object_object_get(registry.devices, vk) : NULL)))
			json_object_object_add(present, vk, json_object_new_string(""));
	}

	moves = mm_cfgtxn_vid_guard(&cfg, vids, present, id_shared_keys());
	for (i = 0; i < json_object_array_length(moves); i++) {
		json_object *m = json_object_array_get_idx(moves, i);

		if (jstr(m, "error"))
			ULOG_ERR("the interfaces of modems in another maker's port: %s\n", jstr(m, "error"));
		else
			note_vid_move("interface", jstr(m, "from"), jstr(m, "to"));
	}
	json_object_put(moves);
	frozen_vid_guard(vids, present);
	ops = mm_identity_vid_guard(img, vids, present);
	json_object_put(vids);
	if (json_object_array_length(ops)) {
		cur = json_object_new_object();
		json_object_object_add(cur, "medvemodem", json_object_get(img));
		checked = mm_cfg_check(cur, ops);
		apply = json_object_object_get(checked, "apply");
		if (apply && json_object_array_length(apply)) {
			if (mm_uci_apply(conf_dir, cfg.savedir, apply, err, sizeof(err))) {
				ULOG_ERR("names and settings could not stay with their modem's maker: %s\n", err);
			} else {
				/* only the sections that moved are told: a merge's copied fields and the VIDs stamped are not moves */
				json_object *mv = mm_identity_moves(img, apply);

				done = true;
				for (i = 0; i < json_object_array_length(mv); i++) {
					json_object *m = json_object_array_get_idx(mv, i);

					note_vid_move(jstr(m, "type"), jstr(m, "from"), jstr(m, "to"));
				}
				json_object_put(mv);
			}
		}
		json_object_put(checked);
		json_object_put(cur);
	}
	json_object_put(ops);
	json_object_put(present);
	return done;
}

static void identity_sync_on(json_object *img);

/* identity_sync holds its own reference: a re-read of the config inside it frees the cached image (Gemini's review of r15) */
void identity_sync(void)
{
	json_object *img = json_object_get(medvemodem_uci());

	if (img)
		identity_sync_on(img);
	json_object_put(img);
}

static void identity_sync_on(json_object *img)
{
	json_object *present, *ops, *cur, *checked, *apply, *rekey, *strong;
	char key[MM_IMEI_KEY_SIZE], err[160];
	size_t i;

	if (!img || !id_salt_ready())
		return;
	/* the config changed under img: the rest waits for the next pass, on the image read again */
	if (sim_labels_rekey(img))
		return;
	present = json_object_new_object();
	rekey = json_object_new_array();
	strong = json_object_new_object();
	if (mm_devices) {
		json_object_object_foreach(mm_devices, id, m) {
			if (!mm_valid_imei(jstr(m, "imei")))
				continue;
			mm_imei_key(id_salt, jstr(m, "imei"), key);
			json_object_object_add(present, id, json_object_new_string(key));
			id_keys_add(strong, id, "hw", key);
		}
	}
	/*
	 * A modem in router mode (HiLink, UFI) is never ModemManager's: no IMEI to follow, and with no serial of its own
	 * its name stayed in the old port (the owner, 2026-10-20: a UFI moved to another port lost «Chinese LTE dongle»).
	 * Its USB identity (VID:PID, manufacturer, product) keys it instead while no other present device shares it;
	 * a second identical one makes it no key at all, so a name never jumps to the wrong stick.
	 */
	if (registry.devices) {
		json_object_object_foreach(registry.devices, rid, rec) {
			const char *prefer = jstr(json_object_object_get(rec, "profile"), "prefer_owner"), *strength = jstr(rec, "identity_strength");
			char tuple[200];
			int same = 0;

			const char *wk = web_id_key(rid, rec);

			if (!json_object_get_boolean(json_object_object_get(rec, "present")) || !prefer || strcmp(prefer, "hilink") ||
			    (strength && !strcmp(strength, "serial")) || !jstr(rec, "vidpid") || json_object_object_get(present, rid))
				continue;
			snprintf(tuple, sizeof(tuple), "usb:%s:%s:%s", jstr(rec, "vidpid"), jstr(rec, "manufacturer") ? jstr(rec, "manufacturer") : "",
				 jstr(rec, "product") ? jstr(rec, "product") : "");
			/* its web gave its IMEI: that keys it, two identical sticks too. A name first keyed by the USB identity in
			 * this port is keyed again by the IMEI (and a freeze with it), so nothing is parked on the way */
			if (wk) {
				json_object *ro, *fz = frozen_map ? json_object_object_get(frozen_map, rid) : NULL;
				size_t r;

				id_keys_add(strong, rid, "hw", wk);

				mm_imei_key(id_salt, tuple, key);
				ro = mm_identity_rekey(img, rid, key, wk);
				for (r = 0; r < json_object_array_length(ro); r++)
					json_object_array_add(rekey, json_object_get(json_object_array_get_idx(ro, r)));
				json_object_put(ro);
				if (fz && jstr(fz, "key") && !strcmp(jstr(fz, "key"), key)) {
					json_object_object_add(fz, "key", json_object_new_string(wk));
					frozen_save();
				}
				/* and the record of its interface (r16 keyed it): left on the USB identity, the maker guard took the IMEI
				 * key for another modem's and parked the stick's interface for good (the owner's r19 bench) */
				if (mm_cfgtxn_vid_rekey(&cfg, rid, key, wk) > 0)
					ULOG_INFO("interface of %s keyed by the modem's IMEI from its web now\n", rid);
				json_object_object_add(present, rid, json_object_new_string(wk));
				continue;
			}
			json_object_object_foreach(registry.devices, oid, other) {
				(void)oid;
				if (json_object_get_boolean(json_object_object_get(other, "present")) && jstr(other, "vidpid") &&
				    !strcmp(jstr(other, "vidpid"), jstr(rec, "vidpid")) &&
				    !strcmp(jstr(other, "manufacturer") ? jstr(other, "manufacturer") : "", jstr(rec, "manufacturer") ? jstr(rec, "manufacturer") : "") &&
				    !strcmp(jstr(other, "product") ? jstr(other, "product") : "", jstr(rec, "product") ? jstr(rec, "product") : ""))
					same++;
			}
			if (same != 1)
				continue;
			mm_imei_key(id_salt, tuple, key);
			/* keyed by its IMEI already: the USB identity says nothing until its web is read (a name parked on every
			 * start in its own port otherwise) */
			if (mm_identity_keyed_other(img, rid, key))
				continue;
			/* nor while its interface's record in this port carries another key and its web is still to be read: the
			 * key to come decides it (the owner's r23 bench: a ZTE with no name of its own, put back in its port, read
			 * by its USB identity as «not its key», its mm12 parked) */
			{
				json_object *lv = cfg.ledger ? json_object_object_get(json_object_object_get(cfg.ledger, "vids"), rid) : NULL;

				/* left out here; the maker guard reads it as a key to come (web_key_coming), the follow as no key */
				if (jstr(lv, "key") && strcmp(jstr(lv, "key"), key) && web_key_coming(rid, rec))
					continue;
			}
			json_object_object_add(present, rid, json_object_new_string(key));
		}
	}
	/* one IMEI on two modems (written into both by their owner): neither follows by it, now or later */
	if (mm_identity_shared(present, id_shared_keys())) {
		ULOG_WARN("two modems report the same IMEI: their names and settings stay with their USB ports\n");
		id_shared_save();
	}
	{
		json_object *ids, *sims = sim_keys_now(&ids);

		json_object_object_foreach(sims, sid, sk)
			id_keys_add(strong, sid, "sim", json_object_get_string(sk));
		json_object_put(sims);
		json_object_put(ids);
	}
	forget_moved_by_key(strong);
	json_object_put(strong);
	/* the keys change first; the follow runs on the next pass, on the image they made */
	if (json_object_array_length(rekey)) {
		json_object_put(present);
		cur = json_object_new_object();
		json_object_object_add(cur, "medvemodem", json_object_get(img));
		checked = mm_cfg_check(cur, rekey);
		apply = json_object_object_get(checked, "apply");
		if (apply && json_object_array_length(apply) && !mm_uci_apply(conf_dir, cfg.savedir, apply, err, sizeof(err)))
			ULOG_INFO("names and settings keyed by the modem's IMEI from its web now (%zu)\n", json_object_array_length(apply));
		json_object_put(checked);
		json_object_put(cur);
		json_object_put(rekey);
		return;
	}
	json_object_put(rekey);
	/* the maker of a modem only its port names, below its IMEI key: the follow waits for the next pass when it changed */
	if (vid_guard(img, present)) {
		json_object_put(present);
		return;
	}
	frozen_follow(present);
	ops = mm_identity_follow(img, present);
	json_object_put(present);
	/* nothing to move by the IMEI: the SIM key (its IMEI or USB identity with its SIM) moves what is left */
	if (!json_object_array_length(ops)) {
		json_object *ids, *sims = sim_keys_now(&ids);

		json_object_put(ops);
		ops = mm_identity_follow_sim(img, sims, ids, id_keys, id_shared_keys());
		json_object_put(sims);
		json_object_put(ids);
	}
	if (!json_object_array_length(ops)) {
		json_object_put(ops);
		return;
	}
	cur = json_object_new_object();
	json_object_object_add(cur, "medvemodem", json_object_get(img));
	checked = mm_cfg_check(cur, ops);
	apply = json_object_object_get(checked, "apply");
	if (apply && json_object_array_length(apply) && mm_uci_apply(conf_dir, cfg.savedir, apply, err, sizeof(err))) {
		if (strcmp(err, id_follow_err))
			ULOG_ERR("names and settings could not follow their modem: %s\n", err);
		snprintf(id_follow_err, sizeof(id_follow_err), "%s", err);
	} else {
		/* the moves alone (Gemini's review of r15: a merge's delete-section has no option, its copied fields no
		 * expect, and the journal read both as moves; strcmp on the missing option crashed the engine) */
		json_object *mv = mm_identity_moves(img, apply);

		id_follow_err[0] = '\0';
		for (i = 0; i < json_object_array_length(mv); i++) {
			json_object *m = json_object_array_get_idx(mv, i);
			const char *to = jstr(m, "to"), *from = jstr(m, "from"), *type = jstr(m, "type");
			char detail[200];

			if (!strncmp(to, "parked:", 7)) {
				snprintf(detail, sizeof(detail), "%s: parked, another modem is in this port", type);
				ULOG_INFO("%s settings of %s parked: another modem is in its port\n", type, from);
				if (rec_states)
					json_object_object_del(rec_states, from);
				mm_history_add(&history, from, (long long)time(NULL), now_mono_ms(), "settings-follow", detail);
			} else {
				snprintf(detail, sizeof(detail), "%s: from %.160s", type, strncmp(from, "parked:", 7) ? from : "parked");
				ULOG_INFO("%s settings followed their modem to %s (from %s)\n", type, to,
					  strncmp(from, "parked:", 7) ? from : "parked");
				mm_history_add(&history, to, (long long)time(NULL), now_mono_ms(), "settings-follow", detail);
				forget_moved(from, to);
			}
			history_dirty = true;
		}
		json_object_put(mv);
	}
	json_object_put(checked);
	json_object_put(cur);
	json_object_put(ops);
}

/* what keeps a modem's name and settings with it: its own USB serial, its IMEI key, or only the port */
static const char *name_follows(const char *id, json_object *rec)
{
	json_object *mm = mm_devices && id ? json_object_object_get(mm_devices, id) : NULL;

	if (jstr(rec, "identity_strength") && !strcmp(jstr(rec, "identity_strength"), "serial"))
		return "serial";
	if (id_salt_state > 0 && mm_valid_imei(jstr(mm, "imei"))) {
		char key[MM_IMEI_KEY_SIZE];

		mm_imei_key(id_salt, jstr(mm, "imei"), key);
		return json_object_object_get(id_shared_keys(), key) ? "port" : "imei";
	}
	return "port";
}

/* the operator's label of a SIM: config sim / option key (the salted ICCID) / option number, option description */
static json_object *sim_label(const char *iccid)
{
	json_object *img = medvemodem_uci(), *o;

	char key[MM_IMEI_KEY_SIZE];

	if (!img || !sim_label_key_of(iccid, key))
		return NULL;
	json_object_object_foreach(img, sec, s) {
		(void)sec;
		char old[MM_IMEI_KEY_SIZE];

		if (strcmp(jstr(s, ".type") ? jstr(s, ".type") : "", "sim"))
			continue;
		/* a label still under its ICCID (written by hand, or before identity_sync keyed it): matched by its key too */
		if (!(jstr(s, "key") && !strcmp(jstr(s, "key"), key)) &&
		    !(jstr(s, "iccid") && sim_label_key_of(jstr(s, "iccid"), old) && !strcmp(old, key)))
			continue;
		if (!(jstr(s, "number") && *jstr(s, "number")) && !(jstr(s, "description") && *jstr(s, "description")) &&
		    !(jstr(s, "sms_center") && *jstr(s, "sms_center")))
			return NULL;
		o = json_object_new_object();
		if (jstr(s, "number") && *jstr(s, "number"))
			json_object_object_add(o, "number", json_object_new_string(jstr(s, "number")));
		if (jstr(s, "description") && *jstr(s, "description"))
			json_object_object_add(o, "description", json_object_new_string(jstr(s, "description")));
		if (jstr(s, "sms_center") && *jstr(s, "sms_center"))
			json_object_object_add(o, "sms_center", json_object_new_string(jstr(s, "sms_center")));
		return o;
	}
	return NULL;
}

/*
 * The SMS centre the operator gave a SIM (config sim / option sms_center, by
 * its ICCID): every message sent from it carries that centre — in the PDU over
 * AT, `smsc=` to ModemManager. NULL: the one written on the SIM.
 */
const char *sms_center_of(const char *id)
{
	static char buf[24];
	json_object *mm = mm_devices && id ? json_object_object_get(mm_devices, id) : NULL;
	json_object *lab = sim_label(sim_iccid_of(id, mm));
	const char *v = jstr(lab, "sms_center");

	buf[0] = '\0';
	if (v && mm_sms_number_ok(v))
		snprintf(buf, sizeof(buf), "%s", v);
	json_object_put(lab);
	return buf[0] ? buf : NULL;
}

#define USB_POWER_WINDOW_S 600
static void usb_keep_awake(const char *id, const char *usb_path)
{
	json_object *c = core_uci();
	char path[300], now[16] = "";
	FILE *f;

	if (c && jstr(c, "usb_autosuspend") && !strcmp(jstr(c, "usb_autosuspend"), "1"))
		return;
	if (strchr(usb_path, '/') || strstr(usb_path, ".."))
		return;
	snprintf(path, sizeof(path), "%s/%s/power/control", SYS_USB, usb_path);
	if (!(f = fopen(path, "r")))
		return;
	if (!fgets(now, sizeof(now), f))
		*now = 0;
	fclose(f);
	if (strncmp(now, "auto", 4))
		return;
	if ((f = fopen(path, "w"))) {
		bool ok = fputs("on\n", f) >= 0;

		ok = !fclose(f) && ok;
		if (ok)
			ULOG_INFO("%s: USB autosuspend off for %s (a suspended modem's data path hangs)\n", id, usb_path);
	}
}

void usb_power_scan(void)
{
	const char *file = getenv("MEDVEMODEM_KMSG_FILE"), *nowenv = getenv("MEDVEMODEM_KMSG_NOW");
	char *log = NULL;
	struct timespec ts;
	double now;

	if (file) {
		log = slurp(file);
	} else {
		int size = klogctl(10, NULL, 0), n;

		if (size > 0 && (log = calloc(1, (size_t)size + 1))) {
			n = klogctl(3, log, size);
			if (n < 0) {
				free(log);
				log = NULL;
			} else {
				log[n] = 0;
			}
		}
	}
	clock_gettime(CLOCK_BOOTTIME, &ts);
	now = nowenv ? strtod(nowenv, NULL) : ts.tv_sec + ts.tv_nsec / 1e9;
	json_object_put(usb_power);
	usb_power = NULL;
	json_object_put(usb_txstall);
	usb_txstall = NULL;
	if (log && registry.devices) {
		json_object_object_foreach(registry.devices, id, rec) {
			const char *att = jstr(rec, "attachment_id");
			char last[200];
			int n;

			if (!att || strncmp(att, "usb:", 4))
				continue;
			if (json_object_get_boolean(json_object_object_get(rec, "present")))
				usb_keep_awake(id, att + 4);
			n = mm_usb_tx_stalls(log, att + 4, now, USB_POWER_WINDOW_S, last, sizeof(last));
			if (n) {
				json_object *o = json_object_new_object();

				if (!usb_txstall)
					usb_txstall = json_object_new_object();
				json_object_object_add(o, "events", json_object_new_int(n));
				json_object_object_add(o, "last", json_object_new_string(last));
				json_object_object_add(usb_txstall, id, o);
			}
			n = mm_usb_power_events(log, att + 4, now, USB_POWER_WINDOW_S, last, sizeof(last));
			if (!n)
				continue;
			if (!usb_power)
				usb_power = json_object_new_object();
			{
				json_object *o = json_object_new_object();
				json_object_object_add(o, "events", json_object_new_int(n));
				json_object_object_add(o, "last", json_object_new_string(last));
				json_object_object_add(usb_power, id, o);
			}
		}
	}
	free(log);
}

/*
 * The modem's connection settings for the page (spec 25.9.10): which
 * interface carries it, whether the engine manages it or it is the user's
 * (the image's "modem", one made by hand: it can be handed over, option
 * adopt), the APN and IP type set, and an APN suggestion for the SIM's
 * network from profiles/apn.json.
 */
static struct { char *db, *overrides; struct timespec db_mtime; char db_path[PATH_MAX]; } apn_data;
static json_object *apn_cache;		/* device_id -> {"key", "pick"} */


/* the APN data: a database fetched by apn-update (state dir) before the packaged one; re-read when it changes */
static void apn_load(void)
{
	char etc[PATH_MAX], pkg[PATH_MAX];
	const char *path;
	struct stat st;

	snprintf(etc, sizeof(etc), "%s/providers.tsv", state_dir);
	snprintf(pkg, sizeof(pkg), "%s/providers.tsv", APN_DIR);
	path = !stat(etc, &st) && st.st_size > 0 ? etc : pkg;
	if (stat(path, &st)) {
		memset(&st, 0, sizeof(st));
	}
	if (!apn_data.db || strcmp(path, apn_data.db_path) || st.st_mtim.tv_sec != apn_data.db_mtime.tv_sec ||
	    st.st_mtim.tv_nsec != apn_data.db_mtime.tv_nsec) {
		free(apn_data.db);
		apn_data.db = slurp(path);
		apn_data.db_mtime = st.st_mtim;
		snprintf(apn_data.db_path, sizeof(apn_data.db_path), "%s", path);
		json_object_put(apn_cache);
		apn_cache = NULL;
	}
	if (!apn_data.overrides) {
		snprintf(pkg, sizeof(pkg), "%s/overrides.list", APN_DIR);
		apn_data.overrides = slurp(pkg);
	}
}

static json_object *apn_suggest(const char *id, json_object *mm)
{
	json_object *card = json_object_object_get(mm, "sim_card"), *sec = sim_secret ? json_object_object_get(sim_secret, id) : NULL;
	struct mm_apn_sim sim = { jstr(card, "operator_code"), jstr(sec, "imsi"), jstr(card ? card : sec, card ? "operator_name" : "spn"), jstr(card ? card : sec, "gid1"),
				  jstr(sec, "iccid"), jstr(mm, "operator_code") };
	json_object *c, *pick;
	char key[512];

	apn_load();
	/* a new database clears the cache (apn_load) */
	snprintf(key, sizeof(key), "%.32s|%.20s|%.64s|%.40s|%.24s|%.16s", sim.home ? sim.home : "", sim.imsi ? sim.imsi : "",
		 sim.spn ? sim.spn : "", sim.gid1 ? sim.gid1 : "", sim.iccid ? sim.iccid : "", sim.network ? sim.network : "");
	if (!apn_cache)
		apn_cache = json_object_new_object();
	c = json_object_object_get(apn_cache, id);
	if (!c || !jstr(c, "key") || strcmp(jstr(c, "key"), key)) {
		c = json_object_new_object();
		json_object_object_add(c, "key", json_object_new_string(key));
		json_object_object_add(c, "pick", mm_apn_pick(apn_data.db, apn_data.overrides, &sim));
		json_object_object_add(apn_cache, id, c);
	}
	pick = json_object_object_get(c, "pick");
	return pick ? json_object_get(pick) : NULL;
}

json_object *decision_of(const char *id)
{
	json_object *img = medvemodem_uci();

	if (!img || !id)
		return NULL;
	json_object_object_foreach(img, sec, s) {
		(void)sec;
		if (jstr(s, ".type") && !strcmp(jstr(s, ".type"), "device") && jstr(s, "id") && !strcmp(jstr(s, "id"), id))
			return s;
	}
	return NULL;
}

/* dnsmasq asks only its own servers, not the uplinks' (option noresolv: podkop points it at its sing-box, 127.0.0.42):
 * the DNS of a modem's session, the operator's or typed, does not reach the router's names. Read at most every 30 s */
static bool dnsmasq_noresolv(void)
{
	static long long at = -1;
	static bool on;
	long long now = now_mono_ms();

	if (at < 0 || now - at >= 30000) {
		static const char *const pkgs[] = { "dhcp", NULL };
		char err[160];
		json_object *img = mm_uci_read(conf_dir, pkgs, err, sizeof(err)), *dhcp = json_object_object_get(img, "dhcp");

		on = false;
		if (dhcp) {
			json_object_object_foreach(dhcp, sec, val) {
				(void)sec;
				if (jstr(val, ".type") && !strcmp(jstr(val, ".type"), "dnsmasq") && jstr(val, "noresolv") &&
				    !strcmp(jstr(val, "noresolv"), "1"))
					on = true;
			}
		}
		json_object_put(img);
		at = now;
	}
	return on;
}

json_object *connection_of(const char *id, json_object *srv)
{
	json_object *c = json_object_new_object(), *led = mm_cfgtxn_ledger(&cfg, id), *dec = decision_of(id);
	json_object *netif = iface_checks ? json_object_object_get(iface_checks, id) : NULL, *first = NULL, *op;
	const char *iface;
	bool managed = jstr(led, "interface") != NULL;
	size_t i;

	for (i = 0; netif && i < json_object_array_length(netif); i++) {
		json_object *n = json_object_array_get_idx(netif, i);

		/* another modem's interface the engine runs, left on this modem's port, is not this modem's (2026-11-10: the
		 * M150-4 read the moved MF192's mm8 as its own: no «Подключить», no web chip) */
		if (json_object_get_boolean(json_object_object_get(n, "engine")) &&
		    !(managed && jstr(n, "name") && !strcmp(jstr(n, "name"), jstr(led, "interface"))))
			continue;
		if (!first || (managed && jstr(n, "name") && !strcmp(jstr(n, "name"), jstr(led, "interface"))))
			first = n;
	}
	iface = managed ? jstr(led, "interface") : jstr(first, "name");
	json_object_object_add(c, "interface", iface ? json_object_new_string(iface) : NULL);
	json_object_object_add(c, "managed", json_object_new_boolean(managed));
	/* the modem's priority is its interface's route metric: the lowest carries the traffic (spec 20.8) */
	if (iface && iface_metrics && json_object_object_get(iface_metrics, iface))
		json_object_object_add(c, "metric", json_object_get(json_object_object_get(iface_metrics, iface)));
	if (managed && iface) {
		char key[128];

		snprintf(key, sizeof(key), "network.%s", iface);
		json_object_object_add(c, "adopted", json_object_new_boolean(json_object_get_boolean(json_object_object_get(
			json_object_object_get(json_object_object_get(led, "sections"), key), "adopted"))));
	}
	if (!managed && jstr(first, "name"))
		json_object_object_add(c, "user_interface", json_object_new_string(jstr(first, "name")));
	else if (!managed && user_ifaces && jstr(user_ifaces, id))
		json_object_object_add(c, "user_interface", json_object_new_string(jstr(user_ifaces, id)));
	/* a session interface set up outside MedveModem (mgr_foreign.c): the modem is its until the operator hands it over */
	if (!managed && foreign_of(id)) {
		json_object *f = foreign_of(id), *v = json_object_new_object();

		json_object_object_add(v, "interface", json_object_new_string(jstr(f, "interface")));
		json_object_object_add(v, "proto", json_object_new_string(jstr(f, "proto")));
		if (json_object_get_boolean(json_object_object_get(f, "off")))
			json_object_object_add(v, "off", json_object_new_boolean(1));
		if (foreign_handed(id))
			json_object_object_add(v, "handed", json_object_new_boolean(1));
		json_object_object_add(c, "foreign", v);
		if (!jstr(first, "name"))
			json_object_object_add(c, "user_interface", json_object_new_string(jstr(f, "interface")));
	}
	/* unset is on only before the modem has an interface (the owner, 2026-10-17: a new modem takes its SIM's
	 * APN); a working setup, ours or the operator's, keeps what it has (review 2026-10-17) */
	json_object_object_add(c, "auto_connect", json_object_new_boolean(!jstr(dec, "auto_connect") || strcmp(jstr(dec, "auto_connect"), "0")));
	if (jstr(dec, "apn_auto") ? strcmp(jstr(dec, "apn_auto"), "0") != 0 : !iface) {
		/* the field is the administrator's: what they typed, never the APN taken from the SIM (which the
		 * interface carries), or a save would freeze it */
		json_object_object_add(c, "apn_auto", json_object_new_boolean(1));
		if (jstr(dec, "apn") && *jstr(dec, "apn"))
			json_object_object_add(c, "apn", json_object_new_string(jstr(dec, "apn")));
		if (jstr(first, "apn") && *jstr(first, "apn"))
			json_object_object_add(c, "apn_in_use", json_object_new_string(jstr(first, "apn")));
	} else if (jstr(dec, "apn") || jstr(first, "apn")) {
		json_object_object_add(c, "apn", json_object_new_string(jstr(dec, "apn") ? jstr(dec, "apn") : jstr(first, "apn")));
	}
	if (jstr(dec, "iptype") || jstr(first, "iptype"))
		json_object_object_add(c, "iptype", json_object_new_string(jstr(dec, "iptype") ? jstr(dec, "iptype") : jstr(first, "iptype")));
	{
		/* the DNS servers typed for this modem (option dns), used instead of the operator's */
		json_object *dns = mm_netcfg_manual_dns(dec);

		if (dns)
			json_object_object_add(c, "dns", dns);
		json_object_object_add(c, "dns_mode", json_object_new_string(jstr(dec, "dns_mode") && !strcmp(jstr(dec, "dns_mode"), "replace") ?
									      "replace" : "add"));
		if (dnsmasq_noresolv())
			json_object_object_add(c, "dns_bypassed", json_object_new_boolean(1));
	}
	/* the operator's choices the modem page shows: who drives the modem, the AT interface */
	json_object_object_add(c, "backend", json_object_new_string(jstr(dec, "backend") && *jstr(dec, "backend") ? jstr(dec, "backend") : "auto"));
	if (jstr(dec, "at_interface") && *jstr(dec, "at_interface"))
		json_object_object_add(c, "at_interface", json_object_new_string(jstr(dec, "at_interface")));
	{
		json_object *uc = usbconf_view(id, srv);

		if (uc)
			json_object_object_add(c, "usb_config", uc);
	}
	/* the SIM PIN kept for netifd (option pin -> pincode): only whether there is one, never the digits */
	json_object_object_add(c, "pin_saved", json_object_new_boolean(jstr(dec, "pin") && *jstr(dec, "pin")));
	/* the modem web's password (HiLink, ZTE): only whether there is one, for a web modem */
	if (jstr(json_object_object_get(srv, "owner"), "control") && !strcmp(jstr(json_object_object_get(srv, "owner"), "control"), "hilink"))
		json_object_object_add(c, "web_password_saved", json_object_new_boolean(jstr(dec, "web_password") && *jstr(dec, "web_password")));
	/* its web page through the router: the port on the router's own address (web-forward) */
	webfwd_view(id, c);
	if (sim_known(srv) && (op = apn_suggest(id, json_object_object_get(srv, "modemmanager")))) {
		json_object *mm = json_object_object_get(srv, "modemmanager"), *card = json_object_object_get(mm, "sim_card");
		const char *name = jstr(card, "operator_name") ? jstr(card, "operator_name") : mm ? jstr(mm, "operator") : sim_spn_of(id);

		if (name)
			json_object_object_add(op, "operator", json_object_new_string(name));
		json_object_object_add(c, "apn_suggestion", op);
	}
	if ((op = ttl_view(id)))
		json_object_object_add(c, "ttl", op);
	if ((op = ttl_in_view(id)))
		json_object_object_add(c, "ttl_in", op);
	if (dial_last && json_object_object_get(dial_last, id))
		json_object_object_add(c, "dial", json_object_get(json_object_object_get(dial_last, id)));
	{
		/* down and kept down: by the operator (connect, kept on flash), else netifd gave up (autostart off
		 * after an error) and the engine brings it up again (iface_retry) */
		json_object *nd = json_object_object_get(json_object_object_get(srv, "session"), "netifd"), *as, *errs;
		json_object *known = deactivated ? json_object_object_get(deactivated, id) : NULL;

		as = json_object_object_get(nd, "autostart");
		errs = json_object_object_get(nd, "errors");
		if (iface && nd && !json_object_get_boolean(json_object_object_get(nd, "up")) && as && !json_object_get_boolean(as)) {
			json_object *d = known ? json_object_get(known) : json_object_new_object();

			if (!known) {
				json_object *rs = iface_retries ? json_object_object_get(iface_retries, id) : NULL;

				json_object_object_add(d, "by", json_object_new_string(operator_down(nd) ? "ifdown" : "netifd"));
				if (errs && json_object_is_type(errs, json_type_array) && json_object_array_length(errs))
					json_object_object_add(d, "why", json_object_get(json_object_array_get_idx(errs, 0)));
				if (rs) {
					long long left = (json_object_get_int64(json_object_object_get(rs, "next")) - now_mono_ms()) / 1000;

					json_object_object_add(d, "retry_in_s", json_object_new_int64(left > 0 ? left : 0));
					json_object_object_add(d, "retries", json_object_get(json_object_object_get(rs, "step")));
				}
			}
			json_object_object_add(c, "deactivated", d);
		}
	}
	{
		/* the network refused the registration: since when, and when the next connect is tried (LuCI's card) */
		json_object *dn = reg_denied ? json_object_object_get(reg_denied, id) : NULL;

		if (dn) {
			json_object *o = json_object_new_object();
			long long left = (json_object_get_int64(json_object_object_get(dn, "mono")) +
					  (budget_override_ms ? 3000 : MM_DENIED_RETRY_MS) - now_mono_ms()) / 1000;

			json_object_object_add(o, "since", json_object_get(json_object_object_get(dn, "since")));
			json_object_object_add(o, "at", json_object_get(json_object_object_get(dn, "at")));
			json_object_object_add(o, "retry_in_s", json_object_new_int64(left > 0 ? left : 0));
			json_object_object_add(c, "registration_denied", o);
		}
	}
	json_object_put(led);
	return c;
}

/*
 * option apn_auto '1' (the owner's request, test report 2026-10-15): the APN follows the SIM. A
 * modem whose interface MedveModem manages and whose session is not up gets its configuration
 * again when the APN it should have (the one the operator typed, else the SIM's suggestion)
 * differs from the one written (a SIM swapped, a database
 * update); a working connection is left alone until it drops. One APN tried once per modem, so a
 * wrong suggestion does not loop; one modem at a time, never while a change or a recovery runs.
 */
static json_object *apn_auto_tried;	/* device id -> the APN last applied automatically */

void apn_auto_sync(void)
{
	if (job_is_active() || reload_is_running() || pending_release_active() || !registry.devices)
		return;
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *dec = decision_of(id), *srv, *led, *o;
		const char *sug, *want, *iface, *applied, *ss, *tried;
		char key[128], detail[160];

		/* following a swapped SIM stays opt-in ('1'): a modem left with the default takes its SIM's APN when its
		 * interface is made, and is not reconfigured under a running setup afterwards */
		if (!dec || !jstr(dec, "apn_auto") || strcmp(jstr(dec, "apn_auto"), "1") ||
		    !json_object_get_boolean(json_object_object_get(rec, "present")) || esim_reserved(id) || rec_busy(id) || frozen(id))
			continue;
		led = mm_cfgtxn_ledger(&cfg, id);
		iface = jstr(led, "interface");
		if (!iface) {		/* not brought up through MedveModem yet: the operator's first «Подключить» does it */
			json_object_put(led);
			continue;
		}
		snprintf(key, sizeof(key), "network.%s", iface);
		applied = jstr(json_object_object_get(json_object_object_get(json_object_object_get(led, "sections"), key), "fields"), "apn");
		srv = served(rec);
		sug = jstr(json_object_object_get(json_object_object_get(srv, "connection"), "apn_suggestion"), "apn");
		want = jstr(dec, "apn") && *jstr(dec, "apn") ? jstr(dec, "apn") : sug && *sug ? sug : NULL;
		ss = jstr(json_object_object_get(srv, "session"), "state");
		tried = apn_auto_tried ? jstr(apn_auto_tried, id) : NULL;
		if (!want || (applied && !strcmp(applied, want)) || (ss && (!strcmp(ss, "connected") || !strcmp(ss, "connecting"))) ||
		    (tried && !strcmp(tried, want))) {
			json_object_put(srv);
			json_object_put(led);
			continue;
		}
		if (!apn_auto_tried)
			apn_auto_tried = json_object_new_object();
		json_object_object_add(apn_auto_tried, id, json_object_new_string(want));
		snprintf(detail, sizeof(detail), "%s: %s -> %s%s", iface, applied ? applied : "(none)", want, jstr(dec, "apn") && *jstr(dec, "apn") ? " (typed)" : "");
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "apn-auto", detail);
		history_dirty = true;
		ULOG_INFO("apn_auto: %s for %s\n", detail, id);
		o = json_object_new_object();
		bringup_go(rec, o);
		json_object_put(o);
		json_object_put(srv);
		json_object_put(led);
		return;		/* one modem at a time: the next pass takes the next */
	}
}

/*
 * -b 1 (UCI core.auto_connect, default on in the init script; the owner, 2026-10-17: «авто подключение с выбором
 * APN авто»): a modem nothing connects, one with no interface of MedveModem's and none of the operator's, is
 * brought up by itself with its SIM's APN (apn_auto is on unless set '0'), once per attachment. Not a modem
 * QModem drives, nor one whose owner is not settled, waiting for a driver the router lacks, held by an eSIM
 * operation or a recovery, or with `option auto_connect '0'` in its device section. ModemManager's modem waits
 * until ModemManager holds it in a usable state (disabled counts: the bring-up enables it).
 */
static int auto_connect_on;
static json_object *auto_connect_tried;	/* "<id>|<generation>" -> true */

void auto_connect_sync(void)
{
	if (!auto_connect_on || job_is_active() || reload_is_running() || pending_release_active() || !registry.devices)
		return;
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *dec, *srv, *led, *conn, *miss, *mm = NULL, *o;
		const char *control, *off;
		char key[192];
		bool go;

		if (!json_object_get_boolean(json_object_object_get(rec, "present")) || esim_reserved(id) || rec_busy(id) ||
		    frozen(id))
			continue;
		/* not before the network config was read for it: an operator's own interface must be seen first
		 * (review 2026-10-17: at boot it ran before and journalled a refusal) */
		if (!iface_checks || !json_object_object_get(iface_checks, id))
			continue;
		snprintf(key, sizeof(key), "%s|%lld", id, (long long)json_object_get_int64(json_object_object_get(rec, "generation")));
		if (auto_connect_tried && json_object_object_get(auto_connect_tried, key))
			continue;
		dec = decision_of(id);
		off = jstr(dec, "auto_connect");
		if (off && !strcmp(off, "0"))
			continue;
		led = mm_cfgtxn_ledger(&cfg, id);
		if (jstr(led, "interface")) {
			json_object_put(led);
			continue;
		}
		json_object_put(led);
		srv = served(rec);
		control = jstr(json_object_object_get(srv, "owner"), "control");
		conn = json_object_object_get(srv, "connection");
		miss = json_object_object_get(srv, "drivers_missing");
		/* a native modem has no owner before its first interface: one with a QMI/MBIM control port where
		 * ModemManager does not run is taken as native (review 2026-10-17: it never connected) */
		go = control && (!strcmp(control, "modemmanager") || !strncmp(control, "netifd-", 7) ||
				 (!strcmp(control, "unresolved") && strcmp(mm_backend, "available") &&
				  json_object_object_get(json_object_object_get(srv, "port_roles"), "control"))) &&
		     !jstr(conn, "interface") && (!jstr(conn, "user_interface") || foreign_adopt(id)) &&
		     !(miss && json_object_array_length(miss));
		if (go && !strcmp(control, "modemmanager"))
			go = mm_devices && json_object_object_get_ex(mm_devices, id, &mm) && mm_state_usable(jstr(mm, "state"));
		json_object_put(srv);
		if (!go)
			continue;
		if (!auto_connect_tried)
			auto_connect_tried = json_object_new_object();
		json_object_object_add(auto_connect_tried, key, json_object_new_boolean(1));
		o = json_object_new_object();
		auto_connecting = true;
		go = bringup_go(rec, o);
		auto_connecting = false;
		ULOG_INFO("auto-connect: %s: a new modem with no interface, bring-up %s\n", id, go ? "started" : jstr(o, "result"));
		mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "auto-connect", go ? "started" : jstr(o, "result"));
		history_dirty = true;
		json_object_put(o);
		return;		/* one modem at a time: the next pass takes the next */
	}
}

/* the router's uplink summary: which path carries the traffic, whether it answers, whether a backup is ready */
static const struct ubus_method methods[] = {
	UBUS_METHOD("presets", m_presets, presets_policy),
	UBUS_METHOD_NOARG("status", m_status),
	UBUS_METHOD("devices", m_devices, devices_policy),
	UBUS_METHOD("device", m_device, device_policy),
	UBUS_METHOD("lookup", m_lookup, lookup_policy),
	UBUS_METHOD("events", m_events, events_policy),
	UBUS_METHOD("lease_acquire", m_lease_acquire, lease_acquire_policy),
	UBUS_METHOD("lease_release", m_lease_release, lease_policy),
	UBUS_METHOD("lease_renew", m_lease_renew, lease_policy),
	UBUS_METHOD_NOARG("leases", m_leases),
	UBUS_METHOD_NOARG("rescan", m_rescan),
	UBUS_METHOD("config_plan", m_config_plan, config_policy),
	UBUS_METHOD("config_apply", m_config_apply, config_policy),
	UBUS_METHOD("config_release", m_config_release, config_policy),
	UBUS_METHOD("config_rollback", m_config_rollback, config_policy),
	UBUS_METHOD("config_state", m_config_state, config_policy),
	UBUS_METHOD_NOARG("orphans", m_orphans),
	UBUS_METHOD("orphan_remove", m_orphan_remove, orphan_remove_policy),
	UBUS_METHOD("bringup", m_bringup, bringup_policy),
	UBUS_METHOD("connect", m_connect, connect_policy),
	UBUS_METHOD("freeze", m_freeze, freeze_policy),
	UBUS_METHOD("forget", m_forget, forget_policy),
	UBUS_METHOD("drop_card", m_drop_card, drop_card_policy),
	UBUS_METHOD("aim", m_aim, aim_policy),
	UBUS_METHOD("web_open", m_web_open, web_open_policy),
	UBUS_METHOD("web_info", m_web_info, web_info_policy),
	UBUS_METHOD("web_reboot", m_web_info, web_info_policy),
	UBUS_METHOD("web_do", m_web_do, web_do_policy),
	UBUS_METHOD("priority", m_priority, priority_policy),
	UBUS_METHOD("phone_report", m_phone_report, phone_policy),
	UBUS_METHOD("at_command", m_at_command, at_policy),
	UBUS_METHOD("metrics", m_metrics, metrics_policy),
	UBUS_METHOD("probe", m_probe, device_policy),
	UBUS_METHOD("radio", m_radio, radio_policy),
	UBUS_METHOD("cells", m_cells, cells_policy),
	UBUS_METHOD("signal_history", m_signal_history, sighist_policy),
	UBUS_METHOD("traffic_history", m_traffic_history, trafhist_policy),
	UBUS_METHOD("channel_history", m_channel_history, chanhist_policy),
	UBUS_METHOD("at_history", m_at_history, at_history_policy),
	UBUS_METHOD("radio_set", m_radio_set, radio_set_policy),
	UBUS_METHOD("radio_confirm", m_radio_confirm, radio_confirm_policy),
	UBUS_METHOD("dial", m_dial, dial_policy),
	UBUS_METHOD("hangup", m_dial, dial_policy),
	UBUS_METHOD("esim_status", m_esim_status, esim_policy),
	UBUS_METHOD("esim_action", m_esim_action, esim_policy),
	UBUS_METHOD("recover", m_recover, recover_policy),
	UBUS_METHOD("recovery", m_recovery, device_policy),
	UBUS_METHOD("check", m_check, device_policy),
	UBUS_METHOD("mm_restart", m_mm_restart, mmr_policy),
	UBUS_METHOD_NOARG("uplink", m_uplink),
	UBUS_METHOD("failover_forgive", m_failover_forgive, forgive_policy),
	UBUS_METHOD("pin", m_pin, pin_policy),
	UBUS_METHOD("modeswitch_fix", m_modeswitch_fix, msw_policy),
	UBUS_METHOD("fcc_unlock", m_fcc_unlock, fcc_policy),
	UBUS_METHOD("modeswitch_run", m_modeswitch_run, msw_policy),
	UBUS_METHOD("failover_manual", m_failover_manual, manual_policy),
	UBUS_METHOD("sms_list", m_sms, sms_policy),
	UBUS_METHOD("sms_send", m_sms, sms_policy),
	UBUS_METHOD("sms_delete", m_sms, sms_policy),
	UBUS_METHOD("sms_center", m_sms, sms_policy),
	UBUS_METHOD("sms_storage", m_sms, sms_policy),
	UBUS_METHOD("sms_clear", m_sms, sms_policy),
	UBUS_METHOD("ussd_start", m_ussd, ussd_policy),
	UBUS_METHOD("ussd_respond", m_ussd, ussd_policy),
	UBUS_METHOD("ussd_cancel", m_ussd, ussd_policy),
	UBUS_METHOD("ussd_status", m_ussd, ussd_policy),
	UBUS_METHOD("sim_unlock", m_sim_unlock, sim_unlock_policy),
	UBUS_METHOD("sim_slot", m_sim_slot, sim_slot_policy),
	UBUS_METHOD("sim_slots", m_sim_slots, sim_slots_policy),
	UBUS_METHOD("sim_watch", m_sim_watch, sim_watch_policy),
	UBUS_METHOD("reregister", m_reregister, reregister_policy),
	UBUS_METHOD("fplmn", m_fplmn, fplmn_policy),
	UBUS_METHOD("handover", m_foreign_handover, foreign_handover_policy),
	UBUS_METHOD("neighbours", m_neighbours, neighbours_policy),
	UBUS_METHOD("alerts", m_alerts, alerts_policy),
	UBUS_METHOD("wlmode", m_wlmode, wlmode_policy),
	UBUS_METHOD_NOARG("usbtree", m_usbtree),
	UBUS_METHOD("usbtree_detail", m_usbtree_detail, usbtree_detail_policy),
	UBUS_METHOD("usb_class", m_usb_class, usb_class_policy),
	UBUS_METHOD("usb_rescue", m_usb_rescue, usb_rescue_policy),
	UBUS_METHOD("usb_rescue_run", m_usb_rescue_run, usb_rescue_run_policy),
};

static struct ubus_object_type object_type = UBUS_OBJECT_TYPE("medvemodem", methods);

struct ubus_object object = {
	.name = "medvemodem",
	.type = &object_type,
	.methods = methods,
	.n_methods = ARRAY_SIZE(methods),
};

static void on_connected(struct ubus_context *ctx)
{
	int rc = ubus_add_object(ctx, &object);

	if (rc)
		ULOG_ERR("cannot publish ubus object: %s\n", ubus_strerror(rc));
	else
		ULOG_INFO("ubus object 'medvemodem' published\n");
	ubus_up = !rc;
	core_session_connect(ctx);
	iface_retry_timer.cb = iface_retry_fired;
	uloop_timeout_set(&iface_retry_timer, budget_override_ms ? 300 : 15000);
}

static void usage(const char *prog)
{
	fprintf(stderr, "Usage: %s [-s ubus-socket] [-S (log to stderr)] [-d (debug)] [-t settle-ms]\n"
			"       [-U uevent-test-socket] [-H history-file]\n"
			"       [-M mmcli-path|none] [-K mmcli-timeout-ms] [-X qmicli-path] [-T route-helper] [-I modemmanager-init] [-J modemmanager-process]\n"
			"       [-O proc-dir] [-V modemmanager-rules-file]\n"
			"       [-C uci-confdir] [-E state-dir] [-W run-dir] [-R reload-hook|none]\n"
			"       [-P netifd-proto-dir] [-B bring-up-budget-ms] [-D dev-dir] [-Q qmodem-dir]\n"
			"       [-Y esim-backend] [-G esim-timeout-ms] [-c 0|1 (cell info and 3GPP location from ModemManager)] [-a 0|1 (antennas over qmicli)]\n"
			"       [-b 0|1 (connect a new modem nothing connects, its APN by the SIM)]\n"
			"       [-g gentle-poll-ms (a look reads ModemManager at most once in it)]\n", prog);
}

/* the ids of a map the registry no longer has, dropped (keys "<id>" or "<id>|<generation>|...": those of an earlier
 * attachment go too); kept_gen: a "<id>|<gen>" key of the current generation stays */
static void map_retain(json_object *map, bool by_generation)
{
	json_object *gone;
	size_t i;

	if (!map || !registry.devices)
		return;
	gone = json_object_new_array();
	{
		json_object_object_foreach(map, key, v) {
			char id[256];
			const char *bar = strchr(key, '|');
			json_object *rec;

			(void)v;
			snprintf(id, sizeof(id), "%.*s", bar ? (int)(bar - key) : (int)strlen(key), key);
			rec = json_object_object_get(registry.devices, id);
			if (!rec || (by_generation && bar && atoll(bar + 1) != json_object_get_int64(json_object_object_get(rec, "generation"))))
				json_object_array_add(gone, json_object_new_string(key));
		}
	}
	for (i = 0; i < json_object_array_length(gone); i++)
		json_object_object_del(map, json_object_get_string(json_object_array_get_idx(gone, i)));
	json_object_put(gone);
}

/*
 * Audit 2026-10-20: the engine's per-device books go with the device (the registry keeps 32 absent ones), and the
 * one-try books of an earlier attachment go when the device re-attaches. The operator's own choices (deactivated,
 * on flash) and the books the managers prune themselves are not touched here.
 */
static void caches_retain(void)
{
	json_object *maps[] = { metrics_cache, cells_cache, radio_cache, probes, dial_plmn, dial_cold, dial_last, stab_state,
				mm_withdrawn, mm_reported, sessions, hostfixes, rec_states };
	size_t i;

	for (i = 0; i < sizeof(maps) / sizeof(maps[0]); i++)
		map_retain(maps[i], false);
	map_retain(iface_tried, true);
	/* HANDOFF 200 item 17: these two lived until the engine stopped */
	map_retain(frozen_withdrawn, false);
	webfwd_retain(registry.devices);
	map_retain(mm_return_tried, true);
	map_retain(auto_connect_tried, true);
	/* audit STAB-04: these kept every device ever seen until the service stopped */
	map_retain(web_id_keys, false);
	map_retain(route_lost, false);
}

int main(int argc, char **argv)
{
	int ch, log_channels = ULOG_SYSLOG, log_level = LOG_INFO;

	while ((ch = getopt(argc, argv, "a:b:g:c:s:Sdt:U:H:M:K:C:E:W:R:P:B:D:Q:Y:G:F:A:w:N:L:X:I:J:O:V:T:h")) != -1) {
		switch (ch) {
		case 's': conn.path = optarg; break;
		case 'S': log_channels = ULOG_STDIO; break;
		case 'd': log_level = LOG_DEBUG; break;
		case 't':
			settle_ms = atoi(optarg);
			if (settle_ms < 50 || settle_ms > 60000) {
				fprintf(stderr, "settle-ms must be 50..60000\n");
				return 2;
			}
			break;
		case 'U': uevent_test_socket = optarg; break;
		case 'H': history_path = optarg; break;
		case 'M': mmcli_path = optarg; break;
		case 'X': qmicli_path = optarg; break;
		case 'T': route_helper = optarg; break;
		case 'I': mm_init_path = optarg; break;
		case 'J': mm_process = optarg; break;
		case 'O': proc_dir = optarg; break;
		case 'V': mm_rules_path = optarg; break;
		case 'K': mm_timeout_ms = atoi(optarg) > 0 ? atoi(optarg) : MM_WORKER_TIMEOUT_MS; break;
		case 'C': conf_dir = optarg; break;
		case 'E': state_dir = optarg; break;
		case 'W': run_dir = optarg; break;
		case 'R': reload_hook = optarg; break;
		case 'P': proto_dir = optarg; break;
		case 'B': budget_override_ms = atoi(optarg); break;
		case 'D': dev_dir = optarg; break;
		case 'Q': qmodem_set_dir(optarg); break;
		case 'Y': esim_set_backend(optarg); break;
		case 'F': host_fixes = atoi(optarg); break;
		case 'A': auto_recovery = atoi(optarg); break;
		case 'w': watch_override_ms = atoi(optarg); break;
		case 'N': uplink_override_ms = atoi(optarg); break;
		case 'L': repair_ifaces = atoi(optarg); break;
		case 'c': cell_info_on = atoi(optarg); break;
		case 'a': antennas_on = atoi(optarg); break;
		case 'b': auto_connect_on = atoi(optarg); break;
		case 'g': mm_gentle_ms = atoi(optarg) > 0 ? atoi(optarg) : 0; break;
		case 'G': esim_set_timeout(atoi(optarg)); break;
		default: usage(argv[0]); return ch == 'h' ? 0 : 2;
		}
	}
	ulog_open(log_channels, LOG_DAEMON, "medvemodemd");
	ulog_threshold(log_level);
	/* qmicli by its full path: the worker shell's lookup found none where /usr/bin/qmicli ran by hand (the owner's
	 * T99 and DW5821e, 2026-10-21: «установите qmi-utils» with qmi-utils installed) */
	if (!strchr(qmicli_path, '/')) {
		static const char *const dirs[] = { "/usr/bin", "/usr/sbin", "/bin", "/sbin" };
		static char found[64];
		size_t d;

		for (d = 0; d < sizeof(dirs) / sizeof(dirs[0]); d++) {
			snprintf(found, sizeof(found), "%s/%s", dirs[d], qmicli_path);
			if (!access(found, X_OK)) {
				qmicli_path = found;
				break;
			}
		}
	}

	started = time(NULL);
	mm_registry_init(&registry);
	mm_history_init(&history, MM_HISTORY_CAP);
	stab_state = json_object_new_object();
	core_session_init();
	core_at_init();
	esim_mgr_start();
	mm_leases_init(&leases);
	lease_timer.cb = lease_timeout;
	core_mm_init();
	read_boot_id();
	last_exit_report(history_load());
	uloop_init();
	/* SIGTERM and SIGINT through uloop's signal queue, not its own handler: that one only sets a flag, and uloop_run
	 * clears the flag when it begins, so a stop that came during the start (the rollback, the loads, the first scans
	 * below) was lost; the engine ran on and procd killed it 5 s later (the owner's OPiZ3, r29 2026-11-25: «not stopped
	 * on SIGTERM, sending SIGKILL» right after a restart). Queued in uloop's pipe, it is served once the loop runs. */
	term_sig.signo = SIGTERM;
	term_sig.cb = on_term;
	uloop_signal_add(&term_sig);
	int_sig.signo = SIGINT;
	int_sig.cb = on_term;
	uloop_signal_add(&int_sig);
	/* an interrupted transaction is rolled back before anything else runs */
	mm_cfgtxn_init(&cfg, conf_dir, state_dir, run_dir);
	known_load();
	deactivated_load();
	frozen_load();
	port_off_restore();
	core_config_recover();
	settle_timer.cb = settle_fired;
	stab_timer.cb = stability_recheck;
	/* Listen before the first scan so nothing between them is missed. */
	if (uevent_open())
		ULOG_ERR("cannot listen to uevents: %s; rescan on request only\n", strerror(errno));
	{
		char dups[PATH_MAX];

		snprintf(dups, sizeof(dups), "%s/serial-dups.json", state_dir);
		mm_discovery_serial_dups_file(dups);	/* serials once seen twice stay no identity (audit of r181, D-01) */
	}
	discovery_pass("start");
	/* ModemManager may still be starting at boot: first look now, then later */
	mm_followups = 2;
	mm_schedule(0);
	quota_mgr_start();
	orphans_start();
	downtime_mgr_start();
	chanhist_mgr_start();
	traffic_mgr_start();
	mmlog_start();
	neighbours_start();
	procs_start();
	kfault_start();
	sms_seen_start();
	radio_mgr_start();
	signal_mgr_start();
	usbtree_start();
	sim_mgr_start();
	simslot_mgr_start();
	simwatch_mgr_start();
	core_uplink_start();
	sms_mgr_start();
	holders_timer.cb = holders_scan;
	uloop_timeout_set(&holders_timer, 0);

	conn.cb = on_connected;
	ubus_auto_connect(&conn);
	{
		int rc = uloop_run();

		last_exit_write("stop", term_signo ? term_signo : rc);
	}
	uloop_signal_delete(&term_sig);
	uloop_signal_delete(&int_sig);

	ubus_auto_shutdown(&conn);
	if (uevent_fd.registered) {
		uloop_fd_delete(&uevent_fd);
		close(uevent_fd.fd);
	}
	core_mm_stop();
	/* the checks still running go with the service, not beside the next start (audit STAB-05) */
	core_uplink_stop_procs();
	usbrescue_stop();

	core_config_stop();
	core_session_stop();
	core_at_stop();
	dnschk_stop();
	json_object_put(apn_auto_tried);
	json_object_put(auto_connect_tried);
	uloop_timeout_cancel(&iface_retry_timer);
	radio_mgr_stop();
	json_object_put(user_ifaces);
	esim_mgr_stop();
	aim_mgr_stop();
	sim_mgr_stop();
	simslot_mgr_stop();
	simwatch_mgr_stop();
	web_mgr_stop();
	redirect_mgr_stop();
	arbiter_mgr_stop();
	usbconf_stop();
	usbtree_stop();
	fastboot_stop();
	fcc_native_stop();
	ttlin_stop();
	profile_override_stop();
	qmodem_stop();
	core_uplink_stop_jobs();
	quota_mgr_stop();
	orphans_stop();
	downtime_mgr_stop();
	chanhist_mgr_stop();
	traffic_mgr_stop();
	mmlog_stop();
	neighbours_stop();
	alert_mgr_stop();
	wlmode_mgr_stop();
	clash_mgr_stop();
	procs_stop();
	kfault_stop();
	sms_seen_stop();
	signal_mgr_stop();
	phone_mgr_stop();
	/* the looks after a restart: their AT+CFUN child would hold the modem's AT port past this engine (the r53 audit) */
	after_stop_all();
	/* the route helper stopped and reaped before the routes are given back: its late `ip route` would cross the restore
	 * (the r52 audit) */
	core_uplink_restore_and_free();
	json_object_put(usb_power);
	json_object_put(usb_txstall);
	json_object_put(iface_checks);
	json_object_put(apn_cache);
	json_object_put(sim_secret);
	known_save();
	json_object_put(known_models);
	json_object_put(id_keys);
	free(apn_data.db);
	free(apn_data.overrides);
	json_object_put(iface_tried);
	json_object_put(mmuci_img);
	uloop_done();
	history_save();
	blob_buf_free(&b);
	blob_buf_free(&eb);
	core_mm_cleanup();
	json_object_put(mm_absent);
	json_object_put(twin_parked);
	json_object_put(twin_net);
	twin_net = NULL;
	twin_parked = NULL;
	core_recovery_stop();
	json_object_put(mm_reported);
	sms_mgr_stop();
	at_hist_stop();
	foreign_stop();
	json_object_put(tty_holders);
	json_object_put(holders_known);
	webfwd_stop();
	hostfix_stop();
	json_object_put(stab_state);
	mm_leases_free(&leases);
	mm_history_free(&history);
	mm_registry_free(&registry);
	ulog_close();
	return 0;
}
