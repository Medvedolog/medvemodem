/* SPDX-License-Identifier: GPL-3.0-only */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "trafhist.h"

/* Traffic and peak speed history (spec §42): see trafhist.h. */

#define RAW_S 300		/* every sample of the last 5 minutes */
#define MIN_S 3600		/* one-minute buckets of the last hour */
#define DAY_S 86400		/* five-minute buckets of the last day */
/* hard caps beside the time window: a clock set back never keeps a series growing */
#define RAW_MAX (RAW_S / 5 + 4)
#define MIN_MAX (MIN_S / 60 + 2)
#define DAY_MAX (DAY_S / 300 + 2)

/*
 * The samples and buckets are kept outside json-c, in plain arrays hung on the history object as its userdata, as the
 * signal history is (sighist.c): as json objects a modem's day of buckets took about half a megabyte and grew all day
 * (the owner's bench, 2026-12-02: the engine's RSS 8.1 → 9.9 MB in 12 h with 6 modems), each 5 s tick allocated and
 * freed a dozen small objects besides. Here a modem's whole history is about 20 KB (48 bytes a point), allocated once.
 */
struct tpt {
	long long t, rx, tx, rxp, txp;	/* a raw sample: rx, tx; a bucket: their sums and peaks */
	unsigned int n;
};

struct series {
	struct tpt *p;
	int len, cap;
};

struct tstore {
	struct series raw, min, five;
	struct tpt raw_p[RAW_MAX], min_p[MIN_MAX], five_p[DAY_MAX];
};

static void store_free(json_object *o, void *ud)
{
	(void)o;
	free(ud);
}

static struct tstore *store_of(json_object *hist, bool make)
{
	struct tstore *st = hist ? json_object_get_userdata(hist) : NULL;

	if (!st && make && hist && (st = calloc(1, sizeof(*st)))) {
		st->raw.p = st->raw_p;
		st->raw.cap = RAW_MAX;
		st->min.p = st->min_p;
		st->min.cap = MIN_MAX;
		st->five.p = st->five_p;
		st->five.cap = DAY_MAX;
		json_object_set_userdata(hist, st, store_free);
	}
	return st;
}

static void drop_front(struct series *s, int n)
{
	if (n <= 0)
		return;
	if (n >= s->len) {
		s->len = 0;
		return;
	}
	memmove(s->p, s->p + n, (size_t)(s->len - n) * sizeof(s->p[0]));
	s->len -= n;
}

/* entries older than the window go from the front, and the oldest beyond the cap */
static void trim(struct series *s, long long from)
{
	int n = 0;

	while (n < s->len && s->p[n].t < from)
		n++;
	drop_front(s, n);
	if (s->len > s->cap)
		drop_front(s, s->len - s->cap);
}

static struct tpt *push(struct series *s)
{
	if (s->len >= s->cap)
		drop_front(s, 1);
	memset(&s->p[s->len], 0, sizeof(s->p[0]));
	return &s->p[s->len++];
}

/* a bucket of step s: sums for the average and the peaks */
static void bucket_add(struct series *s, long long step, long long rx, long long tx, long long t)
{
	long long start = t - t % step;
	struct tpt *b = s->len ? &s->p[s->len - 1] : NULL;

	if (!b || b->t != start) {
		b = push(s);
		b->t = start;
	}
	b->n++;
	b->rx += rx;
	b->tx += tx;
	if (rx > b->rxp)
		b->rxp = rx;
	if (tx > b->txp)
		b->txp = tx;
}

void mm_trafhist_add(json_object *hist, long long rx, long long tx, long long t)
{
	struct tstore *st;
	struct tpt *p;

	if (!hist || rx < 0 || tx < 0 || t <= 0 || !(st = store_of(hist, true)))
		return;
	/* a read in the same second is the one already counted: kept once in every series (the r36 audit: the raw point was
	 * replaced, the buckets took both) */
	if (st->raw.len && st->raw.p[st->raw.len - 1].t == t)
		return;
	/* the clock went back (NTP): points «from the future» go, every series starts again from now */
	while (st->raw.len && st->raw.p[st->raw.len - 1].t > t)
		st->raw.len--;
	while (st->min.len && st->min.p[st->min.len - 1].t > t)
		st->min.len--;
	while (st->five.len && st->five.p[st->five.len - 1].t > t)
		st->five.len--;
	p = push(&st->raw);
	p->t = t;
	p->rx = rx;
	p->tx = tx;
	p->n = 1;
	bucket_add(&st->min, 60, rx, tx, t);
	bucket_add(&st->five, 300, rx, tx, t);
	trim(&st->raw, t - RAW_S);
	trim(&st->min, t - MIN_S);
	trim(&st->five, t - DAY_S);
}

