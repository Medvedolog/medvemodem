'use strict';
// Notifications: incidents (episodes.uc) with what the internet does meanwhile, quotas, failovers, ModemManager's and
// QModem's restarts, the day's log.
import * as fs from 'fs';
import * as log from 'log';
import * as ui from './ui.uc';
import * as lang from './lang.uc';
import * as daylog from './daylog.uc';
import { opaque, stepWord } from './safe.uc';
import { gaveUpText, phoneWatch } from './facts.uc';
import { update as updateEpisode } from './episodes.uc';
import { DAYLOG_FILE, PROC, key, live, noticeOn, state } from './conf.uc';
import { enqueue } from './queue.uc';

// a modem that does not carry the internet while the internet works through another channel (plan step 4)
function internetUp() {
    let i = state.uplinks.internet;
    return i == 'available' || i == 'up' || i == 'ok';
}
function isBackup(id) {
    let d = id ? state.deviceSafe[id] : null;
    // the main channel of the last 30 min stays the main one for its outage (pulled out, it carries nothing any more)
    if (id && state.carried?.[id] && time() - state.carried[id] < 1800) return false;
    return !!d && d.uplink.role != 'carrying';
}
// an episode waits 90 s before it is told; a backup modem 10 min while the internet works (mode «all»: 90 s for all)
function episodeWait(entry) {
    // not on the list: its card was taken off it, or it is in another port under a new id; told if it comes back still down
    if (entry.id != '-' && !state.deviceSafe[entry.id]) return 1e9;
    return live.mode != 'all' && (entry.kind == 'session' || entry.kind == 'present' || entry.kind == 'reach') &&
           entry.id != '-' && isBackup(entry.id) && internetUp() ? 600 : 90;
}
// the channel that carries the router's internet now, whole or under a whitelist: its path, or null
function mainPath() {
    let u = state.uplinksNow || state.uplinks, c = u?.carrier?.device;	/* the reading under way, when one is */
    let p = filter(u?.paths || [], (p) => c ? p.device == c : p.role == 'carrying' || p.role == 'limited')[0];
    return p && !p.id && c && u.carrier.name ? {...p, name:u.carrier.name} : p;
}
function pathName(p) { return ui.channelName({devices:state.deviceSafe, uplinks:state.uplinks}, p); }
function incidentMessage(action, kind, id, count, level) {
    let d = id ? state.deviceSafe[id] : null;
    let name = d ? d.name : null;	/* null: the router itself */
    // the main channel says its operator and network: «T99 дача (МТС, LTE)»
    if (d && action == 'outage' && !isBackup(id) && length(d.operator)) {
        let tech = ui.techWords(d.access_tech);
        name += ' (' + d.operator + (tech ? ', ' + tech : '') + ')';
    }
    // a whitelist on the main channel: which one it is, and the backups under one already (the owner, 2026-12-22)
    let wl = kind == 'reach' && level == 'limited' && !d, mp = wl ? mainPath() : null, also = [];
    if (mp) {
        let m = mp.id ? state.deviceSafe[mp.id] : null;
        name = pathName(mp) + (length(m?.operator) ? ' (' + m.operator + ')' : '') + lang.T(' (main)', ' — основной канал');
    }
    if (!state.wlBook) state.wlBook = {};
    // the main one is remembered as told: a backup later, its end is still said (audit of r70)
    // its end is this very notice: nothing is left to say of it
    if (mp?.device && action == 'recovery') delete state.wlBook[mp.device];
    else if (mp?.device) state.wlBook[mp.device] = {since:state.wlBook[mp.device]?.since || time(), told:true, ok:null, name:pathName(mp), reach:true};
    // the backups' own end is not said in «important only»: neither is their start
    if (wl && action == 'outage' && live.mode != 'critical' && noticeOn('whitelist'))
        for (let p in ((state.uplinksNow || state.uplinks)?.paths || []))
            if (p.device && p.role == 'backup_limited') {
                push(also, pathName(p));
                // said here: its own notice is only of the end
                state.wlBook[p.device] = {since:state.wlBook[p.device]?.since || time(), told:true, ok:null, name:pathName(p)};
            }
    let carrier = state.uplinks.carrier, via = carrier ? (carrier.name || carrier.device) : null;
    if (d && carrier && (carrier.device == d.session.device || carrier.name == d.name)) via = null;	/* not through itself */
    let fix = id ? state.fixed[id] : null;
    let ready = filter(state.uplinks.paths || [], (p) => p.role == 'backup_ready');
    let ctx = {backup:isBackup(id), via, internet:state.uplinks.internet, fixing:!!d && d.recovery == 'running',
               switchOff:state.uplinks.switch_off === true && length(ready) > 0 ? (ready[0].name || ready[0].device) : null,
               fixed:action == 'recovery' && fix && time() - fix.t <= count + 180 ? stepWord(fix.step) : null};
    // the backup modems switched off on the settings page: nothing of them while the internet goes another way
    if (ctx.backup && !noticeOn('backup') && internetUp()) return;
    let text = ui.notice(action, kind, name, count, level, ctx);
    if (text && length(also)) text += '\n' + lang.T('Whitelists on the backups too: ', 'Белые списки и на резервных каналах: ') + join(', ', also) + '.';
    // an alert has a sound when the internet suffered; good news and a backup's flaps come quietly
    let quiet = action == 'recovery' || ((action == 'flapping' || action == 'outage') && ctx.backup && internetUp());
    // «the internet is gone» rings in quiet hours too (events.quiet_urgent)
    let critical = !quiet && action != 'recovery' && (kind == 'reach' || kind == 'engine') && (!id || id == '-');
    if (text) enqueue(text, action == 'recovery' ? 'info' : 'warning', quiet ? {silent:true} : critical ? {critical:true} : null);
}
// r33: the engine's watch after an eSIM profile or a SIM slot change ("sim-watch", its closed list: a state and a generation);
// the way back stays on the modem page, the bot never switches
const SIMWATCH = {online:['After the SIM change the modem is online%s.', 'После смены SIM модем в сети%s, интернет есть.'],
    'no-data-2G':['After the SIM change the modem found only 2G and has no internet: the profile or the SIM may have no data service, or there is no 4G here.',
                  'После смены SIM модем подключился только к 2G, интернета нет. Возможно, на SIM-карте или в профиле не подключена передача данных либо здесь нет покрытия 4G.'],
    'no-data':['After the SIM change the modem is registered%s but has no internet: the profile or the SIM may have no data service, or the APN is wrong.',
               'После смены SIM модем зарегистрирован в сети%s, но интернета нет. Возможно, на SIM-карте или в профиле не подключена передача данных либо указана неверная точка доступа (APN).'],
    denied:['After the SIM change the network refused the registration: the profile or the SIM may be blocked or not activated.',
            'После смены SIM сеть отказала в регистрации — возможно, SIM-карта или профиль заблокированы либо не активированы.'],
    'no-sim':['After the SIM change the modem does not see a SIM: the slot may be empty or the eSIM has no active profile.',
              'После смены SIM модем не видит SIM-карту — возможно, слот пуст или на eSIM нет активного профиля.'],
    searching:['After the SIM change the modem has not found a network in 3 minutes.', 'После смены SIM модем за 3 минуты не нашёл сеть.'],
    unknown:['After the SIM change the modem\'s state after 3 minutes is unknown.', 'После смены SIM за 3 минуты не удалось определить состояние модема.']};
