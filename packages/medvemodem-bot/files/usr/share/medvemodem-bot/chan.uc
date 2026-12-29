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
import { histPage } from './chan_hist.uc';
import { speedWords } from './speed.uc';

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
// the channels as listed: in the same order, so a row's number, its place and its buttons agree (the owner's screenshot,
// 2026-12-07: listed as the engine named them, ⬆️⬇️⭐ by the metric; after a modem was main a while ⭐ stood on the main one)
function listed(s) {
    let ps = s.uplinks?.paths || [], order = modemOrder(s), at = (p) => p.id ? index(order, p.id) : -1, n = [];
    for (let i = 0; i < length(ps); i++) push(n, {p:ps[i], i});
    n = sort(n, (a, b) => ((at(a.p) < 0 ? 999 : at(a.p)) - (at(b.p) < 0 ? 999 : at(b.p))) || a.i - b.i);
    return map(n, (x) => x.p);
}
function devOk(d) { return type(d) == 'string' && match(d, /^[A-Za-z0-9_.@-]{1,15}$/) != null; }
// the pin the screens go by: a saved core.pin of a modem the bot does not know (gone long ago, or known under another id
// now) holds nothing, the engine ignores it too; it hid ⭐⬆️⬇️📌 on every channel's screen while the list showed no pin
// (the owner's screenshot, 2026-12-08: an FM350 «основной» with only «Замерить скорость»). It is shown and cleared instead
function pinOf(s) { let p = s.uplinks?.pin; return p && state.deviceSafe[p] ? p : null; }
function pinStale(s) { let p = s.uplinks?.pin; return p && !state.deviceSafe[p] ? p : null; }

// a channel failover never makes main by itself (core.failover_manual, by its network device)
function manualOf(s, p) { return !!(p?.device && index(s.uplinks?.manual || [], p.device) >= 0); }
// a move swaps two places: neither may be a frozen modem (r48 audit: a frozen modem is touched by no one, its metric included)
function movable(order, at, to) {
    return at >= 0 && to >= 0 && to < length(order) && !state.deviceSafe[order[at]]?.frozen && !state.deviceSafe[order[to]]?.frozen;
}
// the name with its place, then the signal, the delay, today's traffic and the SIM's limit: «интернет есть» is what the green
// dot says already (the owner, 2026-12-22)
function line(s, p, n) {
    let id = ui.pathModem(s, p), d = id ? s.devices[id] : null, q = d ? ui.sigPct(d) : null, k = d?.quota;
    let facts = ui.joined([q != null ? '📶 ' + q + ' %' : null, p.ms != null ? int(p.ms) + T(' ms', ' мс') : null,
                           p.today != null ? T('today ', 'сегодня ') + ui.bytes(p.today) : null,
                           ui.phoneWords(d?.phone || s.phones?.[p.device])]), now = ui.rateWords(s.rates?.[p.device]);
    let limit = k?.state && k.state != 'none' ? T('limit: ', 'лимит: ') + ui.quotaWords(k) : null;
    let main = p.role == 'carrying' && p.reach == 'available', plain = main || p.role == 'backup_ready';
    return n + '. ' + (ui.NET_DOT[p.reach] || '⚪') + ' ' + ui.B(ui.channelName(s, p)) + (d && ui.opName(d) ? ' · ' + ui.opName(d) : '') +
           (main ? ' — ' + T('primary', 'основной') : plain ? '' : ' — ' + ui.channelWords(p.role, p.reach)) +
           (manualOf(s, p) ? ' · 🚫 ' + T('manual only', 'только вручную') : '') +
           (facts ? '\n└ ' + facts : '') + (now ? '\n└ ' + now : '') + (limit ? '\n└ ' + limit : '');
}

