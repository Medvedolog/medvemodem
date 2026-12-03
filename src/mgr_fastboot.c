/* SPDX-License-Identifier: GPL-3.0-only */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <linux/usbdevice_fs.h>
#include <libubox/ulog.h>
#include <libubox/uloop.h>

#include "daemon.h"
#include "history.h"
#include "mm_paths.h"

/*
 * A modem out of its fastboot loader (R14; the owner, 2026-12-01: «сделай, возможно не только для этого модема будет
 * полезно, и надо оповещать пользователя о таком восстановлении и в лог»).
 *
 * Some boards hold a pin of the M.2 slot low (pin 67 on the Huasifei WH3000 Pro, H10), and a Dell DW5821e then boots
 * into fastboot (413c:81e1) at every power-up; `fastboot reboot` brings it up as its working 413c:81e0 (4PDA, the WH3000
 * Pro thread, 25.12.4). The engine already tells a fastboot loader by its one vendor interface ff/42/03 with no driver
 * (classify.c), whatever the maker. Here it sends that loader the fastboot command «reboot» itself, over usbfs (the
 * interface's bulk OUT, the answer «OKAY» on bulk IN), in a child process: no fastboot binary, the main loop never
 * waits on USB.
 *
 * Never a write of firmware: «reboot» is the only command. EDL (05c6:9008) and the other loaders classify.c names are
 * not ff/42/03 and are never touched. Guards: the loader has been there FASTBOOT_SETTLE_MS (a person who put it there to
 * flash has the time to start), no fastboot program runs, the interface is not claimed by another program (EBUSY), the
 * modem is not frozen, and at most FASTBOOT_TRIES a port while the engine runs. `option fastboot_exit '0'` in the core
 * section turns it off; the journal then says once that the modem waits in fastboot.
 *
 * Told in the journal (kind fastboot-exit, a closed set of details the bot and the page translate), in the system log,
 * and as the ubus event medvemodem.fastboot (the bot's notice): sent, back <vid:pid> (the port came back as a modem),
 * busy, no-answer, refused, gave-up, off.
 */

#ifndef FASTBOOT_SETTLE_MS
#define FASTBOOT_SETTLE_MS 10000
#endif
#define FASTBOOT_TRIES 3
#define FASTBOOT_IO_MS 3000

static json_object *ports;	/* port_id -> {id, seen, tries, sent, said_off, gave_up} */
static struct uloop_process proc;
static char proc_port[192], proc_id[192];

static long long settle_ms(void)
{
	const char *e = getenv("MEDVEMODEM_FASTBOOT_SETTLE_MS");

	return e && *e ? atoll(e) : FASTBOOT_SETTLE_MS;
}

static bool exit_on(void)
{
	const char *v = jstr(json_object_object_get(medvemodem_uci(), "core"), "fastboot_exit");

	return !v || strcmp(v, "0");
}

static void tell(const char *id, const char *detail)
{
	json_object *ev = json_object_new_object();

	mm_history_add(&history, id, (long long)time(NULL), now_mono_ms(), "fastboot-exit", detail);
	history_dirty = true;
	ULOG_INFO("fastboot %s: %s\n", id, detail);
	json_object_object_add(ev, "device_id", json_object_new_string(id));
	json_object_object_add(ev, "what", json_object_new_string(detail));
	broadcast("medvemodem.fastboot", ev);
	json_object_put(ev);
}

static bool fastboot_record(json_object *rec)
{
	json_object *conf = json_object_object_get(rec, "configuration"), *ev = json_object_object_get(conf, "evidence");
	const char *det = jstr(rec, "detection_status");
	size_t i;

	if (!det || strcmp(det, "service-mode"))
		return false;
	for (i = 0; ev && i < json_object_array_length(ev); i++) {
		const char *s = json_object_get_string(json_object_array_get_idx(ev, i));

		if (s && strstr(s, "fastboot"))
			return true;
	}
	return false;
}

/* a fastboot program at work (a person flashing): left alone */
static bool flasher_running(void)
{
	DIR *d = opendir(getenv("MEDVEMODEM_PROC") ? getenv("MEDVEMODEM_PROC") : "/proc");
	struct dirent *de;
	bool found = false;

	if (!d)
		return false;
	while (!found && (de = readdir(d))) {
		char path[300], comm[64] = "";
		FILE *f;

		if (de->d_name[0] < '0' || de->d_name[0] > '9')
			continue;
		snprintf(path, sizeof(path), "%s/%s/comm", getenv("MEDVEMODEM_PROC") ? getenv("MEDVEMODEM_PROC") : "/proc", de->d_name);
		if (!(f = fopen(path, "r")))
			continue;
		if (fgets(comm, sizeof(comm), f)) {
			comm[strcspn(comm, "\n")] = '\0';
			found = !strcmp(comm, "fastboot") || !strncmp(comm, "QFirehose", 9) || !strcmp(comm, "qdl");
		}
		fclose(f);
	}
	closedir(d);
	return found;
}

