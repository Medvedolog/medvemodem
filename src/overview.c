/* SPDX-License-Identifier: GPL-3.0-only */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "overview.h"
#include "words.h"

#define T(en, r) (ru ? (r) : (en))
#define OV_MODEMS 16

static json_object *get(json_object *o, const char *k)
{
	json_object *v = NULL;

	return o && json_object_is_type(o, json_type_object) && json_object_object_get_ex(o, k, &v) ? v : NULL;
}

static const char *str(json_object *o, const char *k)
{
	json_object *v = get(o, k);

	return v && json_object_is_type(v, json_type_string) && json_object_get_string_len(v) ? json_object_get_string(v) : NULL;
}

static long long num(json_object *o, const char *k)
{
	return json_object_get_int64(get(o, k));
}

static size_t len_of(json_object *a)
{
	return a && json_object_is_type(a, json_type_array) ? json_object_array_length(a) : 0;
}

static void copy(json_object *to, const char *as, json_object *from, const char *k)
{
	if (get(from, k))
		json_object_object_add(to, as, json_object_get(get(from, k)));
}

__attribute__((format(printf, 2, 3))) static void line(json_object *a, const char *fmt, ...)
{
	char buf[512];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	json_object_array_add(a, json_object_new_string(buf));
}

/* the decimal point of the language */
static const char *dec(char *s, bool ru)
{
	char *p = strchr(s, '.');

	if (ru && p)
		*p = ',';
	return s;
}

static const char *span(long long s, bool ru, char *b, size_t n)
{
	if (s < 120)
		snprintf(b, n, T("%lld s", "%lld с"), s);
	else if (s < 7200)
		snprintf(b, n, T("%lld min", "%lld мин"), s / 60);
	else if (s < 172800)
		snprintf(b, n, T("%lld h %lld min", "%lld ч %lld мин"), s / 3600, s / 60 % 60);
	else
		snprintf(b, n, T("%lld d %lld h", "%lld д %lld ч"), s / 86400, s / 3600 % 24);
	return b;
}

static const char *size_words(long long v, bool ru, char *b, size_t n)
{
	if (v >= 1000000000LL)
		snprintf(b, n, T("%.2f GB", "%.2f ГБ"), v / 1e9);
	else
		snprintf(b, n, T("%.1f MB", "%.1f МБ"), v / 1e6);
	return dec(b, ru);
}

/* the modem's model, never the name the operator gave it; two of one model are told apart by the interface */
static void name_modem(json_object *devs, size_t at, char *b, size_t n)
{
	json_object *d = json_object_array_get_idx(devs, at);
	const char *m = str(d, "model") ? str(d, "model") : str(d, "product") ? str(d, "product") : str(d, "vidpid") ? str(d, "vidpid") : "?";
	const char *i = str(get(d, "session"), "interface");

	snprintf(b, n, "%s", m);
	for (size_t k = 0; i && k < len_of(devs); k++)
		if (k != at && str(json_object_array_get_idx(devs, k), "model") && !strcmp(str(json_object_array_get_idx(devs, k), "model"), m)) {
			snprintf(b, n, "%s (%s)", m, i);
			return;
		}
}

static json_object *path_of(json_object *up, const char *id)
{
	json_object *p = get(up, "paths");

	for (size_t i = 0; id && i < len_of(p); i++)
		if (str(json_object_array_get_idx(p, i), "device_id") && !strcmp(str(json_object_array_get_idx(p, i), "device_id"), id))
			return json_object_array_get_idx(p, i);
	return NULL;
}

static bool carries(json_object *p)
{
	const char *r = str(p, "role");

	return r && (!strcmp(r, "carrying") || !strcmp(r, "limited") || !strcmp(r, "no_internet"));
}

