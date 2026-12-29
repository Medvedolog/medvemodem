'use strict';
// Channel and whitelist mode history view (r63/r64, tester Yuri 2026-12-17).
// Kept separate from chan.uc so each bot module stays under 400 lines (test_b1_review).
import * as ui from './ui.uc';
import { T } from './lang.uc';
import { state } from './conf.uc';
import { stepWord } from './safe.uc';

function histDur(sec) {
    let n = int(sec || 0);
    if (n < 60) return sprintf(T('%d s', '%d с'), n);
    let m = int(n / 60), h = int(m / 60);
    if (h < 1) return sprintf(T('%d min', '%d мин'), m);
    return m % 60 ? sprintf(T('%d h %d min', '%d ч %d мин'), h, m % 60) : sprintf(T('%d h', '%d ч'), h);
}

// the time of an event, its day before it when that is not today: a week's events showed the hours alone
function histWhen(at, now) {
    if (!at) return '—';
    let t = localtime(at), d = localtime(now);
    return (t.mday == d.mday && t.mon == d.mon && t.year == d.year ? '' : sprintf('%02d.%02d ', t.mday, t.mon)) +
           sprintf('%02d:%02d', t.hour, t.min);
}

// a channel's name as every other page says it now; the recorded one for a modem that is gone
function histName(s, dev, name) {
    for (let p in (type(s?.uplinks?.paths) == 'array' ? s.uplinks.paths : []))
        if (dev && p.device == dev) return ui.channelName(s, p);
    return name || dev || '?';
}

// two lines an event: when and what, then the details (the owner, 2026-12-22: «тут все кучей»)
function histEventLine(e, now, s) {
    let head = ui.C(histWhen(e.t, now)) + ' ', dur = e.duration_s ? histDur(e.duration_s) : '', what, more = null;
    if (e.kind == 'switch') {
        let why = {
            no_answer: T('no answer', 'канал не отвечал'),
            limited: T('restricted', 'ограничен оператором'),
            pin: T('pinned', 'закреплён'),
            manual: T('manual', 'вручную'),
            gone: T('connection lost', 'соединение пропало'),
            failback: T('returned', 'вернулся'),
            quota: T('SIM cap', 'лимит SIM')
        }[e.reason] || e.reason || '';
        what = '🔀 ' + T('Main: ', 'Основной: ') + ui.B(histName(s, e.to_dev, e.to_name));
        more = ui.joined([T('instead of ', 'вместо ') + ui.esc(histName(s, e.from_dev, e.from_name)), ui.esc(why)]);
    } else if (e.kind == 'wlmode') {
        let on = e.action == 'on';
        what = on ? '🛡 ' + T('Whitelist mode ON', 'Режим белых списков включён') : '🔓 ' + T('Whitelist mode OFF', 'Режим белых списков выключен');
        more = ui.joined([e.server ? ui.esc(e.server) : null, !on ? dur : null]);
    } else if (e.kind == 'outage') {
        what = '🔴 ' + ui.B(T('No internet', 'Нет интернета'));
        more = ui.joined([dur, e.last_name || e.last_dev ? T('last: ', 'последний: ') + ui.esc(histName(s, e.last_dev, e.last_name)) : null]);
    } else if (e.kind == 'recovery') {
        what = '🔧 ' + ui.B(histName(s, e.dev, e.name)) + ': ' + (stepWord(e.level) || T('recovery', 'восстановление'));
        more = e.state == 'ok' ? T('helped', 'помогло') + (e.internet_s ? T(', the internet in ', ', интернет через ') + histDur(e.internet_s) : '') :
               e.state == 'unused' ? T('the connection is off', 'соединение отключено') : T('did not help', 'не помогло');
    } else if (e.kind == 'service') {
        what = '⏸ ' + T('Service offline', 'Служба не работала');
        more = dur;
    } else {
        let lim = e.state == 'limited';
        what = (lim ? '🟡 ' : '🟠 ') + ui.B(histName(s, e.dev, e.name));
        more = ui.joined([e.recovered ? (lim ? T('whitelist lifted', 'белые списки сняты') : T('dropped & back', 'обрыв и восстановление')) :
                                        (lim ? T('whitelist only', 'только белый список') : T('no answer', 'не отвечает')), dur]);
    }
    return head + what + (more ? '\n└ ' + more : '');
}

