// SPDX-License-Identifier: GPL-3.0-only
/*
 * The router's health (the owner, 2026-12-21: «забыли об оповещениях по температуре как модемов, так и роутера, по смс,
 * тг»; «события oom и близко к нему, и залипшую нагрузку на проц роутера, разумеется все это на выбор»): the router's
 * temperature (the hottest thermal zone), a modem's temperature (whenever the engine reads it for a page, and by a read of
 * its own every 5 minutes on the engine's AT port, r69: with the page closed nobody read it; a fragile or frozen modem is
 * not woken for this), the memory running out and a processor stuck busy.
 *
 * A level goes up when two samples in a row say so, and down when the value falls 5 below its threshold (memory: 5 %
 * above, the processor: 10 % below), so one spike or a value on the line wakes nobody. Each change is broadcast as
 * medvemodem.health (the bot says it); a «hot» one (and the kernel's OOM kill) also goes by SMS through mgr_alert.c
 * when the SMS alerts are on. The same level is said again at most once in 30 minutes; one held back
 * by that pause is said after it if the alarm still stands.
 *
 * UCI medvemodem.health (config health 'health'), every kind on by default, its thresholds:
 *   option router_heat '1'  router_warm '80'  router_hot '95'
 *   option modem_heat '1'   modem_warm '75'   modem_hot '85'
 *   option memory '1'       mem_pct '10'      mem_mb '20'       (low: below either)
 *   option cpu '1'          cpu_pct '90'      cpu_min '10'      (busy that long, or load above 2x the cores)
 *   option sms 'hot'        'hot': the hot levels, memory, the processor and the OOM kill; 'all'; 'off'
 * Nothing on flash.
 */
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <libubox/ulog.h>
#include <libubox/uloop.h>

#include "daemon.h"

#define HEALTH_EVERY_MS 60000
#define HEALTH_AGAIN_MS 1800000LL	/* the same level said again at most this often */
#define HEALTH_TOP 3
#define HEALTH_READ_MS 300000LL		/* a modem's heat read by the engine itself, when no page read it meanwhile */
#define HEALTH_NONE_MS 3600000LL	/* ... of a modem that gave none three times in a row */

enum { LV_OK, LV_WARM, LV_HOT };

struct watch {
	int level;		/* what was said */
	int pending, seen;	/* a new level waiting for its second sample */
	int open;		/* the alarm level said and not yet over (0: none) */
	bool owed;		/* the level now is not said yet: the pause holds it */
	long long up_ms[3];	/* when each alarm level was last said */
};

static struct uloop_timeout timer;
static struct watch router, mem, cpu;
static json_object *modems;		/* device_id -> {level, pending, seen, open, owed, warm_ms, hot_ms, c?, at_ms, next_ms, miss, gone_ms?} */
static int router_c = INT_MIN, mem_pct_now = -1, cpu_pct_now = -1;
static long long mem_avail_mb = -1, cpu_busy_ms;
static unsigned long long cpu_prev_total, cpu_prev_idle;
static double load1 = -1;
static json_object *top_prev;		/* pid -> utime+stime, while the processor is busy */

static const char *opt(const char *k, const char *dflt)
{
	const char *v = jstr(json_object_object_get(medvemodem_uci(), "health"), k);

	return v && *v ? v : dflt;
}

static bool on(const char *k)
{
	return strcmp(opt(k, "1"), "0") != 0;
}

static long num(const char *k, long dflt, long lo, long hi)
{
	char *end;
	long v = strtol(opt(k, ""), &end, 10);

	return end != opt(k, "") && v >= lo && v <= hi ? v : dflt;
}

static long long tick_ms(void)
{
	return uplink_override_ms ? uplink_override_ms : HEALTH_EVERY_MS;
}

/* the level a sample says, kept up while the value has not fallen `back` below the threshold */
static int temp_level(int c, int now, long warm, long hot)
{
	if (c >= hot || (now == LV_HOT && c > hot - 5))
		return LV_HOT;
	if (c >= warm || (now >= LV_WARM && c > warm - 5))
		return LV_WARM;
	return LV_OK;
}

