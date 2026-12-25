'use strict';
// «🛠 Обслуживание» (a tester's suggestions, 2026-12-06, the owner's word the same day): the MedveModem service restarted
// and the router rebooted from Telegram, with management allowed in LuCI only, each behind a confirmation. The owner
// the same day: «отдельно перезапуск МедвеМодема вместе с ModemManager, QModem, если они активные, с предупреждением об
// отвале»: MedveModem first, then, once it answers, ModemManager through the engine's own mm_restart (stop, wait, start;
// once in 5 min) and QModem's dial reloaded (its gentle reload: the emergency restart takes the LAN down, so not here).
//
// The router's reboot must not repeat itself. The bot keeps its Telegram offset in /tmp, lost on a reboot, and Telegram
// gives an update again until a poll with a higher offset confirms it: a press handled and the router rebooted at once
// would come back after the boot and reboot it again. So the reboot waits for the next poll that reached Telegram (the
// press confirmed), at most REBOOT_WAIT_MAX_S; the confirmation's stamp lives two minutes; and no reboot is done while
// the router has been up less than BOOT_GUARD_S. «Снова на посту» is the bot's own start summary after the boot.
import * as fs from 'fs';
import * as log from 'log';
import * as ui from './ui.uc';
import { T } from './lang.uc';
import { CONTROL, state, testPath } from './conf.uc';
import { enqueue } from './queue.uc';
import { routerInfo } from './router.uc';

const SERVICE = testPath('MEDVEMODEM_BOT_SERVICE', '/usr/libexec/medvemodem/service');
const REBOOT = testPath('MEDVEMODEM_BOT_REBOOT', '/sbin/reboot');
const BOOT_GUARD_S = 600, ENGINE_GUARD_S = 60, REBOOT_WAIT_MAX_S = 90, RESTART_WAIT_MAX_S = 120;

const OPS = {r:'restart', f:'full', b:'reboot'};

// pw the page, pwr / pwf / pwb asks, pwR:<stamp> / pwF:<stamp> / pwB:<stamp> confirmed
function parse(data) {
    if (data == 'pw') return {kind:'power_page'};
    let m = type(data) == 'string' ? match(data, /^pw([rfb])$/) : null;
    if (m) return {kind:'power_ask', op:OPS[m[1]]};
    m = type(data) == 'string' ? match(data, /^pw([RFB]):([a-f0-9]{6})$/) : null;
    if (m) return {kind:'power_go', op:OPS[lc(m[1])], stamp:m[2]};
    return null;
}

// the service helper's one line of JSON (status, restart, qmodem reload), or null
function service(args) {
    let p = fs.popen(SERVICE + ' ' + args + ' 2>/dev/null', 'r'), out = p ? p.read('all') : '', r = null;
    if (p) p.close();
    try { r = json(split(out || '', '\n')[0]); } catch (e) { r = null; }
    return type(r) == 'object' ? r : null;
}

// ModemManager and QModem's dial: running now (the full restart touches only these)
function others() {
    let st = service('status') || {}, o = st.others || {};
    return {mm:o.modemmanager?.running === true, qm:o.qmodem_network?.running === true, off:st.enabled === false};
}

// seconds on the monotonic clock: a router without a battery clock jumps by hours when NTP answers, and the waits below
// must not end (or never end) by it (audit r39)
function mono() {
    let c = clock(true);
    return type(c) == 'array' ? c[0] : time();
}

// the engine's own uptime and version, or null when it does not answer
function engine() {
    let r = null;
    try { r = state.bus ? state.bus.call('medvemodem', 'status', {}) : null; } catch (e) { r = null; }
    return type(r?.uptime) == 'int' ? {uptime:r.uptime, version:type(r.version) == 'string' && match(r.version, /^[0-9A-Za-z._-]{1,40}$/) ? r.version : null} : null;
}

// a confirmation two minutes old at most (ui.stampFresh allows 30: too long for a reboot)
function fresh(st, now) {
    let age = (int(now / 60) - hex(st)) & 0xffffff;
    return age >= 0 && age <= 2;
}

