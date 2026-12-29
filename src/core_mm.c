/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * ModemManager worker supervision, device inhibition, and backend hook runner.
 * Extracted from medvemodemd.c (core split stage 4).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <json-c/json.h>
#include <libubox/blobmsg_json.h>
#include <libubox/ulog.h>
#include <libubox/uloop.h>
#include <libubus.h>

#include "at.h"
#include "classify.h"
#include "discovery.h"
#include "history.h"
#include "mm_paths.h"
#include "mmgr.h"
#include "netcfg.h"
#include "profile.h"
#include "registry.h"
#include "roles.h"
#include "daemon.h"
#include "core_config.h"
#include "core_at.h"
#include "core_mm.h"

#define MM_WORKER_MAX_OUTPUT (256 * 1024)
#define MM_MAX_MODEMS 16
#define MM_INHIBITS 8
#define MM_HOOK_TIMEOUT_MS 60000

const char *mmcli_path = "mmcli";
const char *qmicli_path = "qmicli";
int mm_timeout_ms = MM_WORKER_TIMEOUT_MS;
static struct uloop_process mm_proc;
static struct uloop_fd mm_out, mm_step;
static struct uloop_timeout mm_kill_timer, mm_sched_timer;
static int mm_armed_ms = MM_WORKER_TIMEOUT_MS;
static const char *mm_mode = "plain";
static const char *mm_pass_arg = "";
static char mm_step_part[48], mm_last_step[48];
static size_t mm_step_plen;
static long long mm_sched_at = -1;
static char *mm_buf, *mm_list_buf;
long long mm_empty_at = -1;
static int mm_read_listed = -1;
static size_t mm_len, mm_cap, mm_list_len;
bool mm_running;
static bool mm_rerun, mm_killed;
static json_object *mm_mbim_qmi_skip;	/* DBus modem object -> {fails, until, mode} for MBIM qmicli backoff */
static int mm_list_fails;
static long long mm_list_fail_since;
#define MM_LIST_FAIL_LIMIT 3
#define MM_LIST_FAIL_MAX_MS 30000LL
#define MM_LIST_RETRY_MS 5000

struct mm_modem_job {
	bool active, ok, killed;
	long long started_at;
	int skip_mbim;			/* 0=probe all, 1=skip all MBIM qmicli, 2=skip TX/RX only */
	char idx[16];
	char obj[128];
	struct uloop_process proc;
	struct uloop_fd out, step;
	struct uloop_timeout kill_timer;
	char *buf;
	size_t len, cap;
	char step_part[48], last_step[48];
	size_t step_plen;
};

static struct mm_modem_job mm_jobs[MM_MAX_MODEMS];
static int mm_jobs_n, mm_jobs_active;
int mm_followups;
long long mm_last_done = -1;
int mm_gentle_ms;
static long long mm_last_start = -1;

const char *mm_backend = "unknown";
json_object *mm_devices;
long long mm_devices_at;
json_object *mm_unmapped, *mm_conflicts;
int mm_modems;
#define MM_NR_NONE_S 180	/* how long the word «no NR carrier» stands without a new one: the next ask (MM_NR_MS) and a margin */
static const int mm_followup_ms[] = { 45000, 15000 };

static struct inhibit {
	bool used, wanted, forgotten;
	bool parked;
	int failures;
	long long spawned;
	char device_id[160], path[256];
	struct uloop_process proc;
	struct uloop_timeout restart;
} inhibits[MM_INHIBITS];

static struct {
	bool running;
	struct uloop_process proc;
	struct uloop_timeout kill;
	void (*done)(int status);
} hook;

/* ---- ModemManager worker ---- */

/* sh only glues fixed mmcli calls; nothing from outside reaches the scripts.
 * Phase 1 (mm_list_script): list active ModemManager modem objects with a per-call --timeout=4.
 * Phase 2 (mm_modem_script): poll one modem ($7) in isolation so one stalled modem never blocks the others;
 * $8=1 skips qmicli --device-open-mbim for an MBIM modem whose previous qmicli probe failed or timed out. */
static const char mm_list_script[] =
	"m=$1\n"
	"st() { printf '%s\\n' \"$1\" >&3 2>/dev/null || :; }\n"
	"st list\n"
	"list=$(\"$m\" --timeout=4 -J -L 2>/dev/null); rc=$?\n"
	"[ $rc -eq 127 ] && exit 127\n"
	"[ $rc -eq 0 ] || exit 3\n"
	"printf '%s\\n' \"$list\"\n"
	"exit 0\n";

static const char mm_modem_script[] =
	"m=$1; i=$7; skip_mbim_qmi=$8\n"
	"st() { printf '%s\\n' \"$1\" >&3 2>/dev/null || :; }\n"
	"st \"m$i:info\"\n"
	"mj=$(\"$m\" --timeout=4 -J -m \"$i\" 2>/dev/null) || exit 4\n"
	"[ -n \"$mj\" ] || exit 4\n"
	"printf '%s\\n' \"$mj\"\n"
	/* the SIM: its home network, operator name and GID1 pick the APN suggestion (identifiers are served, never logged or kept on flash) */
	"s=$(printf '%s' \"$mj\" | tr ',{}' '\\n\\n\\n' | sed -n 's#.*\"sim\" *: *\"/org/freedesktop/ModemManager1/SIM/\\([0-9][0-9]*\\)\".*#\\1#p' | head -n 1)\n"
	"if [ -n \"$s\" ]; then st \"m$i:sim\"; \"$m\" --timeout=4 -J -i \"$s\" 2>/dev/null && printf '\\n'; fi\n"
	/* extended signal (RSRP, SINR) for the signal bars; MM polls it only once asked to, every 30 s */
	"st \"m$i:signal\"\n"
	"if sj=$(\"$m\" --timeout=4 -J -m \"$i\" --signal-get 2>/dev/null); then\n"
	"  printf '%s\\n' \"$sj\"\n"
	"  case $(printf '%s' \"$sj\" | tr -d ' ') in *'\"rate\":\"0\"'*) st \"m$i:signal-setup\"; \"$m\" --timeout=4 -m \"$i\" --signal-setup=30 >/dev/null 2>&1;; esac\n"
	"fi\n"
	/* radio details every 30 s at most ($2 = cells): 3GPP location and serving/neighbour cells (ModemManager >= 1.20) */
	"if [ \"$2\" = cells-bg ]; then st \"m$i:cells-bg\"; \"$m\" --timeout=5 -J -m \"$i\" --get-cell-info 2>/dev/null && printf '\\n'; fi\n"
	"if [ \"$2\" = cells ]; then\n"
	"  st \"m$i:location\"\n"
	"  lj=$(\"$m\" --timeout=5 -J -m \"$i\" --location-get 2>/dev/null) && printf '%s\\n' \"$lj\"\n"
	"  case $(printf '%s' \"$lj\" | tr -d ' ') in *'\"cid\":\"--\"'*|*'\"cid\":\"\"'*|'') st \"m$i:location-enable\"; \"$m\" --timeout=5 -m \"$i\" --location-enable-3gpp >/dev/null 2>&1;; esac\n"
	"  st \"m$i:cells\"\n"
	"  \"$m\" --timeout=5 -J -m \"$i\" --get-cell-info 2>/dev/null && printf '\\n'\n"
	"fi\n"
	/* $2 = ant / cells: antennas and CA over qmicli (qmi-proxy or mbim-proxy) */
	"if [ \"$2\" = cells ] || [ \"$2\" = ant ]; then\n"
	"  w=$(printf '%s' \"$mj\" | tr ',[]' '\\n\\n\\n' | sed -nE 's#.*\"(cdc-wdm[0-9]+) \\((qmi|mbim)\\)\".*#\\1 \\2#p' | head -n 1)\n"
	"  q=$(command -v \"$3\" 2>/dev/null || PATH=/usr/sbin:/usr/bin:/sbin:/bin command -v \"$3\" 2>/dev/null); t=$(command -v timeout 2>/dev/null); if [ -z \"$t\" ]; then b=$(command -v medvemodem 2>/dev/null); [ -z \"$b\" ] && [ -x /usr/sbin/medvemodem ] && b=/usr/sbin/medvemodem; [ -n \"$b\" ] && t=\"$b _timeout\"; fi\n"
	"  if [ -z \"$q\" ]; then printf '{\"txrx-why\":\"no-qmicli\"}\\n'\n"
	"  elif [ -z \"$w\" ]; then printf '{\"txrx-why\":\"no-control-port\"}\\n'\n"
	"  elif [ \"${w#* }\" = mbim ] && [ \"$skip_mbim_qmi\" = 1 ]; then printf '{\"txrx-why\":\"failed\"}\\n'\n"
	"  else\n"
	"    o=; [ \"${w#* }\" = mbim ] && o=--device-open-mbim; got=\n"
	"    if [ \"${w#* }\" = mbim ] && [ \"$skip_mbim_qmi\" = 2 ]; then\n"
	"      printf '{\"txrx-why\":\"failed\"}\\n'\n"
	"    else\n"
	"      for r in lte 5gnr; do\n"
	"        [ $r = 5gnr ] && case $(printf '%s' \"$mj\" | tr -d ' ') in *'5gnr'*) ;; *) continue;; esac\n"
	"        st \"m$i:qmicli-txrx\"\n"
	"        ${t:+$t 3} \"$q\" -p $o -d \"/dev/${w% *}\" --nas-get-tx-rx-info=$r 2>/dev/null | awk -F\"'\" -v ri=$r \"$4\" && got=1\n"
	"      done\n"
	"      [ -n \"$got\" ] || printf '{\"txrx-why\":\"failed\"}\\n'\n"
	"    fi\n"
	"    case $(printf '%s' \"$mj\" | tr -d ' ') in *'\"lte\"'*) st \"m$i:qmicli-ca\"; ${t:+$t 3} \"$q\" -p $o -d \"/dev/${w% *}\" --nas-get-lte-cphy-ca-info 2>/dev/null | awk -F\"'\" \"$5\";; esac\n"
	"    case $(printf '%s' \"$mj\" | tr -d ' ') in *'5gnr'*) st \"m$i:qmicli-siginfo\"; ${t:+$t 3} \"$q\" -p $o -d \"/dev/${w% *}\" --nas-get-signal-info 2>/dev/null | awk -F\"'\" \"$6\";; esac\n"
	"    if [ \"${w#* }\" = qmi ]; then\n"
	"      st \"m$i:qmicli-wda\"\n"
	"      wf=$(${t:+$t 3} \"$q\" -p -d \"/dev/${w% *}\" --wda-get-data-format 2>/dev/null | sed -n \"s/.*Link layer protocol:[[:space:]]*'\\([^']*\\)'.*/\\1/p\" | head -n 1)\n"
	"      nd=$(printf '%s' \"$mj\" | tr ',[]' '\\n\\n\\n' | sed -nE 's#.*\"([a-zA-Z0-9_-]+) \\(net\\)\".*#\\1#p' | head -n 1)\n"
	"      dr=; [ -n \"$nd\" ] && [ -r \"/sys/class/net/$nd/qmi/raw_ip\" ] && read -r dr < \"/sys/class/net/$nd/qmi/raw_ip\"\n"
	"      df=; [ \"$dr\" = Y ] && df=raw-ip; [ \"$dr\" = N ] && df=802-3\n"
	"      [ -n \"$wf\" ] && [ -n \"$df\" ] && printf '{\"qmi-format\":{\"modem\":\"%s\",\"driver\":\"%s\"}}\\n' \"$wf\" \"$df\"\n"
	"    fi\n"
	"  fi\n"
	"fi\n"
	/* $2 = nr: no page looks, yet «5G» of an MBIM modem goes to the history and the bot: is there an NR carrier? */
	"if [ \"$2\" = nr ] && [ \"$skip_mbim_qmi\" != 1 ]; then case $(printf '%s' \"$mj\" | tr -d ' ') in *'5gnr'*)\n"
	"  w=$(printf '%s' \"$mj\" | tr ',[]' '\\n\\n\\n' | sed -nE 's#.*\"(cdc-wdm[0-9]+) \\(mbim\\)\".*#\\1#p' | head -n 1)\n"
	"  q=$(command -v \"$3\" 2>/dev/null || PATH=/usr/sbin:/usr/bin:/sbin:/bin command -v \"$3\" 2>/dev/null); t=$(command -v timeout 2>/dev/null); if [ -z \"$t\" ]; then b=$(command -v medvemodem 2>/dev/null); [ -z \"$b\" ] && [ -x /usr/sbin/medvemodem ] && b=/usr/sbin/medvemodem; [ -n \"$b\" ] && t=\"$b _timeout\"; fi\n"
	"  if [ -n \"$w\" ] && [ -n \"$q\" ]; then st \"m$i:qmicli-siginfo\"; { ${t:+$t 3} \"$q\" -p --device-open-mbim -d \"/dev/$w\" --nas-get-signal-info 2>/dev/null; echo rc=$?; } | awk -F\"'\" \"$6\"; fi;;\n"
	"esac; fi\n"
	"for b in $(printf '%s' \"$mj\" | tr ',' '\\n' | sed -n 's#.*/Bearer/\\([0-9][0-9]*\\).*#\\1#p'); do\n"
	"  st \"m$i:bearer\"\n"
	"  \"$m\" --timeout=4 -J -b \"$b\" 2>/dev/null && printf '\\n'\n"
	"done\n"
	"exit 0\n";