/* a period of ours, or the tests' own */
static long long env_ms(const char *k, long long dflt)
{
	const char *v = getenv(k);

	return v && atoll(v) > 0 ? atoll(v) : dflt;
}

static long long again_ms(void)
{
	return env_ms("MEDVEMODEM_HEALTH_AGAIN_MS", HEALTH_AGAIN_MS);
}

/* an alarm waiting to be said: now, or once 30 minutes have passed since this level was last said. `over`: this sample is
 * past the threshold itself, not only kept up by the margin below it */
static bool due(struct watch *w, bool over, long long now)
{
	if (!w->owed || w->level == LV_OK || !over)
		return false;
	if (w->up_ms[w->level] && now - w->up_ms[w->level] < again_ms())
		return false;
	w->owed = false;
	w->open = w->level;
	w->up_ms[w->level] = now;
	return true;
}

/* a confirmed level. Each alarm level is said at most once in 30 minutes, counted from when it was said and for each level
 * apart (r69: a swing through «warm» got round the pause). One held back by the pause is not lost: it is said when the
 * pause is over if the alarm still stands (r69: a repeated overheating stayed silent for good). The end of an alarm said
 * is always said (the r68 audit), the end of one that was not is quiet too. */
static bool announce(struct watch *w, int lv, bool over, long long now)
{
	w->level = lv;
	if (lv == LV_OK) {
		w->owed = false;
		if (!w->open)
			return false;
		w->open = LV_OK;
		return true;
	}
	w->owed = true;
	return due(w, over, now);
}

/* two samples in a row before a level changes; true when the level is to be said */
static bool settle(struct watch *w, int sample, bool over, long long now)
{
	if (sample == w->level) {
		w->seen = 0;
		return due(w, over, now);
	}
	if (sample != w->pending || !w->seen) {
		w->pending = sample;
		w->seen = 1;
		return false;
	}
	w->seen = 0;
	if (sample > LV_OK && sample < w->level) {
		w->level = sample;	/* down from hot to warm: said when it is over; owed only if nothing was said */
		w->owed = !w->open;
		return due(w, over, now);
	}
	return announce(w, sample, over, now);
}

static const char *sms_mode(void)
{
	const char *m = opt("sms", "hot");

	return !strcmp(m, "all") || !strcmp(m, "off") ? m : "hot";
}

static void say(const char *kind, const char *level, long value, long limit, const char *id, const char *who,
		json_object *top, json_object *more, const char *sms_ru, const char *sms_en)
{
	json_object *e = more ? more : json_object_new_object();
	bool urgent = strcmp(level, "ok") && strcmp(level, "warm");

	ULOG_WARN("health: %s %s (%ld, the threshold %ld)%s%s\n", kind, level, value, limit, who ? ": " : "", who ? who : "");
	json_object_object_add(e, "kind", json_object_new_string(kind));
	json_object_object_add(e, "level", json_object_new_string(level));
	json_object_object_add(e, "value", json_object_new_int64(value));
	json_object_object_add(e, "limit", json_object_new_int64(limit));
	if (id)
		json_object_object_add(e, "device_id", json_object_new_string(id));
	if (who)
		json_object_object_add(e, "who", json_object_new_string(who));
	if (top)
		json_object_object_add(e, "top", json_object_get(top));
	broadcast("medvemodem.health", e);
	json_object_put(e);
	if (strcmp(sms_mode(), "off") && (urgent || !strcmp(sms_mode(), "all")))
		alert_health(kind, sms_ru, sms_en);
}