function page(s, result) {
    let lines = ['🌐 ' + ui.B(T('Channels', 'Каналы')), ui.internetLine(s.uplinks)], rows = [], order = modemOrder(s), now = time();
    let paths = listed(s), sum = 0;
    for (let p in paths) sum += p.today || 0;
    if (sum) push(lines, T('📊 Traffic today: ', '📊 Трафик за сегодня: ') + ui.B(ui.bytes(sum)));
    for (let i = 0; i < length(paths); i++) push(lines, line(s, paths[i], i + 1));
    if (state.speed) push(lines, '⏳ ' + sprintf(T('Speed test of “%s” is running…', 'Идёт замер скорости «%s»…'), ui.esc(state.speed.name)));
    let pinned = pinOf(s);
    if (pinned)
        push(lines, '📌 ' + sprintf(T('“%s” is pinned: it alone carries the traffic, the channels do not switch.',
                                      '«%s» закреплён: трафик идёт только через него, каналы не переключаются.'), ui.esc(state.deviceSafe[pinned].name)));
    if (pinStale(s))
        push(lines, '📍 ' + T('The pinned modem is not in the router now: the pin does not work.',
                              'Закреплён модем, которого сейчас нет в роутере, — закрепление не работает.'));
    if (result) push(lines, '', result);
    if (CONTROL) {
        // two levels (the owner, 2026-12-07: «человеконечитаемая таблица»): a button per channel opens its own screen with
        // the actions in words; a wired or Wi-Fi channel has only the speed test. The arrows are a screen of their own
        // (the owner, 2026-12-22: «хаос из стрелочек»)
        let moves = false;
        for (let i = 0; i < length(paths) && length(rows) < 12; i++) {
            let p = paths[i], key = p.id && s.devices[p.id] ? ui.shortKey(s.devices[p.id]) : null;
            let label = (i + 1) + '. ' + ui.channelName(s, p) + (pinned && pinned == p.id ? ' 📌' : '');
            let at = p.id ? index(order, p.id) : -1;
            if (key && !pinned && (movable(order, at, at - 1) || movable(order, at, at + 1))) moves = true;
            if (key) push(rows, [{text:label, callback_data:'co:' + key + ':' + ui.stamp(now)}]);
            else if (devOk(p.device) && !state.speed) push(rows, [{text:'⚡ ' + label, callback_data:'ct:' + p.device + ':' + ui.stamp(now)}]);
        }
        if (moves) push(rows, [{text:T('↕️ Change the order', '↕️ Изменить порядок'), callback_data:'cq:' + ui.stamp(now)}]);
        // the pinned modem gone from the channels (unplugged, no interface): still unpinned from here, as in LuCI
        let shown = false;
        for (let p in paths) if (p.id == pinned) shown = true;
        if (pinned && !shown && length(rows) < 12)
            push(rows, [{text:'📍 ' + T('Unpin', 'Открепить') + ' «' + state.deviceSafe[pinned].name + '»', callback_data:'cx:' + ui.shortKey(state.deviceSafe[pinned]) + ':' + ui.stamp(now)}]);
        if (pinStale(s) && length(rows) < 12)
            push(rows, [{text:T('📍 Clear the pin', '📍 Снять закрепление'), callback_data:'cz:' + ui.stamp(now)}]);
    }
    push(rows, [{text:'📜 ' + T('Connection history', 'История связи'), callback_data:'v:h'}]);
    for (let r in ui.uplinkKeys().inline_keyboard) push(rows, r);
    return {text:ui.joined(lines, '\n'), markup:{inline_keyboard:rows}};
}

