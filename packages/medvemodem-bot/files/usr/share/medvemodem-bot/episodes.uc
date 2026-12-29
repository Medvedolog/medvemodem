'use strict';

// USB and network incidents are correlation windows, not isolated log lines.
// Records hold only opaque internal device keys and enums, never raw events.
function isBad(kind, current) {
    if (kind == 'present') return current === false;
    if (kind == 'session') return current == 'disconnected' || current == 'failed' || current == 'down';
    if (kind == 'reach') return current == 'limited' || current == 'unavailable' || current == 'offline';
    if (kind == 'engine') return current == 'offline';
    return false;
}

function update(map, id, kind, oldValue, newValue, now, mode, emit) {
    let ident = id + '/' + kind;
    let entry = map[ident];
    let bad = isBad(kind, newValue);
    // taken down on purpose: no recovery («restored» was told, 2026-12-24), and an outage not told yet is none any more
    if (kind == 'session' && newValue == 'idle') {
        if (entry && entry.open && !entry.notice) { entry.open = false; entry.last = now; }
        return;
    }
    // a session that is connecting or an internet that is being checked has not come back yet: neither state
    // closes an outage, or «down → checking → down» reads as a recovery and a blip
    let good = !bad && newValue != 'unknown' && newValue != '' && newValue != null &&
               newValue != 'connecting' && newValue != 'checking';
    if (bad) {
        // the 5 min window counts short blips; an outage still open keeps its start (audit r101 R03: limited → unavailable
        // → available over 10 min read as 200 s)
        if (!entry || (!entry.open && now - entry.window >= 300))
            entry = map[ident] = {id,kind,window:now,since:now,open:false,notice:false,blips:0,flapNotified:false,last:now};
        if (!entry.open) {
            entry.open = true;
            entry.since = now;
            entry.last = now;
            entry.level = newValue;
            if (mode == 'all') { emit('outage',kind,id,0,newValue); entry.notice = true; }
        } else if (entry.level != newValue && !entry.notice)
            entry.level = newValue;	/* not told yet: the notice names the state it is in now */
        else if (entry.level == 'limited' && newValue != 'limited' && entry.notice) {
            // whitelists told, now nothing at all: that is news of its own
            entry.level = newValue;
            emit('outage', kind, id, now - entry.since, newValue);
        }
        return;
    }
    if (!entry || !entry.open || !good) return;
    entry.open = false;
    entry.last = now;
    if (entry.notice) {
        if (mode != 'off') emit('recovery', kind, id, now - entry.since, entry.level);
        entry.notice = false;
    } else {
        entry.blips++;
        if (entry.blips >= 3 && !entry.flapNotified && mode == 'smart') {
            emit('flapping', kind, id, entry.blips);
            entry.flapNotified = true;
        }
    }
}

function flush(map, now, mode, threshold, emit) {
    for (let ident, entry in map) {
        if (!entry.open) {
            if (now - entry.last > 300) delete map[ident];
            continue;
        }
        // critical: the router's internet as a whole only, not a modem's own check (docs/BOT-NOTIFICATIONS-PLAN.md
        // step 7; audit r101 R02: a backup's reach was told in critical)
        if (entry.notice || mode == 'off' || (mode == 'critical' && !(entry.kind == 'reach' && entry.id == '-'))) continue;
        // a threshold per episode: a backup modem waits longer while the internet works through another channel
        if (now - entry.since < (type(threshold) == 'function' ? threshold(entry) : threshold)) continue;
        emit('outage', entry.kind, entry.id, now - entry.since, entry.level);
        entry.notice = true;
    }
}

// the restart's quiet is over (audit r101 R01): its ups and downs are forgotten, an outage still open stays and is told
// by flush() as any other
function settle(map) {
    for (let ident, entry in map)
        if (!entry.open) delete map[ident];
        else { entry.blips = 0; entry.flapNotified = false; }
}

