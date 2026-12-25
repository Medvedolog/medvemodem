// SPDX-License-Identifier: GPL-3.0-only
// «SIM» of a modem (the owner, 2026-12-22): the slot in use and an eSIM's profiles, read when the page asks and switched
// after a confirmation, with management allowed only. An ICCID stays in the bot's memory for the switch: it is in no
// text, button, file or log. What came of a switch the engine's own watch tells (notify.uc «simwatch»).
'use strict';
import * as log from 'log';
import * as ui from './ui.uc';
import * as job from './job.uc';
import { T, W } from './lang.uc';
import { cut, label } from './safe.uc';
import { CONTROL, state } from './conf.uc';
import { enqueue } from './queue.uc';
import { idByKey } from './engine.uc';

// a reading: the chip and its profiles, 60 s each at most, and with ModemManager let go first half a minute more
const READ_S = 130, TAKE_S = 170, SWITCH_S = 60, PROFILE_S = 90, CONFIRM_S = 300;

// ei:<key> the page; es/eS:<key>:<slot>:<stamp> a slot asked and confirmed; er:<key>:<stamp> read the eSIM, eT the same
// with ModemManager let go; ep/eP:<key>:<n>:<read> a profile of that very reading asked and confirmed
function parse(data) {
    if (type(data) != 'string') return null;
    let m = match(data, /^ei:([a-f0-9]{16})$/);
    if (m) return {kind:'sim_page', key:m[1]};
    m = match(data, /^e([sS]):([a-f0-9]{16}):([1-4]):([a-f0-9]{6})$/);
    if (m) return {kind:m[1] == 's' ? 'sim_slot_ask' : 'sim_slot', key:m[2], n:int(m[3]), stamp:m[4]};
    m = match(data, /^e([rT]):([a-f0-9]{16}):([a-f0-9]{6})$/);
    if (m) return {kind:m[1] == 'r' ? 'sim_read' : 'sim_read_take', key:m[2], stamp:m[3]};
    m = match(data, /^e([pP]):([a-f0-9]{16}):([0-9]{1,2}):([a-f0-9]{6})$/);
    if (m) return {kind:m[1] == 'p' ? 'sim_profile_ask' : 'sim_profile', key:m[2], n:int(m[3]), stamp:m[4]};
    return null;
}

// LuCI's words (modem.js esimWhy)
const WHY = {owner_busy:['the control port is held by ModemManager or QModem', 'порт управления занят ModemManager или QModem — доступ к чипу eSIM сейчас невозможен'],
    transport_unavailable:['no way to the chip of this modem (no free QMI, MBIM or AT port)', 'нет доступа к чипу модема — свободный порт QMI, MBIM или AT не найден'],
    operation_busy:['another operation is running on this modem, try again in a minute', 'с модемом выполняется другая операция, повторите через минуту'],
    lpac_missing:['the lpac program is not installed (package medvemodem-lpac)', 'программа lpac не установлена (пакет medvemodem-lpac)'],
    driver_unavailable:['the installed lpac lacks the driver this modem needs', 'в установленном lpac нет драйвера, нужного этому модему'],
    euicc_absent:['no eSIM chip answered', 'чип eSIM не ответил'], timeout:['the chip did not answer in time', 'чип не ответил вовремя'],
    stale_generation:['the modem was re-plugged during the reading, try again', 'модем переподключился во время чтения, повторите']};
const SLOT_WHY = {'the modem is frozen by the operator':['modem management is paused', 'управление модемом приостановлено'],
    'this slot is in use already':['this slot is in use already', 'этот слот уже используется'],
    'a recovery or a connection of this modem is running':['the modem is being connected or restored', 'модем подключается или восстанавливается'],
    'a SIM operation of this modem is running':['another SIM operation is running', 'уже идёт другая операция с SIM']};
function why(r) {
    if (index(r?.detail || '', 'profileNotInDisabledState') >= 0) return T('this profile is already in use', 'этот профиль уже используется');
    if (index(r?.detail || '', 'iccidOrAidNotFound') >= 0) return T('the chip has no such profile any more: read it again', 'на чипе уже нет такого профиля: прочитайте eSIM заново');
    let w = r?.refused || r?.error;
    return W(WHY[w]) || W(SLOT_WHY[w]) || ui.esc(label(w)) || T('no answer', 'нет ответа');
}
// a modem someone else holds or that is paused is left alone
function usable(d) { return CONTROL && d?.present && !d.frozen && state.engine == 'ok'; }
function profileName(p) { return cut(p.name || p.provider || T('unnamed profile', 'профиль без названия'), 48); }

