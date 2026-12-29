// SPDX-License-Identifier: GPL-3.0-only
// What helps at a distance (the owner, 2026-12-22: a router at the dacha, no SSH): the report for a developer as a file,
// a host pinged through any channel, who is in the home network.
'use strict';
import * as fs from 'fs';
import * as log from 'log';
import * as ui from './ui.uc';
import * as job from './job.uc';
import { T } from './lang.uc';
import { DIR, state, testPath } from './conf.uc';
import { enqueue } from './queue.uc';
import { clients } from './lan.uc';

// a modem's own reading may take 20 s: the report's limit grows with their number
const ONE_REPORT_S = 20;
const CLI = testPath('MEDVEMODEM_BOT_CLI', '/usr/sbin/medvemodem'), PING = testPath('MEDVEMODEM_BOT_PING', 'ping');
const PING_S = 20;

function parse(data) {
    if (type(data) != 'string') return null;
    if (data == 'kd') return {kind:'tool_report'};
    if (data == 'kc') return {kind:'tool_clients'};
    if (data == 'kp') return {kind:'tool_ping_ask'};
    let m = match(data, /^kp:([A-Za-z0-9_.@-]{1,15})$/);
    return m ? {kind:'tool_ping', device:m[1]} : null;
}

// a host's name or IPv4 address as typed, a link's host too; never something ping or the shell reads as an option
function hostOf(text) {
    let s = lc(trim(type(text) == 'string' ? text : ''));
    s = replace(replace(s, /^https?:\/\//, ''), /[\/?#].*$/, '');
    return length(s) <= 100 && match(s, /^[a-z0-9]([a-z0-9-]*[a-z0-9])?(\.[a-z0-9]([a-z0-9-]*[a-z0-9])?)*$/) ? s : null;
}
// the channels a ping can take: never a frozen modem's
function links() {
    let out = [], s = {devices:state.deviceSafe, uplinks:state.uplinks};
    for (let p in (state.uplinks?.paths || []))
        if (match(p.device || '', /^[A-Za-z0-9_.@-]{1,15}$/) && !(p.id && state.deviceSafe[p.id]?.frozen) && length(out) < 8)
            push(out, {device:p.device, name:ui.channelName(s, p)});
    return out;
}
function pingPage(note) {
    let k = state.ping || {}, rows = [], lines = ['🏓 ' + ui.B(T('Ping', 'Пинг')) + (k.host ? ' · ' + ui.C(k.host) : '')];
    if (note) push(lines, note);
    if (!k.host) push(lines, T('Send the address to check, for example 1.1.1.1 or ya.ru.', 'Отправьте адрес для проверки, например 1.1.1.1 или ya.ru.'));
    for (let r in (k.rows || []))
        push(lines, (r.ok ? '🟢 ' : '🔴 ') + ui.B(r.name) + ' — ' + (r.ok ? r.ms + T(' ms', ' мс') + (r.loss ? T(' · lost ', ' · потеряно ') + r.loss + ' %' : '') :
                    r.unknown ? T('address not found', 'адрес не найден') : T('no answer', 'нет ответа')));
    if (job.busy('ping')) push(lines, '⏳ ' + T('Testing…', 'Идёт проверка…'));
    else if (k.host) {
        push(rows, [{text:T('➡️ Main route', '➡️ Основной маршрут'), callback_data:'kp:-'}]);
        for (let l in links()) push(rows, [{text:ui.shortName(l.name), callback_data:'kp:' + l.device}]);
        push(rows, [{text:T('✏️ Another address', '✏️ Другой адрес'), callback_data:'kp'}]);
    }
    push(rows, [{text:T('← Network', '← Сеть'), callback_data:'w'}, {text:T('🏠 Menu', '🏠 Меню'), callback_data:'v:m'}]);
    return {text:join('\n', lines), markup:{inline_keyboard:rows}};
}
function show(mid, page) {
    enqueue(page.text, 'info', mid ? {method:'editMessageText', edit:mid, markup:page.markup, html:true, raw:true, urgent:true} :
                                     {markup:page.markup, html:true, raw:true, reply:true});
}
function pingRun(device, mid) {
    let k = state.ping, l = device == '-' ? {device:'-', name:T('Main route', 'Основной маршрут')} : filter(links(), (x) => x.device == device)[0];
    if (!k?.host || !l) return false;
    return job.run('ping', PING_S, () => {
        let p = fs.popen('timeout 15 ' + PING + ' -4 -c 4 -W 2 ' + (l.device == '-' ? '' : '-I ' + l.device + ' ') + k.host + ' 2>&1', 'r'), out = p ? p.read('all') : '';
        if (p) p.close();
        let loss = match(out, /([0-9]{1,3})% packet loss/), rtt = match(out, /= [0-9.]+\/([0-9.]+)\//);
        return {ms:rtt ? int(+rtt[1] + 0.5) : null, loss:loss ? int(loss[1]) : null, unknown:!!match(out, /bad address|unknown host|not known|resolve/)};
    }, (r) => {
        // another address typed meanwhile: this answer is not its
        if (state.ping != k) return;
        k.rows = filter(k.rows || [], (x) => x.device != l.device);
        push(k.rows, {device:l.device, name:l.name, ok:r?.ms != null, ms:r?.ms, loss:r?.loss, unknown:r?.unknown});
        // sent anew when it was a command, edited when it was a button
        show(mid, pingPage());
    });
}
// /ping <host>, or the answer to the page's question
function pingText(text) {
    let host = hostOf(text);
    state.ask = null;
    if (!host) {
        state.ping = null;
        state.ask = {what:'ping', until:time() + 300};
        show(null, pingPage(length(trim(text || '')) ? '⚠️ ' + T('This is not an address.', 'Это не похоже на адрес.') : null));
        return;
    }
    // the one under way keeps its page and its answer (audit of r70)
    if (job.busy('ping')) { show(null, pingPage('⏳ ' + T('Check already in progress', 'Проверка уже идёт'))); return; }
    state.ping = {host, rows:[]};
    pingRun('-', null);
}

function clientsPage() {
    let all = clients(), on = filter(all, (c) => c.on), off = length(all) - length(on), lines = ['👥 ' + ui.B(T('Devices in the network', 'Устройства в сети')) + ' · ' + length(on)];
    for (let c in slice(on, 0, 30)) push(lines, (c.wifi ? '📶 ' : '🔌 ') + (c.name ? ui.B(c.name) + ' · ' : '') + ui.C(c.ip));
    if (length(on) > 30) push(lines, T('and ', 'и ещё ') + (length(on) - 30));
    if (!length(on)) push(lines, T('No device answers now.', 'Сейчас ни одно устройство не отвечает.'));
    if (off) push(lines, ui.I(T('Seen earlier, silent now: ', 'Были в сети раньше, сейчас не отвечают: ') + off));
    push(lines, '', ui.freshWords());
    return {text:join('\n', lines), markup:{inline_keyboard:[[{text:T('🔄 Refresh', '🔄 Обновить'), callback_data:'kc'}],
        [{text:T('← Network', '← Сеть'), callback_data:'w'}, {text:T('🏠 Menu', '🏠 Меню'), callback_data:'v:m'}]]}};
}

// «medvemodem diag profile» of every modem on USB in one file: the same report as LuCI's, cleaned by the program itself
function report() {
    let ids = filter(state.deviceIds, (id) => state.deviceSafe[id]?.present && match(id, /^[A-Za-z0-9:._@\/+-]{1,200}$/));
    let rnd = fs.readfile('/dev/urandom', 6), file = DIR + '/log-' + (rnd ? hexenc(rnd) : time()) + '.txt';
    if (!length(ids)) return 'none';
    return job.run('report', min(length(ids), 8) * (ONE_REPORT_S + 2) + ONE_REPORT_S + 15, () => {
        let parts = [], common = fs.popen('timeout ' + ONE_REPORT_S + ' ' + CLI + ' diag overview --lang ' + T('en', 'ru') + ' 2>/dev/null', 'r'), brief = [];
        // the router, the stability and the summary once, before the modems; an engine without it leaves the modems alone (r71)
        let first = common ? common.read('all') : '', o = null;
        if (common) common.close();
        try { o = json(first); } catch (e) {}
        if (type(o?.summary) == 'array') {
            push(parts, trim(first));
            brief = filter(slice(type(o.brief) == 'array' ? o.brief : [], 0, 8), (l) => type(l) == 'string');
        }
        let lead = length(parts);
        for (let id in slice(ids, 0, 8)) {
            let p = fs.popen("timeout " + ONE_REPORT_S + " " + CLI + " diag profile '" + id + "' --stdout 2>/dev/null", 'r'), out = p ? p.read('all') : '';
            if (p) p.close();
            if (substr(trim(out || ''), 0, 1) == '{') push(parts, trim(out));
        }
        return length(parts) > lead && fs.writefile(file, '[' + join(',\n', parts) + ']\n') ? {n:length(parts) - lead, brief:map(brief, (l) => substr(l, 0, 300))} : null;
    }, (r) => {
        let t = localtime(time()), sent = false, n = r?.n;
        if (n) sent = enqueue(sprintf(T('🩺 Diagnostics report · modems: %d. SIM and phone numbers, IMEI and passwords are removed; look it through before you pass it on.',
                                        '🩺 Отчёт диагностики · модемов: %d. Номера SIM и телефонов, IMEI и пароли удалены. Перед отправкой просмотрите файл.'), n) + (length(r.brief) ? '\n\n' + join('\n', r.brief) : ''), 'info',
                                {method:'sendDocument', file, filename:sprintf('medvemodem-report-%04d%02d%02d-%02d%02d.json', t.year, t.mon, t.mday, t.hour, t.min)});
        log.syslog(log.LOG_INFO, 'control_report_%s', sent ? 'queued' : 'failed');
        if (sent) return;
        fs.unlink(file);
        enqueue('❌ ' + T('The report could not be made.', 'Не удалось собрать отчёт.'), 'info', {html:true, reply:true});
    }, () => fs.unlink(file)) ? 'started' : 'busy';
}

function reportText() {
    let r = report();
    return r == 'started' ? T('Collecting, the file comes in a minute', 'Собираю отчёт, файл придёт в течение минуты') :
           r == 'busy' ? T('Already in progress', 'Уже выполняется') : T('No modems', 'Модемов нет');
}
function onPress(p, answer, edit, mid) {
    if (p.kind == 'tool_clients') { answer(''); show(mid, clientsPage()); return; }
    if (p.kind == 'tool_report') {
        answer(reportText());
        return;
    }
    if (p.kind == 'tool_ping_ask') {
        if (job.busy('ping')) { answer(T('Check already in progress', 'Проверка уже идёт')); return; }
        state.ping = null;
        state.ask = {what:'ping', until:time() + 300};
        answer('');
        show(mid, pingPage());
        return;
    }
    if (!state.ping?.host) { answer(T('Button expired', 'Кнопка устарела')); show(mid, pingPage()); return; }
    answer(pingRun(p.device, mid) ? T('Checking…', 'Проверка…') : T('Check already in progress', 'Проверка уже идёт'));
    show(mid, pingPage());
}

export { clientsPage, hostOf, onPress, parse, pingPage, pingText, reportText };
