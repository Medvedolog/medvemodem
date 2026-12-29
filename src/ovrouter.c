/* SPDX-License-Identifier: GPL-3.0-only */
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <time.h>

#include "overview.h"
#include "usbtree.h"

#define OV_PROCS 1024
#define OV_SAMPLE_MS 700

/* the router's root, another directory in the tests */
static const char *at_root(const char *path, char *buf, size_t size)
{
	const char *r = getenv("MEDVEMODEM_OVERVIEW_ROOT");

	snprintf(buf, size, "%s%s", r ? r : "", path);
	return buf;
}

static bool slurp(const char *path, char *buf, size_t size)
{
	char p[512];
	FILE *f = fopen(at_root(path, p, sizeof(p)), "r");
	size_t n;

	if (!f)
		return false;
	n = fread(buf, 1, size - 1, f);
	buf[n] = '\0';
	fclose(f);
	return n > 0;
}

static void add_line(json_object *o, const char *key, const char *path)
{
	char v[256];

	if (!slurp(path, v, sizeof(v)))
		return;
	v[strcspn(v, "\r\n")] = '\0';
	if (*v)
		json_object_object_add(o, key, json_object_new_string(v));
}

static void add_cpu(json_object *o)
{
	static char buf[65536];
	static const char *const names[] = { "model name", "cpu model", "Hardware" };
	int cores = 0;

	if (!slurp("/proc/cpuinfo", buf, sizeof(buf)))
		return;
	for (char *l = strtok(buf, "\n"); l; l = strtok(NULL, "\n")) {
		char *v = strchr(l, ':');

		if (!strncmp(l, "processor", 9))
			cores++;
		for (size_t i = 0; v && i < 3; i++)
			if (!strncmp(l, names[i], strlen(names[i])) && !json_object_object_get(o, "cpu"))
				json_object_object_add(o, "cpu", json_object_new_string(v + 1 + strspn(v + 1, " \t")));
	}
	if (cores)
		json_object_object_add(o, "cores", json_object_new_int(cores));
}

static long meminfo(const char *buf, const char *key)
{
	const char *p = strstr(buf, key);

	return p ? atol(p + strlen(key)) / 1024 : -1;
}

static void add_space(json_object *o, const char *key, const char *path, const char *other)
{
	char p[512];
	struct statvfs v;
	json_object *s;

	if (statvfs(at_root(path, p, sizeof(p)), &v) && (!other || statvfs(at_root(other, p, sizeof(p)), &v)))
		return;
	if (!v.f_blocks)
		return;
	s = json_object_new_object();
	json_object_object_add(s, "total_mb", json_object_new_int64((long long)v.f_blocks * v.f_frsize / 1048576));
	json_object_object_add(s, "free_mb", json_object_new_int64((long long)v.f_bavail * v.f_frsize / 1048576));
	json_object_object_add(o, key, s);
}

struct ov_proc { int pid; unsigned long long ticks; char comm[32]; };

/* every process with its CPU ticks, and all of the router's in *total; the name alone, never the arguments */
static int procs(struct ov_proc *t, unsigned long long *total)
{
	char p[512], buf[1024];
	DIR *d = opendir(at_root("/proc", p, sizeof(p)));
	struct dirent *de;
	int n = 0;

	*total = 0;
	if (slurp("/proc/stat", buf, sizeof(buf)) && !strncmp(buf, "cpu ", 4)) {
		char *q = buf + 4;

		for (int i = 0; i < 8; i++)
			*total += strtoull(q, &q, 10);
	}
	while (d && (de = readdir(d)) && n < OV_PROCS) {
		char *a, *b;
		unsigned long long u = 0, s = 0;

		if (!isdigit((unsigned char)de->d_name[0]))
			continue;
		snprintf(p, sizeof(p), "/proc/%.20s/stat", de->d_name);
		if (!slurp(p, buf, sizeof(buf)) || !(a = strchr(buf, '(')) || !(b = strrchr(buf, ')')))
			continue;
		if (sscanf(b + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &u, &s) != 2)
			continue;
		t[n].pid = atoi(de->d_name);
		t[n].ticks = u + s;
		*b = '\0';
		snprintf(t[n++].comm, sizeof(t[0].comm), "%.31s", a + 1);
	}
	if (d)
		closedir(d);
	return n;
}

static void add_busiest(json_object *o)
{
	struct ov_proc *a = calloc(OV_PROCS, sizeof(*a)), *b = calloc(OV_PROCS, sizeof(*b));
	struct timespec ts = { 0, OV_SAMPLE_MS * 1000000L };
	unsigned long long t0, t1, most = 0;
	int n, m, top = -1;

	if (a && b) {
		n = procs(a, &t0);
		nanosleep(&ts, NULL);
		m = procs(b, &t1);
		for (int i = 0, j = 0; i < m; i++) {
			for (j = 0; j < n && a[j].pid != b[i].pid; j++)
				;
			if (j < n && b[i].ticks > a[j].ticks && b[i].ticks - a[j].ticks > most) {
				most = b[i].ticks - a[j].ticks;
				top = i;
			}
		}
		if (top >= 0 && t1 > t0) {
			json_object *p = json_object_new_object();

			json_object_object_add(p, "name", json_object_new_string(b[top].comm));
			json_object_object_add(p, "cpu_pct", json_object_new_int((int)(100 * most / (t1 - t0))));
			json_object_object_add(o, "busiest", p);
		}
	}
	free(a);
	free(b);
}

