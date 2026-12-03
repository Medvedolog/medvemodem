'use strict';
// «🌐 Каналы» (the owner, 2026-12-03: «очень скупо: без метрик, без управления приоритетом … без теста скорости любого
// канала»): each channel with its delay, operator and signal; a modem moved up or down the order with a confirmation
// (ubus priority, as LuCI's dashboard); a speed test of any channel (the engine's speedtest helper through bg, as LuCI),
// asked first, its result written into the page when it ends. One test at a time.
import * as fs from 'fs';
import * as uloop from 'uloop';
import * as log from 'log';
import * as ui from './ui.uc';
import { T, W } from './lang.uc';
import { CONTROL, state } from './conf.uc';
import { enqueue } from './queue.uc';
import { freshen, idByKey, view } from './engine.uc';

const BG = '/usr/libexec/medvemodem/bg';
const SPEED = '/usr/libexec/medvemodem/speedtest';
const SPEED_MAX_S = 180;

// the modems in the router's order: the channels by their route metric, the rest after
function modemOrder(s) {
    let ps = filter(s.uplinks?.paths || [], (p) => p.id && s.devices[p.id]), out = [];
    let met = (p) => type(p.metric) == 'int' ? p.metric : 999999;
    ps = sort(slice(ps), (a, b) => met(a) - met(b));
    for (let p in ps) if (index(out, p.id) < 0) push(out, p.id);
    for (let id in state.deviceIds) if (index(out, id) < 0 && state.deviceSafe[id]) push(out, id);
    return out;
}
function devOk(d) { return type(d) == 'string' && match(d, /^[A-Za-z0-9_.@-]{1,15}$/) != null; }

function line(s, p, n) {
    let d = p.id ? s.devices[p.id] : null, extra = [];
    if (d) {
        if (type(d.uplink?.latency_ms) == 'int') push(extra, d.uplink.latency_ms + T(' ms', ' мс'));
        push(extra, ui.opName(d));
        if (ui.sigPct(d) != null) push(extra, ui.sigPct(d) + '%');
    }
    return n + '. ' + (ui.NET_DOT[p.reach] || '⚪') + ' ' + ui.B(ui.channelName(s, p)) + ' · ' + ui.channelWords(p.role, p.reach) +
           (length(filter(extra, (x) => x)) ? ' · ' + ui.joined(extra) : '');
}

function page(s, result) {
    let lines = ['🌐 ' + ui.B(T('Channels', 'Каналы')), ui.internetLine(s.uplinks)], rows = [], order = modemOrder(s), now = time();
    let paths = s.uplinks?.paths || [];
    for (let i = 0; i < length(paths); i++) push(lines, line(s, paths[i], i + 1));
    if (state.speed) push(lines, '⏳ ' + sprintf(T('Speed test of “%s” is running…', 'Идёт замер скорости «%s»…'), ui.esc(state.speed.name)));
    if (result) push(lines, '', result);
    if (CONTROL) {
        for (let i = 0; i < length(paths) && length(rows) < 12; i++) {
            let p = paths[i], row = [], at = p.id ? index(order, p.id) : -1, key = p.id ? ui.shortKey(s.devices[p.id]) : null;
            if (key && at > 0) push(row, {text:'⬆️ ' + (i + 1), callback_data:'cu:' + key + ':' + ui.stamp(now)});
            if (key && at >= 0 && at < length(order) - 1) push(row, {text:'⬇️ ' + (i + 1), callback_data:'cd:' + key + ':' + ui.stamp(now)});
            if (devOk(p.device) && !state.speed) push(row, {text:'⚡ ' + (i + 1), callback_data:'ct:' + p.device + ':' + ui.stamp(now)});
            if (length(row)) push(rows, row);
        }
    }
    for (let r in ui.uplinkKeys().inline_keyboard) push(rows, r);
    return {text:ui.joined(lines, '\n'), markup:{inline_keyboard:rows}};
}