/* the hottest thermal zone, in °C; INT_MIN when the router has none */
static int router_temp(void)
{
	const char *dir = getenv("MEDVEMODEM_THERMAL") ? getenv("MEDVEMODEM_THERMAL") : "/sys/class/thermal";
	DIR *d = opendir(dir);
	struct dirent *de;
	int best = INT_MIN;

	if (!d)
		return best;
	while ((de = readdir(d))) {
		char path[PATH_MAX], buf[32];
		FILE *f;

		if (strncmp(de->d_name, "thermal_zone", 12))
			continue;
		snprintf(path, sizeof(path), "%s/%s/temp", dir, de->d_name);
		if (!(f = fopen(path, "r")))
			continue;
		if (fgets(buf, sizeof(buf), f)) {
			long v = strtol(buf, NULL, 10);
			int c = (int)(v > 1000 || v < -1000 ? v / 1000 : v);

			if (c > -60 && c < 200 && c > best)
				best = c;
		}
		fclose(f);
	}
	closedir(d);
	return best;
}

static void look_router(long long now)
{
	long warm = num("router_warm", 80, 30, 150), hot = num("router_hot", 95, 30, 160);
	char ru[160], en[160];
	int lv;

	router_c = router_temp();
	if (!on("router_heat")) {	/* turned off: no alarm is left standing in the status */
		memset(&router, 0, sizeof(router));
		return;
	}
	if (router_c == INT_MIN)
		return;
	if (hot < warm)		/* a hand edit with the thresholds swapped: the one used is the one said */
		hot = warm;
	lv = temp_level(router_c, router.level, warm, hot);
	if (!settle(&router, lv, router_c >= (lv == LV_HOT ? hot : warm), now))
		return;
	snprintf(ru, sizeof(ru), lv == LV_OK ? "Роутер остыл: %d °C." : "Роутер нагрелся до %d °C (порог %ld °C).", router_c,
		 lv == LV_HOT ? hot : warm);
	snprintf(en, sizeof(en), lv == LV_OK ? "The router cooled down: %d °C." : "The router is at %d °C (the threshold %ld °C).",
		 router_c, lv == LV_HOT ? hot : warm);
	say("router-heat", lv == LV_HOT ? "hot" : lv == LV_WARM ? "warm" : "ok", router_c, lv == LV_HOT ? hot : warm, NULL,
	    NULL, NULL, NULL, ru, en);
}

static long long meminfo(const char *buf, const char *key)
{
	const char *p = strstr(buf, key);

	return p ? atoll(p + strlen(key)) : -1;
}

static void look_memory(long long now)
{
	char path[PATH_MAX], buf[4096], ru[160], en[160];
	long pct = num("mem_pct", 10, 1, 90), mb = num("mem_mb", 20, 1, 4096);
	long long total, avail;
	size_t n = 0;
	FILE *f;
	int lv;

	snprintf(path, sizeof(path), "%s/meminfo", proc_dir);
	if (!(f = fopen(path, "r")))
		return;
	n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = 0;
	total = meminfo(buf, "MemTotal:");
	avail = meminfo(buf, "MemAvailable:");
	if (total <= 0 || avail < 0)
		return;
	mem_avail_mb = avail / 1024;
	mem_pct_now = (int)(avail * 100 / total);
	if (!on("memory")) {
		memset(&mem, 0, sizeof(mem));
		return;
	}
	/* the end needs a margin on both: 5 % above the share and a quarter (at least 5 MB) above the megabytes */
	lv = mem_pct_now < pct || mem_avail_mb < mb ? LV_HOT :
	     mem.level == LV_HOT && (mem_pct_now <= pct + 5 || mem_avail_mb < mb + (mb / 4 > 5 ? mb / 4 : 5)) ? LV_HOT : LV_OK;
	if (!settle(&mem, lv, mem_pct_now < pct || mem_avail_mb < mb, now))
		return;
	snprintf(ru, sizeof(ru), lv == LV_OK ? "Память роутера снова в норме: свободно %lld МБ (%d %%)." :
		 "На роутере высокое использование оперативной памяти: свободно %lld МБ (%d %%).", mem_avail_mb, mem_pct_now);
	snprintf(en, sizeof(en), lv == LV_OK ? "The router's memory is fine again: %lld MB free (%d %%)." :
		 "The router is running out of memory: %lld MB free (%d %%).", mem_avail_mb, mem_pct_now);
	{
		json_object *more = json_object_new_object();

		json_object_object_add(more, "mb", json_object_new_int64(mem_avail_mb));
		json_object_object_add(more, "limit_mb", json_object_new_int64(mb));
		say("memory", lv == LV_HOT ? "low" : "ok", mem_pct_now, pct, NULL, NULL, NULL, more, ru, en);
	}
}