// a profile's name as its owner wrote it, a phone number in it too («[hidden]_Tinkoff», the owner's r70); only a run as
// long as an ICCID is hidden
function chipName(v) { return type(v) == 'string' ? cut(replace(replace(v, /[\x01-\x1f\x7f<>]/g, ' '), /[a-fA-F0-9]{15,}/g, '[hidden]'), 64) : ''; }

// slots: the engine's answer to sim_slots, read for this page
function page(id, note) {
    let d = state.deviceSafe[id], key = ui.shortKey(d), st = ui.stamp(time()), rows = [], r = null, e = state.esim?.id == id ? state.esim : null;
    let lines = ['💳 ' + ui.B('SIM') + ' · ' + ui.esc(ui.shortName(d.name))], busy = job.busy('sim');
    let sl = d.facts?.slots, list = [], active = sl?.active;
    if (sl?.native) {
        try { r = state.bus.call('medvemodem', 'sim_slots', {id}); } catch (err) { r = null; }
        active = type(r?.active) == 'int' && r.active > 0 ? r.active : null;
        for (let x in (type(r?.slots) == 'array' ? r.slots : [])) if (type(x?.id) == 'int') push(list, {n:x.id, name:label(x.label) || 'SIM' + x.id});
        if (r?.switchable !== true) sl = null;
    } else if (sl) for (let i = 1; i <= sl.n; i++) push(list, {n:i, name:sprintf(T('slot %d', 'слот %d'), i)});
    if (d.sim?.name || d.sim?.number) push(lines, ui.joined([d.sim.name ? '«' + ui.esc(d.sim.name) + '»' : null, d.sim.number ? ui.C(d.sim.number) : null]));
    if (length(list) > 1)
        for (let x in list) push(lines, (x.n == active ? '🟢 ' : active ? '⚪ ' : '• ') + ui.esc(x.name) + (x.n == active ? T(' — in use', ' — используется') : ''));
    // two «not in use» slots were a lie: which one works is not known until the modem is asked (the owner's r70)
    if (length(list) > 1 && !active) push(lines, busy ? T('Asking the modem which slot is in use…', 'Уточняю у модема, какой слот используется…') :
                                                        T('The modem did not say which slot is in use.', 'Модем не сообщил, какой слот используется.'));
    if (e?.list) {
        push(lines, '', '📲 ' + ui.B('eSIM') + (length(e.list) ? '' : ' — ' + T('no profiles on the chip', 'профилей на чипе пока нет')));
        for (let p in e.list) push(lines, (p.on ? '🟢 ' : '⚪ ') + ui.esc(profileName(p)) + (p.provider && p.provider != p.name ? ' · ' + ui.esc(p.provider) : '') + (p.on ? T(' — in use', ' — используется') : ''));
    }
    if (note) push(lines, '', note);
    if (busy && !state.slotAsking) push(lines, '', '⏳ ' + T('Working with the SIM, up to two minutes…', 'Идёт работа с SIM, это займёт до двух минут…'));
    if (!CONTROL) push(lines, ui.I(T('Control from Telegram is off in LuCI.', 'Управление из Telegram отключено в LuCI.')));
    if (usable(d) && !busy) {
        let row = [];
        if (sl && length(list) > 1) for (let x in slice(list, 0, 4)) if (x.n != active) push(row, {text:'🔀 ' + x.name, callback_data:'es:' + key + ':' + x.n + ':' + st});
        if (length(row)) push(rows, row);
        for (let i = 0; i < length(e?.list || []) && i < 8; i++)
            if (!e.list[i].on) push(rows, [{text:'🔀 ' + profileName(e.list[i]), callback_data:'ep:' + key + ':' + i + ':' + e.read}]);
        push(rows, [{text:e?.list ? T('📲 Read the eSIM again', '📲 Прочитать eSIM заново') : T('📲 Read the eSIM', '📲 Прочитать eSIM'), callback_data:'er:' + key + ':' + st}]);
    }
    if (busy) push(rows, [{text:T('🔄 Refresh', '🔄 Обновить'), callback_data:'ei:' + key}]);
    push(rows, [{text:T('← Back to the modem', '← К модему'), callback_data:'m:' + key}, {text:T('🏠 Menu', '🏠 Меню'), callback_data:'v:m'}]);
    return {text:join('\n', filter(lines, (l) => l != null)), markup:{inline_keyboard:rows}};
}
function show(mid, id, note) {
    let pg = state.deviceSafe[id] ? page(id, note) : ui.modemList({ids:state.deviceIds, devices:state.deviceSafe, uplinks:state.uplinks}, 0);
    enqueue(pg.text, 'info', {method:'editMessageText', edit:mid, markup:pg.markup, html:true, urgent:true});
}
function question(key, text, yes) {
    return {text:'❓ ' + ui.B(T('Confirm', 'Подтвердите')) + '\n' + text,
            markup:{inline_keyboard:[[{text:T('✅ Yes', '✅ Да'), callback_data:yes}, {text:T('✖️ Cancel', '✖️ Отмена'), callback_data:'ei:' + key}]]}};
}