function simwatchText(detail) {
    let m = match(type(detail) == 'string' ? detail : '', /^(online|no-data|denied|searching|no-sim|unknown)( (2G|3G|LTE|5G))?$/);
    if (!m) return null;
    let w = SIMWATCH[m[1] == 'no-data' && m[3] == '2G' ? 'no-data-2G' : m[1]], tech = m[3] ? ' (' + m[3] + ')' : '';
    let text = sprintf(lang.T(w[0], w[1]), tech);
    return m[1] == 'online' ? text : text + lang.T(' The previous profile or slot can be restored on the modem page under the “SIM” tab.',
                                                   ' Вернуть прежний профиль или слот можно на странице модема во вкладке «SIM».');
}
// R14: a modem the engine brought out of its fastboot loader (the owner, 2026-12-01: «надо оповещать пользователя о таком
// восстановлении»); the engine's closed details only. The sending and a refused try stay in the journal
const FASTBOOT = {
    back:['The modem was stuck in its fastboot loader (as after a power-up in some M.2 slots); MedveModem restarted it and it is back as a modem.',
          'Модем остался в режиме загрузчика fastboot (так бывает после включения в некоторых слотах M.2). MedveModem перезапустил его — модем снова работает.'],
    'gave-up':['The modem is stuck in its fastboot loader and did not leave it after 3 restarts. Check the M.2 slot or adapter (pin 67) and the power.',
               'Модем остался в режиме загрузчика fastboot даже после 3 перезапусков. Проверьте слот или переходник M.2 (контакт 67) и питание.'],
    off:['The modem is in its fastboot loader; leaving it is turned off (fastboot_exit 0), so it stays there.',
         'Модем в режиме загрузчика fastboot. Автовыход отключён (fastboot_exit 0), перезапуск не выполняется.'],
    busy:['The modem is in its fastboot loader and another program holds it (flashing?): MedveModem leaves it alone.',
          'Модем в режиме загрузчика fastboot, но занят другой программой (возможно, идёт прошивка). MedveModem его не трогает.']};
