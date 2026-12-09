/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef MM_ARBITER_H
#define MM_ARBITER_H

#include <stddef.h>

/*
 * The verdict on the lines of reach-arbiter (files/usr/libexec/medvemodem/reach-arbiter):
 *   "internet"     a certificate verified or a 204 came back: the link reaches the internet
 *   "intercepted"  no such proof, and something answered in the internet's place: a certificate that did not verify,
 *                  or a captive-portal probe answered with a page or a redirect
 *   "unknown"      nothing proved either way (timeouts, no DNS, a tunnel's FakeIP): the plain check stands
 * why: for "intercepted", the evidence in English for the log and the reach error; host: a redirect's host, or "".
 */
const char *mm_arbiter_verdict(const char *lines, char *why, size_t why_size, char *host, size_t host_size);

/*
 * 1 when no request answered at all (timeouts, resets, failed handshakes) and one of them was a TLS request to the
 * very address that answered the plain check (plain: its target, "host:port" or "[v6]:port"). Within "unknown" this is
 * the silence that contradicts the plain check: the engine takes it against the link the second time in a row.
 */
int mm_arbiter_silent_on(const char *lines, const char *plain);

#endif