// the chip, then its profiles: seconds each; with take ModemManager lets go of the modem first (asked before)
function read(id, take, mid) {
    let limit = take ? TAKE_S : READ_S;
    return job.run('sim', limit, () => {
        // each step within what is left, so the answer comes before the job is ended (audit of r70)
        let till = clock(true)[0] + limit - 5, left = () => max(5, min(60, till - clock(true)[0]));
        let st = null, args = take ? {id, takeover:true} : {id};
        for (let i = 0; i < 10; i++) {
            st = job.ask('esim_status', args, left());
            if (!take || st?.error != 'taking_over') break;
            sleep(3000);
        }
        if (!st?.ok || st.euicc?.state == 'unreachable' || st.euicc?.state == 'absent')
            return {error:st?.euicc?.state == 'absent' ? 'absent' : st?.error || 'owner_busy', detail:label(st?.detail), can:st?.target?.takeover_possible === true};
        let p = job.ask('esim_action', {id, action:'profiles'}, left()), list = [];
        if (!p?.ok || type(p.data) != 'array') return {error:p?.error || 'timeout', detail:label(p?.detail)};
        for (let x in slice(p.data, 0, 16))
            if (type(x?.iccid) == 'string' && match(x.iccid, /^[0-9]{18,20}$/))
                push(list, {iccid:x.iccid, name:chipName(x.profileNickname || x.profileName), provider:label(x.serviceProviderName), on:x.profileState == 'enabled'});
        return {list};
    }, (r) => {
        state.esim = r?.list ? {id, list:r.list, read:sprintf('%06x', time() & 0xffffff), at:time()} : null;
        log.syslog(log.LOG_INFO, 'control_esim_read_%s', r?.list ? 'done' : 'failed');
        if (!r?.list && r?.can && !take && state.deviceSafe[id]) {
            let q = question(ui.shortKey(state.deviceSafe[id]),
                T('To read the eSIM, MedveModem takes this modem from ModemManager for about two minutes: the internet through this modem is off meanwhile, then ModemManager takes it back and connects it. Continue?',
                  'Для чтения eSIM MedveModem временно освободит модем от ModemManager (примерно на 2 минуты). Интернет на этом модеме пропадёт, затем ModemManager снова возьмёт его под управление и восстановит соединение. Продолжить?'),
                'eT:' + ui.shortKey(state.deviceSafe[id]) + ':' + ui.stamp(time()));
            enqueue(q.text, 'info', {method:'editMessageText', edit:mid, markup:q.markup, html:true, urgent:true});
            return;
        }
        show(mid, id, r?.list ? null : r?.error == 'absent' ?
            T('There is no eSIM chip in this modem (or the SIM inserted is an ordinary one).', 'В этом модеме нет чипа eSIM (или вставлена обычная SIM-карта).') :
            '❌ ' + sprintf(T('eSIM not read: %s.', 'eSIM не прочитана: %s.'), why(r)));
    });
}
// the slot in use where the modem's own command tells it, asked once a minute at most when its page is opened
function askSlot(id, mid) {
    if (!usable(state.deviceSafe[id]) || !state.deviceSafe[id].facts?.slots?.native || state.slotAsked?.[id] > time() - 60) return false;
    let r = null;
    try { r = state.bus.call('medvemodem', 'sim_slots', {id}); } catch (e) { r = null; }
    if (r?.switchable !== true || r.active > 0) return false;
    state.slotAsking = job.run('sim', 25, () => { job.ask('sim_slots', {id, refresh:true}, 20); return true; }, () => { state.slotAsking = false; show(mid, id); });
    if (state.slotAsking) state.slotAsked = {...(state.slotAsked || {}), [id]:time()};
    return state.slotAsking;
}
function switchSlot(id, n, mid) {
    return job.run('sim', SWITCH_S, () => {
        let r = job.ask('sim_slot', {id, slot:n}, 50);
        return r ? {ok:r.ok === true || (r.state != null && r.state != 'failed' && !r.refused && !r.error), refused:r.refused, error:r.error} : null;
    }, (r) => {
        log.syslog(log.LOG_INFO, 'control_sim_slot_%s', r?.ok ? 'done' : 'refused');
        state.last.devices = 0;
        if (r?.ok) state.esim = null;	/* the chip of the other slot is another one */
        show(mid, id, r?.ok ? '✅ ' + sprintf(T('Switching to slot %d. The connection comes back in a minute or two, the outcome comes as a message.',
                                                'Переключаю на слот %d. Связь вернётся через 1–2 минуты, о результате придёт сообщение.'), n) :
                              '❌ ' + T('The slot is not switched: ', 'Не удалось переключить слот: ') + why(r));
    });
}
function switchProfile(id, p, mid) {
    return job.run('sim', PROFILE_S, () => {
        let r = job.ask('esim_action', {id, action:'enable', iccid:p.iccid}, 80);
        return r ? {ok:r.ok === true, error:r.error, detail:label(r.detail), restart:r.restart_advised === true} : null;
    }, (r) => {
        log.syslog(log.LOG_INFO, 'control_esim_switch_%s', r?.ok ? 'done' : 'refused');
        state.last.devices = 0;
        if (r?.ok && state.esim?.id == id) for (let x in state.esim.list) x.on = x.iccid == p.iccid;
        let name = ui.esc(profileName(p));
        show(mid, id, !r?.ok ? '❌ ' + sprintf(T('eSIM not switched: %s.', 'eSIM не переключена: %s.'), why(r)) : '✅ ' + sprintf(r.restart ?
            T('Switched to “%s”. This modem keeps the old profile until it restarts: press “Restart the modem” on its card.',
              'Включён профиль «%s». Этот модем сохраняет прежний профиль до перезапуска — нажмите «Перезагрузить модем» в карточке.') :
            T('Switched to “%s”. The modem reads the SIM again; the connection comes back in a few minutes.',
              'Включён профиль «%s». Модем перечитывает SIM, связь вернётся через несколько минут.'), name));
    });
}