static int cores(void)
{
	long n = sysconf(_SC_NPROCESSORS_ONLN);

	return n > 0 ? (int)n : 1;
}

/* the processes that took most of the processor since the last look (names only), while it is busy */
static json_object *top_now(void)
{
	json_object *now = json_object_new_object(), *out = json_object_new_array();
	struct { char name[32]; long long d; } best[HEALTH_TOP];
	DIR *d = opendir(proc_dir);
	struct dirent *de;
	int i, k;

	memset(best, 0, sizeof(best));
	while (d && (de = readdir(d))) {
		char path[PATH_MAX], buf[512], *open, *close;
		unsigned long long ut = 0, st = 0;
		FILE *f;

		if (!isdigit((unsigned char)de->d_name[0]))
			continue;
		snprintf(path, sizeof(path), "%s/%s/stat", proc_dir, de->d_name);
		if (!(f = fopen(path, "r")))
			continue;
		if (!fgets(buf, sizeof(buf), f) || !(open = strchr(buf, '(')) || !(close = strrchr(buf, ')')) || close[1] != ' ' ||
		    sscanf(close + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &ut, &st) != 2) {
			fclose(f);
			continue;
		}
		fclose(f);
		*close = 0;
		json_object_object_add(now, de->d_name, json_object_new_int64((long long)(ut + st)));
		if (top_prev && json_object_object_get(top_prev, de->d_name)) {
			long long dd = (long long)(ut + st) - json_object_get_int64(json_object_object_get(top_prev, de->d_name));

			for (i = 0; i < HEALTH_TOP; i++)
				if (dd > best[i].d) {
					for (k = HEALTH_TOP - 1; k > i; k--)
						best[k] = best[k - 1];
					snprintf(best[i].name, sizeof(best[i].name), "%.31s", open + 1);
					best[i].d = dd;
					break;
				}
		}
	}
	if (d)
		closedir(d);
	for (i = 0; i < HEALTH_TOP; i++)
		if (best[i].d > 0)
			json_object_array_add(out, json_object_new_string(best[i].name));
	json_object_put(top_prev);
	top_prev = now;
	return out;
}

