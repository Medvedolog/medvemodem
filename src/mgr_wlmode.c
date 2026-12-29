// SPDX-License-Identifier: GPL-3.0-only
/*
 * mgr_wlmode.c: the whitelist mode (TECHNICAL-SPEC §44; the owner, 2026-11-03: «в случае наступления БС режима
 * переключать заданную админом прокси как основную … и включать безусловную маршрутизацию всех клиентов роутера»).
 * Owns: whether the mode is on, the admin's manual word, the times the carrier has been limited or whole, the last
 * answer of the helper (RAM). The hands are /usr/libexec/medvemodem/wlmode (podkop-exp or forkop 2); its ledger on
 * flash is what makes a crash or a reboot in the mode give back the manager's settings.
 *
 * On: the carrier limited (an operator's whitelist) for hold_s, or the admin's «on». Off: the carrier whole for
 * clear_s, unless the admin turned it on by hand, or the admin's «off» (which holds until the carrier is whole). While on, the pinned server is checked every
 * 5 min and moved to the next of the pool that answers. One helper at a time.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <libubox/uloop.h>
#include <libubox/ulog.h>

#include "daemon.h"

#ifndef WL_CHECK_MS
#define WL_CHECK_MS (5 * 60 * 1000)
#endif
#ifndef WL_WAIT_MS
#define WL_WAIT_MS 60000	/* the LAN waits for a server that answers: asked more often */
#endif
#ifndef WL_REAPPLY_MS
#define WL_REAPPLY_MS (10 * 60 * 1000)
#endif
#define WL_RETRY_MS 60000
#define WL_HELPER_MS 180000	/* 16 servers asked twice at 3 s each, then the reload */

static struct uloop_process proc;
static struct uloop_timeout kill_timer;
static bool running, on, manual, known, held_off, held_read, limited_now;	/* held_off: the admin's «off» lasts until the carrier is whole */
static char doing[8], out_path[PATH_MAX], off_why[48];
static long long lim_since, ok_since, next_check, next_try, since;
static json_object *last;	/* the helper's last answer */
static char applied[1024], run_fp[1024];	/* run_fp: the settings an «on» was started with */
static int reapply_fails;	/* «on» with the same changed settings failed so often: the checks go on meanwhile */
static char reapply_fp[1024];
static long long reapply_after;	/* the same settings tried again after their three failures, now and then (the r53 audit:
				 * a cause outside fixed, the same save never applied) */
	/* the settings the mode was last turned on with (state/wlmode.applied) */

static json_object *conf(void)
{
	return json_object_object_get(medvemodem_uci(), "wlmode");
}

static const char *opt(const char *k, const char *def)
{
	const char *v = jstr(conf(), k);

	return v && *v ? v : def;
}

static bool enabled(void)
{
	return !strcmp(opt("enabled", "0"), "1") && strcmp(opt("manager", ""), "") && strcmp(opt("section", ""), "");
}

/*
 * The admin's «on» kept on flash (state/wlmode.manual), only when it is said: a restart of the engine in the mode
 * read it back as the mode's own, and 180 s of a whole carrier turned it off although auto was off (field report,
 * 2026-12-06: «wlmode: off» six minutes after the engine started, nobody had asked).
 */
static void flag_keep(const char *name, bool v)
{
	char path[PATH_MAX];
	FILE *f;

	if (!state_dir || snprintf(path, sizeof(path), "%s/%s", state_dir, name) >= (int)sizeof(path))
		return;
	if (!v) {
		unlink(path);
		return;
	}
	if ((f = fopen(path, "w"))) {
		fputs("on\n", f);
		fclose(f);
	}
}

static bool flag_kept(const char *name)
{
	char path[PATH_MAX];

	return state_dir && snprintf(path, sizeof(path), "%s/%s", state_dir, name) < (int)sizeof(path) &&
	       !access(path, F_OK);
}

/*
 * What the mode was turned on with: the manager, the section, the LAN and the router, the choice of servers. A save in
 * the settings while the mode is on is applied by the engine itself (a tester, 2026-12-12: the LAN asked whole was not
 * routed until «off» and «on» by hand, even after a reboot); kept on flash, so a save before a reboot is seen after it.
 */
#define WL_SERVERS_MAX 16	/* the helper's arguments after its six fixed ones */