/* the modems on the router, the main one first, then the others in the order of their metrics */
static json_object *modems_of(json_object *facts)
{
	json_object *devs = get(facts, "devices"), *up = get(facts, "uplink"), *heat = get(get(facts, "health"), "modems");
	json_object *out = json_object_new_array(), *in[OV_MODEMS];
	long long key[OV_MODEMS];
	int n = 0;

	for (size_t i = 0; i < len_of(devs) && n < OV_MODEMS; i++) {
		json_object *d = json_object_array_get_idx(devs, i), *mm = get(d, "modemmanager"), *m, *p, *sig, *at;
		const char *id = str(d, "device_id");
		char nm[128];

		if (get(d, "present") && !json_object_get_boolean(get(d, "present")))
			continue;
		m = json_object_new_object();
		p = path_of(up, id);
		name_modem(devs, i, nm, sizeof(nm));
		json_object_object_add(m, "name", json_object_new_string(nm));
		copy(m, "operator", mm, "operator");
		if (len_of(at = get(mm, "access_tech")))
			json_object_object_add(m, "tech", json_object_get(at));
		copy(m, "role", p ? p : get(d, "uplink"), "role");
		copy(m, "session", get(d, "session"), "state");
		if (get(d, "frozen"))
			json_object_object_add(m, "frozen", json_object_new_boolean(true));
		copy(m, "latency_ms", get(p, "reach"), "latency_ms");
		copy(m, "today_bytes", p, "today_bytes");
		sig = get(get(mm, "signal"), "lte") ? get(get(mm, "signal"), "lte") : get(get(mm, "signal"), "5g");
		copy(m, "rsrp", sig, "rsrp");
		copy(m, "snr", sig, "snr");
		copy(m, "temperature", heat, id ? id : "");
		copy(m, "problem", get(d, "diagnosis"), "reason");
		if (get(get(d, "health"), "gave_up"))
			json_object_object_add(m, "gave_up", json_object_new_boolean(true));
		{
			long long k = carries(p) ? -1 : p && get(p, "kernel_metric") ? num(p, "kernel_metric") : p ? 1000000 : 2000000;
			int j = n++;

			for (; j > 0 && key[j - 1] > k; j--) {
				key[j] = key[j - 1];
				in[j] = in[j - 1];
			}
			key[j] = k;
			in[j] = m;
		}
	}
	for (int i = 0; i < n; i++)
		json_object_array_add(out, in[i]);
	return out;
}

/* one period of the channel history: the channels by the modem's model, the rest as counted there */
static json_object *period_of(json_object *facts, json_object *h)
{
	static const char *const keep[] = { "observed_s", "no_internet_s", "no_internet_count", "no_internet_longest_s", "backup_s", "wlmode_s",
		"wlmode_count", "switches", "service_down_count", "service_down_s", "recoveries" };
	static const char *const ch[] = { "observed_s", "up_pct", "drops", "down_s", "longest_s" };
	json_object *s = get(h, "summary"), *o, *list, *devs = get(facts, "devices");

	if (!s || !num(s, "observed_s"))
		return NULL;
	o = json_object_new_object();
	for (size_t i = 0; i < sizeof(keep) / sizeof(keep[0]); i++)
		copy(o, keep[i], s, keep[i]);
	list = json_object_new_array();
	for (size_t i = 0; i < len_of(get(s, "channels")); i++) {
		json_object *c = json_object_array_get_idx(get(s, "channels"), i), *e = json_object_new_object();
		const char *id = str(c, "id"), *is;
		char nm[128] = "";

		for (size_t k = 0; id && k < len_of(devs) && !*nm; k++)
			if ((is = str(json_object_array_get_idx(devs, k), "device_id")) && !strcmp(is, id))
				name_modem(devs, k, nm, sizeof(nm));
		if (*nm)
			json_object_object_add(e, "name", json_object_new_string(nm));
		else if (id)		/* a modem no longer on the router: its name may be the operator's own */
			json_object_object_add(e, "gone", json_object_new_boolean(true));
		else if (str(c, "dev"))
			json_object_object_add(e, "name", json_object_get(get(c, "dev")));
		for (size_t k = 0; k < sizeof(ch) / sizeof(ch[0]); k++)
			copy(e, ch[k], c, ch[k]);
		json_object_array_add(list, e);
	}
	json_object_object_add(o, "channels", list);
	return o;
}

static const char *why_of(json_object *m, bool ru)
{
	const char *w = mm_word(MM_WHY_W, str(m, "problem"), ru);

	return get(m, "gave_up") ? T("automatic recovery did not help", "автоматическое восстановление не помогло") :
	       get(m, "frozen") ? T("control is paused", "управление приостановлено") : w;
}

