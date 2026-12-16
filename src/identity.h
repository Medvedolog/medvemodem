#ifndef MEDVEMODEM_IDENTITY_H
#define MEDVEMODEM_IDENTITY_H

#include <stdbool.h>
#include <stddef.h>
#include <json-c/json.h>

bool mm_valid_serial(const char *s);
/* Devices sharing a serial fall back to their port identity. */
void mm_resolve_serial_collisions(json_object *arr);


/* SHA-256 (FIPS 180-4) of data as 64 hex digits */
void mm_sha256_hex(const void *data, size_t len, bool upper, char out[65]);

/*
 * The IMEI key (HANDOFF 167): a modem's name and settings (config modem, device, esim) follow it into
 * another USB port by "<tag>:<hash>", 4 + 16 hex digits of SHA-256 over a salt of this router's own and the
 * IMEI. The IMEI itself is never written down; the tag names the salt, so a key made with another salt (a
 * new router, a lost salt file) is made again rather than trusted.
 */
#define MM_IMEI_KEY_SIZE 22

/* The router's salt from path, made (16 random bytes as hex, 0600) when missing. false: no randomness. */
bool mm_salt_load(const char *path, char *salt, size_t size, bool *kept);
/* 14-16 digits and not a firmware placeholder */
bool mm_valid_imei(const char *s);
void mm_imei_key(const char *salt, const char *imei, char out[MM_IMEI_KEY_SIZE]);
/* the sections keyed to `id` that hold the key `old` get `key` instead: a stick first keyed by its USB identity is keyed
 * by its IMEI once its web gives one (set ops for mm_uci_apply, a new array) */
json_object *mm_identity_rekey(json_object *img, const char *id, const char *old, const char *key);
/* a section keyed to `id` holds a key other than `key` (an IMEI key where the USB identity's is offered) */
bool mm_identity_keyed_other(json_object *img, const char *id, const char *key);

/*
 * The UCI ops (package medvemodem) that make the sections follow the modems present ({device_id: IMEI key}):
 * a section keyed to a modem in another port moves there; one keyed to a modem that is away while another
 * sits in its port is parked ("parked:<key>") until its own comes back; an unkeyed one of a modem whose key
 * is known gets the key. Two modems with one key move nothing. New array.
 */
json_object *mm_identity_follow(json_object *img, json_object *present);

/*
 * A modem only its USB port names (no serial) keeps the maker it was set up for (the owner, 2026-11-16: «Подставлять
 * чужое имя по порту … запретить — да»; a MegaFon M150-4 in the FM350's port showed as «FM350 под MedveModem»). `vids`
 * ({device_id: USB VID}) of the present modems identified by their port only. A section (modem, device, esim) keyed to
 * such a modem gets `usb_vid` when it has none; one whose `usb_vid` is another maker's is parked as
 * "parked:vid:<vid>@<port id>" until a modem of that maker is in that port again, and then comes back (merged into a
 * section the engine made there meanwhile, as a moved modem's). Set ops (and a delete-section for a merge), a new array.
 */
json_object *mm_identity_vid_guard(json_object *img, json_object *vids, json_object *present);
/* `present` ({device_id: IMEI key}, as mm_identity_follow takes it) ranks above the maker: a section whose key names the
 * modem in its port takes that modem's VID; one whose key names another modem there is left to mm_identity_follow;
 * the maker decides only where the port's modem has no key. A section back in its port where one of unknown maker
 * (no usb_vid) is wins over it (merge_over). NULL present: the maker alone. */

/* The moves a follow's ops make, for the journal: [{type, from, to}]; a merge (move_or_merge) counts as a move of the
 * deleted section to the one it went into. Keys and the fields a merge copies are not moves. New array. */
json_object *mm_identity_moves(json_object *img, json_object *ops);
/* an id parked by mm_identity_vid_guard: its maker's VID and its port id */
bool mm_identity_vid_parked(const char *id, char *vid, size_t vsize, char *port, size_t psize);
/*
 * «Забыть сохранённый для этого порта модем» (the owner, 2026-11-23: a modem in another's place, like a another modem manager
 * profile reset): whether a section's or a ledger's id is this port's own or one parked from it (parked:vid:…@port,
 * parked:key:…@port; not parked:<key> of a modem that moved), and the ops that delete the modem, device and eSIM
 * sections of those ids ([] when none). A new array.
 */