static void look_cpu(long long now)
{
	char path[PATH_MAX], buf[256], ru[400], en[400], names[120] = "", la[32] = "", la_ru[80] = "", la_en[64] = "";
	unsigned long long v[8] = { 0 }, total = 0, idle;
	long pct = num("cpu_pct", 90, 10, 100), mins = num("cpu_min", 10, 1, 240);
	json_object *top = NULL;
	bool busy, say_it;
	FILE *f;
	int i, lv;

	snprintf(path, sizeof(path), "%s/loadavg", proc_dir);
	if ((f = fopen(path, "r"))) {
		if (fgets(buf, sizeof(buf), f))
			load1 = strtod(buf, NULL);
		fclose(f);
	}
	snprintf(path, sizeof(path), "%s/stat", proc_dir);
	if (!(f = fopen(path, "r")))
		return;
	if (!fgets(buf, sizeof(buf), f) || sscanf(buf, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3],
						  &v[4], &v[5], &v[6], &v[7]) < 4) {
		fclose(f);
		return;
	}
	fclose(f);
	for (i = 0; i < 8; i++)
		total += v[i];
	idle = v[3] + v[4];
	/* iowait is not monotonic (the r68 audit): idle may step back while the total grows; the share is held in 0..100 */
	if (cpu_prev_total && total > cpu_prev_total) {
		unsigned long long dt = total - cpu_prev_total, di = idle > cpu_prev_idle ? idle - cpu_prev_idle : 0;

		cpu_pct_now = (int)(100 - (di > dt ? dt : di) * 100 / dt);
	}
	cpu_prev_total = total;
	cpu_prev_idle = idle;
	if (!on("cpu")) {
		memset(&cpu, 0, sizeof(cpu));
		cpu_busy_ms = 0;
		json_object_put(top_prev);
		top_prev = NULL;
		return;
	}
	if (cpu_pct_now < 0)
		return;
	busy = cpu_pct_now >= pct || load1 > 2.0 * cores();
	if (cpu.level == LV_OK) {
		if (!busy) {
			cpu_busy_ms = 0;
			json_object_put(top_prev);
			top_prev = NULL;
			return;
		}
		top = top_now();	/* rolling: the last look's share names who took it */
		cpu_busy_ms += tick_ms();
		if (cpu_busy_ms < mins * 60000) {
			json_object_put(top);
			return;
		}
		lv = LV_HOT;
		say_it = announce(&cpu, lv, true, now);
	} else if (busy) {
		cpu_busy_ms += tick_ms();
		if (!cpu.owed)
			return;
		/* held back by the pause: the names are kept fresh until it is said */
		top = top_now();
		lv = LV_HOT;
		say_it = due(&cpu, true, now);
	} else {
		if (cpu_pct_now >= pct - 10)
			return;
		lv = LV_OK;
		say_it = announce(&cpu, lv, false, now);
		cpu_busy_ms = 0;
		json_object_put(top_prev);
		top_prev = NULL;
	}
	if (say_it) {
		if (cpu_busy_ms / 60000 > mins)
			mins = (long)(cpu_busy_ms / 60000);
		if (load1 >= 0) {
			snprintf(la, sizeof(la), "%.1f", load1);
			snprintf(la_en, sizeof(la_en), " (load average %s)", la);
			if (strchr(la, '.'))
				*strchr(la, '.') = ',';
			snprintf(la_ru, sizeof(la_ru), " (средняя нагрузка %s)", la);
		}
		for (i = 0; top && i < (int)json_object_array_length(top); i++)
			snprintf(names + strlen(names), sizeof(names) - strlen(names), "%s%s", i ? ", " : "",
				 json_object_get_string(json_object_array_get_idx(top, i)));
		snprintf(ru, sizeof(ru), lv == LV_OK ? "Нагрузка на процессор роутера спала: %d %%." :
			 "Зафиксирована длительная нагрузка на процессор: %d %%%s уже %ld мин%s%s.", cpu_pct_now, la_ru, mins,
			 *names ? ": " : "", names);
		snprintf(en, sizeof(en), lv == LV_OK ? "The router's processor is no longer busy: %d %%." :
			 "The router's processor has been %d %% busy%s for %ld min%s%s.", cpu_pct_now, la_en, mins,
			 *names ? ": " : "", names);
		{
			/* a long run queue (load above 2x the cores) rings with a low share: the load is said too (r68 audit) */
			json_object *more = json_object_new_object();

			if (load1 >= 0)
				json_object_object_add(more, "load1", json_object_new_double(load1));
			say("cpu", lv == LV_HOT ? "busy" : "ok", cpu_pct_now, pct, NULL, NULL, top, more, ru, en);
		}
	}
	json_object_put(top);
}

static long long st_num(json_object *st, const char *k)
{
	return json_object_get_int64(json_object_object_get(st, k));
}

static void st_set(json_object *st, const char *k, long long v)
{
	json_object_object_add(st, k, json_object_new_int64(v));
}

static json_object *modem_state(const char *id)
{
	json_object *st = modems ? json_object_object_get(modems, id) : NULL;

	if (!modems)
		modems = json_object_new_object();
	if (!st) {
		st = json_object_new_object();
		json_object_object_add(modems, id, st);
	}
	return st;
}

static long long read_ms(void)
{
	return env_ms("MEDVEMODEM_HEAT_READ_MS", HEALTH_READ_MS);
}