/* a list in one line, cut on a whole word */
static void put_item(char *l, size_t size, const char *name, const char *ver)
{
	size_t n = strlen(l);

	if (n + strlen(name) + (ver ? strlen(ver) : 0) + 4 < size)
		snprintf(l + n, size - n, "%s%s%s%s", n ? ", " : "", name, ver ? " " : "", ver ? ver : "");
}

/* the packages MedveModem cannot do without that are not installed, and who needs them (pkg-install status) */
static void missing_of(json_object *facts, char *l, size_t size, bool ru)
{
	json_object *needs = get(get(facts, "components"), "needs");

	for (size_t i = 0; i < len_of(needs); i++) {
		json_object *e = json_object_array_get_idx(needs, i);
		char b[96];

		if (!str(e, "state") || strcmp(str(e, "state"), "missing") || !str(e, "package"))
			continue;
		snprintf(b, sizeof(b), "%.60s%s", str(e, "package"), str(e, "for") && !strcmp(str(e, "for"), "bot") ? T(" (the bot)", " (для бота)") : "");
		put_item(l, size, b, NULL);
	}
}

static json_object *brief_of(json_object *facts, json_object *modems, json_object *router, bool ru)
{
	json_object *b = json_object_new_array(), *up = get(facts, "uplink"), *h = get(facts, "health");
	char need[400] = "";
	const char *net = str(up, "internet"), *first = NULL, *lv = str(h, "router");
	char via[200] = "", ready[400] = "", what[300] = "";

	missing_of(facts, need, sizeof(need), ru);
	if (!json_object_get_boolean(get(facts, "running"))) {
		line(b, "%s", T("⚠ The MedveModem service is not running: no data on the modems", "⚠ Служба MedveModem не работает: данных о модемах нет"));
		if (*need)
			line(b, strstr(need, ", ") ? T("⚠ Packages missing: %s", "⚠ Не хватает пакетов: %s") : T("⚠ Package missing: %s", "⚠ Не хватает пакета: %s"), need);
		return b;
	}
	for (size_t i = 0; i < len_of(modems); i++) {
		json_object *m = json_object_array_get_idx(modems, i);
		const char *r = str(m, "role");

		if (carries(m)) {
			snprintf(via, sizeof(via), "%s%s%s%s", str(m, "name"), str(m, "operator") ? " (" : "", str(m, "operator") ? str(m, "operator") : "",
				 str(m, "operator") ? ")" : "");
			if (get(m, "latency_ms"))
				snprintf(via + strlen(via), sizeof(via) - strlen(via), T(", answers in %lld ms", ", ответ %lld мс"), num(m, "latency_ms"));
		} else if (r && !strcmp(r, "backup_ready") && strlen(ready) < sizeof(ready) - 160)
			snprintf(ready + strlen(ready), sizeof(ready) - strlen(ready), "%s%s", *ready ? T(", then ", ", затем ") : "", str(m, "name"));
	}
	if (!*via && str(get(up, "carrier"), "device") && !str(get(up, "carrier"), "device_id"))
		snprintf(via, sizeof(via), "%s", str(get(up, "carrier"), "device"));
	line(b, "%s%s%s", !net || !strcmp(net, "checking") ? T("Internet: being checked", "Интернет: проверяется") :
	     !strcmp(net, "available") ? T("The internet works", "Интернет есть") : !strcmp(net, "limited") ?
	     T("⚠ The operator's whitelist only", "⚠ Открыт только белый список оператора") : T("⚠ No internet", "⚠ Интернета нет"), *via ? ": " : "", via);
	if (*ready)
		line(b, T("Backup ready: %s", "Резерв готов: %s"), ready);
	else
		line(b, "%s", json_object_get_boolean(get(up, "backup_ready")) ? T("Backup ready", "Резерв готов") : T("No backup is ready", "Готового резерва нет"));
	for (size_t i = 0; i < len_of(modems); i++) {
		json_object *m = json_object_array_get_idx(modems, i);
		const char *w = why_of(m, ru);

		if (!w)
			continue;
		line(b, "⚠ %s: %s", str(m, "name"), w);
		if (!first && !get(m, "frozen")) {
			first = str(m, "name");
			snprintf(what, sizeof(what), "%s — %s", first, w);
		}
	}
	if (lv && strcmp(lv, "ok"))
		line(b, T("⚠ The router is hot: %lld °C", "⚠ Роутер нагрелся: %lld °C"), num(h, "router_c"));
	if (str(h, "memory") && strcmp(str(h, "memory"), "ok"))
		line(b, T("⚠ Little free memory: %lld MB", "⚠ Мало свободной памяти: %lld МБ"), num(h, "mem_avail_mb"));
	if (*need)
		line(b, strstr(need, ", ") ? T("⚠ Packages missing: %s", "⚠ Не хватает пакетов: %s") : T("⚠ Package missing: %s", "⚠ Не хватает пакета: %s"), need);
	if (get(router, "storage") && num(get(router, "storage"), "free_mb") < 1)
		line(b, "%s", T("⚠ The router's storage is full", "⚠ Память роутера для настроек заполнена"));
	if (*what)
		line(b, T("Look first at: %s", "Проверить в первую очередь: %s"), what);
	return b;
}