/* `qmicli --nas-get-tx-rx-info` text ("RX Chain 0:", "Radio tuned: 'yes'", "Power: '-61.5 dBm'", ...,
 * "TX:", "In traffic: 'yes'") to one JSON line of fixed keys and numbers; nothing of the text is copied */
const char txrx_awk[] =
	"function flush() { if (cur != \"\") { chains = chains (chains == \"\" ? \"\" : \",\") cur \"}\"; cur = \"\" } }\n"
	"function num(s) { return s ~ /^ *-?[0-9]+(\\.[0-9]+)? / || s ~ /^ *-?[0-9]+(\\.[0-9]+)?$/ }\n"
	"/RX Chain [0-9]+:/ { flush(); match($0, /RX Chain [0-9]+/); cur = \"{\\\"chain\\\":\" (substr($0, RSTART + 9, RLENGTH - 9) + 0); rx = 1; tx = 0; next }\n"
	"/(^|[] \\t])TX:/ { flush(); rx = 0; tx = 1; next }\n"
	"rx && /Radio tuned:/ { cur = cur \",\\\"tuned\\\":\" ($2 == \"yes\" ? \"true\" : \"false\") }\n"
	"rx && /Power:/ && num($2) { cur = cur \",\\\"power\\\":\" ($2 + 0) }\n"
	/* an EP06 says RSRP without its minus ("RSRP: '89.1 dBm'", the owner's WBR3000, r51 2026-12-10): never positive */
	"rx && /RSRP:/ && num($2) { v = $2 + 0; if (v > 0) v = -v; cur = cur \",\\\"rsrp\\\":\" v }\n"
	"rx && /ECIO:/ && num($2) { cur = cur \",\\\"ecio\\\":\" ($2 + 0) }\n"
	"rx && /Phase:/ && num($2) { cur = cur \",\\\"phase\\\":\" ($2 + 0) }\n"
	"tx && /In traffic:/ { txt = \"\\\"traffic\\\":\" ($2 == \"yes\" ? \"true\" : \"false\") }\n"
	"tx && /Power:/ && num($2) && txt != \"\" { txt = txt \",\\\"power\\\":\" ($2 + 0) }\n"
	"END { flush(); if (chains == \"\") exit 1;\n"
	"  printf \"{\\\"txrx\\\":{\\\"ri\\\":\\\"%s\\\",\\\"chains\\\":[%s]%s}}\\n\", ri, chains, txt == \"\" ? \"\" : \",\\\"tx\\\":{\" txt \"}\" }\n";

/* `qmicli --nas-get-lte-cphy-ca-info` ("Primary Cell Info", "Secondary Cell 1 Info", "Physical Cell ID: '135'",
 * "RX Channel: '525'", "DL Bandwidth: '15'", "State: 'deactivated'", "Cell index: '1'") to one JSON line of
 * fixed keys and numbers; the band is not taken from it (the T77W968 reports it one too high) */
const char ca_awk[] =
	"function flush() { if (cur != \"\") { cells = cells (cells == \"\" ? \"\" : \",\") cur \"}\"; cur = \"\" } }\n"
	"function num(s) { return s ~ /^ *[0-9]+(\\.[0-9]+)? *$/ }\n"
	"/^Primary Cell Info/ { flush(); cur = \"{\\\"role\\\":\\\"primary\\\"\"; next }\n"
	"/^Secondary Cell( [0-9]+)? Info/ { flush(); cur = \"{\\\"role\\\":\\\"secondary\\\"\"; next }\n"
	"/^[^ \\t]/ { flush(); next }\n"
	"cur != \"\" && /Physical Cell ID:/ && num($2) { cur = cur \",\\\"pci\\\":\" ($2 + 0) }\n"
	"cur != \"\" && /RX Channel:/ && num($2) { cur = cur \",\\\"earfcn\\\":\" ($2 + 0) }\n"
	"cur != \"\" && /DL Bandwidth:/ && num($2) { cur = cur \",\\\"bandwidth_mhz\\\":\" ($2 + 0) }\n"
	"cur != \"\" && /Cell index:/ && num($2) { cur = cur \",\\\"index\\\":\" ($2 + 0) }\n"
	"cur != \"\" && /State:/ { st = $2; gsub(/[^a-z-]/, \"\", st); if (st != \"\") cur = cur \",\\\"state\\\":\\\"\" st \"\\\"\" }\n"
	"END { flush(); if (cells == \"\") exit 1; printf \"{\\\"ca\\\":{\\\"cells\\\":[%s]}}\\n\", cells }\n";

/* `qmicli --nas-get-signal-info` ("5G:" then "RSRP: '-95 dBm'", "SNR: '6.0 dB'", "RSRQ: '-11 dB'") to one JSON line of
 * the NR levels in their physical ranges (a firmware's -32768 is no level), strings as mmcli prints them */
const char nr_awk[] =
	"/^5G/ { in5 = 1; inl = 0; next }\n"
	"/^[^ \\t]/ { in5 = 0; inl = /^LTE/ }\n"
	"inl && /RSRP:/ { v = $2 + 0; if (v > -160 && v < -30) lte = 1 }\n"
	"in5 && /RSRP:/ { v = $2 + 0; if (v > -160 && v < -30) o = o \",\\\"rsrp\\\":\\\"\" v \"\\\"\" }\n"
	"in5 && /RSRQ:/ && $2 ~ /^-?[0-9]/ { v = $2 + 0; if (v > -45 && v < 21) o = o \",\\\"rsrq\\\":\\\"\" v \"\\\"\" }\n"
	"in5 && /SNR:/ && $2 ~ /^-?[0-9]/ { v = $2 + 0; if (v > -30 && v < 61) o = o \",\\\"snr\\\":\\\"\" v \"\\\"\" }\n"
	/* LTE's levels and none of NR's in the modem's own answer: no NR carrier now */
	"/^rc=(124|137|143)$/ { hung = 1 }\n"	/* the call ran out of its time: said, so the next ones wait */
	"END { if (o == \"\" && !lte && hung) { print \"{\\\"nr-why\\\":\\\"failed\\\"}\"; exit 0 }\n"
	"  if (o == \"\" && lte) { print \"{\\\"qsig-none\\\":true}\"; exit 0 }\n"
	"  if (o == \"\") exit 1; printf \"{\\\"qsig\\\":{%s}}\\n\", substr(o, 2) }\n";

static void mm_drain(void)
{
	char chunk[4096];
	ssize_t n;

	while (mm_out.fd >= 0 && (n = read(mm_out.fd, chunk, sizeof(chunk))) > 0) {
		if (mm_len + (size_t)n > MM_WORKER_MAX_OUTPUT)
			continue;	/* keep reading so the worker never blocks; drop the excess */
		if (mm_len + (size_t)n > mm_cap) {
			size_t cap = mm_cap ? mm_cap * 2 : 16384;
			char *nb;

			while (cap < mm_len + (size_t)n)
				cap *= 2;
			nb = realloc(mm_buf, cap);
			if (!nb)
				continue;
			mm_buf = nb;
			mm_cap = cap;
		}
		memcpy(mm_buf + mm_len, chunk, (size_t)n);
		mm_len += (size_t)n;
	}
}

static void mm_close_out(void)
{
	if (mm_out.fd >= 0) {
		if (mm_out.registered)
			uloop_fd_delete(&mm_out);
		close(mm_out.fd);
		mm_out.fd = -1;
	}
}

static void mm_readable(struct uloop_fd *u, unsigned int events)
{
	(void)u; (void)events;
	mm_drain();
	if (mm_out.eof || mm_out.error)
		mm_close_out();
}

static void mm_step_drain(void)
{
	char chunk[256];
	ssize_t n, i;

	while (mm_step.fd >= 0 && (n = read(mm_step.fd, chunk, sizeof(chunk))) > 0) {
		for (i = 0; i < n; i++) {
			unsigned char c = (unsigned char)chunk[i];

			if (c == '\n') {
				if (mm_step_plen > 0) {
					memcpy(mm_last_step, mm_step_part, mm_step_plen);
					mm_last_step[mm_step_plen] = '\0';
					mm_step_plen = 0;
				}
			} else if ((isalnum(c) || c == ':' || c == '-' || c == '_') && mm_step_plen + 1 < sizeof(mm_step_part)) {
				mm_step_part[mm_step_plen++] = (char)c;
			}
		}
	}
}