/* a field of the print: its length, then its bytes (FNV-1a), so «a|b» and «a», «b» differ and no length cuts it */
static void fp_add(uint64_t *h, const char *v)
{
	size_t len = v ? strlen(v) : 0;
	char head[24];

	snprintf(head, sizeof(head), "%zu:", len);
	for (const char *p = head; *p; p++)
		*h = (*h ^ (unsigned char)*p) * 1099511628211ULL;
	for (size_t i = 0; i < len; i++)
		*h = (*h ^ (unsigned char)v[i]) * 1099511628211ULL;
}

/* the servers the helper is given: the list's first WL_SERVERS_MAX, its first only in «one» mode */
static size_t servers_used(json_object *list, const char **out, size_t max)
{
	size_t n = 0;

	if (json_object_is_type(list, json_type_array)) {
		for (size_t i = 0; i < json_object_array_length(list) && n < max; i++) {
			out[n++] = json_object_get_string(json_object_array_get_idx(list, i));
			if (!strcmp(opt("mode", "pool"), "one"))
				break;
		}
	} else if (json_object_is_type(list, json_type_string) && max) {
		out[n++] = json_object_get_string(list);
	}
	return n;
}

static void settings_print(char *buf, size_t size)
{
	const char *srv[WL_SERVERS_MAX];
	size_t n = servers_used(json_object_object_get(conf(), "server"), srv, WL_SERVERS_MAX);
	uint64_t h = 14695981039346656037ULL;

	/* direct and unguarded decide the LAN's routing too (the r52 audit: a direct section chosen later was not applied);
	 * a hash of what the helper is given, not a text a long list cut at 1023 bytes (the r54 audits) */
	fp_add(&h, opt("manager", ""));
	fp_add(&h, opt("section", ""));
	fp_add(&h, opt("lan", "0"));
	fp_add(&h, opt("router", "0"));
	fp_add(&h, opt("mode", "pool"));
	fp_add(&h, opt("direct", ""));
	fp_add(&h, opt("unguarded", "0"));
	fp_add(&h, opt("pattern", ""));
	for (size_t i = 0; i < n; i++)
		fp_add(&h, srv[i]);
	snprintf(buf, size, "v2:%zu:%016llx", n, (unsigned long long)h);
}

static void applied_keep(const char *v)
{
	char path[PATH_MAX];
	FILE *f;

	snprintf(applied, sizeof(applied), "%s", v);
	if (!state_dir || snprintf(path, sizeof(path), "%s/wlmode.applied", state_dir) >= (int)sizeof(path))
		return;
	if (!*v) {
		unlink(path);
		return;
	}
	if ((f = fopen(path, "w"))) {
		fputs(v, f);
		fclose(f);
	}
}

static void applied_load(void)
{
	char path[PATH_MAX], buf[sizeof(applied)];
	FILE *f;
	size_t n = 0;

	applied[0] = 0;
	if (state_dir && snprintf(path, sizeof(path), "%s/wlmode.applied", state_dir) < (int)sizeof(path) &&
	    (f = fopen(path, "r"))) {
		n = fread(buf, 1, sizeof(buf) - 1, f);
		fclose(f);
	}
	buf[n] = 0;
	if (n)
		snprintf(applied, sizeof(applied), "%s", buf);
	else	/* the mode on from a release before this one: taken as it is, applied again only on the next save */
		settings_print(applied, sizeof(applied));
}

static void manual_keep(bool v) { flag_keep("wlmode.manual", v); }
static bool manual_kept(void) { return flag_kept("wlmode.manual"); }

/*
 * The admin's «off» lasts until the carrier is whole again (state/wlmode.held, a tester, 2026-12-06): kept on flash, so
 * an engine restart while the whitelist still holds does not turn the mode back on by itself; «auto» gives it back to
 * the automation at once.
 */
static void held_set(bool v)
{
	if (held_off != v || flag_kept("wlmode.held") != v)
		flag_keep("wlmode.held", v);
	held_off = v;
}

static void held_load(void)
{
	if (!held_read) {
		held_off = flag_kept("wlmode.held");
		held_read = true;
	}
}

static void notify(const char *what)
{
	json_object *o = json_object_new_object();

	json_object_object_add(o, "event", json_object_new_string(what));
	json_object_object_add(o, "on", json_object_new_boolean(on));
	if (last && jstr(last, "server"))
		json_object_object_add(o, "server", json_object_new_string(jstr(last, "server")));
	if (last && jstr(last, "label") && *jstr(last, "label"))
		json_object_object_add(o, "label", json_object_new_string(jstr(last, "label")));
	broadcast("medvemodem.wlmode", o);
	json_object_put(o);
}

