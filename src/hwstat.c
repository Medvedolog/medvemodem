#include "hwstat.h"

#include <dirent.h>
#include <linux/ethtool.h>
#include <linux/sockios.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include "mm_paths.h"

#define MM_SYS_NET SYS_NET

/* the port's own byte counters by the names the drivers give them: mt7530/an8855 switch ports (RxGoodBytes,
 * TxBytes), others' MIBs (octets); rx_bytes/tx_bytes are the MAC's in mtk_eth_soc and most NICs, but a DSA port lists
 * its CPU software counters under these names first */
static const char *const RX_HW[] = { "RxGoodBytes", "RxBytes", "rx_octets", "RxOctets", "rx_good_bytes", NULL };
static const char *const TX_HW[] = { "TxBytes", "TxGoodBytes", "tx_octets", "TxOctets", "tx_good_bytes", NULL };

static int find(const char *const *names, size_t n, const char *const *want)
{
	for (size_t w = 0; want[w]; w++)
		for (size_t i = 0; i < n; i++)
			if (names[i] && !strcmp(names[i], want[w]))
				return (int)i;
	return -1;
}

bool mm_hwstat_pick(const char *const *names, const unsigned long long *values, size_t n, bool dsa,
		    long long *rx, long long *tx)
{
	static const char *const RX_MAC[] = { "rx_bytes", NULL }, *const TX_MAC[] = { "tx_bytes", NULL };
	int r = find(names, n, RX_HW), t = find(names, n, TX_HW);

	if ((r < 0 || t < 0) && !dsa) {
		r = find(names, n, RX_MAC);
		t = find(names, n, TX_MAC);
	}
	if (r < 0 || t < 0)
		return false;
	*rx = (long long)values[r];
	*tx = (long long)values[t];
	return true;
}

static bool sys_read(const char *dev, const char *file, char *buf, size_t size)
{
	char path[160];
	FILE *f;
	bool ok;

	snprintf(path, sizeof(path), MM_SYS_NET "/%s/%s", dev, file);
	if (!(f = fopen(path, "r")))
		return false;
	ok = fgets(buf, (int)size, f) != NULL;
	fclose(f);
	return ok;
}

/* a VLAN's port: its single lower device */
static bool vlan_lower(const char *dev, char *out, size_t size)
{
	char path[160], line[256];
	FILE *f;
	DIR *d;
	struct dirent *e;
	bool vlan = false, found = false;

	snprintf(path, sizeof(path), MM_SYS_NET "/%s/uevent", dev);
	if (!(f = fopen(path, "r")))
		return false;
	while (fgets(line, sizeof(line), f))
		vlan = vlan || !strcmp(line, "DEVTYPE=vlan\n");
	fclose(f);
	if (!vlan)
		return false;
	snprintf(path, sizeof(path), MM_SYS_NET "/%s", dev);
	if (!(d = opendir(path)))
		return false;
	while ((e = readdir(d)))
		if (!strncmp(e->d_name, "lower_", 6) && strlen(e->d_name + 6) < size) {
			if (found) {
				found = false;
				break;
			}
			snprintf(out, size, "%s", e->d_name + 6);
			found = true;
		}
	closedir(d);
	return found;
}

#ifdef MM_HWSTAT_FAKE
/* the tests: «name value» lines in <net>/<port>/MM_HWSTAT_FAKE stand for the driver's statistics (an ioctl would
 * read the test host's own interface of that name) */
static bool fake_read(const char *port, bool dsa, long long *rx, long long *tx)
{
	char path[256], line[160], nm[64][ETH_GSTRING_LEN];
	const char *names[64];
	unsigned long long values[64];
	size_t n = 0;
	FILE *f;

	snprintf(path, sizeof(path), MM_SYS_NET "/%s/%s", port, MM_HWSTAT_FAKE);
	if (!(f = fopen(path, "r")))
		return false;
	while (n < 64 && fgets(line, sizeof(line), f))
		if (sscanf(line, "%31s %llu", nm[n], &values[n]) == 2) {
			names[n] = nm[n];
			n++;
		}
	fclose(f);
	return mm_hwstat_pick(names, values, n, dsa, rx, tx);
}
#endif

#ifndef MM_HWSTAT_FAKE
static int ethtool(int fd, const char *dev, void *cmd)
{
	struct ifreq ifr;

	memset(&ifr, 0, sizeof(ifr));
	snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", dev);
	ifr.ifr_data = cmd;
	return ioctl(fd, SIOCETHTOOL, &ifr);
}

/* the driver's statistics as `ethtool -S` reads them */
static bool driver_read(const char *port, bool dsa, long long *rx, long long *tx)
{
	struct {
		struct ethtool_sset_info hdr;
		__u32 len;
	} info;
	struct ethtool_gstrings *strs = NULL;
	struct ethtool_stats *stats = NULL;
	const char **names = NULL;
	unsigned long long *values = NULL;
	bool ok = false;
	int fd;
	__u32 n;

	if ((fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0)) < 0)
		return false;
	memset(&info, 0, sizeof(info));
	info.hdr.cmd = ETHTOOL_GSSET_INFO;
	info.hdr.sset_mask = 1ULL << ETH_SS_STATS;
	if (ethtool(fd, port, &info) || !(info.hdr.sset_mask & (1ULL << ETH_SS_STATS)) || !(n = info.len) || n > 4096)
		goto out;
	strs = calloc(1, sizeof(*strs) + (size_t)n * ETH_GSTRING_LEN);
	stats = calloc(1, sizeof(*stats) + (size_t)n * sizeof(__u64));
	names = calloc(n, sizeof(*names));
	values = calloc(n, sizeof(*values));
	if (!strs || !stats || !names || !values)
		goto out;
	strs->cmd = ETHTOOL_GSTRINGS;
	strs->string_set = ETH_SS_STATS;
	strs->len = n;
	stats->cmd = ETHTOOL_GSTATS;
	stats->n_stats = n;
	if (ethtool(fd, port, strs) || ethtool(fd, port, stats))
		goto out;
	if (strs->len < n)
		n = strs->len;
	if (stats->n_stats < n)
		n = stats->n_stats;
	for (__u32 i = 0; i < n; i++) {
		char *s = (char *)strs->data + (size_t)i * ETH_GSTRING_LEN;

		s[ETH_GSTRING_LEN - 1] = '\0';
		names[i] = s;
		values[i] = stats->data[i];
	}
	ok = mm_hwstat_pick(names, values, n, dsa, rx, tx);
out:
	free(strs);
	free(stats);
	free(names);
	free(values);
	close(fd);
	return ok;
}
#endif

bool mm_hwstat_read(const char *dev, long long *rx, long long *tx)
{
	char port[IFNAMSIZ], next[IFNAMSIZ], buf[64];
	bool dsa;
	int depth;

	if (!dev || !*dev || strlen(dev) >= sizeof(port))
		return false;
	snprintf(port, sizeof(port), "%s", dev);
	for (depth = 0; depth < 3 && vlan_lower(port, next, sizeof(next)); depth++)
		snprintf(port, sizeof(port), "%s", next);
	/* a switchdev port (DSA) names its switch; its lower device is the CPU's conduit, never followed */
	dsa = sys_read(port, "phys_switch_id", buf, sizeof(buf));
#ifdef MM_HWSTAT_FAKE
	return fake_read(port, dsa, rx, tx);
#else
	return driver_read(port, dsa, rx, tx);
#endif
}