static void router_lines(json_object *a, json_object *facts, json_object *r, bool ru)
{
	json_object *sys = get(facts, "system"), *h = get(facts, "health"), *mem = get(r, "memory"), *l = get(r, "load"), *st = get(r, "storage"), *tmp = get(r, "tmp");
	const char *none = T("no data", "нет данных");
	char b[64], c[200] = "";
	int over = 0;

	if (get(r, "cores"))
		snprintf(c, sizeof(c), T(" · cores: %lld", " · ядер: %lld"), num(r, "cores"));
	line(a, "  %s%s", str(r, "model") ? str(r, "model") : str(r, "board") ? str(r, "board") : none, c);
	line(a, T("  OpenWrt %s · kernel %s", "  OpenWrt %s · ядро %s"), str(sys, "release") ? str(sys, "release") : "?", str(sys, "kernel") ? str(sys, "kernel") : "?");
	line(a, T("  Uptime: %s", "  Работает: %s"), get(r, "uptime_s") ? span(num(r, "uptime_s"), ru, b, sizeof(b)) : none);
	if (get(h, "router_c"))
		line(a, T("  Temperature: %lld °C", "  Температура: %lld °C"), num(h, "router_c"));
	else
		line(a, T("  Temperature: %s", "  Температура: %s"), none);
	if (mem && get(mem, "available_mb"))
		line(a, T("  Memory: %lld of %lld MB free", "  Память: свободно %lld из %lld МБ"), num(mem, "available_mb"), num(mem, "total_mb"));
	else
		line(a, T("  Memory: %s", "  Память: %s"), none);
	c[0] = '\0';
	for (size_t i = 0; i < len_of(get(r, "services")); i++) {
		static const char *const w[][3] = { { "medvemodem", "MedveModem", "MedveModem" }, { "bot", "bot", "бот" },
			{ "modemmanager", "ModemManager", "ModemManager" }, { "qmodem", "QModem", "QModem" }, { NULL, NULL, NULL } };
		json_object *e = json_object_array_get_idx(get(r, "services"), i);
		const char *n = mm_word(w, str(e, "name"), ru);
		long long t = (num(e, "rss_kb") * 10 + 512) / 1024;
		size_t k = strlen(c);

		if (n)
			snprintf(c + k, sizeof(c) - k, T("%s%s %lld.%lld MB", "%s%s %lld,%lld МБ"), k ? " · " : "", n, t / 10, t % 10);
	}
	if (*c)
		line(a, T("  Memory of the services: %s", "  Память служб: %s"), c);
	c[0] = '\0';
	if (get(r, "busiest"))
		snprintf(c, sizeof(c), T(" · the busiest is %s, %lld%%", " · больше всех занят %s, %lld %%"), str(get(r, "busiest"), "name"), num(get(r, "busiest"), "cpu_pct"));
	if (len_of(l) == 3)
		line(a, T("  Load: %s / %s / %s%s", "  Нагрузка: %s / %s / %s%s"), json_object_get_string(json_object_array_get_idx(l, 0)),
		     json_object_get_string(json_object_array_get_idx(l, 1)), json_object_get_string(json_object_array_get_idx(l, 2)), c);
	else
		line(a, T("  Load: %s", "  Нагрузка: %s"), none);
	if (st)
		line(a, T("  Storage: %lld of %lld MB free", "  Накопитель: свободно %lld из %lld МБ"), num(st, "free_mb"), num(st, "total_mb"));
	else
		line(a, T("  Storage: %s", "  Накопитель: %s"), none);
	if (tmp)
		line(a, T("  /tmp: %lld of %lld MB free", "  /tmp: свободно %lld из %lld МБ"), num(tmp, "free_mb"), num(tmp, "total_mb"));
	for (size_t i = 0; i < len_of(get(r, "usb")); i++)
		over += (int)num(json_object_array_get_idx(get(r, "usb"), i), "over_current");
	if (over)
		line(a, T("  USB power: overcurrent seen, times: %d", "  Питание USB: срабатывала защита по току, раз: %d"), over);
}