/* the memory of MedveModem's own services and of those it drives, by a closed list: a command line is only matched,
 * never written down */
static void add_ours(json_object *o)
{
	static const char *const name[] = { "medvemodem", "bot", "modemmanager", "qmodem" };
	long long rss[4] = { 0 };
	int count[4] = { 0 };
	char p[512], buf[4096], comm[32];
	DIR *d = opendir(at_root("/proc", p, sizeof(p)));
	struct dirent *de;
	json_object *all = json_object_new_array();

	while (d && (de = readdir(d))) {
		const char *v;
		size_t n = 0;
		FILE *f;
		int w;

		if (!isdigit((unsigned char)de->d_name[0]))
			continue;
		snprintf(p, sizeof(p), "/proc/%.20s/comm", de->d_name);
		if (!slurp(p, comm, sizeof(comm)))
			continue;
		comm[strcspn(comm, "\n")] = '\0';
		snprintf(p, sizeof(p), "/proc/%.20s/cmdline", de->d_name);
		if ((f = fopen(at_root(p, buf, sizeof(buf)), "r"))) {
			n = fread(buf, 1, sizeof(buf) - 1, f);
			fclose(f);
		} else
			n = 0;
		buf[n] = '\0';
		for (size_t i = 0; i + 1 < n; i++)
			if (!buf[i])
				buf[i] = ' ';
		w = !strcmp(comm, "medvemodemd") ? 0 : strstr(buf, "/medvemodem-bot/main.uc") ? 1 : !strcmp(comm, "ModemManager") ? 2 :
			!strncmp(comm, "qmodem", 6) || strstr(buf, "/usr/share/qmodem/") || strstr(buf, "/usr/libexec/qmodem") ? 3 : -1;
		snprintf(p, sizeof(p), "/proc/%.20s/status", de->d_name);
		if (w < 0 || !slurp(p, buf, sizeof(buf)) || !(v = strstr(buf, "VmRSS:")))
			continue;
		rss[w] += atoll(v + 6);
		count[w]++;
	}
	if (d)
		closedir(d);
	for (int i = 0; i < 4; i++) {
		json_object *e;

		if (!count[i])
			continue;
		e = json_object_new_object();
		json_object_object_add(e, "name", json_object_new_string(name[i]));
		json_object_object_add(e, "rss_kb", json_object_new_int64(rss[i]));
		json_object_object_add(e, "processes", json_object_new_int(count[i]));
		json_object_array_add(all, e);
	}
	json_object_object_add(o, "services", all);
}

/* the USB devices without their names' owners: speed, the current they declare, an overcurrent the hub saw */
static json_object *usb_list(void)
{
	static const char *const keep[] = { "path", "kind", "vidpid", "speed_mbps", "max_power_ma", "runtime" };
	json_object *tree = mm_usbtree_scan(), *out = json_object_new_array();

	json_object_object_foreach(tree, name, n) {
		json_object *e, *ports = json_object_object_get(n, "ports");
		int over = 0;

		(void)name;
		for (size_t i = 0; ports && i < json_object_array_length(ports); i++)
			over += json_object_get_int(json_object_object_get(json_object_array_get_idx(ports, i), "over_current"));
		if (!over && json_object_object_get(n, "kind") && !strcmp(json_object_get_string(json_object_object_get(n, "kind")), "controller"))
			continue;
		e = json_object_new_object();
		for (size_t i = 0; i < sizeof(keep) / sizeof(keep[0]); i++)
			if (json_object_object_get(n, keep[i]))
				json_object_object_add(e, keep[i], json_object_get(json_object_object_get(n, keep[i])));
		if (over)
			json_object_object_add(e, "over_current", json_object_new_int(over));
		json_object_array_add(out, e);
	}
	json_object_put(tree);
	return out;
}

json_object *mm_overview_router(void)
{
	json_object *o = json_object_new_object(), *m;
	char buf[8192];
	double l[3];

	add_line(o, "model", "/tmp/sysinfo/model");
	add_line(o, "board", "/tmp/sysinfo/board_name");
	add_cpu(o);
	if (slurp("/proc/uptime", buf, sizeof(buf)))
		json_object_object_add(o, "uptime_s", json_object_new_int64(atoll(buf)));
	if (slurp("/proc/loadavg", buf, sizeof(buf)) && sscanf(buf, "%lf %lf %lf", &l[0], &l[1], &l[2]) == 3) {
		m = json_object_new_array();
		for (int i = 0; i < 3; i++) {
			char t[24];

			snprintf(t, sizeof(t), "%.2f", l[i]);
			json_object_array_add(m, json_object_new_double_s(l[i], t));
		}
		json_object_object_add(o, "load", m);
	}
	if (slurp("/proc/meminfo", buf, sizeof(buf)) && meminfo(buf, "MemTotal:") > 0) {
		m = json_object_new_object();
		json_object_object_add(m, "total_mb", json_object_new_int64(meminfo(buf, "MemTotal:")));
		if (meminfo(buf, "MemAvailable:") >= 0)
			json_object_object_add(m, "available_mb", json_object_new_int64(meminfo(buf, "MemAvailable:")));
		json_object_object_add(o, "memory", m);
	}
	add_space(o, "storage", "/overlay", "/");
	add_space(o, "tmp", "/tmp", NULL);
	add_busiest(o);
	add_ours(o);
	json_object_object_add(o, "usb", usb_list());
	return o;
}