// the order alone: who comes after whom, a modem moved by one place at a press, asked first
function orderPage(s, result) {
    let order = modemOrder(s), now = time(), rows = [], pinned = pinOf(s);
    let lines = ['↕️ ' + ui.B(T('Channel order', 'Порядок каналов')),
                 T('The first working channel carries the traffic, the rest are backups.', 'Трафик идёт через первый работающий канал, остальные — в резерве.')];
    for (let i = 0; i < length(order); i++) {
        let d = state.deviceSafe[order[i]], key = ui.shortKey(d), row = [];
        push(lines, (i + 1) + '. ' + ui.B(d.name));
        if (!CONTROL || pinned || length(rows) >= 12) continue;
        if (movable(order, i, i - 1)) push(row, {text:'⬆️ ' + ui.shortName(d.name), callback_data:'cul:' + key + ':' + ui.stamp(now)});
        if (movable(order, i, i + 1)) push(row, {text:'⬇️ ' + ui.shortName(d.name), callback_data:'cdl:' + key + ':' + ui.stamp(now)});
        if (length(row)) push(rows, row);
    }
    if (result) push(lines, '', result);
    push(rows, [{text:T('← Channels', '← Каналы'), callback_data:'v:u'}]);
    return {text:join('\n', lines), markup:{inline_keyboard:rows}};
}

// a channel's own screen: its line, then the actions in words; a pin in force leaves only its unpinning (the owner,
// 2026-12-07: «Открепить на закреплённом модеме только»)
function card(s, id, result) {
    let paths = listed(s), order = modemOrder(s), at = index(order, id), d = state.deviceSafe[id], now = time(), n = 0, p = null;
    for (let i = 0; i < length(paths); i++) if (paths[i].id == id) { p = paths[i]; n = i + 1; }
    if (!d || !p) return page(s, result);
    let key = ui.shortKey(d), st = ui.stamp(now), pinned = pinOf(s), cold = d.frozen, rows = [];
    let lines = ['🌐 ' + ui.B(T('Channels', 'Каналы')), line(s, p, n)];
    if (pinned == id) push(lines, '📌 ' + T('Pinned: the traffic goes through it alone.', 'Закреплён: трафик идёт только через него.'));
    if (manualOf(s, p)) push(lines, '🚫 ' + T('Manual only: failover does not choose this channel.', 'Только вручную: автопереключение не выбирает этот канал.'));
    if (p.device) push(lines, T('Device: ', 'Устройство: ') + ui.C(p.device));
    if (state.speed) push(lines, '⏳ ' + sprintf(T('Speed test of “%s” is running…', 'Идёт замер скорости «%s»…'), ui.esc(state.speed.name)));
    if (result) push(lines, '', result);
    if (CONTROL) {
        if (!pinned && at > 0 && !cold) push(rows, [{text:T('➡️ Set as primary', '➡️ Сделать основным'), callback_data:'cm:' + key + ':' + st}]);
        let mv = [];
        // a pin in force leaves the order alone (audit fb354160 BOT-02): the move buttons go with ⭐ and 📌
        if (!pinned && movable(order, at, at - 1)) push(mv, {text:T('⬆️ Up', '⬆️ Выше'), callback_data:'cu:' + key + ':' + st});
        if (!pinned && movable(order, at, at + 1)) push(mv, {text:T('⬇️ Down', '⬇️ Ниже'), callback_data:'cd:' + key + ':' + st});
        if (length(mv)) push(rows, mv);
        if (pinned == id) push(rows, [{text:T('📍 Unpin', '📍 Открепить'), callback_data:'cx:' + key + ':' + st}]);
        else if (!pinned && at >= 0 && !cold) push(rows, [{text:T('📌 Pin as the only channel', '📌 Закрепить единственным каналом'), callback_data:'cp:' + key + ':' + st}]);
        // the failover exclusion of this channel, in place of a screen of its own (the owner, 2026-12-08)
        if (devOk(p.device))
            push(rows, [{text:manualOf(s, p) ? T('🔁 Back to failover', '🔁 Вернуть в автопереключение') : T('🚫 Manual only', '🚫 Только вручную'),
                         callback_data:'cy:' + key + ':' + st}]);
        let tools = [];
        // a frozen modem is not measured or checked (net.uc leaves it out too; the audit of r49)
        if (devOk(p.device) && !state.speed && !cold) push(tools, {text:T('⚡ Speed', '⚡ Скорость'), callback_data:'ct:' + p.device + ':' + st});
        if (d.session?.state == 'connected' && !cold) push(tools, {text:T('🧪 Services', '🧪 Сервисы'), callback_data:'ws:' + key});
        if (length(tools)) push(rows, tools);
        push(rows, [{text:T('✏️ Traffic limit', '✏️ Лимит трафика'), callback_data:'qm:' + key}]);
    }
    push(rows, [{text:T('📶 Modem card', '📶 Карточка модема'), callback_data:'m:' + key}]);
    push(rows, [{text:T('← Channels', '← Каналы'), callback_data:'v:u'}]);
    return {text:ui.joined(lines, '\n'), markup:{inline_keyboard:rows}};
}

