/* SPDX-License-Identifier: GPL-3.0-only */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "simslot.h"

struct dialect {
	const char *via, *read, *set, *tag;
	int base;		/* the number the command gives the first slot */
};

static const struct dialect dialects[] = {
	{ "foxconn", "AT^SWITCH_SLOT?", "AT^SWITCH_SLOT=%d", "SWITCH_SLOT:", 0 },
	{ "foxconn-plus", "AT+SWITCH_SLOT?", "AT+SWITCH_SLOT=%d", "SWITCH_SLOT:", 0 },
	{ "quectel", "AT+QUIMSLOT?", "AT+QUIMSLOT=%d", "+QUIMSLOT:", 1 },
	{ "fibocom", "AT+GTDUALSIM?", "AT+GTDUALSIM=%d", "+GTDUALSIM:", 0 },
};

static const struct dialect *find(const char *via)
{
	size_t i;

	for (i = 0; via && i < sizeof(dialects) / sizeof(dialects[0]); i++)
		if (!strcmp(dialects[i].via, via))
			return &dialects[i];
	return NULL;
}

bool mm_slot_known(const char *via)
{
	return find(via) != NULL;
}

const char *mm_slot_read_cmd(const char *via)
{
	const struct dialect *d = find(via);

	return d ? d->read : NULL;
}

bool mm_slot_set_cmd(const char *via, int slot, char *buf, size_t size)
{
	const struct dialect *d = find(via);

	if (!d || slot < 1 || slot > 2)
		return false;
	return snprintf(buf, size, d->set, slot - 1 + d->base) < (int)size;
}

/* a case-blind search: the Foxconn firmwares answer «SIM1 ENABLE» in either case */
static const char *find_word(const char *s, const char *w)
{
	size_t n = strlen(w);

	for (; s && *s; s++)
		if (!strncasecmp(s, w, n))
			return s;
	return NULL;
}

bool mm_slot_refused(const char *answer)
{
	return answer && find_word(answer, "ERROR") != NULL;
}

int mm_slot_parse(const char *via, const char *answer)
{
	const struct dialect *d = find(via);
	const char *p;
	char *end;
	long n;

	if (!d || !answer)
		return 0;
	if (mm_slot_refused(answer))
		return -1;
	/* Foxconn: «SIM1 ENABLE» / «SIM2 ENABLE», the slot named, not numbered (a field report) */
	if (!strncmp(d->via, "foxconn", 7)) {
		if ((p = find_word(answer, "SIM1 ENABLE")))
			return find_word(p + 1, "SIM2 ENABLE") ? 0 : 1;
		if (find_word(answer, "SIM2 ENABLE"))
			return 2;
	}
	if (!(p = find_word(answer, d->tag)))
		return 0;
	p += strlen(d->tag);
	while (*p == ' ')
		p++;
	if (!isdigit((unsigned char)*p))
		return 0;
	n = strtol(p, &end, 10);
	/* only a lone number, or one before a comma: «ENABLE,1» or «0x1» is not a slot */
	if (*end && *end != ',' && *end != '\r' && *end != '\n' && *end != ' ')
		return 0;
	n = n - d->base + 1;
	return n == 1 || n == 2 ? (int)n : 0;
}