function onPress(p, answer, edit, mid) {
    let id = idByKey(p.key), d = id ? state.deviceSafe[id] : null;
    if (!d) { answer(T('Modem not found — list refreshed', 'Модем не найден, список обновлён')); show(mid, null); return; }
    if (p.kind == 'sim_page') { answer(''); askSlot(id, mid); edit(page(id)); return; }
    if (!CONTROL) { answer(T('Control disabled in LuCI', 'Управление отключено в LuCI')); edit(page(id)); return; }
    let prof = p.kind == 'sim_profile_ask' || p.kind == 'sim_profile', x = null;
    // a profile by the very reading its button was drawn from
    if (prof) x = state.esim?.id == id && state.esim.read == p.stamp && time() - state.esim.at < 1800 ? state.esim.list[p.n] : null;
    // a confirmation is good for five minutes, not for the half hour of a page's button (audit of r70)
    if (p.kind == 'sim_profile' && !(state.esim?.asked?.n == p.n && time() - state.esim.asked.at < CONFIRM_S)) x = null;
    let old = (p.kind == 'sim_slot' || p.kind == 'sim_read_take') && ((int(time() / 60) - hex(p.stamp)) & 0xffffff) > CONFIRM_S / 60;
    if (prof ? !x : old || !ui.stampFresh(p.stamp, time())) { answer(T('Button expired — page refreshed', 'Кнопка устарела, страница обновлена')); edit(page(id)); return; }
    if (!usable(d)) { answer(T('The modem is not available now', 'Модем сейчас недоступен')); edit(page(id)); return; }
    if (p.kind == 'sim_slot_ask') {
        answer('');
        edit(question(p.key, sprintf(T('Switch “%s” to SIM slot %d? The connection through it drops for 1–3 minutes.',
                                       'Переключить «%s» на слот SIM %d? Связь через этот модем пропадёт на 1–3 минуты.'), ui.esc(d.name), p.n), 'eS:' + p.key + ':' + p.n + ':' + ui.stamp(time())));
        return;
    }
    if (p.kind == 'sim_profile_ask') {
        answer('');
        state.esim.asked = {n:p.n, at:time()};
        edit(question(p.key, sprintf(T('Switch the eSIM to “%s”? The connection through this modem drops for 1–3 minutes while the modem reads the SIM again; then MedveModem connects it with the new profile.',
                                       'Переключить eSIM на «%s»? Связь через этот модем пропадёт на 1–3 минуты, пока он перечитывает SIM. Затем MedveModem подключит его с новым профилем.'), ui.esc(profileName(x))),
                      'eP:' + p.key + ':' + p.n + ':' + p.stamp));
        return;
    }
    let ok = p.kind == 'sim_slot' ? switchSlot(id, p.n, mid) : p.kind == 'sim_profile' ? switchProfile(id, x, mid) : read(id, p.kind == 'sim_read_take', mid);
    answer(ok ? T('Working…', 'Выполнение…') : T('Already in progress', 'Уже выполняется'));
    edit(page(id));
}

export { onPress, page, parse };
