#ifndef MEDVEMODEM_CFGTXN_H
#define MEDVEMODEM_CFGTXN_H

#include <stdbool.h>
#include <json-c/json.h>

/*
 * Configuration transactions (spec 17): one writer at a time (process lock
 * plus a lock file), a plan from the committed state, a journal on flash
 * before the first commit, the ledger of managed fields written atomically
 * after the last one. A journal found at start is rolled back.
 *
 * Files in statedir: managed.json (ledger), journal.json (only during a
 * transaction). UCI staging in a private directory under rundir.
 */
struct mm_cfgtxn {
	char confdir[256], statedir[256], savedir[256], lockfile[256];
	json_object *ledger;	/* {"schema": 1, "devices": {id: ledger}} */
	json_object *log;	/* recent transactions, newest last */
	json_object *recovered;	/* report of a journal rolled back at start, or NULL */
	unsigned long next;
};

/* Generator: {"action": "configure"|"none", "desired"?, ...} for this device. */
typedef json_object *(*mm_cfg_desire_fn)(void *arg, json_object *current, json_object *ledgers);

int mm_cfgtxn_init(struct mm_cfgtxn *t, const char *confdir, const char *statedir, const char *rundir);
void mm_cfgtxn_free(struct mm_cfgtxn *t);

/*
 * Configure (fn) or release (fn NULL) one device. dry_run plans only.
 * {"txn"?, "device_id", "status": planned | unchanged | committed | refused | failed,
 *  "reason"?, "ops", "conflicts", "skipped", "packages", "generator"?, "error"?}
 */
json_object *mm_cfgtxn_run(struct mm_cfgtxn *t, const char *device_id, mm_cfg_desire_fn fn, void *arg,
			   bool dry_run, long long now);

/* Undo the device's last committed transaction where nobody changed it since. */
json_object *mm_cfgtxn_rollback(struct mm_cfgtxn *t, const char *device_id, long long now);

/* Ledger of one device (new reference) or NULL; and recent transactions. */
json_object *mm_cfgtxn_ledger(struct mm_cfgtxn *t, const char *device_id);
json_object *mm_cfgtxn_log(struct mm_cfgtxn *t, const char *device_id);
/*
 * The interface of a modem only its USB port names stays with its maker (identity.h, mm_identity_vid_guard): the ledger
 * keeps the VID of each such device ("vids", beside "devices": {vid, key}); one whose port now holds another maker's modem
 * (`vids`: {device_id: VID} of those present) is parked as "parked:vid:<vid>@<port id>", and goes back when that
 * maker's modem is in that port again. The moves made: [{from, to}], and {error} when the ledger could not be written; a new array.
 */
json_object *mm_cfgtxn_vid_guard(struct mm_cfgtxn *t, json_object *vids, json_object *keys, json_object *shared);
/* `keys` ({device_id: IMEI key} of the modems present, may be NULL) outranks the VID: the record is {vid, key}; a
 * modem whose key is the record's keeps its ledger under another VID (one modem, two compositions), one whose key is
 * another's parks it as "parked:key:<key>@<port>"; a key "" (still to be read) decides nothing keyed. A parked ledger
 * takes its transactions in the log along; a keyed one comes back to its key whatever the VID. A keyed ledger is parked
 * for its key whatever modem took the port. `shared` ({key: …}, may be NULL): keys two modems report, which key nobody:
 * a record with one is decided by its VID. */
/* A modem's key changed in its port (a router-mode stick keyed by its USB identity until its web gave the IMEI): the
 * record of its interface, and an interface parked for the old key from that port, take the new one, as its name and
 * freeze do (the owner's r19 bench, 2026-11-23: mm9 of a stick was parked 20 s after the start, "not its key"). 1 when the
 * ledger changed, 0 when nothing named the old key, -1 when the lock or the write failed. */
int mm_cfgtxn_vid_rekey(struct mm_cfgtxn *t, const char *id, const char *from, const char *to);
/* The interface of a modem proved to have left port `from` for `to`: its ledger, record and transactions go to `to`, unless
 * that one has an interface already. 1 moved, 0 nothing to move, -1 when the lock or the write failed. */
int mm_cfgtxn_move(struct mm_cfgtxn *t, const char *from, const char *to);

#endif