static void mm_step_close(void)
{
	if (mm_step.fd >= 0) {
		if (mm_step.registered)
			uloop_fd_delete(&mm_step);
		close(mm_step.fd);
		mm_step.fd = -1;
	}
}

static void mm_step_readable(struct uloop_fd *u, unsigned int events)
{
	(void)u; (void)events;
	mm_step_drain();
	if (mm_step.eof || mm_step.error)
		mm_step_close();
}

static void mm_withdraw_ttys(const char *id, json_object *mm);

static void mm_apply(void)
{
	json_object *modems = mm_mmgr_parse(mm_buf ? mm_buf : "", mm_len);
	json_object *map = mm_mmgr_map(modems, &registry), *devs = NULL, *un = NULL, *cf = NULL, *changes;
	long long wall = (long long)time(NULL), mono = now_mono_ms();
	size_t i;

	json_object_object_get_ex(map, "devices", &devs);
	json_object_object_get_ex(map, "unmapped", &un);
	json_object_object_get_ex(map, "conflicts", &cf);
	if (devs) {
		json_object_object_foreach(devs, fid_k, fm) {
			const char *fobj = jstr(fm, "object");
			long long at = mm_last_start >= 0 ? mm_last_start : mono;
			(void)fid_k;
			for (int k = 0; fobj && k < mm_jobs_n; k++) {
				if (!strcmp(mm_jobs[k].obj, fobj) && mm_jobs[k].started_at > 0) {
					at = mm_jobs[k].started_at;
					break;
				}
			}
			json_object_object_add(fm, "polled_at", json_object_new_int64(at));
			json_object_object_del(fm, "stale");
		}
	}
	/* partial-poll preservation: if a modem from the valid list failed, timed out, or returned an unmappable
	 * incomplete card (not a real ownership conflict), keep its previous snapshot marked stale (MM-01/MM-03) */
	if (devs && mm_devices && mm_jobs_n > 0) {
		json_object_object_foreach(mm_devices, pid_k, prev_m) {
			const char *pobj = jstr(prev_m, "object");
			bool in_devs = false, in_cf = false;

			if (!pobj || json_object_object_get(devs, pid_k))
				continue;
			json_object_object_foreach(devs, did_k, dm) {
				(void)did_k;
				if (jstr(dm, "object") && !strcmp(jstr(dm, "object"), pobj))
					in_devs = true;
			}
			for (size_t c = 0; cf && c < json_object_array_length(cf); c++) {
				json_object *ce = json_object_array_get_idx(cf, c);
				if (jstr(ce, "object") && !strcmp(jstr(ce, "object"), pobj))
					in_cf = true;
			}
			if (in_devs || in_cf)
				continue;
			for (int k = 0; k < mm_jobs_n; k++) {
				if (!strcmp(mm_jobs[k].obj, pobj)) {
					const char *raw = json_object_to_json_string_ext(prev_m, JSON_C_TO_STRING_PLAIN);
					json_object *copy = raw ? json_tokener_parse(raw) : NULL;
					if (copy)
						json_object_object_add(copy, "stale", json_object_new_boolean(true));
					json_object_object_add(devs, pid_k, copy ? copy : json_object_get(prev_m));
					break;
				}
			}
		}
	}
	/* the modem's word that it has no NR carrier stands until the next one, or «5G» would come back between the reads */
	if (devs && mm_devices) {
		json_object_object_foreach(devs, nid, nm) {
			json_object *was = json_object_object_get(mm_devices, nid), *none = json_object_object_get(was, "nr_none_at");

			if (!none || json_object_object_get(nm, "nr_none_at") || !jstr(was, "object") || !jstr(nm, "object") ||
			    strcmp(jstr(was, "object"), jstr(nm, "object")) || llabs((long long)wall - json_object_get_int64(none)) > MM_NR_NONE_S)
				continue;
			if (mm_mmgr_nr_seen(nm))	/* its cells or levels show one: the word is over */
				continue;
			json_object_object_add(nm, "nr_none_at", json_object_get(none));
			mm_mmgr_nr_offered(nm);
		}
	}
	changes = mm_mmgr_diff(mm_devices, devs);
	for (i = 0; i < json_object_array_length(changes); i++) {
		json_object *e = json_object_array_get_idx(changes, i), *id = NULL, *k = NULL, *d = NULL;

		json_object_object_get_ex(e, "device_id", &id);
		json_object_object_get_ex(e, "kind", &k);
		json_object_object_get_ex(e, "detail", &d);
		ULOG_INFO("%s %s %s\n", json_object_get_string(k), json_object_get_string(id), d ? json_object_get_string(d) : "");
		mm_history_add(&history, json_object_get_string(id), wall, mono, json_object_get_string(k),
			       d ? json_object_get_string(d) : NULL);
		history_dirty = true;
		json_object_object_add(e, "event", json_object_get(k));
		broadcast("medvemodem.device", e);
		note_stability(json_object_get_string(id));
		if (!strcmp(json_object_get_string(k), "mm-add"))
			ifup_after_take(json_object_get_string(id));
	}
	for (i = 0; cf && i < json_object_array_length(cf); i++) {
		json_object *c = json_object_array_get_idx(cf, i), *o = NULL, *r = NULL;
		json_object_object_get_ex(c, "object", &o);
		json_object_object_get_ex(c, "reason", &r);
		ULOG_WARN("ModemManager %s not mapped: %s\n", json_object_get_string(o), json_object_get_string(r));
	}
	/* the radio details are read every 30 s only: a read without them keeps the last ones of the same object */
	if (devs && mm_devices) {
		json_object_object_foreach(devs, rid, rm) {
			json_object *was = json_object_object_get(mm_devices, rid);
			static const char *const keep[] = { "cells", "location", "radio_at", "antennas", "ca" };
			size_t k;

			if (!was || !jstr(was, "object") || !jstr(rm, "object") || strcmp(jstr(was, "object"), jstr(rm, "object")))
				continue;
			for (k = 0; k < sizeof(keep) / sizeof(keep[0]); k++) {
				json_object *old = json_object_object_get(was, keep[k]);

				/* a reason there are no antennas is not kept past 2 min (bench 2026-10-20: «install qmi-utils» stayed
				 * for days with qmicli installed: no antenna read came to clear it while no page asked for one) */
				if (old && !strcmp(keep[k], "antennas") && jstr(old, "why") && !json_object_object_get(old, "lte") &&
				    !json_object_object_get(old, "nr") &&
				    (long long)wall - json_object_get_int64(json_object_object_get(old, "why_at")) > 120)
					continue;
				if (!json_object_object_get(rm, keep[k]) && old)
					json_object_object_add(rm, keep[k], json_object_get(old));
			}
		}
	}
	/* the owner's router (2026-10-21): «no-qmicli» while the same lookup by hand found /usr/bin/qmicli; said once, with
	 * what the engine ran, for the next look */
	if (devs) {
		static bool said;

		json_object_object_foreach(devs, nid, nm) {
			const char *why = jstr(json_object_object_get(nm, "antennas"), "why");

			(void)nid;
			if (!said && why && !strcmp(why, "no-qmicli")) {
				said = true;
				ULOG_WARN("antennas: the ModemManager worker found no %s (executable: %s, PATH %s)\n", qmicli_path,
					  access(qmicli_path, X_OK) ? strerror(errno) : "yes", getenv("PATH") ? getenv("PATH") : "unset");
			}
		}
	}
	if (devs) {
		json_object_object_foreach(devs, cid, cm) {
			if (json_object_get_boolean(json_object_object_get(cm, "stale")))
				continue;	/* carried-over snapshot: never record stale signal with a fresh timestamp (MM-03) */
			if (json_object_object_get(cm, "cells") && !json_object_object_get(cm, "radio_at"))
				json_object_object_add(cm, "radio_at", json_object_new_int64(wall));
			signal_sample(cid, cm, wall);	/* the radio quality history (spec 25.9.13): every read is a sample */
		}
	}
	/* the SIM's identifiers are served to the operator (decision 2026-10-09) but never logged or kept on
	 * flash; diagnostic bundles redact them (diag.c) */
	if (devs) {
		json_object_object_foreach(devs, sid, sm) {
			json_object *card = json_object_object_get(sm, "sim_card"), *sec;

			mm_withdraw_ttys(sid, sm);

			/* the model stays known while the modem is away (a reset, USB re-enumeration) */
			if (jstr(sm, "model")) {
				json_object *was, *k;
				const char *vp = jstr(mm_registry_find(&registry, sid), "vidpid");

				if (!known_models)
					known_models = json_object_new_object();
				was = json_object_object_get(known_models, sid);
				if (!was || !jstr(was, "model") || strcmp(jstr(was, "model"), jstr(sm, "model")) ||
				    (vp && (!jstr(was, "vidpid") || strcmp(jstr(was, "vidpid"), vp))) ||
				    (jstr(sm, "manufacturer") && (!jstr(was, "manufacturer") ||
								  strcmp(jstr(was, "manufacturer"), jstr(sm, "manufacturer")))) ||
				    (jstr(sm, "revision") && (!jstr(was, "revision") ||
							      strcmp(jstr(was, "revision"), jstr(sm, "revision"))))) {
					k = json_object_new_object();
					json_object_object_add(k, "model", json_object_new_string(jstr(sm, "model")));
					if (jstr(sm, "manufacturer"))
						json_object_object_add(k, "manufacturer", json_object_new_string(jstr(sm, "manufacturer")));
					/* the firmware tells modems apart that share an OEM's model name (T99W175 vs Compal RXM-G1) */
					if (jstr(sm, "revision"))
						json_object_object_add(k, "revision", json_object_new_string(jstr(sm, "revision")));
					/* the USB identity it was named for: a port-keyed id passes to whatever modem
					 * is plugged in next (field report, 2026-12-06: a ZTE MF79U shown as the
					 * DW5821e that sat in that port before) */
					if (vp)
						json_object_object_add(k, "vidpid", json_object_new_string(vp));
					json_object_object_add(known_models, sid, k);
					known_dirty = true;
					known_save();
				}
			}
			if (!card)
				continue;
			sec = json_object_new_object();
			if (!sim_secret)
				sim_secret = json_object_new_object();
			json_object_object_add(sec, "imsi", json_object_get(json_object_object_get(card, "imsi")));
			json_object_object_add(sec, "iccid", json_object_get(json_object_object_get(card, "iccid")));
			json_object_object_add(sim_secret, sid, sec);
		}
	}
	json_object_put(mm_devices);
	json_object_put(mm_unmapped);
	json_object_put(mm_conflicts);
	mm_devices = json_object_get(devs);
	mm_devices_at = now_mono_ms();
	mm_unmapped = json_object_get(un);
	mm_conflicts = json_object_get(cf);
	/* a restart of ModemManager is made only on such a read: nothing listed, nothing mapped, unmapped or in conflict
	 * (the external audit of fb354160, 01: a connected modem no device matched was stopped with it) */
	mm_empty_at = mm_read_listed == 0 && (!devs || !json_object_object_length(devs)) &&
		      (!un || !json_object_array_length(un)) && (!cf || !json_object_array_length(cf)) ? mono : -1;
	/* a modem ModemManager holds on a USB device the classifier dropped (a tester's MF192, 2026-11-09): its path makes
	 * the device a modem, and the scan runs again once when that set changes */
	{
		static json_object *held;
		json_object *now = json_object_new_object();
		size_t h;

		bool loose = false;

		/* every modem ModemManager holds, the mapped ones too: a device taken once stays taken */
		for (h = 0; un && h < json_object_array_length(un); h++) {
			const char *dev = jstr(json_object_array_get_idx(un, h), "usb_name");

			if (dev) {
				json_object_object_add(now, dev, json_object_new_boolean(1));
				loose = true;
			}
		}
		if (devs) {
			json_object_object_foreach(devs, hid, hm) {
				const char *dev = jstr(hm, "usb_name");

				(void)hid;
				if (dev)
					json_object_object_add(now, dev, json_object_new_boolean(1));
			}
		}
		if (strcmp(json_object_to_json_string(now), held ? json_object_to_json_string(held) : "{}")) {
			json_object_put(held);
			held = now;
			mm_discovery_held(held);
			if (loose)
				discovery_pass("modemmanager");
		} else
			json_object_put(now);
	}
	/* the modems of the list, not the cards read: a hang on the cards said «0 modems» (2026-12-23) */
	mm_modems = mm_read_listed >= 0 ? mm_read_listed : (int)json_object_array_length(modems);
	json_object_put(changes);
	json_object_put(map);
	json_object_put(modems);
	identity_sync();	/* before the settings are read: they may have to follow their modem first */
	gone_down_sync();
	history_save();
	inhibits_sync();	/* ModemManager may have just come up */
	mm_kick_check();
	hostfix_sync();
	watch_sync();		/* a profile from ModemManager's identity may ask for a binding */
	iface_sync();		/* ModemManager's path of the modem may differ from the configured one */
	apn_auto_sync();	/* a new SIM may want another APN */
	auto_connect_sync();	/* a new modem ModemManager now holds */
}


