/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * The arbitration of a link that passed the plain reach check (the owner, 2026-12-08: «TLS-проверка с сертификатом, и
 * как у андроида, пусть будет арбитраж»; the plain checks stay). Proof of the internet wins over any evidence against
 * it; evidence against it wins over silence; silence changes nothing. curl's exits: 0 an answer, 60 and 51 a
 * certificate that did not verify (35, the handshake failed, is not counted: a DPI cut looks the same).
 * One kind of silence is evidence after all (the owner, 2026-12-09: «это же явно нет инета», «после двух подряд»): none
 * of the requests answered, while the address they asked is the one that answered the plain check's TLS hello
 * (mm_arbiter_silent_on); the engine counts it against the link when it comes twice in a row.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "arbiter.h"

/* a tunnel's FakeIP (podkop, sing-box, Clash: 198.18.0.0/15): the name went to the tunnel, the link was not asked */
static int fake_ip(const char *ip)
{
	return !strncmp(ip, "198.18.", 7) || !strncmp(ip, "198.19.", 7);
}

/* one line of the helper's output into buf: sscanf on the whole text would run on past its newline (r48 audit: a short
 * line took its fields from the next one; a blank one read the next line twice) */
static const char *next_line(const char *p, char *buf, size_t size)
{
	const char *nl = strchr(p, '\n');
	size_t len = nl ? (size_t)(nl - p) : strlen(p);

	if (len >= size)
		len = size - 1;
	memcpy(buf, p, len);
	buf[len] = 0;
	return nl ? nl + 1 : NULL;
}

const char *mm_arbiter_verdict(const char *lines, char *why, size_t why_size, char *host, size_t host_size)
{
	const char *p = lines;
	int proof = 0, forged = 0, page = 0;
	char page_why[256] = "", forged_on[64] = "";

	if (why && why_size)
		*why = 0;
	if (host && host_size)
		*host = 0;
	while (p && *p) {
		char line[512], kind[8], target[64], ip[64], loc[64];
		int rc, code, n;

		p = next_line(p, line, sizeof(line));
		n = sscanf(line, "%7s %63s %d %d %63s %63s", kind, target, &rc, &code, ip, loc);
		if (n < 4)
			continue;
		if (n < 5)
			strcpy(ip, "-");
		if (n < 6)
			strcpy(loc, "-");
		if (!strcmp(kind, "tls")) {
			if (rc == 0 && code > 0)
				proof++;
			else if (rc == 60 || rc == 51) {
				forged++;
				if (!*forged_on)
					snprintf(forged_on, sizeof(forged_on), "%s", target);
			}
		} else if (!strcmp(kind, "http")) {
			if (rc != 0 || code <= 0 || fake_ip(ip))
				continue;
			if (code == 204) {
				proof++;
			} else {
				page++;
				if (!*page_why) {
					if (strcmp(loc, "-") && strcmp(loc, target)) {
						snprintf(page_why, sizeof(page_why), "%s answered HTTP %d to %s", target, code, loc);
						if (host && host_size)
							snprintf(host, host_size, "%s", loc);
					} else {
						snprintf(page_why, sizeof(page_why), "%s answered HTTP %d, not 204", target, code);
					}
				}
			}
		}
	}
	if (proof)
		return "internet";
	if (forged || page) {
		if (why && why_size) {
			if (forged && page)
				snprintf(why, why_size, "not the internet: the certificate of %s did not verify, %s", forged_on, page_why);
			else if (forged)
				snprintf(why, why_size, "not the internet: the certificate of %s did not verify", forged_on);
			else
				snprintf(why, why_size, "not the internet: %s", page_why);
		}
		return "intercepted";
	}
	return "unknown";
}

int mm_arbiter_silent_on(const char *lines, const char *plain)
{
	const char *p = lines;
	char want[64];
	size_t len;
	int asked = 0, same = 0;

	if (!lines || !plain || !*plain)
		return 0;
	/* the plain check's target is host:port; an IPv6 one is [host]:port */
	if (*plain == '[') {
		const char *e = strchr(plain, ']');

		len = e ? (size_t)(e - plain - 1) : 0;
		plain++;
	} else {
		const char *c = strrchr(plain, ':');

		len = c ? (size_t)(c - plain) : strlen(plain);
	}
	if (!len || len >= sizeof(want))
		return 0;
	memcpy(want, plain, len);
	want[len] = 0;
	while (p && *p) {
		char line[512], kind[8], target[64];
		int rc, code, n;

		p = next_line(p, line, sizeof(line));
		n = sscanf(line, "%7s %63s %d %d", kind, target, &rc, &code);
		if (n < 4 || (strcmp(kind, "tls") && strcmp(kind, "http")))
			continue;
		/* anything that answered, a tunnel's FakeIP and a certificate that did not verify included, is no silence */
		if (rc == 0 || code > 0 || rc == 60 || rc == 51)
			return 0;
		asked++;
		if (!strcmp(kind, "tls") && !strcmp(target, want))
			same = 1;
	}
	return asked >= 2 && same;
}

int mm_arbiter_listed(const char *lines, char *host, size_t host_size)
{
	const char *p = lines;

	while (p && *p) {
		char line[512], kind[8], target[64], ip[64];
		int rc, code;

		p = next_line(p, line, sizeof(line));
		if (sscanf(line, "%7s %63s %d %d %63s", kind, target, &rc, &code, ip) < 5 || strcmp(kind, "list") ||
		    rc != 0 || code <= 0 || fake_ip(ip))
			continue;
		if (host && host_size)
			snprintf(host, host_size, "%s", target);
		return 1;
	}
	return 0;
}

int mm_page_of_modem(const char *host, unsigned int addr, unsigned int mask)
{
	static const char *const names[] = { "hi.link", "m.hi.link", "homerouter.cpe" };
	unsigned int a, b, c, d;
	char tail;
	size_t i;

	for (i = 0; host && i < sizeof(names) / sizeof(names[0]); i++)
		if (!strcasecmp(host, names[i]))
			return 1;
	if (!host || !mask || mask == 0xffffffffu || sscanf(host, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4 ||
	    a > 255 || b > 255 || c > 255 || d > 255)
		return 0;
	/* a stick's own LAN: a private network, a small one. The operator's page may lie in its CGNAT or its 10/8 */
	if (mask < 0xfffff000u || !(addr >> 24 == 10 || addr >> 20 == 0xac1 || addr >> 16 == 0xc0a8))
		return 0;
	return ((a << 24 | b << 16 | c << 8 | d) & mask) == (addr & mask);
}