// a state already bad when nothing was compared yet (the bot started, or the restart's quiet ended, with no internet):
// an episode from now, told after the usual wait
function seed(map, id, kind, current, now) {
    let entry = map[id + '/' + kind];
    if (isBad(kind, current) && !(entry && entry.open))
        update(map, id, kind, null, current, now, 'smart', () => null);
}

// a modem back on the list after its card was taken off it while unplugged: the poll has nothing to compare it with, and the
// episode opened when it left stayed open and said «unplugged for 10 min» of a modem that was back in half a minute (the
// owner, 2026-12-29). The state its open episodes hold, to be compared as any other; null when none is open
function away(map, id, now) {
    let was = null;
    for (let kind in ['present', 'session', 'reach'])
        if (map[id + '/' + kind]?.open) was = {...(was || now), [kind]:map[id + '/' + kind].level};
    return was;
}

// what a modem's state is compared with. One known by its port has a new id in another: its open episodes, and what else is
// kept by id, go along, else «unplugged for 2 min» came of an id no longer there and its return was never told (the owner,
// 2026-12-29). Once, on the first look that names the old id
function before(st, id, now) {
    let from = now.from, old = st.previous[id];
    if (!from || old?.from == from) return old || away(st.episodes, id, now);
    for (let kind in ['present', 'session', 'reach']) {
        let e = st.episodes[from + '/' + kind];
        if (e?.open) { e.id = id; st.episodes[id + '/' + kind] = e; }
        delete st.episodes[from + '/' + kind];
    }
    for (let m in [st.carried, st.stalledOpen])
        if (m?.[from]) { m[id] = m[from]; delete m[from]; }
    delete st.previous[from];
    return away(st.episodes, id, now) || old;
}

// a backup channel under a whitelist (the owner, 2026-11-27: the SMS came for the FM350 in backup, the bot said nothing): told
// after holdS of it as the SMS alerts are, its end after clearS of the whole internet with how long it lasted. paths: the
// engine's uplink paths ({device, name, role}); book: {device: {since, told, ok, name}}; returns [{on, device, name, secs}].
// A channel that became the main one under it is the reach episodes' (their own notice): its entry goes without a word; one
// that became the main with the whole internet back is told as a backup is (the owner, 2026-12-22). An entry told stays
// through the change of roles (audit of r70); reach: the router's own notice named this channel and will name its end
const WL_HOLD = {backup_not_ready:true, checking:true, down:true};
function whitelists(book, paths, now, holdS, clearS) {
    let out = [], seen = {};
    for (let p in paths) {
        if (!p.device) continue;
        seen[p.device] = true;
        let e = book[p.device];
        if (p.role == 'backup_limited') {
            if (!e) e = book[p.device] = {since:now, told:false, ok:null};
            e.name = p.name;
            e.ok = null;
            e.reach = false;	/* a backup now: its end is told here */
            if (!e.told && now - e.since >= holdS) { e.told = true; push(out, {on:true, device:p.device, name:p.name, secs:now - e.since}); }
        } else if (e && e.told && p.role == 'limited') {
            e.ok = null;	/* the main one now, the whitelist goes on */
        } else if (e && e.told && !(e.reach && p.role == 'carrying') && (p.role == 'backup_ready' || p.role == 'carrying')) {
            if (e.ok == null) e.ok = now;
            if (now - e.ok >= clearS) { push(out, {on:false, device:p.device, name:e.name, secs:e.ok - e.since}); delete book[p.device]; }
        } else if (e && !WL_HOLD[p.role])
            delete book[p.device];	/* nothing answers, or a check under way: the whitelist neither ends nor starts */
    }
    // gone: an untold one at once, a told one after an hour (the SMS alerts' memory)
    for (let d, e in book)
        if (!seen[d] && (!e.told || now - (e.ok || e.since) > 3600)) delete book[d];
    return out;
}

// ucode as pinned by OpenWrt 24.10 and 25.12 does not parse `export function` declarations
export { before, isBad, update, flush, settle, seed, whitelists };