static int read_int(const char *path, int base)
{
	char buf[32] = "";
	FILE *f = fopen(path, "r");

	if (!f)
		return -1;
	if (!fgets(buf, sizeof(buf), f))
		buf[0] = '\0';
	fclose(f);
	return buf[0] ? (int)strtol(buf, NULL, base) : -1;
}

/* the bulk endpoints of the loader's interface: ep_XX/{type,direction} in sysfs */
static bool endpoints(const char *iface_dir, int *out, int *in)
{
	DIR *d = opendir(iface_dir);
	struct dirent *de;

	*out = *in = -1;
	if (!d)
		return false;
	while ((de = readdir(d))) {
		char path[512], type[16] = "", dir[8] = "";
		FILE *f;

		if (strncmp(de->d_name, "ep_", 3))
			continue;
		snprintf(path, sizeof(path), "%s/%s/type", iface_dir, de->d_name);
		if ((f = fopen(path, "r"))) {
			if (!fgets(type, sizeof(type), f))
				type[0] = '\0';
			fclose(f);
		}
		snprintf(path, sizeof(path), "%s/%s/direction", iface_dir, de->d_name);
		if ((f = fopen(path, "r"))) {
			if (!fgets(dir, sizeof(dir), f))
				dir[0] = '\0';
			fclose(f);
		}
		if (strncmp(type, "Bulk", 4))
			continue;
		if (!strncmp(dir, "out", 3) && *out < 0)
			*out = (int)strtol(de->d_name + 3, NULL, 16);
		else if (!strncmp(dir, "in", 2) && *in < 0)
			*in = (int)strtol(de->d_name + 3, NULL, 16);
	}
	closedir(d);
	return *out >= 0 && *in >= 0;
}

/*
 * The device behind the open usbfs node is the one the registry saw (the r36 audit): its descriptors, read from that very
 * node, name the same vendor and product, and the interface is a fastboot one (ff/42/03) with these two endpoints. A
 * loader that left and a device that took its number fail here, before anything is sent.
 */
static bool same_loader(int fd, unsigned vid, unsigned pid, int ifnum, int ep_out, int ep_in)
{
	unsigned char d[4096];
	ssize_t n = read(fd, d, sizeof(d));
	size_t off = 18;
	bool in_if = false, iface = false, out_ok = false, in_ok = false;

	if (n < 18 || d[1] != 1 || (unsigned)(d[8] | d[9] << 8) != vid || (unsigned)(d[10] | d[11] << 8) != pid)
		return false;
	while (off + 2 <= (size_t)n && d[off] >= 2 && off + d[off] <= (size_t)n) {
		const unsigned char *x = d + off;

		if (x[1] == 4 && x[0] >= 9) {		/* interface */
			in_if = x[2] == ifnum && x[3] == 0;
			if (in_if)
				iface = x[5] == 0xff && x[6] == 0x42 && x[7] == 0x03;
		} else if (x[1] == 5 && x[0] >= 7 && in_if && (x[3] & 3) == 2) {	/* a bulk endpoint of it */
			out_ok = out_ok || x[2] == ep_out;
			in_ok = in_ok || x[2] == ep_in;
		}
		off += x[0];
	}
	return iface && out_ok && in_ok;
}

/* the child: usbfs claim, «reboot», the answer. Exit 0 OKAY, 2 busy, 3 no answer, 4 FAIL or another answer, 5 another
 * device, 1 else */