static void mm_buf_append(char **buf, size_t *len, size_t *cap, const char *data, size_t n)
{
	if (!n || *len + n > MM_WORKER_MAX_OUTPUT)
		return;
	if (*len + n > *cap) {
		size_t ncap = *cap ? *cap * 2 : 16384;
		char *nb;

		while (ncap < *len + n)
			ncap *= 2;
		nb = realloc(*buf, ncap);
		if (!nb)
			return;
		*buf = nb;
		*cap = ncap;
	}
	memcpy(*buf + *len, data, n);
	*len += n;
}

static void mm_step_feed(const char *chunk, ssize_t n, char *part, size_t *plen, char *last, size_t cap)
{
	for (ssize_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)chunk[i];

		if (c == '\n') {
			if (*plen > 0) {
				memcpy(last, part, *plen);
				last[*plen] = '\0';
				*plen = 0;
			}
		} else if ((isalnum(c) || c == ':' || c == '-' || c == '_') && *plen + 1 < cap) {
			part[(*plen)++] = (char)c;
		}
	}
}

static void mm_job_close_out(struct mm_modem_job *j)
{
	if (j->out.fd >= 0) {
		if (j->out.registered)
			uloop_fd_delete(&j->out);
		close(j->out.fd);
		j->out.fd = -1;
	}
}

static void mm_job_close_step(struct mm_modem_job *j)
{
	if (j->step.fd >= 0) {
		if (j->step.registered)
			uloop_fd_delete(&j->step);
		close(j->step.fd);
		j->step.fd = -1;
	}
}

static void mm_job_drain_out(struct mm_modem_job *j)
{
	char chunk[4096];
	ssize_t n;

	while (j->out.fd >= 0 && (n = read(j->out.fd, chunk, sizeof(chunk))) > 0)
		mm_buf_append(&j->buf, &j->len, &j->cap, chunk, (size_t)n);
}

static void mm_job_drain_step(struct mm_modem_job *j)
{
	char chunk[256];
	ssize_t n;

	while (j->step.fd >= 0 && (n = read(j->step.fd, chunk, sizeof(chunk))) > 0)
		mm_step_feed(chunk, n, j->step_part, &j->step_plen, j->last_step, sizeof(j->last_step));
}

static void mm_job_readable(struct uloop_fd *u, unsigned int events)
{
	struct mm_modem_job *j = container_of(u, struct mm_modem_job, out);

	(void)events;
	mm_job_drain_out(j);
	if (j->out.eof || j->out.error)
		mm_job_close_out(j);
}

static void mm_job_step_readable(struct uloop_fd *u, unsigned int events)
{
	struct mm_modem_job *j = container_of(u, struct mm_modem_job, step);

	(void)events;
	mm_job_drain_step(j);
	if (j->step.eof || j->step.error)
		mm_job_close_step(j);
}

static void mm_jobs_reset(void)
{
	for (int i = 0; i < MM_MAX_MODEMS; i++) {
		uloop_timeout_cancel(&mm_jobs[i].kill_timer);
		mm_job_close_out(&mm_jobs[i]);
		mm_job_close_step(&mm_jobs[i]);
		free(mm_jobs[i].buf);
		mm_jobs[i].buf = NULL;
		mm_jobs[i].len = mm_jobs[i].cap = 0;
		mm_jobs[i].active = mm_jobs[i].ok = mm_jobs[i].killed = false;
		mm_jobs[i].proc.pid = 0;
		mm_jobs[i].idx[0] = mm_jobs[i].obj[0] = mm_jobs[i].last_step[0] = '\0';
		mm_jobs[i].step_plen = 0;
	}
	mm_jobs_n = 0;
	mm_jobs_active = 0;
}

static pid_t mm_spawn_sh(const char *const argv[], int *out_fd, int *step_fd)
{
	int fds[2], sfds[2], nul;
	pid_t pid;

	if (pipe2(fds, O_CLOEXEC))
		return -1;
	if (pipe2(sfds, O_CLOEXEC)) {
		close(fds[0]);
		close(fds[1]);
		return -1;
	}
	pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		close(sfds[0]);
		close(sfds[1]);
		return -1;
	}
	if (pid == 0) {
		setpgid(0, 0);
		/* the worker and its mmcli/qmicli keep none of the daemon's descriptors (the ubus socket, an fd without CLOEXEC);
		 * fd 3 carries fixed step tokens only, while stderr of child utilities stays on /dev/null */
		if (fds[1] <= 3) {
			int t = fcntl(fds[1], F_DUPFD, 4);
			if (t >= 0) {
				close(fds[1]);
				fds[1] = t;
			}
		}
		if (sfds[1] <= 3) {
			int t = fcntl(sfds[1], F_DUPFD, 4);
			if (t >= 0) {
				close(sfds[1]);
				sfds[1] = t;
			}
		}
		nul = open("/dev/null", O_RDWR);
		if (nul >= 0) {
			dup2(nul, 0);
			dup2(nul, 2);
		}
		dup2(fds[1], 1);
		dup2(sfds[1], 3);
		for (int fd = 4; fd < 1024; fd++)
			close(fd);
		execv("/bin/sh", (char *const *)argv);
		_exit(126);
	}
	close(fds[1]);
	close(sfds[1]);
	fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
	fcntl(sfds[0], F_SETFL, fcntl(sfds[0], F_GETFL) | O_NONBLOCK);
	*out_fd = fds[0];
	*step_fd = sfds[0];
	return pid;
}

static bool mm_buf_has(const char *buf, size_t len, const char *needle)
{
	return buf && len > 0 && memmem(buf, len, needle, strlen(needle)) != NULL;
}

static void mm_note_mbim_qmi_skip(const char *obj, bool all)
{
	static const long long backoff_ms[] = { 120000LL, 300000LL, 600000LL };
	json_object *rec;
	int fails = 1;
	long long delay;

	if (!obj || !*obj)
		return;
	if (!mm_mbim_qmi_skip)
		mm_mbim_qmi_skip = json_object_new_object();
	rec = json_object_object_get(mm_mbim_qmi_skip, obj);
	if (json_object_is_type(rec, json_type_object))
		fails = json_object_get_int(json_object_object_get(rec, "fails")) + 1;
	delay = backoff_ms[fails - 1 < 3 ? fails - 1 : 2];
	rec = json_object_new_object();
	json_object_object_add(rec, "fails", json_object_new_int(fails));
	json_object_object_add(rec, "until", json_object_new_int64(now_mono_ms() + delay));
	json_object_object_add(rec, "mode", json_object_new_string(all ? "all" : "txrx"));
	json_object_object_add(mm_mbim_qmi_skip, obj, rec);
	ULOG_INFO("ModemManager %s: backing off MBIM qmicli (%s) for %lld s (attempt %d)\n",
		  obj, all ? "all" : "txrx", delay / 1000LL, fails);
}

static void mm_clear_mbim_qmi_skip(const char *obj)
{
	if (mm_mbim_qmi_skip && obj && json_object_object_get(mm_mbim_qmi_skip, obj)) {
		json_object_object_del(mm_mbim_qmi_skip, obj);
		ULOG_INFO("ModemManager %s: MBIM qmicli recovered; backoff cleared\n", obj);
	}
}

static bool mm_job_has_valid_card(const struct mm_modem_job *j)
{
	const char *nl, *dp;
	size_t end;
	char *line;
	json_object *o, *m = NULL, *g = NULL;
	bool ok = false;

	if (!j || !j->buf || !j->len)
		return false;
	nl = memchr(j->buf, '\n', j->len);
	end = nl ? (size_t)(nl - j->buf) : j->len;
	if (!end || !(line = strndup(j->buf, end)))
		return false;
	o = json_tokener_parse(line);
	free(line);
	if (json_object_is_type(o, json_type_object) &&
	    json_object_object_get_ex(o, "modem", &m) && json_object_is_type(m, json_type_object) &&
	    json_object_object_get_ex(m, "generic", &g) && json_object_is_type(g, json_type_object)) {
		dp = jstr(m, "dbus-path");
		if (dp && !strcmp(dp, j->obj))
			ok = true;
	}
	json_object_put(o);
	return ok;
}

static bool mm_handle_list_failure(const char *reason, bool may_clear)
{
	long long now;

	if (!may_clear) {
		ULOG_WARN("ModemManager %s; keeping last snapshot\n", reason);
		mm_backend = "error";
		return false;
	}
	if (!mm_devices || !json_object_object_length(mm_devices)) {
		mm_list_fails = 0;
		mm_list_fail_since = 0;
		return true;
	}
	now = now_mono_ms();
	if (mm_list_fails == 0)
		mm_list_fail_since = now;
	mm_list_fails++;
	if (mm_list_fails >= MM_LIST_FAIL_LIMIT || (now - mm_list_fail_since) >= MM_LIST_FAIL_MAX_MS) {
		ULOG_WARN("ModemManager %s (%d failures in %lld ms); clearing cached snapshot\n",
			  reason, mm_list_fails, now - mm_list_fail_since);
		mm_list_fails = 0;
		mm_list_fail_since = 0;
		return true;
	}
	ULOG_WARN("ModemManager %s (attempt %d); keeping last snapshot\n", reason, mm_list_fails);
	mm_backend = "error";
	return false;
}