/* what MedveModem can install, there or not, with the versions */
static void component_lines(json_object *a, json_object *facts, bool ru)
{
	static const char *const w[][3] = { { "modemmanager", "ModemManager", "ModemManager" }, { "lpac", "lpac (eSIM)", "lpac (eSIM)" },
		{ "bot", "Telegram bot", "Telegram-бот" }, { "bot-luci", "the bot's page", "страница бота" }, { NULL, NULL, NULL } };
	json_object *all = get(get(facts, "components"), "components");
	char have[700] = "", none[500] = "", drv[400] = "", nodrv[400] = "", miss[400] = "";

	for (size_t i = 0; i < len_of(all); i++) {
		json_object *e = json_object_array_get_idx(all, i);
		const char *id = str(e, "id"), *st = str(e, "state"), *n = mm_word(w, id, ru);
		bool no = st && !strcmp(st, "missing"), d = str(e, "kind") && !strcmp(str(e, "kind"), "driver");

		if (!id || !st)
			continue;
		if (d)
			put_item(no ? nodrv : drv, no ? sizeof(nodrv) : sizeof(drv), id, NULL);
		else
			put_item(no ? none : have, no ? sizeof(none) : sizeof(have), n ? n : id, no ? NULL : str(e, "version"));
	}
	missing_of(facts, miss, sizeof(miss), ru);
	if (!len_of(all)) {
		line(a, "  %s", T("no data", "нет данных"));
		return;
	}
	if (*miss)
		line(a, strstr(miss, ", ") ? T("  ⚠ Packages missing: %s", "  ⚠ Не хватает пакетов: %s") : T("  ⚠ Package missing: %s", "  ⚠ Не хватает пакета: %s"), miss);
	else if (len_of(get(get(facts, "components"), "needs")))
		line(a, "  %s", T("Everything required is installed", "Всё необходимое установлено"));
	if (*have)
		line(a, T("  Installed: %s", "  Установлено: %s"), have);
	if (*none)
		line(a, T("  Not installed: %s", "  Не установлено: %s"), none);
	if (*drv)
		line(a, T("  Modem drivers: %s", "  Драйверы модемов: %s"), drv);
	if (*nodrv)
		line(a, T("  Drivers not installed: %s", "  Не установлены драйверы: %s"), nodrv);
}

static void modem_lines(json_object *a, json_object *m, int n, bool ru)
{
	json_object *t = get(m, "temperature"), *at = get(m, "tech");
	const char *role = mm_word(MM_ROLE_W, str(m, "role"), ru), *sep = "";
	char b[64], l[400] = "";
	bool lte = false, nr = false, old = false;

#define ADD(...) do { snprintf(l + strlen(l), sizeof(l) - strlen(l), "%s", sep); \
		snprintf(l + strlen(l), sizeof(l) - strlen(l), __VA_ARGS__); sep = " · "; } while (0)
	for (size_t i = 0; i < len_of(at); i++) {
		const char *v = json_object_get_string(json_object_array_get_idx(at, i));

		nr |= !strncmp(v, "5g", 2);
		lte |= !strcmp(v, "lte");
		old |= strncmp(v, "5g", 2) && strcmp(v, "lte");
	}
	ADD("%d. %s", n, str(m, "name"));
	if (str(m, "operator"))
		ADD("%s", str(m, "operator"));
	if (lte || nr || old)
		ADD("%s", lte && nr ? "LTE/5G" : nr ? "5G" : lte ? "LTE" : "2G/3G");
	ADD("%s", get(m, "frozen") ? T("paused", "приостановлен") : role ? role : T("not connected", "не подключён"));
	line(a, "  %s", l);
	l[0] = '\0';
	sep = "";
	if (get(m, "rsrp"))
		ADD(T("signal %lld dBm", "сигнал %lld dBm"), num(m, "rsrp"));
	if (get(m, "snr"))
		ADD("SNR %.0f", json_object_get_double(get(m, "snr")));
	if (get(m, "latency_ms"))
		ADD(T("answers in %lld ms", "ответ %lld мс"), num(m, "latency_ms"));
	if (get(t, "c")) {
		ADD("%lld °C", num(t, "c"));
		if (num(t, "age_s") >= 600)
			snprintf(l + strlen(l), sizeof(l) - strlen(l), T(" (%s ago)", " (%s назад)"), span(num(t, "age_s"), ru, b, sizeof(b)));
	}
	if (get(m, "today_bytes"))
		ADD(T("today %s", "сегодня %s"), size_words(num(m, "today_bytes"), ru, b, sizeof(b)));
	if (*l)
		line(a, "     %s", l);