/* the LAN and the router out of the tunnel until a server answers (the helper's «no_server», its ledger's «wait») */
static bool waits(json_object *r)
{
	const char *w = r ? jstr(r, "whole") : NULL, *l = r ? jstr(r, "wait") : NULL;

	return (w && !strcmp(w, "no_server")) || (l && *l);
}

static void exited(struct uloop_process *p, int ret)
{
	json_object *r = json_object_from_file(out_path);
	bool ok = WIFEXITED(ret) && WEXITSTATUS(ret) == 0;
	long long now = now_mono_ms();

	(void)p;
	running = false;
	uloop_timeout_cancel(&kill_timer);
	unlink(out_path);
	if (!strcmp(doing, "status")) {
		known = true;
		on = r && jstr(r, "manager");
		if (on) {
			since = json_object_get_int64(json_object_object_get(r, "since"));
			manual = manual_kept();
			applied_load();
			/* what the first check is compared with, and what the pages say until it: the helper's own ledger */
			if (!last) {
				const char *leak = jstr(r, "leak");

				last = json_object_new_object();
				for (size_t i = 0; i < 4; i++) {
					static const char *const keep[] = { "server", "label", "wait", "leak" };

					if (jstr(r, keep[i]))
						json_object_object_add(last, keep[i], json_object_get(json_object_object_get(r, keep[i])));
				}
				if (waits(r) || (leak && *leak))
					json_object_object_add(last, "whole", json_object_new_string(waits(r) ? "no_server" : "leak"));
			}
			next_check = now + (waits(r) ? WL_WAIT_MS : WL_CHECK_MS);
			ULOG_INFO("wlmode: the mode was on before this engine (%s): %s\n", jstr(r, "server"),
				  manual ? "turned on by the admin, kept until the admin turns it off" :
				  "kept until the whitelist ends");
		} else if (manual_kept()) {
			manual_keep(false);	/* the mode is off: an admin's «on» kept from before has nothing to hold */
		}
	} else if (!strcmp(doing, "on")) {
		if (ok && r) {
			bool was = on;

			on = true;
			if (!was)
				since = (long long)time(NULL);
			/* what was applied is what the helper was started with: a save during its run is applied next (the r52 audit) */
			applied_keep(run_fp);
			reapply_fails = 0;
			next_check = now + (waits(r) ? WL_WAIT_MS : WL_CHECK_MS);
			ULOG_WARN("wlmode: on, server %s%s\n", jstr(r, "server") ? jstr(r, "server") : "?", manual ? " (by the admin)" : "");
			/* the LAN asked whole and refused: the direct section does not guard it (docs/WL-ROUTING-AND-SERVER-CHECKS-TZ.md §3.0) */
			if (waits(r))
				ULOG_WARN("wlmode: no server answers: the LAN and the router stay out of the tunnel until one does\n");
			else if (jstr(r, "whole") && *jstr(r, "whole"))
				ULOG_WARN("wlmode: the LAN and the router not routed whole: the direct section %s\n", jstr(r, "whole"));
			if (!was) {
				const char *srv = jstr(r, "label") && *jstr(r, "label") ? jstr(r, "label") : jstr(r, "server");
				chanhist_wlmode(true, manual ? "manual" : "auto_limited",
						manual ? "operator" : "carrier limited (whitelist)", srv);
				notify("on");
			}
		} else {
			ULOG_WARN("wlmode: could not turn on: %s\n", r && jstr(r, "error") ? jstr(r, "error") : "the helper failed");
			next_try = now + WL_RETRY_MS;
			if (on)
				if (++reapply_fails >= 3)
					reapply_after = now + WL_REAPPLY_MS;
			/* the admin's «on» failed: not kept, or it would block the automation with the mode off (audit r39) */
			if (!on && manual) {
				manual = false;
				manual_keep(false);
			}
		}
	} else if (!strcmp(doing, "off")) {
		if (ok) {
			on = false;
			since = 0;
			applied_keep("");
			ULOG_WARN("wlmode: off (%s), the manager's settings given back\n", off_why[0] ? off_why : "?");
			{
				const char *code = strstr(off_why, "operator") ? "manual" :
						   strstr(off_why, "settings") ? "disabled" : "carrier_ok";
				const char *srv = last && jstr(last, "label") && *jstr(last, "label") ? jstr(last, "label") :
						  (last ? jstr(last, "server") : NULL);
				chanhist_wlmode(false, code, off_why[0] ? off_why : "carrier whole", srv);
			}
			notify("off");
		} else {
			ULOG_WARN("wlmode: could not turn off: %s\n", r && jstr(r, "error") ? jstr(r, "error") : "the helper failed");
			next_try = now + WL_RETRY_MS;
		}
	} else if (!strcmp(doing, "check")) {
		/* a dead tunnel is asked every minute too: after three such checks the helper takes the LAN out of it */
		next_check = now + (waits(r) || !ok ? WL_WAIT_MS : WL_CHECK_MS);
		if (last && waits(r) && !waits(last)) {
			ULOG_WARN("wlmode: no server answers any more: the LAN and the router taken out of the tunnel until one does\n");
			notify("no_server");
		}
		if (ok && waits(last) && !waits(r)) {
			ULOG_WARN("wlmode: %s answers: the LAN and the router no longer wait for a server\n",
				  r && jstr(r, "server") ? jstr(r, "server") : "a server");
			notify("server");
		}
		/* a site of the probe list left through the tunnel: the helper took the LAN and the router out of it (FR-1.0d) */
		if (r && json_object_get_boolean(json_object_object_get(r, "dropped"))) {
			ULOG_WARN("wlmode: %s went through the tunnel: the LAN and the router taken out of it until the mode turns off\n",
				  jstr(r, "leak") ? jstr(r, "leak") : "a site of the probe list");
			notify("leak");
		}
		if (r && json_object_get_boolean(json_object_object_get(r, "moved"))) {
			ULOG_WARN("wlmode: the pinned server stopped answering: moved to %s\n", jstr(r, "server"));
			notify("server");
		}
	}
	/* the last word kept, the error with it; a status read keeps the one before */
	if (r && strcmp(doing, "status")) {
		json_object_put(last);
		last = json_object_get(r);
	}
	json_object_put(r);
	doing[0] = 0;
}