static void mm_finish_cycle(bool all_killed)
{
	mm_running = false;
	mm_last_done = now_mono_ms();
	load_note_mm_done(mm_last_done - mm_last_start, all_killed);
	mm_jobs_reset();
	free(mm_list_buf);
	mm_list_buf = NULL;
	mm_list_len = 0;
	if (!all_killed)
		mm_len = 0;
	if (mm_rerun) {
		mm_rerun = false;
		mm_schedule(0);
	} else if (mm_followups > 0) {
		mm_schedule(mm_followup_ms[--mm_followups]);
	}
	mm_waiters_answer();
}

static void mm_modem_kill(struct uloop_timeout *t)
{
	struct mm_modem_job *j = container_of(t, struct mm_modem_job, kill_timer);

	if (j->active && j->proc.pid > 0) {
		j->killed = true;
		kill(-j->proc.pid, SIGKILL);
	}
}

static void mm_modem_exited(struct uloop_process *p, int ret)
{
	struct mm_modem_job *j = container_of(p, struct mm_modem_job, proc);

	uloop_timeout_cancel(&j->kill_timer);
	mm_job_drain_out(j);
	mm_job_close_out(j);
	mm_job_drain_step(j);
	mm_job_close_step(j);
	j->active = false;
	j->proc.pid = 0;
	if (j->killed) {
		ULOG_WARN("mmcli worker killed after %d ms (mode=%s budget=%dms step=%s)\n",
			  mm_armed_ms, mm_mode, mm_armed_ms, j->last_step[0] ? j->last_step : "none");
		if (strstr(j->last_step, ":qmicli-") && mm_buf_has(j->buf, j->len, "(mbim)"))
			mm_note_mbim_qmi_skip(j->obj, true);
	} else if (WIFEXITED(ret) && WEXITSTATUS(ret) == 0 && mm_job_has_valid_card(j)) {
		j->ok = true;
		if (mm_buf_has(j->buf, j->len, "(mbim)")) {
			if (mm_buf_has(j->buf, j->len, "\"nr-why\":\"failed\"")) {
				mm_note_mbim_qmi_skip(j->obj, true);
			} else if (mm_buf_has(j->buf, j->len, "\"txrx-why\":\"failed\"")) {
				if (j->skip_mbim == 0)
					mm_note_mbim_qmi_skip(j->obj, false);
			} else if (!strcmp(mm_pass_arg, "ant") || !strcmp(mm_pass_arg, "cells")) {
				mm_clear_mbim_qmi_skip(j->obj);
			}
		}
	} else if (WIFEXITED(ret) && WEXITSTATUS(ret) == 0) {
		ULOG_WARN("mmcli worker for %s returned empty or invalid modem JSON\n", j->obj);
	}
	if (--mm_jobs_active > 0)
		return;

	int ok_count = 0, killed_count = 0;
	for (int i = 0; i < mm_jobs_n; i++) {
		if (mm_jobs[i].ok)
			ok_count++;
		if (mm_jobs[i].killed)
			killed_count++;
	}
	mm_len = 0;
	mm_buf_append(&mm_buf, &mm_len, &mm_cap, mm_list_buf, mm_list_len);
	for (int i = 0; i < mm_jobs_n; i++)
		if (mm_jobs[i].ok && mm_jobs[i].buf && mm_jobs[i].len > 0)
			mm_buf_append(&mm_buf, &mm_len, &mm_cap, mm_jobs[i].buf, mm_jobs[i].len);
	mm_backend = ok_count > 0 ? "available" : (killed_count > 0 ? "timeout" : "error");
	mm_apply();
	mm_finish_cycle(ok_count == 0 && killed_count > 0);
}

static void mm_spawn_modem_workers(void)
{
	json_object *o = NULL, *list = NULL, *keep_skip = NULL;
	const char *nl;
	char *line;
	size_t end;

	if (!mm_list_buf || !mm_list_len) {
		mm_read_listed = -1;
		mm_handle_list_failure("list returned empty output", false);
		mm_finish_cycle(false);
		if (!mm_running)
			mm_schedule(MM_LIST_RETRY_MS);
		return;
	}
	nl = memchr(mm_list_buf, '\n', mm_list_len);
	end = nl ? (size_t)(nl - mm_list_buf) : mm_list_len;
	if (!(line = strndup(mm_list_buf, end))) {
		mm_read_listed = -1;
		mm_backend = "error";
		mm_finish_cycle(false);
		return;
	}
	o = json_tokener_parse(line);
	free(line);
	if (!o || !json_object_object_get_ex(o, "modem-list", &list) || !json_object_is_type(list, json_type_array)) {
		json_object_put(o);
		mm_read_listed = -1;
		mm_handle_list_failure("list returned malformed JSON", false);
		mm_finish_cycle(false);
		if (!mm_running)
			mm_schedule(MM_LIST_RETRY_MS);
		return;
	}
	size_t total = json_object_array_length(list);
	for (size_t k = 0; k < total; k++) {
		json_object *it = json_object_array_get_idx(list, k);
		const char *obj = json_object_is_type(it, json_type_string) ? json_object_get_string(it) : NULL;
		const char *slash = obj ? strstr(obj, "/Modem/") : NULL;
		const char *p = slash ? slash + 7 : NULL;
		size_t dlen = 0;
		if (p)
			while (isdigit((unsigned char)p[dlen]) && dlen + 1 < sizeof(mm_jobs[0].idx))
				dlen++;
		if (!p || !dlen || p[dlen] != '\0') {
			json_object_put(o);
			mm_read_listed = -1;
			mm_handle_list_failure("list returned invalid modem entry", false);
			mm_finish_cycle(false);
			if (!mm_running)
				mm_schedule(MM_LIST_RETRY_MS);
			return;
		}
	}
	mm_list_fails = 0;
	mm_list_fail_since = 0;
	mm_read_listed = (int)total;
	if (total == 0) {
		json_object_put(o);
		json_object_put(mm_mbim_qmi_skip);
		mm_mbim_qmi_skip = NULL;
		mm_backend = "available";
		mm_len = 0;
		mm_buf_append(&mm_buf, &mm_len, &mm_cap, mm_list_buf, mm_list_len);
		mm_apply();
		mm_finish_cycle(false);
		return;
	}
	mm_jobs_reset();
	keep_skip = json_object_new_object();
	for (size_t k = 0; k < total && mm_jobs_n < MM_MAX_MODEMS; k++) {
		const char *obj = json_object_get_string(json_object_array_get_idx(list, k));
		const char *slash, *p;
		struct mm_modem_job *j;
		const char *skip_arg;
		int out_fd = -1, step_fd = -1;
		pid_t pid;

		if (!obj || !(slash = strstr(obj, "/Modem/")))
			continue;
		p = slash + 7;
		if (!*p)
			continue;
		size_t dlen = 0;
		while (isdigit((unsigned char)p[dlen]) && dlen + 1 < sizeof(mm_jobs[0].idx))
			dlen++;
		if (!dlen || p[dlen] != '\0')
			continue;
		json_object *srec = mm_mbim_qmi_skip ? json_object_object_get(mm_mbim_qmi_skip, obj) : NULL;
		int skip_mode = 0;
		if (json_object_is_type(srec, json_type_object)) {
			json_object_object_add(keep_skip, obj, json_object_get(srec));
			if (now_mono_ms() < json_object_get_int64(json_object_object_get(srec, "until"))) {
				const char *sm = jstr(srec, "mode");
				skip_mode = (sm && !strcmp(sm, "txrx")) ? 2 : 1;
			}
		}
		j = &mm_jobs[mm_jobs_n++];
		memcpy(j->idx, p, dlen);
		j->idx[dlen] = '\0';
		snprintf(j->obj, sizeof(j->obj), "%s", obj);
		j->skip_mbim = skip_mode;
		skip_arg = skip_mode == 1 ? "1" : (skip_mode == 2 ? "2" : "0");
		const char *const argv[] = {
			"/bin/sh", "-c", mm_modem_script, "mmcli-modem",
			mmcli_path, mm_pass_arg, qmicli_path,
			txrx_awk, ca_awk, nr_awk, j->idx, skip_arg, NULL
		};
		pid = mm_spawn_sh(argv, &out_fd, &step_fd);
		if (pid < 0)
			continue;
		j->active = true;
		j->started_at = now_mono_ms();
		j->out.fd = out_fd;
		j->out.cb = mm_job_readable;
		uloop_fd_add(&j->out, ULOOP_READ);
		j->step.fd = step_fd;
		j->step.cb = mm_job_step_readable;
		uloop_fd_add(&j->step, ULOOP_READ);
		j->proc.pid = pid;
		j->proc.cb = mm_modem_exited;
		uloop_process_add(&j->proc);
		j->kill_timer.cb = mm_modem_kill;
		uloop_timeout_set(&j->kill_timer, mm_armed_ms);
		mm_jobs_active++;
	}
	json_object_put(mm_mbim_qmi_skip);
	mm_mbim_qmi_skip = json_object_object_length(keep_skip) ? keep_skip : (json_object_put(keep_skip), NULL);
	json_object_put(o);
	if (mm_jobs_active == 0) {
		mm_handle_list_failure("failed to start modem workers", false);
		mm_finish_cycle(false);
		if (!mm_running)
			mm_schedule(MM_LIST_RETRY_MS);
	}
}

static void mm_exited(struct uloop_process *p, int ret)
{
	(void)p;
	uloop_timeout_cancel(&mm_kill_timer);
	mm_drain();
	mm_close_out();
	mm_step_drain();
	mm_step_close();
	mm_proc.pid = 0;
	mm_read_listed = -1;
	if (mm_killed) {
		mm_backend = "timeout";
		ULOG_WARN("mmcli worker killed after %d ms (mode=%s budget=%dms step=%s)\n",
			  mm_timeout_ms, mm_mode, mm_timeout_ms, mm_last_step[0] ? mm_last_step : "none");
		mm_finish_cycle(true);
		return;
	}
	if (WIFEXITED(ret) && WEXITSTATUS(ret) == 0) {
		free(mm_list_buf);
		mm_list_buf = mm_len ? malloc(mm_len + 1) : NULL;
		if (mm_list_buf) {
			memcpy(mm_list_buf, mm_buf, mm_len);
			mm_list_buf[mm_len] = '\0';
			mm_list_len = mm_len;
		} else {
			mm_list_len = 0;
		}
		mm_len = 0;
		mm_spawn_modem_workers();
		return;
	}
	if (WIFEXITED(ret) && WEXITSTATUS(ret) == 127) {
		/* mmcli not installed: no owner objects */
		mm_list_fails = 0;
		mm_list_fail_since = 0;
		if (strcmp(mm_backend, "unavailable"))
			ULOG_INFO("ModemManager not available (no mmcli)\n");
		mm_backend = "unavailable";
		mm_len = 0;
		mm_apply();
	} else if (WIFEXITED(ret) && WEXITSTATUS(ret) == 3) {
		/* transient list error keeps last snapshot until confirmed absent (MM-02) */
		if (mm_handle_list_failure("not running or list failed", true)) {
			if (strcmp(mm_backend, "unavailable"))
				ULOG_INFO("ModemManager not available (not running)\n");
			mm_backend = "unavailable";
			mm_len = 0;
			mm_apply();
		}
	} else {
		mm_backend = "error";
	}
	mm_finish_cycle(false);
	if (mm_list_fails > 0 && !mm_running)
		mm_schedule(MM_LIST_RETRY_MS);
}