function parse(data) {
    if (type(data) != 'string') return null;
    let mh = match(data, /^ch:(day|week|month)(:w)?:([a-f0-9]{6})$/);
    if (mh) return {kind:'chan_hist', period:mh[1], wl:!!mh[2]};
    let m = match(data, /^co:([a-f0-9]{16}):([a-f0-9]{6})$/);
    if (m) return {kind:'chan_open', key:m[1], stamp:m[2]};
    m = match(data, /^cq:([a-f0-9]{6})$/);
    if (m) return {kind:'chan_order', stamp:m[1]};
    // l: pressed on the order's screen, the answer goes back there
    m = match(data, /^c([udUD])(l?):([a-f0-9]{16}):([a-f0-9]{6})$/);
    if (m) return {kind:'chan_' + (m[1] == 'u' || m[1] == 'd' ? 'ask' : 'move'), up:m[1] == 'u' || m[1] == 'U', list:m[2] == 'l', key:m[3], stamp:m[4]};
    m = match(data, /^cy:([a-f0-9]{16}):([a-f0-9]{6})$/);
    if (m) return {kind:'chan_manual', key:m[1], stamp:m[2]};
    // m/M make main, p/P pin, x/X unpin: the lower case asks, the upper case is confirmed
    m = match(data, /^c([mMpPxX]):([a-f0-9]{16}):([a-f0-9]{6})$/);
    if (m) {
        let c = lc(m[1]);
        return {kind:'chan_' + (c == 'm' ? 'main' : 'pin') + (m[1] == c ? 'ask' : ''), pin:c == 'p', key:m[2], stamp:m[3]};
    }
    m = match(data, /^cz:([a-f0-9]{6})$/);
    if (m) return {kind:'chan_unstale', stamp:m[1]};
    m = match(data, /^ct:([A-Za-z0-9_.@-]{1,15}):([a-f0-9]{6})$/);
    if (m) return {kind:'chan_speedask', device:m[1], stamp:m[2]};
    // the confirmation names the modem it asked about too, «-» for a channel without one (audit fb354160 BOT-01)
    m = match(data, /^cT:([A-Za-z0-9_.@-]{1,15}):([a-f0-9]{16}|-):([a-f0-9]{6})$/);
    if (m) return {kind:'chan_speed', device:m[1], key:m[2], stamp:m[3]};
    return null;
}