function page(note) {
    let r = routerInfo(), e = engine(), lines = ['🛠 ' + ui.B(T('Maintenance', 'Обслуживание'))];
    if (r.uptime_s != null) push(lines, T('Router up for ', 'Роутер работает ') + ui.duration(r.uptime_s));
    push(lines, e ? T('MedveModem service up for ', 'Служба MedveModem работает ') + ui.duration(e.uptime) + (e.version ? ' · ' + ui.C(e.version) : '') :
                    T('The MedveModem service does not answer.', 'Служба MedveModem не отвечает.'));
    if (state.power) push(lines, '⏳ ' + (state.power.op == 'reboot' ? T('The router is being rebooted…', 'Роутер перезагружается…') :
                                          state.power.op == 'full' ? T('MedveModem and the modem services are restarting…', 'MedveModem и службы модемов перезапускаются…') :
                                                                     T('MedveModem is restarting…', 'MedveModem перезапускается…')));
    if (note) push(lines, '', note);
    if (!CONTROL) push(lines, ui.I(T('Control from Telegram is off in LuCI.', 'Управление из Telegram отключено в LuCI.')));
    let rows = [];
    if (CONTROL && !state.power) {
        push(rows, [{text:T('🔄 Restart MedveModem', '🔄 Перезапустить MedveModem'), callback_data:'pwr'}]);
        push(rows, [{text:T('♻️ Restart MedveModem and modem services', '♻️ Перезапустить MedveModem и службы модемов'), callback_data:'pwf'}]);
        push(rows, [{text:T('🔁 Reboot the router', '🔁 Перезагрузить роутер'), callback_data:'pwb'}]);
    }
    push(rows, [{text:T('🩺 Diagnostics report as a file', '🩺 Отчёт диагностики файлом'), callback_data:'kd'}]);
    push(rows, [{text:T('🔌 USB devices', '🔌 USB-устройства'), callback_data:'pu'}]);
    // while it runs: a refresh in place, so the next item is a press away once it is done (a tester, 2026-12-10)
    if (state.power && state.power.op != 'reboot') push(rows, [{text:T('🔄 Refresh', '🔄 Обновить'), callback_data:'pw'}]);
    push(rows, [{text:T('← Back', '← Назад'), callback_data:'g'}, {text:T('🏠 Menu', '🏠 Меню'), callback_data:'v:m'}]);
    return {text:ui.joined(lines, '\n'), markup:{inline_keyboard:rows}};
}

// under a message that says the end: the way back to the maintenance screen
function again() { return {inline_keyboard:[[{text:T('🛠 Maintenance', '🛠 Обслуживание'), callback_data:'pw'}]]}; }

// what the full restart touches, in words: «ModemManager и QModem», «ModemManager», «QModem», or null (none runs)
function othersWords(o) {
    return o.mm && o.qm ? 'ModemManager ' + T('and', 'и') + ' QModem' : o.mm ? 'ModemManager' : o.qm ? 'QModem' : null;
}

function ask(op) {
    let text;
    if (op == 'restart')
        text = T('Restart the MedveModem service? The modems and the internet keep working; for 10–30 seconds nobody watches the channels. ModemManager and the modems are not restarted.',
                 'Перезапустить службу MedveModem? Модемы и интернет продолжают работать; на 10–30 секунд за каналами никто не следит. ModemManager и модемы не перезапускаются.');
    else if (op == 'full') {
        let w = othersWords(others());
        text = w ? sprintf(T('Restart MedveModem together with %s? ⚠️ The internet through the modems goes for 1–3 minutes while the modems are found and connected again. A wired WAN and Wi-Fi keep working. If the bot works through a modem, it is silent for that time.',
                             'Перезапустить MedveModem вместе с %s? ⚠️ Интернет через модемы пропадёт на 1–3 минуты, пока модемы заново определяются и подключаются. Проводной WAN и Wi-Fi работают. Если связь идёт через модем, бот на это время замолчит.'), w) :
                   T('ModemManager and QModem do not run on this router: only MedveModem is restarted. The modems and the internet keep working.',
                     'ModemManager и QModem на роутере не запущены: перезапустится только MedveModem. Модемы и интернет продолжают работать.');
    } else
        text = T('Reboot the router? The internet and Wi-Fi go for 1–3 minutes. The bot writes when it is back.',
                 'Перезагрузить роутер? Интернет и Wi-Fi пропадут на 1–3 минуты. Бот напишет, когда снова будет на связи.');
    return {text:'❓ ' + ui.B(T('Confirm', 'Подтвердите')) + '\n' + text,
            markup:{inline_keyboard:[[{text:op == 'reboot' ? T('✅ Yes, reboot', '✅ Да, перезагрузить') : T('✅ Yes, restart', '✅ Да, перезапустить'),
                                       callback_data:{restart:'pwR:', full:'pwF:', reboot:'pwB:'}[op] + ui.stamp(time())},
                                      {text:T('✖️ Cancel', '✖️ Отмена'), callback_data:'pw'}]]}};
}

