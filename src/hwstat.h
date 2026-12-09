#ifndef MEDVEMODEM_HWSTAT_H
#define MEDVEMODEM_HWSTAT_H

#include <stdbool.h>
#include <stddef.h>

/*
 * A wired port's bytes from its hardware counters (the MAC's or the switch port's, read as `ethtool -S` reads them).
 * With hardware flow offload (MediaTek PPE and the like) the forwarded traffic passes the netdev by, and
 * /sys/class/net/<dev>/statistics count only what reaches the CPU: the owner's bench, r41, a 60 MB download on the
 * wired WAN counted 1.5 MB. The port's own counters see every frame.
 */

/* the rx and tx byte counters among a driver's statistics; dsa: a switch port, whose rx_bytes/tx_bytes are the CPU's
 * software counters, not the port's */
bool mm_hwstat_pick(const char *const *names, const unsigned long long *values, size_t n, bool dsa,
		    long long *rx, long long *tx);

/* the hardware byte counters of netdev dev (a VLAN followed to its port); false when it has none */
bool mm_hwstat_read(const char *dev, long long *rx, long long *tx);

#endif