function modemDev(s, device) {
    for (let p in (s.uplinks?.paths || [])) if (p.device == device) return p.id != null;
    return false;
}
// the key a speed test's confirmation carries: the modem on that device now, «-» for none, null for no such channel
function speedKey(s, device) {
    for (let p in (s.uplinks?.paths || [])) if (p.device == device) return p.id ? (ui.shortKey(state.deviceSafe[p.id]) || null) : '-';
    return null;
}
function nameOf(s, device) {
    for (let p in (s.uplinks?.paths || [])) if (p.device == device) return ui.channelName(s, p);
    return device;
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

const ASK_MAIN = ['Make “%s” the main channel? The traffic moves to it if it has the internet.',
                  'Сделать «%s» основным каналом? Трафик перейдёт на него, если там есть интернет.'];
const ASK_PIN = ['Pin “%s”? All the traffic goes through it alone, with the internet or without; the channels do not switch until it is unpinned.',
                 'Закрепить «%s»? Весь трафик пойдёт только через него, даже без интернета; каналы не переключаются, пока закрепление не снято.'];
const ASK_UNPIN = ['Unpin “%s”? The channels switch by themselves again; the traffic may move to another channel.',
                   'Открепить «%s»? Каналы снова переключаются сами; трафик может перейти на другой канал.'];

function ask(text, cb, back) {
    return {text:'❓ ' + ui.B(T('Confirm', 'Подтвердите')) + '\n' + text,
            markup:{inline_keyboard:[[{text:T('✅ Yes', '✅ Да'), callback_data:cb + ':' + ui.stamp(time())},
                                      {text:T('✖️ Cancel', '✖️ Отмена'), callback_data:back || 'v:u'}]]}};
}

// ⭐ «Сделать основным» (first in the order, ubus priority as LuCI's dashboard) and 📌 «Закрепить» (ubus pin, who Telegram)
// the channels as they are this moment, not as the bot read them last: LuCI may have moved one (audit of r70)
function reread() { state.last.devices = 0; state.last.uplink = 0; freshen(); return view(); }

function onMainPin(pressed, s, answer, edit) {
    let id = idByKey(pressed.key), order = modemOrder(s), at = id ? index(order, id) : -1, d = id ? state.deviceSafe[id] : null;
    let main = index(pressed.kind, 'chan_main') == 0, pinned = pinOf(s) == id, on = pressed.pin;
    // unpinning needs no place in the order (the pinned modem may be gone); the rest do, and never on a frozen modem
    if (!d || (main && at == 0) || (!main && on == pinned) || ((main || on) && (at < 0 || d.frozen))) { answer(T('Channel list changed', 'Список каналов изменился')); edit(page(s)); return; }
    if (substr(pressed.kind, -3) == 'ask') {
        answer('');
        edit(ask(sprintf(W(main ? ASK_MAIN : on ? ASK_PIN : ASK_UNPIN), ui.esc(d.name)),
                 'c' + (main ? 'M' : on ? 'P' : 'X') + ':' + pressed.key, 'co:' + pressed.key + ':' + ui.stamp(time())));
        return;
    }
    if (main) {
        s = reread(); order = modemOrder(s);
        if (state.engine != 'ok' || pinOf(s) || index(order, id) < 1 || state.deviceSafe[id]?.frozen) { answer(T('Channel list changed', 'Список каналов изменился')); edit(page(s)); return; }
    }
    let first = [id];
    for (let x in order) if (x != id) push(first, x);
    let r = null;
    try { r = main ? state.bus.call('medvemodem', 'priority', {order:first}) : state.bus.call('medvemodem', 'pin', {id, pin:on, who:'Telegram'}); } catch (e) { r = null; }
    let ok = r?.result == 'done' || r?.result == 'unchanged';
    log.syslog(log.LOG_INFO, 'control_%s_%s', main ? 'main' : on ? 'pin' : 'unpin', ok ? 'done' : 'refused');
    answer(ok ? T('Done', 'Готово') : T('Could not change it', 'Не удалось изменить'));
    reread();
    edit(card(view(), id, ok ? '✅ ' + sprintf(main ? T('“%s” is first in the order', '«%s» теперь первый по приоритету') :
                                           on ? T('“%s” pinned', '«%s» закреплён') : T('“%s” unpinned', '«%s» откреплён'), ui.esc(d.name)) :
                           '❌ ' + T('Not changed: ', 'Не удалось изменить: ') + (ui.esc(r?.reason || r?.why) || T('no answer', 'нет ответа'))));
}

function onPress(pressed, answer, edit, mid) {
    let s = view();
    if (pressed.kind == 'chan_hist') {
        answer('');
        edit(histPage(pressed.period, s, pressed.wl));
        return;
    }
    if (!CONTROL) { answer(T('Control disabled in LuCI', 'Управление отключено в LuCI')); edit(page(s)); return; }
    if (!ui.stampFresh(pressed.stamp, time())) { answer(T('Button expired — page refreshed', 'Кнопка устарела, страница обновлена')); edit(page(s)); return; }
    if (pressed.kind == 'chan_order') { answer(''); edit(orderPage(s)); return; }
    if (pressed.kind == 'chan_open') {
        let id = idByKey(pressed.key);
        answer(id ? '' : T('Channel list changed', 'Список каналов изменился'));
        edit(id ? card(s, id) : page(s));
        return;
    }
    if (index(pressed.kind, 'chan_main') == 0 || index(pressed.kind, 'chan_pin') == 0) { onMainPin(pressed, s, answer, edit); return; }
    // «Только вручную» on a channel's screen: core.failover_manual with this device added or taken away, against the
    // list as the bot read it (the engine refuses a list changed in LuCI meanwhile)
    if (pressed.kind == 'chan_manual') {
        let id = idByKey(pressed.key), p = null, d = id ? state.deviceSafe[id] : null;
        for (let x in listed(s)) if (x.id == id) p = x;
        if (!d || !p || !devOk(p.device)) { answer(T('Channel list changed', 'Список каналов изменился')); edit(page(s)); return; }
        let base = slice(s.uplinks?.manual || []), on = !manualOf(s, p), devices = filter(base, (x) => x != p.device), r = null;
        if (on) push(devices, p.device);
        try { r = state.bus.call('medvemodem', 'failover_manual', {devices, expect:base}); } catch (e) { r = null; }
        let ok = r?.result == 'done';
        log.syslog(log.LOG_INFO, 'control_exclusions_%s', ok ? 'done' : 'refused');
        answer(ok ? T('Done', 'Готово') : T('Could not change it', 'Не удалось изменить'));
        state.last.uplink = 0;
        freshen();
        edit(card(view(), id, ok ? '✅ ' + sprintf(on ? T('“%s”: manual only', '«%s»: только вручную') : T('“%s” is back in failover', '«%s» снова в автопереключении'), ui.esc(d.name)) :
                                 '❌ ' + (r?.result == 'changed' ? T('The list has already changed', 'Список уже изменился') :
                                                                    T('Not changed: no answer', 'Не удалось изменить: нет ответа'))));
        return;
    }
    // a stale pin goes without a question: it holds nothing (ubus pin unpins by the id alone, the modem gone or not)
    if (pressed.kind == 'chan_unstale') {
        let id = pinStale(s), r = null;
        if (!id) { answer(T('Channel list changed', 'Список каналов изменился')); edit(page(s)); return; }
        try { r = state.bus.call('medvemodem', 'pin', {id, pin:false, who:'Telegram'}); } catch (e) { r = null; }
        let ok = r?.result == 'done' || r?.result == 'unchanged';
        log.syslog(log.LOG_INFO, 'control_unpin_stale_%s', ok ? 'done' : 'refused');
        answer(ok ? T('Done', 'Готово') : T('Could not change it', 'Не удалось изменить'));
        reread();
        edit(page(view(), ok ? '✅ ' + T('Pin cleared', 'Закрепление снято') :
                              '❌ ' + T('Not changed: ', 'Не удалось изменить: ') + (ui.esc(r?.reason || r?.why) || T('no answer', 'нет ответа'))));
        return;
    }
    if (pressed.kind == 'chan_ask' || pressed.kind == 'chan_move') {
        let id = idByKey(pressed.key), order = modemOrder(s), at = id ? index(order, id) : -1, to = at + (pressed.up ? -1 : 1);
        if (pinOf(s) || !movable(order, at, to)) { answer(T('Channel list changed', 'Список каналов изменился')); edit(pressed.list ? orderPage(s) : page(s)); return; }
        let d = state.deviceSafe[id];
        if (pressed.kind == 'chan_ask') {
            answer('');
            edit({text:'❓ ' + ui.B(T('Confirm', 'Подтвердите')) + '\n' + sprintf(W(pressed.up ? ASK_UP : ASK_DOWN), ui.esc(d.name)),
                  markup:{inline_keyboard:[[{text:T('✅ Yes', '✅ Да'), callback_data:'c' + (pressed.up ? 'U' : 'D') + (pressed.list ? 'l' : '') + ':' + pressed.key + ':' + ui.stamp(time())},
                                            {text:T('✖️ Cancel', '✖️ Отмена'), callback_data:pressed.list ? 'cq:' + ui.stamp(time()) : 'co:' + pressed.key + ':' + ui.stamp(time())}]]}});
            return;
        }
        s = reread();
        if (state.engine != 'ok' || pinOf(s) || join(' ', modemOrder(s)) != join(' ', order) || !movable(order, at, to)) { answer(T('Channel list changed', 'Список каналов изменился')); edit(pressed.list ? orderPage(s) : page(s)); return; }
        let o = slice(order), x = o[at];
        o[at] = o[to]; o[to] = x;
        let r = null;
        try { r = state.bus.call('medvemodem', 'priority', {order:o}); } catch (e) { r = null; }
        let ok = r?.result == 'done' || r?.result == 'unchanged';
        log.syslog(log.LOG_INFO, 'control_priority_%s', ok ? 'done' : 'refused');
        answer(ok ? T('Order changed', 'Порядок изменён') : T('Could not change it', 'Не удалось изменить'));
        reread();
        let said = ok ? '✅ ' + sprintf(W(pressed.up ? MOVED_UP : MOVED_DOWN), ui.esc(d.name)) :
                        '❌ ' + T('The order was not changed: ', 'Порядок не изменён: ') + (ui.esc(r?.reason || r?.why) || T('no answer', 'нет ответа'));
        edit(pressed.list ? orderPage(view(), said) : card(view(), id, said));
        return;
    }
    let name = nameOf(s, pressed.device);
    if (state.speed) { answer(T('A speed test is already running', 'Замер скорости уже идёт')); edit(page(s)); return; }
    if (pressed.kind == 'chan_speedask') {
        if (!devOk(pressed.device) || !speedKey(s, pressed.device)) { answer(T('Channel list changed', 'Список каналов изменился')); edit(page(s)); return; }
        answer('');
        edit({text:'❓ ' + ui.B(T('Confirm', 'Подтвердите')) + '\n' +
                   // a modem's SIM, or a wired or Wi-Fi channel's own traffic (the owner's note, 2026-12-03)
                   sprintf(modemDev(s, pressed.device) ?
                           T('Measure the speed of “%s”? It takes about a minute and uses the SIM\'s traffic (30–100 MB on fast LTE).',
                             'Замерить скорость «%s»? Займёт около минуты и израсходует трафик SIM-карты (30–100 МБ на быстром LTE).') :
                           T('Measure the speed of “%s”? It takes about a minute and uses the channel\'s traffic.',
                             'Замерить скорость «%s»? Займёт около минуты и израсходует трафик канала.'), ui.esc(name)),
              markup:{inline_keyboard:[[{text:T('⚡ Measure', '⚡ Замерить'), callback_data:'cT:' + pressed.device + ':' + speedKey(s, pressed.device) + ':' + ui.stamp(time())},
                                        {text:T('✖️ Cancel', '✖️ Отмена'), callback_data:'v:u'}]]}});
        return;
    }
    // the SIM asked about, not whichever modem holds that device name now (another one after a replug): asked afresh
    s = reread();
    // a failed uplink read after a good devices read leaves the old paths: no start on them (the re-audit of 884ab0be)
    name = nameOf(s, pressed.device);
    if (state.engine != 'ok' || !devOk(pressed.device) || speedKey(s, pressed.device) != pressed.key) { answer(T('Channel list changed', 'Список каналов изменился')); edit(page(s)); return; }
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
