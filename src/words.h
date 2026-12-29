/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef MEDVEMODEM_WORDS_H
#define MEDVEMODEM_WORDS_H

#include <stdbool.h>
#include <string.h>

/* the engine's closed lists in words, {key, English, Russian}: the terminal view and the report say the same */
static const char *const MM_ROLE_W[][3] = {
	{ "carrying", "main", "основной" }, { "limited", "main, limited", "основной, ограничен" },
	{ "no_internet", "main, no internet", "основной, без интернета" }, { "backup_ready", "backup", "резерв" },
	{ "backup_limited", "backup, limited", "резерв, ограничен" }, { "backup_not_ready", "backup, offline", "резерв, без связи" },
	{ "checking", "checking", "проверяется" }, { "down", "not connected", "не подключён" }, { NULL, NULL, NULL } };
static const char *const MM_WHY_W[][3] = {
	{ "absent", "the modem is not seen on USB", "модем не виден на USB" },
	{ "composition", "the modem came up incomplete", "модем определился не полностью" },
	{ "service-mode", "service mode", "служебный режим" },
	{ "modeswitch-rule", "a usb-modeswitch rule resets the modem", "правило usb-modeswitch сбрасывает модем" },
	{ "sim-missing", "no SIM card", "нет SIM-карты" }, { "sim-locked", "the SIM waits for its PIN", "SIM ждёт PIN-код" },
	{ "registration-denied", "the operator denied registration", "оператор отказал в регистрации" },
	{ "searching", "searching for a network", "поиск сети" }, { "not-registered", "not registered on a network", "нет регистрации в сети" },
	{ "qmi-frame-format-mismatch", "QMI frame format mismatch (raw-IP / 802.3)", "у драйвера и модема разный формат кадров QMI (raw-IP / 802.3)" },
	{ "no-session", "no session", "сеанс не установлен" }, { "session-failed", "the session does not come up", "сеанс не устанавливается" },
	{ "whitelist", "operator's whitelist only", "только белый список оператора" },
	{ "restricted", "the operator restricted access", "оператор ограничил доступ" },
	{ "modem-offline", "the modem itself is not connected to the internet", "сам модем не подключён к интернету" },
	{ "no-answer", "the check addresses do not answer", "проверочные адреса не отвечают" },
	{ "dns-failed", "the router's DNS does not answer", "DNS роутера не отвечает" },
	{ "dns-intercepted", "the operator answers for other DNS servers", "оператор отвечает за чужие DNS-серверы" },
	{ "dns-stub", "a stub instead of a blocked site's address", "заглушка вместо адреса заблокированного сайта" },
	{ "dns-rewritten", "the operator's DNS rewrites nonexistent names", "DNS оператора подменяет несуществующие имена" },
	{ NULL, NULL, NULL } };

static inline const char *mm_word(const char *const (*w)[3], const char *key, bool ru)
{
	for (; key && (*w)[0]; w++)
		if (!strcmp((*w)[0], key))
			return (*w)[ru ? 2 : 1];
	return NULL;
}

#endif