static void kill_fired(struct uloop_timeout *t)
{
	(void)t;
	if (running && proc.pid > 0)
		kill(-proc.pid, SIGKILL);
}

/* the helper with its words; argv ends with NULL */
static bool run(const char *what, const char *const *args)
{
	const char *prog = getenv("MEDVEMODEM_WLMODE");
	char path[PATH_MAX];
	pid_t pid;

	if (running)
		return false;
	if (prog && *prog)
		snprintf(path, sizeof(path), "%s", prog);
	else
		helper_path("wlmode", path, sizeof(path));
	mkdir(run_dir, 0755);
	snprintf(out_path, sizeof(out_path), "%s/wlmode.out", run_dir);
	pid = fork();
	if (pid == 0) {
		int fd = open("/dev/null", O_RDWR), out = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);

		setpgid(0, 0);
		if (fd >= 0) {
			dup2(fd, 0);
			dup2(fd, 2);
		}
		if (out >= 0)
			dup2(out, 1);
		for (fd = 3; fd < 1024; fd++)
			close(fd);
		execv(path, (char *const *)args);
		_exit(127);
	}
	if (pid < 0)
		return false;
	snprintf(doing, sizeof(doing), "%s", what);
	running = true;
	proc.pid = pid;
	proc.cb = exited;
	uloop_process_add(&proc);
	kill_timer.cb = kill_fired;
	uloop_timeout_set(&kill_timer, WL_HELPER_MS);
	return true;
}

/* 1 the helper started, 0 nothing chosen to turn on with, -1 not started (another run, no fork) */
static int turn_on(void)
{
	const char *args[24];
	json_object *list = json_object_object_get(conf(), "server");
	size_t n = 0;

	args[n++] = "wlmode";
	args[n++] = "on";
	args[n++] = opt("manager", "");
	args[n++] = opt("section", "");
	args[n++] = !strcmp(opt("lan", "0"), "1") ? "1" : "0";
	args[n++] = !strcmp(opt("router", "0"), "1") ? "1" : "0";
	n += servers_used(list, args + n, WL_SERVERS_MAX);
	/* podkop-exp's rule with fallback rows needs none: its fallbacks choose, the mode changes the routing only (the
	 * helper says «no server given» for a rule without them) */
	if (n == 6 && strcmp(opt("manager", ""), "podkop")) {
		ULOG_WARN("wlmode: no server chosen: the mode cannot turn on\n");
		next_try = now_mono_ms() + WL_CHECK_MS;
		return 0;
	}
	args[n] = NULL;
	settings_print(run_fp, sizeof(run_fp));
	return run("on", args) ? 1 : -1;
}