function fastbootText(detail) {
    let k = type(detail) == 'string' ? (match(detail, /^back ([0-9a-f]{4}:[0-9a-f]{4}|\?)$/) ? 'back' : detail) : '';
    return FASTBOOT[k] ? lang.T(FASTBOOT[k][0], FASTBOOT[k][1]) : null;
}
// a TTL rule of the operator's own on a modem's device (the owner, 2026-12-02): its file and value, nothing else of the detail
function ttlForeignText(detail) {
    let m = match(type(detail) == 'string' ? detail : '', /^([A-Za-z0-9_.\/ -]{1,80}) ([0-9]{1,3})$/);
    if (!m) return null;
    return sprintf(lang.T('A TTL rule not from MedveModem is set for this modem: %s (TTL %s). Tick “Force TTL” on the modem page and remove that rule: MedveModem follows the modem when its network device changes.',
                          'Для модема задано стороннее правило TTL: %s (TTL %s). Включите «Фиксировать TTL» на странице модема и удалите это правило — MedveModem применяет TTL к самому модему, даже если у него сменится сетевое устройство.'), m[1], m[2]);
}
// the operator sends TTL 1 down (the owner, 2026-12-06, MTS): the router online, the LAN not; only the number is read
function ttlInLowText(detail) {
    let m = match(type(detail) == 'string' ? detail : '', /^([0-9]{1,3})$/);
    if (!m) return null;
    return sprintf(lang.T('The operator sets TTL %s on incoming packets: the router is online, the devices are not (sharing is limited by the operator). “Raise the TTL of incoming packets” in the modem\'s settings works around it.',
                          'Оператор задаёт входящим пакетам TTL %s: роутер в сети, устройства — нет (раздача ограничена). Обойти это можно в настройках модема: «Увеличивать TTL входящих пакетов».'), m[1]);
}
function report(kind, id, previous, current, why) {
    if (!state.baseline || !noticeOn('enabled') || live.mode == 'off') return;
    // the first 2 min after the engine (re)started: every modem comes up again, one summary says it (plan step 3)
    // the restart's quiet holds the messages, not the accounting (audit r101 R01): an outage that begins in it and goes on
    // is told when it ends
    let quietNow = time() < state.quietUntil;
    // a backup's whitelist is told by its own notice (wlbackup, after the SMS alerts' minutes), not as a reach episode too
    if (kind == 'reach' && id && id != '-' && current == 'limited' && (isBackup(id) || mainPath()?.id == id)) current = 'unknown';
    if (kind == 'present' || kind == 'session' || kind == 'reach' || kind == 'engine') {
        updateEpisode(state.episodes, id || '-', kind, previous, current, time(), live.mode, quietNow ? () => null : incidentMessage);
        return;
    }
    if (kind == 'wlmode') {
        if (quietNow || live.mode == 'off' || live.mode == 'critical') return;
        enqueue(ui.wlmodeText(current), 'warning', null);
        return;
    }
    // a backup channel under a whitelist, told as the SMS alerts are (the owner, 2026-11-27); quietly: the internet works
    if (kind == 'wlbackup') {
        if (quietNow || live.mode == 'critical' || !noticeOn('whitelist')) return;
        enqueue(ui.backupWlText(current, !!(id && state.deviceSafe[id])), current.on ? 'warning' : 'info', {silent:true});
        return;
    }
    // after a SIM change the admin made: told even in the restart's quiet, quietly when the modem is online
    if (kind == 'simwatch') {
        let msg = live.mode == 'critical' ? null : simwatchText(current), name = id && state.deviceSafe[id] ? state.deviceSafe[id].name : null;
        let ok = match(current, /^online/) != null;
        if (msg) enqueue(name ? msg + ' · ' + name : msg, ok ? 'info' : 'warning', ok ? {silent:true} : null);
        return;
    }
    if (kind == 'ttlforeign') {
        let msg = live.mode == 'critical' ? null : ttlForeignText(current), name = id && state.deviceSafe[id] ? state.deviceSafe[id].name : null;
        if (msg) enqueue(name ? msg + ' · ' + name : msg, 'info', {silent:true});
        return;
    }
    // the LAN without internet while the router has it: a warning, in the critical mode too
    if (kind == 'ttlinlow') {
        let msg = ttlInLowText(current), name = id && state.deviceSafe[id] ? state.deviceSafe[id].name : null;
        if (msg) enqueue(name ? msg + ' · ' + name : msg, 'warning', null);
        return;
    }
    // gone from USB and back between two polls; several at once: a hub or its power
    if (kind == 'usbblip') {
        if (quietNow || live.mode == 'critical') return;
        let names = filter(map(current, (i) => state.deviceSafe[i]?.name), (n) => n);
        if (!length(names)) return;
        let fp = opaque(key, 'usbblip:' + join(',', sort(slice(current))));	// by id: two modems may share a name
        if (state.seen[fp] && time() - state.seen[fp] < 600) return;
        state.seen[fp] = time();
        let q = map(names, (n) => '«' + n + '»');
        enqueue('🔌 ' + (length(names) == 1 ?
            sprintf(lang.T('%s dropped off USB for a moment and came back. If it repeats, check the power, the cable or the hub.',
                           '%s на миг пропадал с USB и вернулся. Если это повторяется, проверьте питание, кабель или хаб.'), q[0]) :
            sprintf(lang.T('Several modems dropped off USB at once and came back: %s. It looks like the USB hub or a power sag.',
                           'Несколько модемов разом пропадали с USB и вернулись: %s. Похоже на сбой USB-хаба или просадку питания.'), join(', ', q))),
            'warning', null);
        return;
    }
    // the engine's watch ran out of steps for a modem, and its end; once each
    if (kind == 'stalled') {
        let name = id && state.deviceSafe[id] ? state.deviceSafe[id].name : null;
        if (!name || !noticeOn('recovery') || live.mode == 'critical' && current != 'stalled') return;
        if (current == 'stalled' && state.deviceSafe[id].facts?.why?.reason == 'modem-offline')
            enqueue('❌ ' + sprintf(lang.T('“%s” is on, but it has no internet connection of its own. Open the modem\'s web page and check mobile data, the balance and the data limit.',
                                           'Модем «%s» работает, но сам не подключён к интернету. Откройте его веб-интерфейс и проверьте мобильные данные, баланс и лимит трафика.'), name),
                    'warning', {keep:true});
        else if (current == 'stalled') {
            // by the clock: with no way out it waits for one (keep), and says when it was
            let d = state.deviceSafe[id], g = why, c = state.uplinks.carrier, t = localtime(time());
            if (!g) return;
            let via = c && c.device != d.session.device && c.name != d.name ? (c.name || c.device) : null;
            enqueue(gaveUpText(g, name, d.operator, via, internetUp(), sprintf('%02d.%02d, %02d:%02d', t.mday, t.mon, t.hour, t.min)), 'warning', {keep:true});
        }
        else if (current == 'ok')
            enqueue('✅ ' + sprintf(lang.T('«%s» works again.', '«%s» снова работает.'), name), 'info', {silent:true, keep:true});
        return;
    }
    if (kind == 'fastboot') {
        let msg = fastbootText(current), ok = current != 'gave-up' && current != 'off';
        if (msg && !(ok && live.mode == 'critical')) enqueue(msg, ok ? 'info' : 'warning', ok ? {silent:true} : null);
        return;
    }
    if (quietNow && kind == 'failover') return;
    // critical: the internet as a whole and a used-up quota only (plan step 7; audit r101 R02)
    if (live.mode == 'critical' && kind == 'failover') return;
    let msg = null;
    if (kind == 'quota' && !noticeOn('quota')) return;
    if (kind == 'quota') msg = current == 'warn' ? lang.T('Data cap warning', 'Лимит трафика: предупреждение') :
                               current == 'exceeded' ? lang.T('Data cap reached', 'Лимит трафика исчерпан') : null;
    if (kind == 'failover') msg = ui.failoverText(previous, current, why);
    if (!msg) return;
    if (live.mode == 'critical' && kind == 'quota' && current != 'exceeded') return;
    let fingerprint = opaque(key, kind + ':' + (id || '-') + ':' + current);
    if (state.seen[fingerprint] && time() - state.seen[fingerprint] < 180) return;
    state.seen[fingerprint] = time();
    let name = id && state.deviceSafe[id] ? state.deviceSafe[id].name : null;
    enqueue(name ? msg + ' · ' + name : msg, 'warning', kind == 'quota' && current == 'exceeded' ? {critical:true} : null);
}
// a tethering phone running down or hot (r71): the health switch; «critical only» hears of the one the internet goes through
function phoneNotices(id, name, p, main) {
    if (!state.baseline || !p) return;
    let w = (state.phoneTold ??= {})[id] ??= {};
    for (let what in phoneWatch(w, p, time())) {
        log.syslog(log.LOG_INFO, 'phone_%s', what);
        if (!noticeOn('enabled') || live.mode == 'off' || !noticeOn('health') || live.mode == 'critical' && (!main || what == 'cool')) continue;
        enqueue(ui.phoneNotice(what, name, p), what == 'cool' ? 'info' : 'warning', what == 'cool' ? {silent:true} : null);
    }
}
// the day's log for «Статус» («За сутки»): written only when something changed
function dayNote(k, v) {
    if (daylog.add(state.daylog, k, v, time())) daylog.save(DAYLOG_FILE, state.daylog);
}
// ModemManager's process by its name: a new pid is a restart, none a stop (the owner, 2026-10-28: «падения/перезапуски
// modemmanager бот собирает, присылает?»); whoever restarted it, the engine or not
function mmPidNow() {
    let scanned = 0;
    for (let pid in (fs.lsdir(PROC) || [])) {
        if (++scanned > 4096) break;
        if (!match(pid, /^[0-9]{1,10}$/)) continue;
        let comm = fs.readfile(PROC + '/' + pid + '/comm', 32);
        if (comm == 'ModemManager\n' || comm == 'ModemManager') return pid;
    }
    return null;
}
function watchModemManager() {
    let pid = mmPidNow() || '', was = state.mmPid;	/* '': not running */
    state.mmPid = pid;
    if (was === null || was == pid) return;	/* the first look, or no change */
    /* an engine that watches it (r125, its status has services.modemmanager) says it, with who restarted it */
    if (state.engine == 'ok' && state.cache.status?.mem?.modemmanager) return;
    let what = pid == '' ? 'stopped' : was == '' ? 'started' : 'restarted';
    dayNote('mm', what);
    log.syslog(log.LOG_INFO, 'modemmanager_%s', what);
    if (!state.baseline || !noticeOn('enabled') || live.mode == 'off' || !noticeOn('services')) return;
    if (what == 'stopped')
        enqueue('⚠️ ' + lang.T('ModemManager stopped: managed modems unavailable; verifying connections',
                               'ModemManager остановлен: управление через него недоступно, проверяем связь'), 'warning');
    else if (live.mode != 'critical')
        enqueue('🔄 ' + (what == 'started' ? lang.T('ModemManager is running again', 'ModemManager снова работает')
                                          : lang.T('ModemManager restarted', 'ModemManager перезапущен')), 'info', {silent:true});
}
// ModemManager's or QModem's restart or stop as the engine saw it (the owner, 2026-10-30: «в реальном времени присылать
// факт рестарта»): the day's line counts it, a notice says it and who did it
function serviceEvents() {
    while (length(state.svcEvents)) {
        let e = shift(state.svcEvents);
        dayNote(e.name == 'qmodem' ? 'qm' : 'mm', e.what);
        log.syslog(log.LOG_INFO, '%s_%s', e.name, e.what);
        if (!state.baseline || !noticeOn('enabled') || live.mode == 'off' || !noticeOn('services')) continue;
        if (e.what == 'stopped' && e.by != 'medvemodem') enqueue(ui.serviceNotice(e), 'warning');
        else if (live.mode != 'critical')
            enqueue(ui.serviceNotice(e), 'info', {silent:e.by == 'medvemodem'});
    }
}