bool mm_identity_of_port(const char *id, const char *port);
json_object *mm_identity_forget(json_object *img, const char *port);

/*
 * One IMEI on two modems (an operator who wrote the same IMEI into both, a tester 2026-11-03): its key names no single
 * modem, and while one of the two is away the other would take the away one's name and settings. A key seen on two
 * present modems at once goes into `shared` (key -> true, kept by the caller) and every shared key out of `present`:
 * those modems keep their settings by the USB port. True when `shared` grew.
 */
bool mm_identity_shared(json_object *present, json_object *shared);

/*
 * The SIM key (the owner, 2026-11-05: «дополнительный детект модема в другом USB», «пусть будет соль»): a salted hash
 * of the modem's identity (its IMEI, or its USB identity when it has none) with its SIM's IMSI, so two modems with one
 * IMEI are told apart by their SIMs and a modem without an IMEI is found in another port by the SIM in it. It moves
 * a section only: `sims` ({device_id: SIM key} of the modems present), `present_ids` (every device present). A
 * section of a modem present gets its modem's SIM key (sim_key); a section of a modem away goes to the one present
 * modem with its SIM key that has no section of that kind yet. A new SIM in the same modem changes the key and moves
 * nothing; a section is never parked by it. `keys` and `shared` (id-keys.json and the shared IMEIs, as
 * mm_identity_moved takes them; NULL: no veto) keep a section where it is when the two records are two units by those
 * rules: records seen side by side, known hardware keys that differ, or one known and the other not (the r54 audit: a
 * SIM moved into another stick of one model gave that stick the pulled one's settings). One away section of the kind with
 * the key, too. Set ops, a new array.
 */
json_object *mm_identity_follow_sim(json_object *img, json_object *sims, json_object *present_ids, json_object *keys,
				    json_object *shared);

/*
 * Which absent records are modems now present in another port (the owner's T77, 2026-12-14; HiLink and router sticks
 * the same day). `keys`: {device_id: {"vidpid", "hw": [...], "sim": [...], "with": [...]}}, what id-keys.json keeps of
 * each port- or path-keyed record: its hardware keys (IMEI from ModemManager or its web, salted), its SIM keys, and the
 * ids of the records of its VID:PID present beside it. `absent` and `present`: arrays of ids. Keys in `shared` (an IMEI
 * on two modems) count for nothing. An absent record is the present one when (r54 audit):
 *  - both have hardware keys and one of them meets: a known IMEI on either side that does not meet is another unit,
 *    whatever SIM is in it;
 *  - neither has one, a SIM key meets, and they were never present side by side: the SIM key of a modem with no IMEI
 *    holds only its model and its SIM, and a SIM moved into another stick of the model gives that stick the same key;
 *  - one has a hardware key and the other none: nothing yet.
 * And only one each way: one present modem for the absent record, one absent record for the present modem. A new array
 * of {"from", "to"}.
 */
json_object *mm_identity_moved(json_object *keys, json_object *absent, json_object *present, json_object *shared);

/*
 * A SIM's label (config sim: number, description, SMS centre, data limit) is keyed by a salted hash of its ICCID, never
 * the ICCID itself (the owner, 2026-11-20: «делаем»; CLAUDE.md: SIM identifiers are never stored). The modems give one
 * ICCID in several forms: 19 or 20 digits, an F pad, the Luhn digit or not, spaces. mm_iccid_norm keeps its digits and
 * drops a valid Luhn digit, so each form gives one key; false when what is left is not 17..21 digits.
 */
bool mm_iccid_norm(const char *iccid, char *out, size_t size);
/* "xxxx:<16 hex>" as the IMEI key, of the normalized ICCID; false when the ICCID does not normalize */
bool mm_sim_label_key(const char *salt, const char *iccid, char out[MM_IMEI_KEY_SIZE]);
/* every config sim still holding an ICCID gets its key and loses the ICCID (set + delete ops, a new array); one whose
 * ICCID does not normalize loses the ICCID too: it could never be matched again */
json_object *mm_identity_sim_rekey(json_object *img, const char *salt);

#endif