static long long num(json_object *o, const char *k)
{
	return json_object_get_int64(json_object_object_get(o, k));
}

int mm_trafpeak_add(json_object *peak, long long rx, long long tx, long long t)
{
	int grew = 0;

	if (!peak || rx < 0 || tx < 0)
		return 0;
	if (rx * 8 > num(peak, "rx_bps")) {
		json_object_object_add(peak, "rx_bps", json_object_new_int64(rx * 8));
		json_object_object_add(peak, "rx_at", json_object_new_int64(t));
		grew = 1;
	}
	if (tx * 8 > num(peak, "tx_bps")) {
		json_object_object_add(peak, "tx_bps", json_object_new_int64(tx * 8));
		json_object_object_add(peak, "tx_at", json_object_new_int64(t));
		grew = 1;
	}
	return grew;
}

json_object *mm_trafhist_view(json_object *hist, const char *range, long long now)
{
	json_object *o = json_object_new_object(), *pts = json_object_new_array(), *peak = json_object_new_object();
	struct tstore *st;
	const struct series *src;
	const char *r = range && (!strcmp(range, "5m") || !strcmp(range, "24h")) ? range : "1h";
	long long span = !strcmp(r, "5m") ? RAW_S : !strcmp(r, "24h") ? DAY_S : MIN_S, step = !strcmp(r, "5m") ? 5 : !strcmp(r, "24h") ? 300 : 60;
	long long brx = 0, btx = 0, prx = -1, ptx = -1, prx_at = 0, ptx_at = 0;
	bool raw = !strcmp(r, "5m");
	int i;

	st = store_of(hist, false);
	src = !st ? NULL : raw ? &st->raw : !strcmp(r, "24h") ? &st->five : &st->min;
	for (i = 0; src && i < src->len; i++) {
		const struct tpt *e = &src->p[i];
		json_object *p;
		long long t = e->t, n = raw ? 1 : e->n, rx, tx, rxp, txp;

		if (t < now - span || t > now + 60 || n <= 0)
			continue;
		rx = raw ? e->rx : e->rx / n;
		tx = raw ? e->tx : e->tx / n;
		rxp = raw ? rx : e->rxp;
		txp = raw ? tx : e->txp;
		p = json_object_new_object();
		json_object_object_add(p, "t", json_object_new_int64(t));
		json_object_object_add(p, "rx_bps", json_object_new_int64(rx * 8));
		json_object_object_add(p, "tx_bps", json_object_new_int64(tx * 8));
		json_object_object_add(p, "rx_peak_bps", json_object_new_int64(rxp * 8));
		json_object_object_add(p, "tx_peak_bps", json_object_new_int64(txp * 8));
		json_object_object_add(p, "rx_bytes", json_object_new_int64(raw ? rx * 5 : e->rx * 5));
		json_object_object_add(p, "tx_bytes", json_object_new_int64(raw ? tx * 5 : e->tx * 5));
		json_object_array_add(pts, p);
		/* bytes of the range: each sample stands for 5 s (raw), a bucket for its samples' 5 s each */
		brx += raw ? rx * 5 : e->rx * 5;
		btx += raw ? tx * 5 : e->tx * 5;
		if (rxp > prx) { prx = rxp; prx_at = t; }
		if (txp > ptx) { ptx = txp; ptx_at = t; }
	}
	json_object_object_add(o, "range", json_object_new_string(r));
	json_object_object_add(o, "step_s", json_object_new_int64(step));
	json_object_object_add(o, "points", pts);
	if (prx >= 0) {
		json_object_object_add(peak, "rx_bps", json_object_new_int64(prx * 8));
		json_object_object_add(peak, "tx_bps", json_object_new_int64(ptx * 8));
		json_object_object_add(peak, "rx_at", json_object_new_int64(prx_at));
		json_object_object_add(peak, "tx_at", json_object_new_int64(ptx_at));
	}
	json_object_object_add(o, "peak", peak);
	{
		json_object *b = json_object_new_object();

		json_object_object_add(b, "rx", json_object_new_int64(brx));
		json_object_object_add(b, "tx", json_object_new_int64(btx));
		json_object_object_add(o, "bytes", b);
	}
	return o;
}