static void mm_kill(struct uloop_timeout *t)
{
	(void)t;
	if (mm_running && mm_proc.pid > 0) {
		mm_killed = true;
		kill(-mm_proc.pid, SIGKILL);	/* the worker's whole process group */
	}
}

#define MM_CELLS_MS 30000
#define MM_CELLS_BG_MS 300000		/* with nobody looking: the cells every 5 min, for the carriers' history */
static long long mm_cells_at = -1;
/*
 * The cells and the 3GPP location cost ModemManager a request to the modem:
 * read only while a client looks (a page, top, the CLI), within this of its
 * last request; the background reads for the signal history are plain
 * property reads (field 2026-10-12: «get location» and «retrieve cell info»
 * every 40 s with nobody looking).
 */
#define MM_CLIENT_MS 60000
static long long mm_client_at = -1;
/*
 * -c 0 (UCI core.cell_info 0, the default since r33): no `--location-get`, `--location-enable-3gpp` or
 * `--get-cell-info` at all. Bench 2026-10-15 (Orange Pi Zero 3, H616, T99W175 under ModemManager): the router
 * stalled a CPU and the watchdog reset it 30-90 s after these started with a page open, with qmicli off too,
 * and never in an hour without them. The signal (`--signal-get`) is still read.
 */
int cell_info_on = 0;
/* -a 1 (UCI core.antennas, default on): with the cell info off, the antennas and the carriers are still read
 * over qmicli through ModemManager's proxy while a client looks, every 30 s (the owner, 2026-10-16) */
int antennas_on = 1;
static long long mm_ant_at = -1;
#define MM_NR_MS 120000		/* an MBIM modem's NR carrier with no page open */
static long long mm_nr_at = -1;
int uplink_override_ms;		/* -N: every period, and the client window, shorter in tests */

static void mm_start(void)
{
	int out_fd = -1, step_fd = -1;
	pid_t pid;
	bool cells, cells_bg = false, ant = false, nr = false;

	if (mm_running) {
		mm_rerun = true;
		return;
	}
	if (!strcmp(mmcli_path, "none")) {
		mm_backend = "disabled";
		return;
	}
	/* the radio details (cells, 3GPP location) cost ModemManager a request to the modem: every 30 s at most */
	/* the first read after the start brings them once, then only while a client looks */
	cells = cell_info_on && (mm_cells_at < 0 || (mm_client_at >= 0 && now_mono_ms() - mm_client_at < (uplink_override_ms ? 5 * uplink_override_ms : MM_CLIENT_MS) &&
				    now_mono_ms() - mm_cells_at >= MM_CELLS_MS));
	/* the carriers' history (spec 25.9.13) fills without a page too: the cell info alone (no location: field
	 * 2026-10-12), once in 5 min, while the history is on */
	if (cell_info_on && !cells && signal_history_on() && now_mono_ms() - mm_cells_at >= (uplink_override_ms ? 5 * uplink_override_ms : MM_CELLS_BG_MS))
		cells_bg = true;
	if (cells || cells_bg)
		mm_cells_at = now_mono_ms();
	if (!cell_info_on && antennas_on && mm_client_at >= 0 &&
	    now_mono_ms() - mm_client_at < (uplink_override_ms ? 5 * uplink_override_ms : MM_CLIENT_MS) &&
	    (mm_ant_at < 0 || now_mono_ms() - mm_ant_at >= MM_CELLS_MS)) {
		ant = true;
		mm_ant_at = now_mono_ms();
	}
	if (cells || ant) {
		mm_nr_at = now_mono_ms();
	} else if (!cells_bg && antennas_on && (mm_nr_at < 0 || now_mono_ms() - mm_nr_at >= (uplink_override_ms ? 5 * uplink_override_ms : MM_NR_MS))) {
		nr = true;
		mm_nr_at = now_mono_ms();
	}
	const char *const argv[] = {
		"/bin/sh", "-c", mm_list_script, "mmcli-list", mmcli_path, NULL
	};
	pid = mm_spawn_sh(argv, &out_fd, &step_fd);
	if (pid < 0)
		return;
	mm_len = 0;
	mm_step_plen = 0;
	mm_last_step[0] = '\0';
	mm_killed = false;
	mm_pass_arg = cells ? "cells" : cells_bg ? "cells-bg" : ant ? "ant" : nr ? "nr" : "";
	mm_mode = cells ? "cells" : cells_bg ? "cells-bg" : ant ? "ant" : nr ? "nr" : "plain";
	mm_armed_ms = mm_timeout_ms + (cells || ant || nr ? mm_timeout_ms / 2 : 0);
	mm_out.fd = out_fd;
	mm_out.cb = mm_readable;
	uloop_fd_add(&mm_out, ULOOP_READ);
	mm_step.fd = step_fd;
	mm_step.cb = mm_step_readable;
	uloop_fd_add(&mm_step, ULOOP_READ);
	mm_proc.pid = pid;
	mm_proc.cb = mm_exited;
	uloop_process_add(&mm_proc);
	mm_last_start = now_mono_ms();
	load_note_mm_start(mm_last_start, cells || cells_bg);
	mm_kill_timer.cb = mm_kill;
	uloop_timeout_set(&mm_kill_timer, mm_timeout_ms);
	mm_running = true;
}

static void mm_sched_fired(struct uloop_timeout *t)
{
	(void)t;
	mm_sched_at = -1;
	mm_start();
}

/* Keep the earliest request; at most one worker runs at a time. */
void mm_schedule(int delay_ms)
{
	long long at = now_mono_ms() + delay_ms;

	if (mm_sched_at >= 0 && mm_sched_at <= at)
		return;
	mm_sched_at = at;
	uloop_timeout_set(&mm_sched_timer, delay_ms);
}

void mm_reread(void)
{
	mm_followups = 2;
	mm_schedule(budget_override_ms ? 200 : 2000);
}

/* ModemManager's reading of this modem was begun after mono: what the registry says of it is not older than that */
bool mm_read_since(const char *id, long long mono)
{
	json_object *m = json_object_object_get(mm_devices, id);

	return m && !json_object_get_boolean(json_object_object_get(m, "stale")) &&
	       json_object_get_int64(json_object_object_get(m, "polled_at")) > mono;
}

/* Is the owner view too old for a client that is looking? (an MM that was down is retried sooner on request) */
bool mm_stale(void)
{
	long long age = mm_last_done < 0 ? -1 : now_mono_ms() - mm_last_done;

	if (!strcmp(mm_backend, "disabled") || !strcmp(mmcli_path, "none"))
		return false;
	return age < 0 || age > (!strcmp(mm_backend, "available") ? (mm_gentle_ms > MM_FRESH_MS ? mm_gentle_ms : MM_FRESH_MS) : 10000);
}

/* a look-driven read: now, or when the gentle period since the last start is over */
void mm_schedule_look(void)
{
	long long wait = mm_gentle_ms && mm_last_start >= 0 ? mm_last_start + mm_gentle_ms - now_mono_ms() : 0;

	mm_schedule(wait > 0 ? (int)wait : 0);
}

/* A client is looking: refresh stale owner data. */
void mm_maybe_refresh(void)
{
	mm_client_at = now_mono_ms();
	if (!mm_running && mm_stale())
		mm_schedule_look();
}


/* ---- control backends: QModem and ModemManager inhibition ---- */



json_object *session_states(void)
{
	return sessions;
}

static void inhibit_spawn(struct inhibit *h);

static void inhibit_restart(struct uloop_timeout *t)
{
	struct inhibit *h = container_of(t, struct inhibit, restart);

	if (h->wanted && !h->proc.pid)
		inhibit_spawn(h);
}

/*
 * OpenWrt's ModemManager runs without udev and learns about ports only from
 * the hotplug scripts' kernel event reports, which come when the modem is
 * plugged. After an inhibition ends nothing reports them again, and the modem
 * stays nobody's (bench 2026-10-02): report its ports the way those scripts
 * do. Detached, so it also runs when the engine itself is stopping.
 */
/*
 * R3 at boot: the tty hotplug hook withdraws a control-only modem's serial ports, but when ModemManager is
 * still starting the withdrawal is refused ("device tty/ttyUSB8 not found") and the add it cached is replayed
 * once it runs, so it probes the AT port anyway (bench 2026-10-09: ttyUSB9 became the T99's primary port).
 * When a ModemManager read shows such a modem holding serial ports, they are withdrawn here — once per
 * ModemManager object, and never while a session is up or coming up: that would cost the connection.
 */
json_object *mm_withdrawn;	/* device_id -> the ModemManager object already handled */