void health_modem_heat(const char *id, const char *name, double c)
{
	long warm = num("modem_warm", 75, 30, 150), hot = num("modem_hot", 85, 30, 160);
	long long now = now_mono_ms();
	struct watch w = { 0 };
	json_object *st;
	char ru[320], en[320];
	int lv;

	if (!id || !on("modem_heat") || c < -60 || c > 200)
		return;
	st = modem_state(id);
	w.level = (int)st_num(st, "level");
	w.pending = (int)st_num(st, "pending");
	w.seen = (int)st_num(st, "seen");
	w.open = (int)st_num(st, "open");
	w.owed = st_num(st, "owed") != 0;
	w.up_ms[LV_WARM] = st_num(st, "warm_ms");
	w.up_ms[LV_HOT] = st_num(st, "hot_ms");
	if (hot < warm)
		hot = warm;
	if (!name || !*name)	/* a modem without a name is named by its id, in the bot as in the SMS (r68 audit) */
		name = id;
	lv = temp_level((int)c, w.level, warm, hot);
	if (settle(&w, lv, (int)c >= (lv == LV_HOT ? hot : warm), now)) {
		snprintf(ru, sizeof(ru), lv == LV_OK ? "Модем %s остыл: %d °C." : "Модем %s нагрелся до %d °C (порог %ld °C).",
			 name, (int)c, lv == LV_HOT ? hot : warm);
		snprintf(en, sizeof(en), lv == LV_OK ? "The modem %s cooled down: %d °C." : "The modem %s is at %d °C (the threshold %ld °C).",
			 name, (int)c, lv == LV_HOT ? hot : warm);
		say("modem-heat", lv == LV_HOT ? "hot" : lv == LV_WARM ? "warm" : "ok", (long)c, lv == LV_HOT ? hot : warm, id, name,
		    NULL, NULL, ru, en);
	}
	st_set(st, "level", w.level);
	st_set(st, "pending", w.pending);
	st_set(st, "seen", w.seen);
	st_set(st, "open", w.open);
	st_set(st, "owed", w.owed);
	st_set(st, "warm_ms", w.up_ms[LV_WARM]);
	st_set(st, "hot_ms", w.up_ms[LV_HOT]);
	json_object_object_add(st, "c", json_object_new_int((int)c));
	st_set(st, "read_ms", now);
	/* a level waiting for its second sample is read again within a minute, not in five */
	st_set(st, "next_ms", now + (w.seen ? read_ms() / 5 : read_ms()));
	st_set(st, "miss", 0);
	json_object_object_del(st, "gone_ms");
}

void health_modem_no_heat(const char *id)
{
	json_object *st = modem_state(id);
	long long miss = st_num(st, "miss") + 1;

	st_set(st, "miss", miss);
	if (miss >= 3)		/* no such sensor, or a silent port: asked seldom */
		st_set(st, "next_ms", now_mono_ms() + HEALTH_NONE_MS);
}

/* The read was cut short for a job that matters more: soon again, not in five minutes. A job of
 * every minute (the SMS pass) that met it once meets it at every read (the owner's stand, 2026-12-27: 263 in the log, five
 * minutes apart; the log names neither the modem nor the other job). */
void health_modem_cut(const char *id)
{
	st_set(modem_state(id), "next_ms", now_mono_ms() + read_ms() / 20);
}

/* the modems no page has read for a while: their heat alone, one job each (core_at.c) */
static void modems_read(long long now)
{
	if (!on("modem_heat") || !registry.devices)
		return;
	json_object_object_foreach(registry.devices, id, rec) {
		json_object *st;

		if (!json_object_get_boolean(json_object_object_get(rec, "present")) || frozen(id))
			continue;
		st = modem_state(id);
		if (!json_object_object_get(st, "next_ms"))	/* new: its bring-up goes first */
			st_set(st, "next_ms", now + read_ms() / 5);
		if (now < st_num(st, "next_ms"))
			continue;
		if (at_heat_read(rec))		/* started, or nothing to read; busy now: at the next look */
			st_set(st, "next_ms", now + read_ms());
	}
}

void health_oom(const char *who)
{
	char ru[160], en[160];

	if (!on("memory") || !strcmp(sms_mode(), "off"))
		return;
	snprintf(ru, sizeof(ru), "На роутере не хватило памяти: ядро остановило %s.", who && *who ? who : "процесс");
	snprintf(en, sizeof(en), "The router ran out of memory: the kernel stopped %s.", who && *who ? who : "a process");
	alert_health("oom", ru, en);
}