// the router's own trouble as the engine read it in the kernel log, once a kind a boot (the owner, 2026-10-31: «HC died и
// failed to set voltage — да обязательно и не только для r3s»): the critical ones ring even in quiet hours, as «no internet»
function kernelEvents() {
    while (length(state.kernEvents)) {
        let e = shift(state.kernEvents);
        if (e.health) {
            // the heat, memory and processor: an alarm rings like a hardware fault, its end is news
            let alarm = e.level != 'ok' && e.level != 'warm';
            log.syslog(log.LOG_WARNING, 'health_%s_%s', e.kind, e.level);
            if (!noticeOn('enabled') || live.mode == 'off' || !noticeOn('health')) continue;
            if (!alarm && live.mode == 'critical') continue;
            enqueue(ui.healthNotice(e), alarm ? 'warning' : 'info', alarm ? {critical:true} : {});
            continue;
        }
        log.syslog(log.LOG_WARNING, 'kernel_%s', e.kind);
        if (!noticeOn('enabled') || live.mode == 'off' || !noticeOn('kernel')) continue;
        if (!e.critical && live.mode == 'critical') continue;
        enqueue(ui.kernelNotice(e), e.critical ? 'warning' : 'info', e.critical ? {critical:true} : {});
    }
}

export { dayNote, episodeWait, incidentMessage, kernelEvents, phoneNotices, report, serviceEvents, watchModemManager };