static void mm_withdraw_ttys(const char *id, json_object *mm)
{
	json_object *ports = json_object_object_get(mm, "ports"), *rec = mm_registry_find(&registry, id), *srv;
	const char *obj = jstr(mm, "object"), *state = jstr(mm, "state"), *mp;
	char names[8][48];
	int n = 0, fd;
	pid_t pid;

	if (!rec || !obj || !ports || !strcmp(mmcli_path, "none"))
		return;
	/* this ModemManager object was seen already: nothing to do (checked first, it runs on every ModemManager read);
	 * one left alone while connected is tried again once its session is down (bench 2026-10-26: the T77 kept its
	 * AT port with ModemManager all day, so the page had no AT tab) */
	if (mm_withdrawn && jstr(json_object_object_get(mm_withdrawn, id), "object") &&
	    !strcmp(jstr(json_object_object_get(mm_withdrawn, id), "object"), obj) &&
	    (!json_object_get_boolean(json_object_object_get(json_object_object_get(mm_withdrawn, id), "waiting")) ||
	     (state && (!strcmp(state, "connected") || !strcmp(state, "connecting") || !strcmp(state, "disconnecting")))))
		return;
	/* only the profile is wanted: its memoized decision, not a whole served() (audit 2026-10-20) */
	srv = profile_from_mm(rec, mm);
	mp = jstr(srv, "mm_ports");
	if (!mp || strcmp(mp, "control")) {
		json_object_put(srv);
		return;
	}
	json_object_put(srv);
	for (size_t i = 0; i < json_object_array_length(ports) && n < 8; i++) {
		const char *p = json_object_get_string(json_object_array_get_idx(ports, i));
		if (p && (!strncmp(p, "ttyUSB", 6) || !strncmp(p, "ttyACM", 6)) && !strpbrk(p, ",=/ "))
			snprintf(names[n++], sizeof(names[0]), "%s", p);
	}
	if (!n)
		return;
	if (!mm_withdrawn)
		mm_withdrawn = json_object_new_object();
	{
		bool up = state && (!strcmp(state, "connected") || !strcmp(state, "connecting") || !strcmp(state, "disconnecting"));
		json_object *note = json_object_new_object();

		json_object_object_add(note, "object", json_object_new_string(obj));
		if (up)
			json_object_object_add(note, "waiting", json_object_new_boolean(1));
		json_object_object_add(mm_withdrawn, id, note);
		if (up) {
			ULOG_WARN("ModemManager holds %d serial port%s of %s (its event cache replayed them at start); left as is while "
				  "the session is up, withdrawn when it is down\n", n, n == 1 ? "" : "s", id);
			return;
		}
	}
	ULOG_WARN("ModemManager took %d serial port%s of %s (its event cache replayed them at start); withdrawing them\n",
		  n, n == 1 ? "" : "s", id);
	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "mm-ports-withdrawn", names[0]);
	history_dirty = true;
	pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		if (fork() != 0)
			_exit(0);	/* the grandchild works; the engine reaps only the child */
		setsid();
		fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			if (fd > 2)
				close(fd);
		}
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		for (int i = 0; i < n; i++) {
			char arg[160];
			pid_t c = fork();

			if (c == 0) {
				snprintf(arg, sizeof(arg), "--report-kernel-event=action=remove,name=%s,subsystem=tty", names[i]);
				execlp(mmcli_path, mmcli_path, arg, (char *)NULL);
				_exit(127);
			}
			if (c > 0)
				while (waitpid(c, NULL, 0) < 0 && errno == EINTR)	/* a signal must not leave a zombie (audit STAB-03) */
					;
		}
		_exit(0);
	}
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)	/* a signal must not leave a zombie (audit STAB-03) */
		;
}

static void mm_report_ports_ex(const char *id, bool forget);

void mm_report_ports(const char *id)
{
	mm_report_ports_ex(id, false);
}

/* mgr_foreign.c: a modem left to an interface set up outside MedveModem: ModemManager stops probing it */
void mm_ports_withdraw(const char *id)
{
	mm_report_ports_ex(id, true);
}

/* ... and handed over by the operator: told again, the count of the reports started afresh */
void mm_ports_again(const char *id)
{
	if (mm_absent)
		json_object_object_del(mm_absent, id);
	mm_report_ports(id);
}

/* forget: only the removes, every kind of port: ModemManager stops probing a modem it may not have */
static void mm_report_ports_ex(const char *id, bool forget)
{
	static const char *const kinds[][2] = { { "tty", "tty" }, { "control", "usbmisc" }, { "net", "net" } };
	json_object *rec = id ? mm_registry_find(&registry, id) : NULL, *ports = json_object_object_get(rec, "ports");
	char names[24][48], subs[24][16], paths[24][PATH_MAX];
	bool common = access(MM_COMMON_SH, R_OK) == 0, control_only;
	int n = 0, k, i, fd;
	pid_t pid;

	if (!ports || !strcmp(mmcli_path, "none"))
		return;
	{
		json_object *srv = served(rec);
		const char *mp = jstr(json_object_object_get(srv, "profile"), "mm_ports");

		control_only = mp && !strcmp(mp, "control");
		json_object_put(srv);
	}
	for (k = control_only && !forget ? 1 : 0; k < 3; k++) {	/* R3: a control-only modem's serial ports stay ours */
		json_object *list = json_object_object_get(ports, kinds[k][0]);
		size_t j;

		for (j = 0; list && j < json_object_array_length(list) && n < 24; j++) {
			const char *node = json_object_get_string(json_object_array_get_idx(list, j)), *name;

			if (!node)
				continue;
			name = strncmp(node, "/dev/", 5) ? node : node + 5;
			if (!*name || strpbrk(name, ",=/ "))
				continue;
			snprintf(names[n], sizeof(names[0]), "%s", name);
			snprintf(subs[n], sizeof(subs[0]), "%s", kinds[k][1]);
			{
				char link[PATH_MAX];

				snprintf(link, sizeof(link), "/sys/class/%s/%s", kinds[k][1], name);
				if (!realpath(link, paths[n]))
					snprintf(paths[n], sizeof(paths[0]), "%s", link);
			}
			n++;
		}
	}
	if (!n)
		return;
	if (forget) {
		ULOG_INFO("withdrawing %d port%s of %s from ModemManager\n", n, n == 1 ? "" : "s", id);
	} else {
		ULOG_INFO("reporting %d port%s of %s to ModemManager\n", n, n == 1 ? "" : "s", id);
		if (!mm_reported)
			mm_reported = json_object_new_object();
		json_object_object_add(mm_reported, id, json_object_new_int64(now_mono_ms()));
	}
	pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		if (fork() != 0)
			_exit(0);	/* the grandchild works; the engine reaps only the child */
		setsid();
		fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			if (fd > 2)
				close(fd);
		}
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		sleep(1);	/* let the inhibition's teardown finish first */
		/* a remove first: an add for a port whose context ModemManager is still probing is dropped
		 * ("port context already being processed", bench 2026-10-07); a remove ends that context */
		for (int a = 0; a < (forget ? 1 : 2); a++)
			for (i = 0; i < n; i++) {
				const char *action = a ? "add" : "remove";
				char arg[160];
				pid_t c = fork();

				if (c == 0) {
					/* MM's own hotplug helper also keeps its event cache, which a restarted MM replays */
					if (common)
						execl("/bin/sh", "sh", "-c", ". \"$0\" && mm_report_event \"$4\" \"$1\" \"$2\" \"$3\"",
						      MM_COMMON_SH, names[i], subs[i], paths[i], action, (char *)NULL);
					snprintf(arg, sizeof(arg), "--report-kernel-event=action=%s,name=%s,subsystem=%s",
						 action, names[i], subs[i]);
					execlp(mmcli_path, mmcli_path, arg, (char *)NULL);
					_exit(127);
				}
				if (c > 0)
					while (waitpid(c, NULL, 0) < 0 && errno == EINTR)	/* a signal must not leave a zombie (audit STAB-03) */
						;
			}
		_exit(0);
	}
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)	/* a signal must not leave a zombie (audit STAB-03) */
		;
}

static void inhibit_exited(struct uloop_process *p, int ret)
{
	struct inhibit *h = container_of(p, struct inhibit, proc);
	int delay = 5000;

	h->proc.pid = 0;
	if (h->wanted) {
		/* a quick exit is a refusal (ModemManager does not hold the modem): back off */
		h->failures = now_mono_ms() - h->spawned < 3000 ? h->failures + 1 : 0;
		for (int i = 1; i < h->failures && delay < 300000; i++)
			delay *= 2;
		if (delay > 300000)
			delay = 300000;
		/*
		 * bench 2026-10-19 (FM350 handed to QModem): "couldn't inhibit device: Modem not exported in the bus"
		 * every few seconds while ModemManager kept probing the modem and building objects for it. ModemManager
		 * refuses to inhibit a modem it has not exported, and probes it meanwhile: the second refusal withdraws
		 * its ports from ModemManager (once), and the retries say so once, then only at the longest wait.
		 */
		if (h->failures >= 2 && !h->forgotten && !(mm_devices && json_object_object_get(mm_devices, h->device_id))) {
			h->forgotten = true;
			mm_report_ports_ex(h->device_id, true);
		}
		/*
		 * bench 2026-10-20 (FM350 under QModem, r68): with its ports withdrawn ModemManager answers NotFound, and
		 * the retries went on forever at the longest wait. A modem ModemManager does not see needs no inhibition:
		 * the next ModemManager read showing it (inhibit_want) inhibits it again.
		 */
		if (h->failures >= 3 && h->forgotten && !(mm_devices && json_object_object_get(mm_devices, h->device_id))) {
			if (!h->parked)
				ULOG_INFO("ModemManager does not see %s (its ports are withdrawn); no inhibition is needed until it does\n",
					  h->device_id);
			h->parked = true;
			return;
		}
		if (h->failures <= 1)
			ULOG_WARN("ModemManager inhibition of %s ended (status %d); retrying in %d s\n", h->device_id, ret,
				  delay / 1000);
		else if (h->failures == 2 || delay >= 300000)
			ULOG_INFO("ModemManager refuses to inhibit %s (it has not exported the modem); retrying in %d s%s\n",
				  h->device_id, delay / 1000, h->failures == 2 ? ", said once" : "");
		h->restart.cb = inhibit_restart;
		uloop_timeout_set(&h->restart, delay);
	} else {
		h->used = false;
		mm_report_ports(h->device_id);	/* hand the modem back */
		/* ModemManager needs some seconds to probe it again: look then, and later */
		mm_followups = 2;
		mm_schedule(5000);
	}
}

/* `mmcli --inhibit-device=UID` holds ModemManager off the device while it runs */
static void inhibit_spawn(struct inhibit *h)
{
	char arg[300];
	pid_t pid;
	int fd;

	snprintf(arg, sizeof(arg), "--inhibit-device=%s", h->path);
	pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		prctl(PR_SET_PDEATHSIG, SIGTERM);	/* never outlive the engine */
		setpgid(0, 0);
		fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			if (fd > 2)
				close(fd);
		}
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		execlp(mmcli_path, mmcli_path, arg, (char *)NULL);
		_exit(127);
	}
	h->proc.pid = pid;
	h->spawned = now_mono_ms();
	h->proc.cb = inhibit_exited;
	uloop_process_add(&h->proc);
	ULOG_INFO("ModemManager inhibited for %s (%s)\n", h->device_id, h->path);
}

/* the device path ModemManager knows the modem by */
static bool mm_uid_of(json_object *rec, const char *id, char *out, size_t size)
{
	json_object *mm = mm_devices ? json_object_object_get(mm_devices, id) : NULL;
	const char *att = jstr(rec, "attachment_id");
	char link[300], real[PATH_MAX];

	if (jstr(mm, "device")) {
		snprintf(out, size, "%s", jstr(mm, "device"));
		return true;
	}
	if (!att || strncmp(att, "usb:", 4))
		return false;
	snprintf(link, sizeof(link), "%s/%s", SYS_USB, att + 4);
	if (!realpath(link, real) || strlen(real) >= size)
		return false;	/* a cut path would inhibit some other device */
	memcpy(out, real, strlen(real) + 1);
	return true;
}