/* why: said in the log with the result (the field report asked who turned it off) */
static void turn_off(const char *why)
{
	static const char *const args[] = { "wlmode", "off", NULL };

	snprintf(off_why, sizeof(off_why), "%s", why);
	run("off", args);
}

void wlmode_tick(const char *level)
{
	long long now = now_mono_ms();
	bool limited = level && !strcmp(level, "limited"), whole = level && !strcmp(level, "ok");

	/* the admin's «off» read before anything, so the view says it from the engine's first second (audit r39) */
	held_load();
	if (running)
		return;
	if (!known) {
		static const char *const args[] = { "wlmode", "status", NULL };

		run("status", args);
		return;
	}
	limited_now = limited;
	lim_since = limited ? (lim_since ? lim_since : now) : 0;
	ok_since = whole ? (ok_since ? ok_since : now) : 0;
	/* ends after clear_s of a whole carrier, as the mode's own «off»: one good check is not the end of the whitelist */
	if (held_off && ok_since && now - ok_since >= atoll(opt("clear_s", "180")) * 1000) {
		held_set(false);
		ULOG_INFO("wlmode: the carrier is whole again, the admin's «off» ends: the automation is back\n");
	}
	if (now < next_try)
		return;
	if (!enabled()) {
		if (held_off)
			held_set(false);	/* the permission taken away: the admin's «off» has nothing left to hold */
		if (manual && !on) {
			manual = false;
			manual_keep(false);
		}
		/* switched off with the mode on: the manager's settings back */
		if (on)
			turn_off("the mode was switched off in the settings");
		return;
	}
	/* saved while on: applied as saved (the helper gives the old section back first, takes out what is no longer
	 * asked); the admin's «on», the start and the checks stay as they were */
	if (on && applied[0]) {
		char fp[sizeof(applied)];

		settings_print(fp, sizeof(fp));
		if (strcmp(fp, reapply_fp)) {
			snprintf(reapply_fp, sizeof(reapply_fp), "%s", fp);
			reapply_fails = 0;
		}
		/* three failed tries with the same settings: the checks (the leak, a dead server) are not starved by them;
		 * a new save tries again (the r52 audit), and the same one every WL_REAPPLY_MS (the r53 audit) */
		if (reapply_fails >= 3 && now >= reapply_after) {
			reapply_fails = 2;
			reapply_after = now + WL_REAPPLY_MS;
		}
		if (strcmp(fp, applied) && reapply_fails < 3) {
			int t;

			ULOG_INFO("wlmode: the settings changed while the mode is on: applied again\n");
			/* nothing chosen to turn on with (0): not marked applied, it did not run (the r53 audit); tried again
			 * after next_try. The helper not started (-1): a failure like one of its own */
			if ((t = turn_on()) < 0) {
				reapply_fails++;
				next_try = now + WL_RETRY_MS;
			} else if (!t) {
				reapply_fails++;
			}
			if (reapply_fails >= 3)
				reapply_after = now + WL_REAPPLY_MS;
			return;
		}
	}
	if (!on && !manual && !held_off && !strcmp(opt("auto", "1"), "1") && lim_since &&
	    now - lim_since >= atoll(opt("hold_s", "60")) * 1000) {
		turn_on();
		return;
	}
	/* the carrier whole again: off, but only what the whitelist itself turned on (auto on, no admin's «on») */
	if (on && !manual && !strcmp(opt("auto", "1"), "1") && ok_since &&
	    now - ok_since >= atoll(opt("clear_s", "180")) * 1000) {
		turn_off("the carrier is whole again");
		return;
	}
	if (on && now >= next_check) {
		static const char *const args[] = { "wlmode", "check", NULL };

		run("check", args);
	}
}