/* a modem taken out leaves the status at once (r68 audit: a hot one stayed «hot» until a restart), but what was said of
 * it is kept for the 30 minutes: a hot modem that drops off USB and comes back is the same alarm, not a new SMS every
 * time (r69: six an hour, the whole max_per_hour) */
static void modems_retain(long long now)
{
	json_object *gone = json_object_new_array();
	size_t i;

	if (modems && !on("modem_heat")) {
		json_object_put(modems);
		modems = NULL;
	}
	if (modems) {
		json_object_object_foreach(modems, id, st) {
			json_object *rec = mm_registry_find(&registry, id);

			if (rec && json_object_get_boolean(json_object_object_get(rec, "present"))) {
				json_object_object_del(st, "gone_ms");
				continue;
			}
			if (!json_object_object_get(st, "gone_ms")) {
				st_set(st, "gone_ms", now);
				st_set(st, "seen", 0);
				st_set(st, "miss", 0);
				json_object_object_del(st, "c");
				json_object_object_del(st, "next_ms");
			} else if (now - st_num(st, "gone_ms") >= again_ms())
				json_object_array_add(gone, json_object_new_string(id));
		}
		for (i = 0; i < json_object_array_length(gone); i++)
			json_object_object_del(modems, json_object_get_string(json_object_array_get_idx(gone, i)));
	}
	json_object_put(gone);
}

static void tick(struct uloop_timeout *t)
{
	long long now = now_mono_ms();

	modems_retain(now);
	look_router(now);
	look_memory(now);
	look_cpu(now);
	modems_read(now);
	uloop_timeout_set(t, (int)tick_ms());
}

void health_start(void)
{
	timer.cb = tick;
	uloop_timeout_set(&timer, (int)(uplink_override_ms ? uplink_override_ms : 15000));
}

void health_stop(void)
{
	uloop_timeout_cancel(&timer);
	json_object_put(modems);
	json_object_put(top_prev);
	modems = top_prev = NULL;
}

/* status.health: what was last read and the levels said (numbers only) */
json_object *health_status(void)
{
	json_object *o = json_object_new_object(), *m = json_object_new_object();
	static const char *const lv[] = { "ok", "warm", "hot" };

	if (router_c != INT_MIN) {
		json_object_object_add(o, "router_c", json_object_new_int(router_c));
		json_object_object_add(o, "router", json_object_new_string(lv[router.level]));
	}
	if (mem_pct_now >= 0) {
		json_object_object_add(o, "mem_avail_mb", json_object_new_int64(mem_avail_mb));
		json_object_object_add(o, "mem_avail_pct", json_object_new_int(mem_pct_now));
		json_object_object_add(o, "memory", json_object_new_string(mem.level ? "low" : "ok"));
	}
	if (cpu_pct_now >= 0) {
		json_object_object_add(o, "cpu_pct", json_object_new_int(cpu_pct_now));
		json_object_object_add(o, "cpu", json_object_new_string(cpu.level ? "busy" : "ok"));
	}
	if (load1 >= 0)
		json_object_object_add(o, "load1", json_object_new_double(load1));
	if (modems) {
		json_object_object_foreach(modems, id, st) {
			json_object *e;
			int l = json_object_get_int(json_object_object_get(st, "level"));

			if (!json_object_object_get(st, "c"))	/* taken out, or not read yet */
				continue;
			e = json_object_new_object();
			json_object_object_add(e, "c", json_object_get(json_object_object_get(st, "c")));
			json_object_object_add(e, "level", json_object_new_string(lv[l < 0 || l > 2 ? 0 : l]));
			if (json_object_object_get(st, "read_ms"))
				json_object_object_add(e, "age_s", json_object_new_int64((now_mono_ms() - json_object_get_int64(json_object_object_get(st, "read_ms"))) / 1000));
			json_object_object_add(m, id, e);
		}
	}
	json_object_object_add(o, "modems", m);
	return o;
}