/*
 * Every present modem whose backend is native or QModem is inhibited while
 * ModemManager runs; everything else is not.
 */
/* one modem ModemManager is kept off */
static void inhibit_want(const char *id)
{
	json_object *rec = mm_registry_find(&registry, id);
	struct inhibit *h = NULL;
	char path[256];
	int i;

	if (!rec || !json_object_get_boolean(json_object_object_get(rec, "present")))
		return;
	/* an inhibition keeps its device path: once ModemManager let go it no longer
	 * reports one; only ModemManager showing the modem at another path replaces it */
	for (i = 0; i < MM_INHIBITS && !h; i++)
		if (inhibits[i].used && !strcmp(inhibits[i].device_id, id))
			h = &inhibits[i];
	if (h && mm_devices && json_object_object_get(mm_devices, id) && mm_uid_of(rec, id, path, sizeof(path)) &&
	    strcmp(path, h->path)) {
		ULOG_INFO("%s is at %s now; inhibiting there\n", id, path);
		if (h->proc.pid > 0)
			kill(h->proc.pid, SIGTERM);
		h->wanted = false;
		h = NULL;
	}
	if (!h && !mm_uid_of(rec, id, path, sizeof(path)))
		return;
	for (i = 0; i < MM_INHIBITS && !h; i++)
		if (!inhibits[i].used) {
			h = &inhibits[i];
			memset(h, 0, sizeof(*h));
			h->used = true;
			snprintf(h->device_id, sizeof(h->device_id), "%s", id);
			snprintf(h->path, sizeof(h->path), "%s", path);
		}
	if (!h)
		return;
	h->wanted = true;
	if (h->parked) {
		if (!(mm_devices && json_object_object_get(mm_devices, id)))
			return;
		ULOG_INFO("ModemManager shows %s again; inhibiting it\n", id);
		h->parked = false;
		h->failures = 0;
	}
	/* a refusal's backoff (inhibit_exited) is waited out: every ModemManager read and discovery pass comes here, and
	 * spawning at once made the 5..300 s wait void (audit 2026-10-20: mmcli every few seconds) */
	if (!h->proc.pid && !h->restart.pending)
		inhibit_spawn(h);
}

/* r34.1: modems ModemManager lets go of while their eSIM is read through the control port (mgr_esim.c, the operator's
 * consent on the page): id -> true */
json_object *esim_holds;

void inhibits_sync(void)
{
	json_object *devs = json_object_object_get(cfg.ledger, "devices");
	int i;

	for (i = 0; i < MM_INHIBITS; i++)
		inhibits[i].wanted = false;
	if (!strcmp(mm_backend, "available") && strcmp(mmcli_path, "none")) {
		if (devs) {
			json_object_object_foreach(devs, id, led) {
				const char *b = jstr(led, "backend");

				if (id[0] == '@' || !b || (strcmp(b, "qmodem") && strcmp(b, "native")) || mm_returning(id) || frozen(id))
					continue;
				/* a ModemManager-only model is never kept from it (mm_netcfg_mm_only: the generator moves it back) */
				if (!strcmp(b, "native") && mm_registry_find(&registry, id) &&
				    mm_netcfg_mm_only(json_object_object_get(mm_registry_find(&registry, id), "profile")))
					continue;
				inhibit_want(id);
			}
		}
		if (esim_holds) {
			json_object_object_foreach(esim_holds, hid, hv) {
				(void)hv;
				if (!frozen(hid))
					inhibit_want(hid);
			}
		}
		/* a frozen modem whatever its backend; its ports out of ModemManager's event cache once per attachment of
		 * this engine's run (after a reboot the boot's hotplug put them back), so a restarted ModemManager does not
		 * take it again (the owner, 2026-10-21) */
		if (frozen_map) {
			json_object_object_foreach(frozen_map, fid, fv) {
				json_object *rec = fid[0] != '@' ? mm_registry_find(&registry, fid) : NULL;
				long long gen;

				(void)fv;
				if (!rec)
					continue;
				inhibit_want(fid);
				gen = json_object_get_int64(json_object_object_get(rec, "generation"));
				if (json_object_get_boolean(json_object_object_get(rec, "present")) &&
				    json_object_get_int64(json_object_object_get(frozen_withdrawn, fid)) != gen) {
					if (!frozen_withdrawn)
						frozen_withdrawn = json_object_new_object();
					json_object_object_add(frozen_withdrawn, fid, json_object_new_int64(gen));
					mm_report_ports_ex(fid, true);
				}
			}
		}
	}
	for (i = 0; i < MM_INHIBITS; i++) {
		struct inhibit *h = &inhibits[i];
		if (!h->used || h->wanted)
			continue;
		uloop_timeout_cancel(&h->restart);
		if (h->proc.pid > 0) {
			ULOG_INFO("ModemManager inhibition of %s released\n", h->device_id);
			kill(h->proc.pid, SIGTERM);	/* inhibit_exited frees the slot */
		} else {
			/* between refusals, or parked: its ports were withdrawn from ModemManager (inhibit_exited) and nothing
			 * hands them back on an exit that never comes: ModemManager did not take the modem again until it
			 * restarted (the owner's T77, 2026-11-30, native → «Автоматически»: «ModemManager is running but has not
			 * taken this modem (yet)») */
			if (h->forgotten && !frozen(h->device_id)) {
				ULOG_INFO("%s is ModemManager's again: its withdrawn ports are reported back\n", h->device_id);
				mm_report_ports(h->device_id);
				mm_followups = 2;
				mm_schedule(5000);
			}
			h->used = false;
		}
	}
}

bool inhibited(const char *id)
{
	int i;

	for (i = 0; i < MM_INHIBITS; i++)
		if (inhibits[i].used && inhibits[i].wanted && !strcmp(inhibits[i].device_id, id) && inhibits[i].proc.pid > 0)
			return true;
	return false;
}

/* the eSIM's hold on a modem (mgr_esim.c): ModemManager kept off it, or given it back */
void esim_hold(const char *id, bool on)
{
	if (!id)
		return;
	if (on) {
		if (!esim_holds)
			esim_holds = json_object_new_object();
		json_object_object_add(esim_holds, id, json_object_new_boolean(1));
	} else if (esim_holds) {
		json_object_object_del(esim_holds, id);
	}
	inhibits_sync();
}

/* ModemManager is kept off the modem now (its inhibition process runs) */
/* ModemManager has let go: its inhibition runs and has held a moment (the r36 audit: a started mmcli alone is no
 * answer; a refused inhibition ends within this, a slow one has not yet let go of the QMI port) */
#ifndef MM_INHIBIT_SURE_MS
#define MM_INHIBIT_SURE_MS 3000
#endif
bool mm_kept_off(const char *id)
{
	int i;

	for (i = 0; i < MM_INHIBITS; i++)
		if (inhibits[i].used && inhibits[i].wanted && !strcmp(inhibits[i].device_id, id) && inhibits[i].proc.pid > 0 &&
		    now_mono_ms() - inhibits[i].spawned >= MM_INHIBIT_SURE_MS)
			return true;
	return false;
}

static void hook_exited(struct uloop_process *p, int ret)
{
	void (*done)(int) = hook.done;

	(void)p;
	uloop_timeout_cancel(&hook.kill);
	hook.running = false;
	hook.done = NULL;
	if (done)
		done(ret);
}

static void hook_timeout(struct uloop_timeout *t)
{
	(void)t;
	if (hook.running && hook.proc.pid > 0)
		kill(-hook.proc.pid, SIGKILL);
}

/* run one helper (QModem's modem_scan.sh) with a hard limit; false when busy or failed */
bool hook_busy(void)
{
	return hook.running;
}


bool hook_run(const char *const argv[], void (*done)(int))
{
	pid_t pid;
	int fd;

	if (hook.running)
		return false;
	if (argv[1] && !strncmp(argv[1], "qmodem", 6))
		procs_expect("qmodem");	/* its service may be reloaded: not a crash (mgr_procs.c) */
	pid = fork();
	if (pid < 0)
		return false;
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
		execv(argv[0], (char *const *)argv);
		_exit(127);
	}
	hook.running = true;
	hook.done = done;
	hook.proc.pid = pid;
	hook.proc.cb = hook_exited;
	uloop_process_add(&hook.proc);
	hook.kill.cb = hook_timeout;
	uloop_timeout_set(&hook.kill, MM_HOOK_TIMEOUT_MS);
	return true;
}


bool uci_plain_name(const char *s)
{
	const char *p;

	for (p = s; *p && (isalnum((unsigned char)*p) || *p == '_'); p++)
		;
	return !*p && *s;
}



void inhibits_rearm_after_mm_restart(void)
{
	int i;

	for (i = 0; i < MM_INHIBITS; i++)
		if (inhibits[i].used && inhibits[i].wanted && !inhibits[i].proc.pid) {
			inhibits[i].failures = 0;
			inhibits[i].restart.cb = inhibit_restart;
			uloop_timeout_set(&inhibits[i].restart, 2000);
		}
}

void core_mm_init(void)
{
	mm_out.fd = -1;
	mm_step.fd = -1;
	for (int i = 0; i < MM_MAX_MODEMS; i++) {
		mm_jobs[i].out.fd = -1;
		mm_jobs[i].step.fd = -1;
	}
	mm_sched_timer.cb = mm_sched_fired;
}

void core_mm_stop(void)
{
	int k;

	if (mm_running && mm_proc.pid > 0)
		kill(-mm_proc.pid, SIGKILL);
	for (k = 0; k < mm_jobs_n; k++)
		if (mm_jobs[k].active && mm_jobs[k].proc.pid > 0)
			kill(-mm_jobs[k].proc.pid, SIGKILL);
	for (k = 0; k < MM_INHIBITS; k++)
		if (inhibits[k].used && inhibits[k].proc.pid > 0) {
			kill(inhibits[k].proc.pid, SIGTERM);
			mm_report_ports(inhibits[k].device_id);
		}
	if (hook.running && hook.proc.pid > 0)
		kill(-hook.proc.pid, SIGKILL);
}

void core_mm_cleanup(void)
{
	mm_close_out();
	mm_step_close();
	mm_jobs_reset();
	free(mm_list_buf);
	mm_list_buf = NULL;
	mm_list_len = 0;
	free(mm_buf);
	mm_buf = NULL;
	mm_list_fails = 0;
	mm_list_fail_since = 0;
	json_object_put(mm_mbim_qmi_skip);
	mm_mbim_qmi_skip = NULL;
	json_object_put(mm_devices);
	mm_devices = NULL;
	json_object_put(mm_unmapped);
	mm_unmapped = NULL;
	json_object_put(mm_conflicts);
	mm_conflicts = NULL;
	json_object_put(mm_withdrawn);
	mm_withdrawn = NULL;
	json_object_put(frozen_withdrawn);
	frozen_withdrawn = NULL;
	json_object_put(esim_holds);
	esim_holds = NULL;
}