// what happened to the internet, only what did happen: a row of zeros said nothing
function histSummary(sm) {
    let n = int(sm.no_internet_count || 0), out = [];
    push(out, sm.no_internet_s > 0 || n ? '🔴 ' + T('No internet: ', 'Без интернета: ') + ui.B(histDur(sm.no_internet_s)) +
                  (n ? ' (' + ui.plural(n, T('time', 'раз'), T('times', 'раза'), T('times', 'раз')) + ')' : '') :
              '🟢 ' + T('The internet was not lost', 'Интернет не пропадал'));
    if (sm.wlmode_s > 0) push(out, '🛡 ' + T('Whitelist mode: ', 'Режим белых списков: ') + histDur(sm.wlmode_s));
    if (sm.backup_s > 0) push(out, '🔁 ' + T('On a backup channel: ', 'На резервном канале: ') + histDur(sm.backup_s));
    if (sm.service_down_s > 0) push(out, '⏸ ' + T('Service offline: ', 'Служба не работала: ') + histDur(sm.service_down_s));
    return join('\n', out);
}
function histChannel(c, s) {
    let up = c.up_pct || 0, n = int(c.drops || 0);
    // 99.96 % with a drop is not «100 %»
    let pct = up >= 100 || up >= 99.95 && !n ? '100' : up >= 99.95 ? '99.9' : sprintf('%.1f', up);
    return (up >= 99 ? '🟢 ' : up >= 50 ? '🟡 ' : '🔴 ') + ui.B(histName(s, c.dev, c.name)) + ' — ' + replace(pct, '.', T('.', ',')) + ' %' +
           (n ? ' · ' + ui.plural(n, T('drop', 'обрыв'), T('drops', 'обрыва'), T('drops', 'обрывов')) : '');
}

function histPage(period, s, wl) {
    let per = (period == 'week' || period == 'month') ? period : 'day';
    let r = null;
    try { r = state.bus.call('medvemodem', 'channel_history', {period: per, filter: wl ? 'wl' : 'all', limit: 12}); } catch (e) { r = null; }
    let pName = per == 'week' ? T('7 d', 'Неделя') : per == 'month' ? T('30 d', 'Месяц') : T('24 h', 'Сутки');
    let blocks = ['📜 ' + ui.B(T('Connection history', 'История связи')) + ' · ' + pName + (wl ? T(' · whitelists', ' · белые списки') : '')];
    if (!r) push(blocks, T('History is unavailable.', 'История недоступна.'));
    else {
        push(blocks, histSummary(r.summary || {}));
        let chs = slice(r.summary?.channels || [], 0, 10), evs = slice(r.events || [], 0, 10);
        if (length(chs)) push(blocks, '📶 ' + ui.B(T('Channels: time connected', 'Каналы: время на связи')) + '\n' + join('\n', map(chs, (c) => histChannel(c, s))));
        push(blocks, length(evs) ? '🗓 ' + ui.B(T('Events', 'События')) + '\n' + join('\n', map(evs, (e) => histEventLine(e, r.to || time(), s))) :
                                   T('No events for this period.', 'За этот период событий нет.'));
    }
    let st = ui.stamp(time()), of = (p, w) => 'ch:' + p + (w ? ':w:' : ':') + st;
    let rows = [[
        {text: (per == 'day' ? '• ' : '') + T('24 h', 'Сутки'), callback_data: of('day', wl)},
        {text: (per == 'week' ? '• ' : '') + T('7 d', 'Неделя'), callback_data: of('week', wl)},
        {text: (per == 'month' ? '• ' : '') + T('30 d', 'Месяц'), callback_data: of('month', wl)}
    ], [{text: (wl ? '' : '• ') + T('Everything', 'Всё'), callback_data: of(per, false)}, {text: (wl ? '• ' : '') + T('Whitelists', 'Только БС'), callback_data: of(per, true)}],
       ...ui.historyKeys('h')];
    return {text: join('\n\n', blocks), markup: {inline_keyboard: rows}};
}

export { histPage, histEventLine, histSummary, histChannel };