#undef ADD
}

static const char *step_noun(const char *k, bool ru)
{
	static const char *const w[][3] = { { "session", "reconnection", "переподключение" }, { "control", "ports reset", "сброс портов" },
		{ "radio", "network search", "поиск сети" }, { "soft-reset", "modem reboot", "перезагрузка модема" }, { "rebind", "driver restart", "перезапуск драйвера" },
		{ "usb-reset", "USB reset", "сброс USB" }, { "power", "USB power reset", "сброс питания USB" }, { NULL, NULL, NULL } };
	const char *v = mm_word(w, k, ru);

	return v ? v : T("recovery", "восстановление");
}

static void day_lines(json_object *a, json_object *d, bool ru)
{
	json_object *c = get(d, "channels"), *r = get(d, "recoveries");
	char b[64], e[64];

	line(a, T("  Observed: %s", "  Наблюдение: %s"), span(num(d, "observed_s"), ru, b, sizeof(b)));
	if (num(d, "no_internet_count"))
		line(a, T("  No internet at all: times %lld, %s in all, the longest %s", "  Совсем без интернета: раз %lld, всего %s, дольше всего %s"), num(d, "no_internet_count"),
		     span(num(d, "no_internet_s"), ru, b, sizeof(b)), span(num(d, "no_internet_longest_s"), ru, e, sizeof(e)));
	else
		line(a, "%s", T("  No internet at all: never", "  Совсем без интернета: ни разу"));
	for (size_t i = 0; i < len_of(c) && i < 6; i++) {
		json_object *x = json_object_array_get_idx(c, i);
		char p[24];

		snprintf(p, sizeof(p), "%.1f", json_object_get_double(get(x, "up_pct")));
		if (num(x, "drops"))
			line(a, T("  %s: up %s%%, drops: %lld, %s in all", "  %s: на связи %s %%, обрывов: %lld, всего %s"), str(x, "name") ? str(x, "name") : T("a removed modem", "отключённый модем"),
			     dec(p, ru), num(x, "drops"), span(num(x, "down_s"), ru, b, sizeof(b)));
		else
			line(a, T("  %s: up %s%%, no drops", "  %s: на связи %s %%, обрывов нет"), str(x, "name") ? str(x, "name") : T("a removed modem", "отключённый модем"), dec(p, ru));
	}
	for (size_t i = 0; i < len_of(r); i++) {
		json_object *x = json_object_array_get_idx(r, i);

		b[0] = '\0';
		if (get(x, "internet_s"))
			span(num(x, "internet_s"), ru, b, sizeof(b));
		line(a, T("  Recovery, %s: helped %lld of %lld%s%s", "  Восстановление, %s: помогло %lld из %lld%s%s"), step_noun(str(x, "level"), ru), num(x, "ok"), num(x, "runs"),
		     *b ? T(", the internet in ", ", интернет в среднем через ") : "", b);
	}
	if (num(d, "switches"))
		line(a, T("  Changes of the main channel: %lld", "  Смен основного канала: %lld"), num(d, "switches"));
	if (num(d, "backup_s"))
		line(a, T("  On the backup: %s", "  На резерве: %s"), span(num(d, "backup_s"), ru, b, sizeof(b)));
	if (num(d, "wlmode_s"))
		line(a, T("  In the whitelist mode: %s", "  В режиме белых списков: %s"), span(num(d, "wlmode_s"), ru, b, sizeof(b)));
	if (num(d, "service_down_count"))
		line(a, T("  The service was not running: times %lld, %s in all", "  Служба не работала: раз %lld, всего %s"), num(d, "service_down_count"), span(num(d, "service_down_s"), ru, b, sizeof(b)));
}