function parse(data) {
    if (type(data) != 'string') return null;
    let m = match(data, /^c([udUD]):([a-f0-9]{16}):([a-f0-9]{6})$/);
    if (m) return {kind:'chan_' + (m[1] == 'u' || m[1] == 'd' ? 'ask' : 'move'), up:m[1] == 'u' || m[1] == 'U', key:m[2], stamp:m[3]};
    m = match(data, /^c([tT]):([A-Za-z0-9_.@-]{1,15}):([a-f0-9]{6})$/);
    if (m) return {kind:m[1] == 't' ? 'chan_speedask' : 'chan_speed', device:m[2], stamp:m[3]};
    return null;
}

function modemDev(s, device) {
    for (let p in (s.uplinks?.paths || [])) if (p.device == device) return p.id != null;
    return false;
}
function nameOf(s, device) {
    for (let p in (s.uplinks?.paths || [])) if (p.device == device) return ui.channelName(s, p);
    return device;
}

// the average of a direction's seconds, the first one left out (the connection's start), in Mbit/s
function mbps(dir) {
    let k = type(dir?.kbps) == 'array' ? filter(dir.kbps, (v) => type(v) == 'int' && v >= 0) : [], sum = 0;
    if (length(k) > 2) k = slice(k, 1);
    for (let v in k) sum += v;
    return length(k) ? sprintf('%.1f', sum / length(k) / 1000) : null;
}
function speedWords(name, r) {
    let down = mbps(r?.down), up = mbps(r?.up), mb = int(((r?.down?.bytes || 0) + (r?.up?.bytes || 0)) / 1048576);
    let speed = (dir, v) => dir?.error || !v ? T('error', 'ошибка') : sprintf(T('%s Mbit/s', '%s Мбит/с'), v);
    if (type(r) != 'object' || (!down && !up))
        return '❌ ' + sprintf(T('The speed test of “%s” failed', 'Замер скорости «%s» не удался'), ui.esc(name));
    return '⚡ ' + ui.B(name) + ': ↓ ' + speed(r.down, down) + ' · ↑ ' + speed(r.up, up) +
           (mb > 0 ? ' · ' + sprintf(T('%s MB used', 'израсходовано %s МБ'), mb) : '');
}

function editTo(mid, pg) {
    enqueue(pg.text, 'info', {method:'editMessageText', edit:mid, markup:pg.markup, html:true, urgent:true});
}

function speedPoll(mid) {
    let sp = state.speed;
    if (!sp) return;
    let p = fs.popen(BG + ' get ' + sp.key + ' 2>/dev/null', 'r'), out = p ? p.read('all') : '';
    if (p) p.close();
    let first = split(out || '', '\n')[0];
    if (index(first, 'done') != 0 && time() - sp.started < SPEED_MAX_S) { uloop.timer(5000, () => speedPoll(mid)); return; }
    let r = null;
    if (index(first, 'done') == 0) {
        for (let l in slice(split(out, '\n'), 1)) if (substr(l, 0, 1) == '{') { try { r = json(l); } catch (e) { r = null; } break; }
    }
    state.speed = null;
    log.syslog(log.LOG_INFO, 'control_speedtest_%s', r ? 'done' : 'failed');
    freshen();
    editTo(mid, page(view(), speedWords(sp.name, r)));
}

// the owner's proofreading, 2026-12-03: «приоритет», as LuCI says it (a channel named in the feminine stays right)
const ASK_UP = ['Raise the priority of “%s”? The traffic may move to another channel.',
                'Повысить приоритет «%s»? Трафик может перейти на другой канал.'];
const ASK_DOWN = ['Lower the priority of “%s”? The traffic may move to another channel.',
                  'Понизить приоритет «%s»? Трафик может перейти на другой канал.'];
const MOVED_UP = ['Priority of “%s” raised', 'Приоритет «%s» повышен'], MOVED_DOWN = ['Priority of “%s” lowered', 'Приоритет «%s» понижен'];