function onPress(p, answer, edit) {
    if (p.kind == 'power_page') { answer(''); edit(page()); return; }
    if (!CONTROL) { answer(T('Control disabled in LuCI', 'Управление отключено в LuCI')); edit(page()); return; }
    if (state.power) { answer(T('Already in progress', 'Уже выполняется')); edit(page()); return; }
    if (p.kind == 'power_ask') { answer(''); edit(ask(p.op)); return; }
    let now = time();
    if (!fresh(p.stamp, now)) { answer(T('Button expired', 'Кнопка устарела')); edit(page()); return; }
    if (p.op == 'reboot') {
        let up = routerInfo().uptime_s;
        if (up == null || up < BOOT_GUARD_S) {
            answer(T('Not now', 'Не сейчас'));
            edit(page('⚠️ ' + T('The router started less than 10 minutes ago: it is not rebooted from Telegram now (a guard against a reboot repeated after the start).',
                                'Роутер запущен меньше 10 минут назад: из Telegram он сейчас не перезагружается (защита от повторного перезапуска после загрузки).')));
            return;
        }
        // fired after a poll that succeeded after the press: the poll's stamp changes (a comparison of wall times would
        // fire at once after a clock jump back)
        state.power = {op:'reboot', at:mono(), poll:state.success?.poll};
        log.syslog(log.LOG_WARNING, 'control_reboot_asked');
        answer(T('Accepted', 'Принято'));
        edit(page('🔁 ' + T('The reboot is accepted: the router reboots within a minute, after Telegram has the press.',
                            'Команда принята: роутер перезагрузится в течение минуты, как только Telegram подтвердит нажатие.')));
        return;
    }
    let e = engine();
    if (e && e.uptime < ENGINE_GUARD_S) {
        answer(T('Not now', 'Не сейчас'));
        edit(page('⚠️ ' + T('The service started less than a minute ago.', 'Служба запущена меньше минуты назад.')));
        return;
    }
    let o = others();
    if (o.off) { answer(T('Not now', 'Не сейчас')); edit(page('⚠️ ' + T('The MedveModem service is switched off in LuCI.', 'Служба MedveModem выключена в LuCI.'))); return; }
    // the full one remembers what ran when it was asked: those alone are restarted after MedveModem
    state.power = {op:p.op, at:mono(), mm:p.op == 'full' && o.mm, qm:p.op == 'full' && o.qm};
    log.syslog(log.LOG_INFO, 'control_engine_restart%s', p.op == 'full' ? '_full' : '');
    system(SERVICE + ' restart >/dev/null 2>&1 &');
    answer(T('Restarting', 'Перезапуск'));
    edit(page());
}

// every tick: the reboot once the press is confirmed to Telegram; the restart's end said when the engine answers again
function tick() {
    let p = state.power, now = mono();
    if (!p) return;
    if (p.op == 'reboot') {
        if (!p.fired && ((state.success?.poll && state.success.poll != p.poll) || now - p.at >= REBOOT_WAIT_MAX_S)) {
            p.fired = true;
            log.syslog(log.LOG_WARNING, 'control_reboot');
            system(REBOOT + ' >/dev/null 2>&1 &');
        }
        return;
    }
    if (now - p.at < 3) return;
    let e = engine();
    if (e && e.uptime <= now - p.at + 2) {
        state.power = null;
        let lines = ['✅ ' + T('MedveModem restarted and works again', 'MedveModem перезапущен и снова работает') + (e.version ? ' · ' + ui.C(e.version) : '')];
        if (p.mm) {
            let r = null;
            try { r = state.bus.call('medvemodem', 'mm_restart', {confirm:true, reason:'Telegram'}); } catch (x) { r = null; }
            let ok = r?.result == 'started' || r?.result == 'running';
            log.syslog(log.LOG_INFO, 'control_mm_restart_%s', ok ? 'started' : 'refused');
            push(lines, ok ? '🔄 ' + T('ModemManager is restarting: the modems are found and connected again in 1–3 minutes.',
                                      'ModemManager перезапускается: модемы заново определятся и подключатся через 1–3 минуты.') :
                             '❌ ' + T('ModemManager was not restarted: ', 'ModemManager не перезапущен: ') + (ui.esc(r?.reason || r?.why) || T('no answer', 'нет ответа')));
        }
        if (p.qm) {
            let r = service('qmodem reload'), ok = r && !r.error;
            log.syslog(log.LOG_INFO, 'control_qmodem_reload_%s', ok ? 'done' : 'failed');
            push(lines, ok ? '🔄 ' + T('QModem reread its settings: modems without a connection connect.', 'QModem перечитал настройки: модемы без связи подключатся.') :
                             '❌ ' + T('QModem was not reloaded: ', 'QModem не перезапущен: ') + (ui.esc(r?.error) || T('no answer', 'нет ответа')));
        }
        enqueue(ui.joined(lines, '\n'), 'info', {html:true, markup:again()});
        return;
    }
    if (now - p.at > RESTART_WAIT_MAX_S) {
        state.power = null;
        enqueue('❌ ' + T('MedveModem did not answer for 2 minutes after the restart: look at LuCI → MedveModem → Settings → Service.',
                          'MedveModem не отвечает 2 минуты после перезапуска: проверьте LuCI → MedveModem → Настройки → Служба.'), 'warning', {markup:again()});
    }
}

export { parse, onPress, tick, page };