static int usbfs_reboot(int bus, int dev, unsigned vid, unsigned pid, int ifnum, int ep_out, int ep_in)
{
	char node[64], buf[80];
	struct usbdevfs_bulktransfer bt;
	int fd, n = 0, tries, err = 0;
	unsigned int ifn = (unsigned int)ifnum;

	snprintf(node, sizeof(node), "/dev/bus/usb/%03d/%03d", bus, dev);
	if ((fd = open(node, O_RDWR | O_CLOEXEC)) < 0)
		return 1;
	if (!same_loader(fd, vid, pid, ifnum, ep_out, ep_in)) {
		close(fd);
		return 5;
	}
	if (ioctl(fd, USBDEVFS_CLAIMINTERFACE, &ifn) < 0) {
		n = errno;
		close(fd);
		return n == EBUSY ? 2 : 1;
	}
	memset(&bt, 0, sizeof(bt));
	bt.ep = (unsigned int)ep_out;
	bt.len = 6;
	bt.timeout = FASTBOOT_IO_MS;
	bt.data = (void *)"reboot";
	if (ioctl(fd, USBDEVFS_BULK, &bt) != 6) {
		ioctl(fd, USBDEVFS_RELEASEINTERFACE, &ifn);
		close(fd);
		return 3;
	}
	/* «INFO…» lines may come first; «OKAY» is done, «FAIL…» a refusal */
	for (tries = 0; tries < 8; tries++) {
		memset(&bt, 0, sizeof(bt));
		memset(buf, 0, sizeof(buf));
		bt.ep = (unsigned int)ep_in;
		bt.len = sizeof(buf) - 1;
		bt.timeout = FASTBOOT_IO_MS;
		bt.data = buf;
		n = ioctl(fd, USBDEVFS_BULK, &bt);
		err = n < 0 ? errno : 0;	/* before the release below overwrites it */
		if (n < 4)
			break;
		if (!strncmp(buf, "OKAY", 4)) {
			close(fd);	/* the modem is gone already; no release */
			return 0;
		}
		if (strncmp(buf, "INFO", 4) && strncmp(buf, "TEXT", 4)) {
			ioctl(fd, USBDEVFS_RELEASEINTERFACE, &ifn);
			close(fd);
			return 4;
		}
	}
	ioctl(fd, USBDEVFS_RELEASEINTERFACE, &ifn);
	close(fd);
	return n < 0 && (err == ENODEV || err == EPROTO || err == ESHUTDOWN) ? 0 : 3;	/* gone at once: rebooted */
}

static void proc_done(struct uloop_process *p, int ret)
{
	json_object *e = ports ? json_object_object_get(ports, proc_port) : NULL;
	int code = WIFEXITED(ret) ? WEXITSTATUS(ret) : 1;
	static const char *const what[] = { "sent", "no-answer", "busy", "no-answer", "refused" };

	(void)p;
	if (!e)
		return;
	json_object_object_add(e, "last_try", json_object_new_int64(now_mono_ms()));
	if (code == 0)
		json_object_object_add(e, "sent", json_object_new_int64(now_mono_ms()));
	/* another device on the port: nothing went to a loader, no try spent (the r36 audit); a busy one (another program
	 * holds the interface) stays counted, or it would be asked every tick */
	if (code == 5) {
		json_object_object_add(e, "tries", json_object_new_int(json_object_get_int(json_object_object_get(e, "tries")) - 1));
		ULOG_INFO("fastboot %s: the device on the port is not the loader seen; nothing sent\n", proc_id);
		return;
	}
	tell(proc_id, what[code >= 0 && code <= 4 ? code : 1]);
}

/* the makers of modems (their loaders): a phone or a board in fastboot on the router's USB is never sent anything */
static bool modem_vendor(unsigned vid)
{
	static const unsigned v[] = { 0x05c6, 0x413c, 0x0489, 0x105b, 0x2c7c, 0x1199, 0x1bc7, 0x2cb7, 0x1e0e, 0x19d2, 0x12d1, 0x2dee };
	size_t i;

	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++)
		if (v[i] == vid)
			return true;
	return false;
}