json_object *wlmode_view(void)
{
	json_object *o;

	if (!enabled() && !on)
		return NULL;
	held_load();
	o = json_object_new_object();
	json_object_object_add(o, "enabled", json_object_new_boolean(enabled()));
	json_object_object_add(o, "auto", json_object_new_boolean(!strcmp(opt("auto", "1"), "1")));
	json_object_object_add(o, "on", json_object_new_boolean(on));
	json_object_object_add(o, "manual", json_object_new_boolean(manual));
	/* three states for the pages (a tester, 2026-12-06): allowed (enabled), active (on), off by hand until the
	 * whitelist ends (held_off); and whether the carrier limits now */
	json_object_object_add(o, "held_off", json_object_new_boolean(held_off && !on));
	json_object_object_add(o, "limited", json_object_new_boolean(limited_now));
	if (!on && off_why[0])
		json_object_object_add(o, "off_why", json_object_new_string(off_why));
	if (since)
		json_object_object_add(o, "since", json_object_new_int64(since));
	json_object_object_add(o, "manager", json_object_new_string(opt("manager", "")));
	json_object_object_add(o, "section", json_object_new_string(opt("section", "")));
	json_object_object_add(o, "lan", json_object_new_boolean(!strcmp(opt("lan", "0"), "1")));
	json_object_object_add(o, "router", json_object_new_boolean(!strcmp(opt("router", "0"), "1")));
	if (running)
		json_object_object_add(o, "busy", json_object_new_string(doing));
	if (last) {
		if (jstr(last, "server"))
			json_object_object_add(o, "server", json_object_new_string(jstr(last, "server")));
		/* what the manager's own page calls it (podkop-exp: «Akenai_Priests: …» for «src1: …», the owner 2026-11-06) */
		if (jstr(last, "label") && *jstr(last, "label"))
			json_object_object_add(o, "label", json_object_new_string(jstr(last, "label")));
		if (json_object_object_get(last, "delay_ms"))
			json_object_object_add(o, "delay_ms", json_object_get(json_object_object_get(last, "delay_ms")));
		/* none of the chosen servers is in the section any more: the manager's own choice carries it */
		if (on && json_object_get_boolean(json_object_object_get(last, "gone")))
			json_object_object_add(o, "gone", json_object_new_boolean(true));
		if (jstr(last, "error"))
			json_object_object_add(o, "error", json_object_new_string(jstr(last, "error")));
		/* why the LAN was not routed whole (none, missing, off, not_direct, below, no_server): the pages say what to fix */
		if (on && jstr(last, "whole") && *jstr(last, "whole")) {
			json_object_object_add(o, "whole_refused", json_object_new_string(jstr(last, "whole")));
			/* «leak»: the site of the probe list seen going through the tunnel */
			if (jstr(last, "leak") && *jstr(last, "leak"))
				json_object_object_add(o, "leak", json_object_new_string(jstr(last, "leak")));
		}
	}
	return o;
}

enum { WL_ACTION, __WL_MAX };
const struct blobmsg_policy wlmode_policy[1] = {
	[WL_ACTION] = { .name = "action", .type = BLOBMSG_TYPE_STRING },
};

/* ubus wlmode {action: status|on|off|auto}: the admin's word; «auto» gives the decision back to the whitelist */
int m_wlmode(struct ubus_context *ctx, struct ubus_object *obj, struct ubus_request_data *req, const char *method,
	     struct blob_attr *msg)
{
	struct blob_attr *tb[__WL_MAX];
	const char *a;
	json_object *o, *v;
	int rc;

	(void)obj;
	(void)method;
	blobmsg_parse(wlmode_policy, __WL_MAX, tb, blob_data(msg), blob_len(msg));
	a = tb[WL_ACTION] ? blobmsg_get_string(tb[WL_ACTION]) : "status";
	o = json_object_new_object();
	if (!strcmp(a, "on") || !strcmp(a, "off") || !strcmp(a, "auto")) {
		if (!enabled() && strcmp(a, "off")) {
			json_object_object_add(o, "result", json_object_new_string("refused"));
			json_object_object_add(o, "reason", json_object_new_string("the whitelist mode is not set up"));
		} else if (running) {
			json_object_object_add(o, "result", json_object_new_string("busy"));
		} else {
			manual = !strcmp(a, "on");
			held_set(!strcmp(a, "off"));
			held_read = true;
			next_try = 0;
			if (!strcmp(a, "on"))
				turn_on();
			else if (!strcmp(a, "off") && on)
				turn_off("asked by the operator");
			if (strcmp(a, "on"))
				manual = false;
			manual_keep(manual);
			ULOG_INFO("wlmode: %s asked by the operator\n", a);
			json_object_object_add(o, "result", json_object_new_string("started"));
		}
	} else if (strcmp(a, "status")) {
		json_object_put(o);
		return UBUS_STATUS_INVALID_ARGUMENT;
	}
	v = wlmode_view();
	json_object_object_add(o, "wlmode", v ? v : json_object_new_object());
	rc = reply_json(ctx, req, NULL, o);
	json_object_put(o);
	return rc;
}

void wlmode_mgr_stop(void)
{
	if (running && proc.pid > 0) {
		uloop_process_delete(&proc);
		kill(-proc.pid, SIGKILL);
	}
	uloop_timeout_cancel(&kill_timer);
	json_object_put(last);
	last = NULL;
}