function onPress(pressed, answer, edit, mid) {
    let s = view();
    if (!CONTROL) { answer(T('Control disabled in LuCI', 'Управление отключено в LuCI')); edit(page(s)); return; }
    if (!ui.stampFresh(pressed.stamp, time())) { answer(T('Button expired — page refreshed', 'Кнопка устарела, страница обновлена')); edit(page(s)); return; }
    if (pressed.kind == 'chan_ask' || pressed.kind == 'chan_move') {
        let id = idByKey(pressed.key), order = modemOrder(s), at = id ? index(order, id) : -1, to = at + (pressed.up ? -1 : 1);
        if (at < 0 || to < 0 || to >= length(order)) { answer(T('Channel list changed', 'Список каналов изменился')); edit(page(s)); return; }
        let d = state.deviceSafe[id];
        if (pressed.kind == 'chan_ask') {
            answer('');
            edit({text:'❓ ' + ui.B(T('Confirm', 'Подтвердите')) + '\n' + sprintf(W(pressed.up ? ASK_UP : ASK_DOWN), ui.esc(d.name)),
                  markup:{inline_keyboard:[[{text:T('✅ Yes', '✅ Да'), callback_data:'c' + (pressed.up ? 'U' : 'D') + ':' + pressed.key + ':' + ui.stamp(time())},
                                            {text:T('✖️ Cancel', '✖️ Отмена'), callback_data:'v:u'}]]}});
            return;
        }
        let o = slice(order), x = o[at];
        o[at] = o[to]; o[to] = x;
        let r = null;
        try { r = state.bus.call('medvemodem', 'priority', {order:o}); } catch (e) { r = null; }
        let ok = r?.result == 'done' || r?.result == 'unchanged';
        log.syslog(log.LOG_INFO, 'control_priority_%s', ok ? 'done' : 'refused');
        answer(ok ? T('Order changed', 'Порядок изменён') : T('Could not change it', 'Не удалось изменить'));
        state.last.devices = 0; state.last.uplink = 0;
        freshen();
        edit(page(view(), ok ? '✅ ' + sprintf(W(pressed.up ? MOVED_UP : MOVED_DOWN), ui.esc(d.name)) :
                       '❌ ' + T('The order was not changed: ', 'Порядок не изменён: ') + (ui.esc(r?.reason || r?.why) || T('no answer', 'нет ответа'))));
        return;
    }
    let name = nameOf(s, pressed.device);
    if (state.speed) { answer(T('A speed test is already running', 'Замер скорости уже идёт')); edit(page(s)); return; }
    if (pressed.kind == 'chan_speedask') {
        answer('');
        edit({text:'❓ ' + ui.B(T('Confirm', 'Подтвердите')) + '\n' +
                   // a modem's SIM, or a wired or Wi-Fi channel's own traffic (the owner's note, 2026-12-03)
                   sprintf(modemDev(s, pressed.device) ?
                           T('Measure the speed of “%s”? It takes about a minute and uses the SIM\'s traffic (30–100 MB on fast LTE).',
                             'Замерить скорость «%s»? Займёт около минуты и израсходует трафик SIM-карты (30–100 МБ на быстром LTE).') :
                           T('Measure the speed of “%s”? It takes about a minute and uses the channel\'s traffic.',
                             'Замерить скорость «%s»? Займёт около минуты и израсходует трафик канала.'), ui.esc(name)),
              markup:{inline_keyboard:[[{text:T('⚡ Measure', '⚡ Замерить'), callback_data:'cT:' + pressed.device + ':' + ui.stamp(time())},
                                        {text:T('✖️ Cancel', '✖️ Отмена'), callback_data:'v:u'}]]}});
        return;
    }
    if (!devOk(pressed.device)) { answer(T('Channel list changed', 'Список каналов изменился')); edit(page(s)); return; }
    let key = sprintf('tg-speed-%d', time() % 100000000);
    let p = fs.popen(BG + ' start ' + key + ' ' + SPEED + ' ' + pressed.device + ' 2>/dev/null', 'r'), out = p ? p.read('all') : '';
    if (p) p.close();
    if (index(out || '', 'started') != 0) { answer(T('Could not start the speed test', 'Не удалось запустить замер')); edit(page(s)); return; }
    state.speed = {key, name, started:time()};
    log.syslog(log.LOG_INFO, 'control_speedtest_started');
    answer(T('Speed test started (about a minute)', 'Замер запущен (около минуты)'));
    edit(page(s));
    uloop.timer(5000, () => speedPoll(mid));
}

export { page, parse, onPress };