/* true when the child started */
static bool start(const char *port, const char *id, json_object *rec)
{
	char root[512], path[700], ifdir[600];
	const char *att = jstr(rec, "attachment_id"), *name = att && !strncmp(att, "usb:", 4) ? att + 4 : NULL;
	json_object *iface = json_object_array_get_idx(json_object_object_get(rec, "interfaces"), 0);
	const char *ifsys = jstr(iface, "sysfs");
	int bus, dev, ifnum, ep_out, ep_in;
	unsigned vid, pid_;
	pid_t pid;

	if (!name || !ifsys || !jstr(rec, "vidpid") || sscanf(jstr(rec, "vidpid"), "%4x:%4x", &vid, &pid_) != 2)
		return false;
	if (!modem_vendor(vid))
		return false;
	snprintf(root, sizeof(root), "%s/%s", SYS_USB, name);
	snprintf(path, sizeof(path), "%s/busnum", root);
	bus = read_int(path, 10);
	snprintf(path, sizeof(path), "%s/devnum", root);
	dev = read_int(path, 10);
	snprintf(ifdir, sizeof(ifdir), "%s/%s", SYS_USB, ifsys);
	snprintf(path, sizeof(path), "%s/bInterfaceNumber", ifdir);
	ifnum = read_int(path, 16);
	if (bus < 0 || dev < 0 || ifnum < 0 || !endpoints(ifdir, &ep_out, &ep_in))
		return false;
	snprintf(proc_port, sizeof(proc_port), "%s", port);
	snprintf(proc_id, sizeof(proc_id), "%s", id);
	pid = fork();
	if (pid < 0)
		return false;
	if (pid == 0) {
#ifdef MM_TEST_HOOKS
		const char *helper = getenv("MEDVEMODEM_FASTBOOT");	/* tests: a stand-in for the USB exchange */
#else
		const char *helper = NULL;
#endif
		int i;

		for (i = 3; i < 1024; i++)
			close(i);	/* the engine's sockets and files are not the child's */
		if (helper && *helper) {
			char a[5][16];

			snprintf(a[0], 16, "%d", bus);
			snprintf(a[1], 16, "%d", dev);
			snprintf(a[2], 16, "%d", ifnum);
			snprintf(a[3], 16, "0x%02x", ep_out);
			snprintf(a[4], 16, "0x%02x", ep_in);
			execl(helper, helper, a[0], a[1], a[2], a[3], a[4], (char *)NULL);
			_exit(1);
		}
		_exit(usbfs_reboot(bus, dev, vid, pid_, ifnum, ep_out, ep_in));
	}
	proc.pid = pid;
	proc.cb = proc_done;
	uloop_process_add(&proc);
	ULOG_INFO("fastboot %s: sending «reboot» to the loader (bus %d dev %d interface %d)\n", id, bus, dev, ifnum);
	return true;
}

void fastboot_tick(void)
{
	long long now = now_mono_ms();

	if (!registry.devices)
		return;
	if (!ports)
		ports = json_object_new_object();
	json_object_object_foreach(registry.devices, id, rec) {
		const char *port = jstr(rec, "port_id");
		json_object *e;

		if (!port || !json_object_get_boolean(json_object_object_get(rec, "present")))
			continue;
		e = json_object_object_get(ports, port);
		if (!fastboot_record(rec)) {
			/* the port that held a loader holds a modem again: said once when it was sent; its count, «gave up» and
			 * «off» are forgotten whatever ended it (the second r36 audit: a modem in fastboot on the same port later
			 * was never helped again) */
			if (e && jstr(rec, "detection_status") && strcmp(jstr(rec, "detection_status"), "service-mode")) {
				if (json_object_object_get(e, "sent")) {
					char d[64];

					snprintf(d, sizeof(d), "back %s", jstr(rec, "vidpid") ? jstr(rec, "vidpid") : "?");
					tell(id, d);
				}
				json_object_object_del(ports, port);
			}
			continue;
		}
		if (!e) {
			e = json_object_new_object();
			json_object_object_add(e, "seen", json_object_new_int64(now));
			json_object_object_add(ports, port, e);
		}
		/* nobody else at work on the modem: a recovery, a bring-up, an eSIM operation (the r36 audit) */
		if (json_object_get_boolean(json_object_object_get(e, "gave_up")) || proc.pending || frozen(id) || rec_busy(id) ||
		    bringup_busy(id) || esim_reserved(id))
			continue;
		if (!exit_on()) {
			if (!json_object_get_boolean(json_object_object_get(e, "said_off"))) {
				json_object_object_add(e, "said_off", json_object_new_boolean(1));
				tell(id, "off");
			}
			continue;
		}
		if (now - json_object_get_int64(json_object_object_get(e, "seen")) < settle_ms())
			continue;
		/* after any try (sent, busy, no answer) the next one waits as long: three tries never go in ten seconds */
		if (json_object_object_get(e, "last_try") &&
		    now - json_object_get_int64(json_object_object_get(e, "last_try")) < settle_ms())
			continue;
		if (json_object_get_int(json_object_object_get(e, "tries")) >= FASTBOOT_TRIES) {
			json_object_object_add(e, "gave_up", json_object_new_boolean(1));
			tell(id, "gave-up");
			continue;
		}
		if (flasher_running())
			continue;
		json_object_object_add(e, "id", json_object_new_string(id));
		if (start(port, id, rec))	/* a try is counted when something may be sent */
			json_object_object_add(e, "tries", json_object_new_int(json_object_get_int(json_object_object_get(e, "tries")) + 1));
	}
}

void fastboot_stop(void)
{
	/* a child still at work is ended with the engine, never left behind (the r36 audit) */
	if (proc.pending) {
		kill(proc.pid, SIGKILL);
		waitpid(proc.pid, NULL, 0);
		uloop_process_delete(&proc);
	}
	json_object_put(ports);
	ports = NULL;
}