static void long_line(json_object *a, json_object *p, json_object *shorter, const char *name, bool ru)
{
	char b[64], e[64];

	/* a history no longer than the shorter period says the same numbers again */
	if (!p || num(p, "observed_s") <= num(shorter, "observed_s"))
		line(a, T("  %s: not enough data yet", "  %s: данных пока недостаточно"), name);
	else
		line(a, T("  %s: observed %s, without internet %s", "  %s: наблюдение %s, без интернета %s"), name, span(num(p, "observed_s"), ru, b, sizeof(b)),
		     span(num(p, "no_internet_s"), ru, e, sizeof(e)));
}

json_object *mm_overview_build(json_object *facts, bool ru)
{
	json_object *o = json_object_new_object(), *s = json_object_new_array(), *modems = modems_of(facts), *stab = json_object_new_object();
	json_object *router = get(facts, "router") ? json_object_get(get(facts, "router")) : json_object_new_object(), *brief, *h = get(facts, "history");
	json_object *day = period_of(facts, get(h, "day")), *week = period_of(facts, get(h, "week")), *month = period_of(facts, get(h, "month"));
	time_t now = (time_t)num(facts, "now");
	struct tm tm;
	char b[64], t[32];

	brief = brief_of(facts, modems, router, ru);
	localtime_r(&now, &tm);
	strftime(t, sizeof(t), ru ? "%d.%m.%Y %H:%M" : "%Y-%m-%d %H:%M", &tm);
	line(s, T("MEDVEMODEM REPORT · %s", "ОТЧЁТ MEDVEMODEM · %s"), t);
	line(s, T("%s · the service has run for %s", "%s · служба работает %s"), str(facts, "version") ? str(facts, "version") : "?",
	     get(facts, "uptime_s") ? span(num(facts, "uptime_s"), ru, b, sizeof(b)) : "—");
	line(s, "%s", "");
	line(s, "%s", T("IN SHORT", "КОРОТКО"));
	for (size_t i = 0; i < len_of(brief); i++)
		line(s, "  %s", json_object_get_string(json_object_array_get_idx(brief, i)));
	line(s, "%s", "");
	line(s, "%s", T("ROUTER", "РОУТЕР"));
	router_lines(s, facts, router, ru);
	line(s, "%s", "");
	line(s, "%s", T("COMPONENTS", "КОМПОНЕНТЫ"));
	component_lines(s, facts, ru);
	line(s, "%s", "");
	line(s, "%s", T("MODEMS", "МОДЕМЫ"));
	for (size_t i = 0; i < len_of(modems); i++)
		modem_lines(s, json_object_array_get_idx(modems, i), (int)i + 1, ru);
	if (!len_of(modems))
		line(s, "  %s", T("no data", "нет данных"));
	line(s, "%s", "");
	line(s, "%s", T("STABILITY OVER 24 HOURS", "СТАБИЛЬНОСТЬ ЗА СУТКИ"));
	if (day)
		day_lines(s, day, ru);
	else
		line(s, "  %s", T("no data", "нет данных"));
	long_line(s, week, day, T("Week", "Неделя"), ru);
	long_line(s, month, week, T("Month", "Месяц"), ru);

	/* the router's temperature, memory and load as the engine watches them go beside the router's own files */
	json_object_object_foreach(get(facts, "health") ? get(facts, "health") : stab, k, v)
		if (strcmp(k, "modems") && strcmp(k, "router") && !get(router, k))
			json_object_object_add(router, k, json_object_get(v));
	if (str(get(facts, "health"), "router"))
		json_object_object_add(router, "heat", json_object_get(get(get(facts, "health"), "router")));
	json_object_object_add(o, "summary", s);
	json_object_object_add(o, "brief", brief);
	json_object_object_add(o, "router", router);
	if (get(facts, "components"))
		json_object_object_add(o, "components", json_object_get(get(facts, "components")));
	json_object_object_add(stab, "day", day);
	json_object_object_add(stab, "week", week);
	json_object_object_add(stab, "month", month);
	json_object_object_add(o, "stability", stab);
	json_object_object_add(o, "modems", modems);
	return o;
}
