'use strict';
// The engine's picture: medvemodem status, devices, uplink and events read into the state, projected (safe.uc), and the
// view the pages are drawn from.
import * as fs from 'fs';
import * as log from 'log';
import * as ui from './ui.uc';
import * as lang from './lang.uc';
import * as daylog from './daylog.uc';
import { opaque, label, modem, uplink, stepWordKey, eventPair, reading } from './safe.uc';
import { BOT_VERSION, HOST, REFRESH_SECONDS, key, live, newCursor, state } from './conf.uc';
import { dayNote, phoneNotices, report, watchModemManager } from './notify.uc';
import { before as beforeOf, whitelists } from './episodes.uc';
import { caBands } from './ca.uc';
import { serviceTemps } from './router.uc';
import { gaveUp, healthFacts, modemFacts, phoneReading, uplinkFacts } from './facts.uc';

function disconnectBus() {
    if (state.bus) {
        try { state.bus.disconnect(); } catch (e) {}
    }
    state.bus = null;
    state.service = null;
    state.listener = null;
    state.busRetryAt = time() + 5;
}
function engineFailure(error, method) {
    // NOT_FOUND is an absent engine, not a broken ubusd socket. Retain our
    // published service and listener so LuCI remains able to diagnose it.
    let reason = '' + (error || 'ubus_no_reply');
    if (state.bus) {
        try { reason += ' ' + (state.bus.error() || ''); } catch (e) {}
    }
    // libubus's words (ubus_strerror): the engine answered and refused the call (an older engine without a
    // method, an argument it does not know) keeps the connection too; only a dead link reconnects
    let code = match(reason, /(PERMISSION_DENIED|permission denied|access denied)/i) ? 'acl_denied' :
               match(reason, /(method not found|invalid argument|not supported|parsing message)/i) ? 'engine_call_refused' :
               match(reason, /(NOT_FOUND|not found|object not found)/i) ? 'engine_not_found' :
               match(reason, /(broken pipe|connection refused|connection reset|disconnected|connection closed)/i) ? 'bus_disconnected' :
               match(reason, /(timed out|timeout)/i) ? 'engine_timeout' :
               'engine_call_failed';
    // ucode says «Invalid argument: Failed to resolve object name» both for a call it refused and for a ubusd
    // that went away (pinned 24.10 and 25.12): the link is asked directly — a live ubusd lists, even nothing
    if (code != 'bus_disconnected' && state.bus) {
        let alive = null;
        try { alive = state.bus.list(); } catch (e) {}	/* by name it is null for an absent engine too */
        if (alive == null) code = 'bus_disconnected';
    }
    if (state.busErrorLogged != code) {
        log.syslog(log.LOG_ERR, 'ubus_%s_%s', method, code);
        state.busErrorLogged = code;
    }
    // a slow engine is not a broken link: dropping the bus withdrew medvemodem.bot and LuCI read «не отвечает»
    // (review 2026-10-22, HANDOFF 199 item 10)
    if (code != 'engine_not_found' && code != 'acl_denied' && code != 'engine_call_refused' && code != 'engine_timeout') disconnectBus();
    if (state.engine != 'offline') { report('engine', null, state.engine, 'offline'); dayNote('svc', 'down'); }
    state.engine = 'offline';
    state.engineError = code;
}
// the services' memory and restarts from the engine's status: numbers and flags only
function serviceMem(r) {
    let m = {};
    if (type(r?.self?.rss_kb) == 'int') m.engine = {rss_kb:r.self.rss_kb};
    // the engine's own respawns and the bot's restarts, as the engine counted them (the owner, 2026-10-31)
    let me = r?.services?.medvemodem, bot = r?.services?.bot;
    if (m.engine && type(me?.restarts_24h) == 'int') m.engine.restarts_24h = me.restarts_24h;
    if (type(bot?.restarts_24h) == 'int') m.bot = {restarts_24h:bot.restarts_24h};
    // why the service last started (the owner, 2026-12-21): a known word, the run before it and its version
    let st = me?.start;
    if (m.engine && st?.why in ['boot', 'update', 'restart', 'crash'])
        m.engine.start = {why:st.why, ran_s:type(st.ran_s) == 'int' ? st.ran_s : null,
                          from:type(st.from) == 'string' && match(st.from, /^[0-9A-Za-z._-]{1,31}$/) ? st.from : null};
    for (let k in ['modemmanager', 'qmodem']) {
        let e = r?.services?.[k];
        if (type(e) != 'object') continue;
        m[k] = {running:e.running === true, rss_kb:type(e.rss_kb) == 'int' ? e.rss_kb : null,
                restarts_24h:type(e.restarts_24h) == 'int' ? e.restarts_24h : 0};
    }
    return m;
}
function botRssKb() {
    let v = match(fs.readfile('/proc/self/status', 4096) || '', /VmRSS:[ \t]*([0-9]+)/);
    return v ? int(v[1]) : null;
}
function refreshStatus() {
    if (!state.bus || time() - state.last.status < REFRESH_SECONDS) return;
    state.last.status = time();
    try {
        let r = state.bus.call('medvemodem', 'status', {});
        if (!r) die('ubus_no_reply');
        // Only a minimal status projection; never cache the raw reply.
        let prev = state.cache.status, next = {version:label(r.version), uptime:type(r.uptime) == 'int' ? r.uptime : 0, devices:r.devices || 0,
                                               mem:serviceMem(r), temps:serviceTemps(r), health:healthFacts(r)};
        // the engine restarted or was updated while the bot ran: quiet for 2 min, then one summary (plan step 3);
        // at the bot's own start the greeting says it
        if (prev && (next.version != prev.version || next.uptime + REFRESH_SECONDS < prev.uptime)) {
            state.quietUntil = time() + 120;
            state.settled = false;
            state.restartInfo = {updated:next.version != prev.version, version:next.version};
            dayNote('svc', 'restarted');
            state.episodes = {};
        } else if (!prev && next.uptime < 120) state.quietUntil = time() + 120 - next.uptime;
        state.cache.status = next;
    } catch (e) {
        engineFailure(e, 'status');
    }
    watchModemManager();
}
function refreshDevices() {
    if (!state.bus || time() - state.last.devices < REFRESH_SECONDS) return;
    state.last.devices = time();
    let response;
    try { response = state.bus.call('medvemodem', 'devices', {absent:true}); if (!response) die('ubus_no_reply'); }
    catch (e) {
        engineFailure(e, 'devices'); return;
    }
    if (state.engine == 'offline') report('engine', null, 'offline', 'ok');
    state.engine = 'ok'; state.engineError = null; state.busErrorLogged = null;
    let ids = [], projected = {}, rawMap = {}, rank = {};
    let priorEvents = state.lastEventMarkers || {};
    let blips = [];
    let nextEvents = {};
    for (let d in (response.devices || [])) {
        if (length(ids) >= 32) break;
        if (!d || type(d.device_id) != 'string') continue;
        let safe = modem(d, key);
        if (!safe) continue;
        safe.ca = caBands(d); safe.facts = modemFacts(d).facts; safe.gave_up = gaveUp(d);
        phoneNotices(d.device_id, safe.name, phoneReading(safe, d).phone, safe.uplink.role == 'carrying');
        let id = d.device_id;
        // without ModemManager: the engine's last reading (at most a minute old; a web modem's page asked at most once a
        // minute, an AT port never: kept), as the dashboard reads it
        let ctl = d.owner?.control;
        if (safe.present && !d.modemmanager && !safe.frozen && ctl && ctl != 'modemmanager' && ctl != 'none' && ctl != 'unresolved') {
            let r = null;
            try { r = state.bus.call('medvemodem', 'metrics', {id:id, kept:true, max_age_ms:60000}); } catch (e) { r = null; }
            if (type(r?.metrics) == 'object') reading(safe, r.metrics);
        }
        push(ids, id);
        projected[id] = safe; state.deviceSafe[id] ??= safe;	/* a new id has a name in this look's notices */
        // the order of «Модемы» and the status (the owner, 2026-10-30: «китайский первым, хотя должен первым быть основной»):
        // the one carrying the traffic, then by the channel priority (the interface metric), the rest after
        let metric = d.connection?.metric;
        rank[id] = d.uplink?.role == 'carrying' ? -1 : type(metric) == 'int' ? metric : 1e9;
        // the main channel is remembered for a while: a main modem pulled out loses the role before its outage is told,
        // and was then told as a backup or not at all (the owner, 2026-11-16: «бот вообще молчал о происходящем»)
        if (d.uplink?.role == 'carrying') state.carried[id] = time();
        // Retain ONLY state machine attributes in memory; no MM object/ICCID.
        // the engine's USB counters and its watch's state: a drop shorter than a poll and a recovery that ran out of steps
        // (a field report, 2026-12-12: a hub's 1 s drops and 16 h without a connection, both unsaid)
        let st = d.stability || {}, hs = d.health?.state;
        rawMap[id] = {present:safe.present, session:safe.session.state,
                      reach:safe.uplink.reach, quota:safe.quota.state,
                      drops:(type(st.physical_disconnects) == 'int' ? st.physical_disconnects : 0) +
                            (type(st.usb_reenumerations) == 'int' ? st.usb_reenumerations : 0),
                      gen:type(d.generation) == 'int' ? d.generation : null, from:type(d.moved_from) == 'string' && d.moved_from != id ? d.moved_from : null,
                      health:safe.gave_up ? 'stalled' : hs == 'stalled' ? 'watching' :	/* told by the engine's episode only */
                             type(hs) == 'string' && match(hs, /^[a-z]{1,16}$/) ? hs : null};
        let before = beforeOf(state, id, rawMap[id]);
        if (!state.stalledOpen) state.stalledOpen = {};
        if (before) {
            for (let field, kind in {present:'present',session:'session',reach:'reach',quota:'quota'})
                if (before[field] != rawMap[id][field]) report(kind,id,before[field],rawMap[id][field]);
            // gone and back between two polls: the present episode never saw it
            // by the attach number first: the drop counters are a sliding window, an old drop leaving it as a new one
            // comes keeps the sum (the r52 audit)
            if (before.present && rawMap[id].present &&
                (type(before.gen) == 'int' && type(rawMap[id].gen) == 'int' ? rawMap[id].gen > before.gen :
                 type(before.drops) == 'int' && rawMap[id].drops > before.drops))
                push(blips, id);
            // a recovery that ran out of steps is said once, and its end once the modem is fine again, through
            // «watching» too (the r52 audit: stalled → watching → ok said nothing)
            if (rawMap[id].health == 'stalled' && before.health != 'stalled') {
                state.stalledOpen[id] = true;
                report('stalled', id, before.health, 'stalled', safe.gave_up);
            } else if (rawMap[id].health == 'ok' && rawMap[id].present && state.stalledOpen[id] &&
                       (rawMap[id].session == 'connected' || rawMap[id].reach == 'ok')) {
                delete state.stalledOpen[id];
                report('stalled', id, before.health, 'ok');
            }
            // a modem gone from USB is a failure of the day too («За сутки»), whatever the notices say
            if (before.present && !rawMap[id].present && state.baseline) dayNote('usb', 'gone');
        } else if (safe.gave_up) {	/* given up while the bot was away: told on the next look; before that: its end only */
            if (safe.gave_up.at > (state.awayAt || 0)) rawMap[id].health = 'watching'; else state.stalledOpen[id] = true;
        }
        // r50 last_event is a cheap change indicator in the devices reply.
        // A first snapshot establishes a baseline; only changes fetch events.
        let last = d.last_event || {};
        let mark = type(last.m) == 'int' ? '' + last.m : null;
        if (mark) {
            nextEvents[id] = mark;
            // Read the first journal immediately, even on the initial device
            // snapshot. It builds the dedupe history without sending old alerts;
            // the next increment of last_event.m is then treated as a new event.
            if (!priorEvents[id] && length(keys(state.pendingIds)) < 64) {
                state.pendingIds[id] = true;
            }
            if (priorEvents[id] && priorEvents[id] != mark && length(keys(state.pendingIds)) < 64) {
                state.pendingIds[id] = true;
                if (!state.eventFloors) state.eventFloors = {};
                state.eventFloors[id] = int(priorEvents[id]);
            }
        }
        // Ubus notifications remain a faster signal when available.
    }
    let order = {};
    for (let i = 0; i < length(ids); i++) order[ids[i]] = i;
    ids = sort(ids, (a, b) => rank[a] != rank[b] ? (rank[a] < rank[b] ? -1 : 1) : order[a] - order[b]);
    for (let id, old in state.previous) {
        if (old.present && !rawMap[id]) report('present', id, true, false);
    }
    // two modems of one name: the USB port tells them apart, as «Порты и устройства» does (plan step 5)
    let seenNames = {};
    for (let id in ids) seenNames[projected[id].name] = (seenNames[projected[id].name] || 0) + 1;
    let nth = {};
    for (let id in ids) {
        let n = projected[id].name;
        if (seenNames[n] < 2) continue;
        nth[n] = (nth[n] || 0) + 1;
        projected[id].name = label(n + ' (' + (projected[id].port ? lang.T('USB port ', 'USB-порт ') + projected[id].port : '№' + nth[n]) + ')');
    }
    state.deviceIds = ids;
    state.deviceSafe = projected;
    // several modems at once (a hub, its power): one message
    if (length(blips)) report('usbblip', null, null, blips);
    state.devicesReadAt = time();
    state.previous = rawMap;
    state.lastEventMarkers = nextEvents;
    // Avoid unbounded growth across repeated USB re-enumerations: every map keyed by modem drops the modems gone (the
    // first-read marks, audit 13.5; the reads due and their floors, the r54 audit: a modem gone before its journal was
    // read kept its slot of the 64, and after 64 such no new modem's journal was read)
    for (let m in [state.last.events, state.historyReady, state.carried, state.stalledOpen, state.pendingIds, state.eventFloors])
        for (let id in keys(m || {}))
            if (!projected[id]) delete m[id];
    state.baseline = true;
}
function refreshUplink() {
    if (!state.bus || time() - state.last.uplink < REFRESH_SECONDS) return;
    state.last.uplink = time();
    try {
        let raw = state.bus.call('medvemodem', 'uplink', {});
        if (!raw) die('ubus_no_reply');
        let next = uplink(raw), more = uplinkFacts(raw);
        state.uplinksNow = next; state.rates = more.rates; state.dnsWarn = more.dns; state.phones = more.phones;
        // a channel by its modem's name, as every page has it: the engine names a modem's channel by its id, and the
        // notices said «wwan1 → wwan0» (the owner's r70, 2026-12-23)
        for (let p in next.paths) { p.name = state.deviceSafe?.[p.id]?.name || p.name; phoneNotices('dev:' + p.device, more.phones[p.device]?.model || p.name || p.device, more.phones[p.device], p.role == 'carrying'); }
        if (next.carrier) {
            let on = filter(next.paths, (p) => p.device == next.carrier.device)[0] || next.carrier;
            next.carrier.name = ui.channelName({devices:state.deviceSafe}, {...on, name:next.carrier.name || on.name});
        }
        if (next.wlmode) next.wlmode.manager = more.manager;
        if (state.uplinkBaseline && state.uplinks.internet != next.internet)
            report('reach', null, state.uplinks.internet, next.internet);
        // Track failover from safe carrier identity, never raw detail strings.
        // against the last channel that carried the traffic, not the last reading: a moment without one between the two
        // (the main modem pulled out, the backup's route not yet up) lost the switch (the owner, 2026-11-16)
        let was = state.lastCarrier;
        // by the modem and its device, not by the name: one learnt later is no switch
        let moved = !!was && !!next.carrier && (was.device != next.carrier.device || !!was.id && !!next.carrier.id && was.id != next.carrier.id);
        if (state.uplinkBaseline && moved) {
            // why the old one lost the traffic, as its path says now (the owner's proofreading, 2026-11-27)
            let left = filter(next.paths, (p) => p.device == was.device)[0];
            let why = !left || left.role == 'backup_not_ready' || left.role == 'down' ? 'down' :
                      left.role == 'backup_limited' ? 'whitelist' : null;
            report('failover', null, was.name || was.device, next.carrier.name || next.carrier.device, why);
        }
        if (state.uplinkBaseline && moved)
            dayNote('main', 'switch');
        if (next.carrier) state.lastCarrier = {device:next.carrier.device, name:next.carrier.name, id:next.carrier.id};
        // the backups under a whitelist, after the SMS alerts' minutes (medvemodem.alerts whitelist_min, clear_min)
        if (state.uplinkBaseline) {
            if (!state.wlBook) state.wlBook = {};
            if (!state.wlMin || time() - state.wlMin.at > 300) {
                let c = newCursor(), m = int(c.get('medvemodem', 'alerts', 'whitelist_min') || 15), k = int(c.get('medvemodem', 'alerts', 'clear_min') || 3);
                state.wlMin = {at:time(), hold:(m > 0 && m <= 1440 ? m : 15) * 60, clear:(k > 0 && k <= 1440 ? k : 3) * 60};
            }
            for (let ev in whitelists(state.wlBook, next.paths, time(), state.wlMin.hold, state.wlMin.clear)) {
                let p = filter(next.paths, (x) => x.device == ev.device)[0];
                ev.name = ev.name || (p?.id ? state.deviceSafe?.[p.id]?.name : null);
                report('wlbackup', p?.id || null, null, ev);
            }
        }
        // spec §44: the whitelist mode turned on or off, or its server moved
        let w0 = state.uplinks?.wlmode, w1 = next.wlmode;
        // and the LAN taken out of the tunnel while it is on (a site of the probe list seen in it, FR-1.0d)
        if (state.uplinkBaseline && w1 && (!!w0?.on != !!w1.on || (w1.on && w0?.on && w1.server && w1.server != state.wlServer) ||
                                           (w1.on && w0?.on && w1.whole_refused == 'leak' && w0.whole_refused != 'leak') ||
                                           // no server answers any more: the LAN taken out; one does again: back in (the owner, 2026-12-26)
                                           (w1.on && w0?.on && w1.whole_refused == 'no_server' && w0.whole_refused != 'no_server') ||
                                           (w1.on && w0?.on && w0.whole_refused == 'no_server' && !w1.whole_refused)))
            report('wlmode', null, w0?.on ? 'on' : 'off', {...w1, was:w0?.on ? state.wlServer : null,
                                                               named:!!w0?.on && !state.wlServer,
                                                               lost:!!w0?.on && w1.whole_refused == 'no_server' && w0.whole_refused != 'no_server',
                                                               answered:!!w0?.on && w0.whole_refused == 'no_server' && !w1.whole_refused});
        // the last proxy known: one named a reading later, or after a reading without a name, is news only when it is another
        state.wlServer = w1?.on ? w1.server || (w0?.on ? state.wlServer : null) : null;
        state.uplinks = next;
        state.uplinkBaseline = true;
        if (next.internet == 'available' || next.internet == 'limited' || next.internet == 'unavailable') dayNote('net', next.internet);
        // the modems that do not carry the default route: live.routes to Telegram of their own when the main one fails
        let links = [];
        for (let p in next.paths)
            if (p.device && (!next.carrier || p.device != next.carrier.device))
                // an unnamed modem by the name its card has (model, product), not by its device (the owner, 2026-11-16:
                // «часть модемов без названий» in the bot page's routes: «через модем eth1»)
                push(links, {device:p.device, name:p.name || (p.id ? state.deviceSafe?.[p.id]?.name : null) || null, role:p.role});
        let linkKey = join(',', map(links, (l) => l.device + '=' + l.role));
        if (linkKey != state.linkKey) { state.links = links; state.linkKey = linkKey; state.lastRouteRefresh = 0; }
    } catch (e) {
        engineFailure(e, 'uplink');
    }
}
function refreshEvents() {
    if (!state.bus) return;
    for (let id in state.deviceIds) {
        if (!state.pendingIds[id] || time() - (state.last.events[id] || 0) < REFRESH_SECONDS) continue;
        state.last.events[id] = time();
        delete state.pendingIds[id];
        let firstRead = !state.historyReady[id];
        try {
            let answer = state.bus.call('medvemodem','events',{id,limit:64});
            if (!answer) die('ubus_no_reply');
            for (let e in (answer.events || [])) {
                // Only fixed enum; NEVER persist or emit untrusted detail.
                if (!e || type(e.kind) != 'string') continue;
                // Never replay old journal entries on the first r50 marker change.
                if (state.eventFloors && type(state.eventFloors[id]) == 'int' &&
                    type(e.m) == 'int' && e.m <= state.eventFloors[id]) continue;
                let name = e.kind;
                // both words kept: /events says them in the language of the moment it is read; the why only from the
                // engine's closed lists (eventPair), never the raw detail: it can contain PII or SMS
                // r33: the watch after a SIM change, told as it ends (never the first batch: an old change is not news);
                // not an /events line (no title there)
                if (name == 'sim-watch' || name == 'fastboot-exit' || name == 'ttl-foreign' || name == 'ttl-in-low') {
                    let sw = opaque(key, id + ':' + e.m + ':' + e.t + ':' + name);
                    if (!state.seen[sw]) { state.seen[sw] = time(); if (!firstRead) report(name == 'sim-watch' ? 'simwatch' : name == 'fastboot-exit' ? 'fastboot' : name == 'ttl-in-low' ? 'ttlinlow' : 'ttlforeign', id, null, e.detail); }
                    continue;
                }
                let summary = eventPair(name, e.detail);
                if (!summary) continue;
                let fp = opaque(key, id + ':' + e.m + ':' + e.t + ':' + name);
                if (state.seen[fp]) continue;
                state.seen[fp] = time();
                // /events: the engine's time of the event, the modem's name, the why in words
                if (length(state.cache.events) >= 64) shift(state.cache.events);
                push(state.cache.events, {t:type(e.t) == 'int' ? e.t : null, summary,
                                          name:state.deviceSafe[id] ? state.deviceSafe[id].name : null});
                // the step after which a link came back, for «Связь восстановилась после шага …» (only the engine's closed list of levels)
                if (name == 'recovery-end' && type(e.detail) == 'string') {
                    let step = match(e.detail, /^([a-z-]{1,12}) succeeded/);
                    if (step && stepWordKey(step[1]) && type(e.t) == 'int') {
                        // only a recent step is told; an old one (a modem gone since) is forgotten here
                        for (let k, v in state.fixed) if (e.t - v.t > 3600) delete state.fixed[k];
                        state.fixed[id] = {step:step[1], t:e.t};
                    }
                }
                // Never replay the initial journal batch as new alerts. Sessions and recovery are not told one entry
                // each (four «Сессия подключена» after a restart, 26.10): the episodes say them as one situation
                // (docs/BOT-NOTIFICATIONS-PLAN.md step 1); the quota is told as it comes.
                // the quota is told once, by its state (report 'quota'); its journal entry only goes to /events (audit r117
                // B02: both told it, in two wordings)
            }
            state.historyReady[id] = true;
            if (state.eventFloors) delete state.eventFloors[id];
        } catch (e) {
            // read again on a later tick: dropped, its events waited for the next change of its marker (the r54 audit)
            state.pendingIds[id] = true;
            engineFailure(e, 'events');
            break;
        }
    }
    // Compact bounded dedupe window; flash snapshot stores only opaque keys.
    for (let keyName, at in state.seen)
        if (time() - at > 7200) delete state.seen[keyName];
    let seenKeys = keys(state.seen);
    while (length(seenKeys) > 512) delete state.seen[shift(seenKeys)];
}
function view() {
    let proxies = 0, proxyNames = [], proxyTitles = {};
    for (let r in live.routes) if (r.proxy) { proxies++; push(proxyNames, r.name); if (r.title) proxyTitles[r.name] = r.title; }
    return {host:HOST, ids:state.deviceIds, devices:state.deviceSafe, uplinks:state.uplinks,
            route:length(live.routes) ? live.routes[state.tiers.poll % length(live.routes)] : null, proxies, proxyNames, proxyTitles, tunnel:state.tunnelBy.poll, routeErrors:state.routeErrors,
            rates:state.rates, phones:state.phones, dns:state.dnsWarn, health:state.cache.status?.health, engine:state.engine, version:(state.cache.status || {}).version, temps:state.cache.status?.temps?.modems || {}, bot_version:BOT_VERSION,
            mem:{...((state.cache.status || {}).mem || {}), bot:{...(((state.cache.status || {}).mem || {}).bot || {}), rss_kb:botRssKb()}},
            day:daylog.summary(state.daylog, time())};
}
// an answer reads the engine again if its picture is older than a few seconds: «Обновить» must mean it
function freshen() {
    if (!state.bus) return;
    if (time() - state.last.devices >= 5) { state.last.devices = 0; refreshDevices(); }
    if (time() - state.last.uplink >= 5) { state.last.uplink = 0; refreshUplink(); }
}
function idByKey(short) {
    for (let id in state.deviceIds)
        if (ui.shortKey(state.deviceSafe[id]) == short) return id;
    return null;
}

export { disconnectBus, freshen, idByKey, refreshDevices, refreshEvents, refreshStatus, refreshUplink, view };
