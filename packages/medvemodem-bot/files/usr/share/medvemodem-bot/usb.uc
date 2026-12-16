'use strict';
// «🔌 USB» under «🛠 Обслуживание» (the owner's r52 plan, 2026-12-13, items D11/D12): what is on the router's USB, as
// lsusb shows it but with the modem MedveModem has on each port, and the restart of a USB controller (all its ports)
// behind a confirmation. The engine's own usbtree and usb_rescue / usb_rescue_run, as LuCI uses them: the engine refuses
// a controller with a mounted disk on it or devices changed since the list was shown (its fingerprint), so the bot only
// shows and asks.
import { open } from 'fs';
import * as ui from './ui.uc';
import { T } from './lang.uc';
import { CONTROL, state } from './conf.uc';

const MAX_LINES = 40;

// pu the list, puc the controllers, puc<key> asks for the controller by its name's key, puY<token>:<stamp> confirms
// what that one ask page showed: the token is one-shot and holds the controller and its fingerprint (the r52 audit: a
// row number let a stale button confirm another controller after the list changed)
function parse(data) {
    if (type(data) != 'string') return null;
    if (data == 'pu') return {kind:'usb_page'};
    if (data == 'puc') return {kind:'usb_ctl'};
    let m = match(data, /^puc([a-f0-9]{8})$/);
    if (m) return {kind:'usb_ask', key:m[1]};
    m = match(data, /^puY([a-f0-9]{8}):([a-f0-9]{6})$/);
    if (m) return {kind:'usb_go', token:m[1], stamp:m[2]};
    return null;
}

// a controller's key: its name (the kernel's, stable while the router runs), hashed short for callback_data
function ctlKey(name) {
    let h = 5381;
    for (let i = 0; i < length(name); i++) h = ((h * 33) ^ ord(name, i)) & 0xffffffff;
    return sprintf('%08x', h);
}

let tokSeq = 0;

// a confirmation's one-time key. Without /dev/urandom: the clock's nanoseconds, a counter and the last key, not the
// second alone (the r53 audit: a key a press of the same second could repeat)
function token() {
    let f = open('/dev/urandom', 'r'), b = f ? f.read(4) : null;
    if (f) f.close();
    let h = 0;
    if (b && length(b) == 4) for (let i = 0; i < 4; i++) h = h * 256 + ord(b, i);
    else {
        let c = clock(true) || clock() || [time(), 0], prev = state.usbAsk ? '' + state.usbAsk.token : '';
        h = ctlKey(sprintf('%d.%d.%d.%s', c[0], c[1], ++tokSeq, prev));
        return h;
    }
    return sprintf('%08x', h & 0xffffffff);
}

function call(method, args) {
    let r = null;
    try { r = state.bus ? state.bus.call('medvemodem', method, args || {}) : null; } catch (e) { r = null; }
    return type(r) == 'object' ? r : null;
}

function back() {
    return [{text:T('← Back', '← Назад'), callback_data:'pw'}, {text:T('🏠 Menu', '🏠 Меню'), callback_data:'v:m'}];
}

// «480 Мбит/с», «5 Гбит/с»
function speed(mbps) {
    if (type(mbps) != 'int' && type(mbps) != 'double' || mbps <= 0) return null;
    if (mbps >= 1000) return replace(sprintf('%g', mbps / 1000.0), '.', T('.', ',')) + T(' Gbit/s', ' Гбит/с');
    return replace(sprintf('%g', mbps), '.', T('.', ',')) + T(' Mbit/s', ' Мбит/с');
}

// one device: «1-1.2 · Quectel EP06 (2c7c:0306) · 480 Мбит/с · 📶 EP06 Билайн»
function nodeLine(n) {
    let what = n.product ? ui.esc(n.product) : n.vidpid ? null : T('unknown device', 'неизвестное устройство');
    let parts = [ui.C(n.label || n.path), ui.joined([what, n.vidpid ? '(' + ui.esc(n.vidpid) + ')' : null], ' '), speed(n.speed_mbps)];
    if (n.modem) push(parts, '📶 ' + (n.name ? ui.B(n.name) : T('modem', 'модем')) + (n.frozen ? ' ❄️' : ''));
    if (n.downgraded) push(parts, '⚠️ ' + T('slower than the port can', 'медленнее, чем позволяет порт'));
    return '• ' + ui.joined(parts, ' · ');
}

function listPage() {
    let r = call('usbtree'), lines = ['🔌 ' + ui.B(T('USB devices', 'USB-устройства'))];
    if (!r) {
        push(lines, T('The MedveModem service does not answer.', 'Служба MedveModem не отвечает.'));
        return {text:ui.joined(lines, '\n'), markup:{inline_keyboard:[back()]}};
    }
    let nodes = type(r.nodes) == 'array' ? r.nodes : [], shown = 0;
    // controllers first, each with what hangs below it (paths sort under their bus)
    let ctls = filter(nodes, n => n.kind == 'controller'), devs = filter(nodes, n => n.kind == 'device');
    sort(ctls, (a, b) => (a.bus || 0) - (b.bus || 0));
    sort(devs, (a, b) => a.path < b.path ? -1 : a.path > b.path ? 1 : 0);
    for (let c in ctls) {
        let mine = filter(devs, d => d.bus == c.bus);
        push(lines, '', '🖥 ' + ui.B(sprintf(T('Bus %d', 'Шина %d'), c.bus)) +
                    (c.controller?.name ? ' · ' + ui.C(c.controller.name) : '') + (speed(c.speed_mbps) ? ' · ' + speed(c.speed_mbps) : ''));
        if (!length(mine)) push(lines, ui.I(T('nothing connected', 'ничего не подключено')));
        for (let d in mine) {
            if (shown++ >= MAX_LINES) break;
            push(lines, nodeLine(d));
        }
    }
    if (shown > MAX_LINES) push(lines, '', ui.I(T('The list is cut: the whole is in LuCI → MedveModem → «Ports and devices».',
                                                 'Список сокращён: целиком он доступен в LuCI → MedveModem → «Порты и устройства».')));
    let away = filter(type(r.absent) == 'array' ? r.absent : [], a => a.last?.modem);
    if (length(away)) {
        push(lines, '', T('Modems gone from USB:', 'Модемы, пропавшие с шины USB:'));
        for (let a in away) push(lines, '• ' + ui.C(a.label || a.path) + (a.last?.name ? ' · ' + ui.B(a.last.name) : ''));
    }
    let rows = [[{text:T('🔄 Refresh', '🔄 Обновить'), callback_data:'pu'}]];
    if (CONTROL) push(rows, [{text:T('♻️ Restart a USB controller', '♻️ Перезапустить USB-контроллер'), callback_data:'puc'}]);
    push(rows, back());
    return {text:ui.joined(lines, '\n'), markup:{inline_keyboard:rows}};
}

// the controllers that carry a modem: usb_rescue is asked by a modem, one modem per controller
function controllers() {
    let r = call('usbtree'), seen = {}, out = [];
    for (let n in (type(r?.nodes) == 'array' ? r.nodes : [])) {
        if (!n.modem || !n.device_id || length(out) >= 10) continue;
        let q = call('usb_rescue', {id:n.device_id});
        let name = q?.controller?.name;
        if (!name || seen[name]) continue;
        seen[name] = true;
        push(out, {id:n.device_id, name:name, driver:q.controller.driver, confirm:q.confirm, blocked:q.blocked,
                   devices:type(q.devices) == 'array' ? q.devices : [], running:q.running === true});
    }
    return out;
}

// the engine's reasons, in the words LuCI uses
function why(s) {
    if (type(s) != 'string' || s == '') return null;
    let m;
    if ((m = match(s, /the router's own storage \((\S+) on/)))
        return sprintf(T('the router\'s own storage (%s) is on this controller: restarting it would take the system down',
                         'на этом контроллере собственный накопитель роутера (%s): его перезапуск уронит систему'), ui.esc(m[1]));
    if ((m = match(s, /a mounted disk \((\S+) on/)))
        return sprintf(T('a disk is mounted from USB (%s): unmount it first, or its data may be lost',
                         'с USB смонтирован диск (%s): сначала размонтируйте его, иначе данные могут пропасть'), ui.esc(m[1]));
    if ((m = match(s, /where (\S+) \(on \S+\) is connected cannot be told/)))
        return sprintf(T('it is unclear which port the disk %s is on: unmount it first',
                         'не удалось определить, к какому порту подключён диск %s — сначала размонтируйте его'), ui.esc(m[1]));
    if (match(s, /the list of mounts could not be read/))
        return T('the list of mounted disks could not be read: restarting the USB is not safe',
                 'не удалось прочитать список смонтированных дисков — перезапускать USB небезопасно');
    if (match(s, /the devices on the controller changed/))
        return T('the devices on the controller changed: look at the list again and confirm',
                 'устройства на контроллере изменились: посмотрите список ещё раз и подтвердите');
    if (match(s, /a rescue is running/))
        return T('a restart of the USB or of the power is already running', 'перезапуск USB или питания уже идёт');
    if (match(s, /the controller has no driver to unbind/))
        return T('the controller has no driver that can be restarted', 'у контроллера нет драйвера, который можно перезапустить');
    return ui.esc(s);
}

function ctlPage(note) {
    let list = controllers(), lines = ['♻️ ' + ui.B(T('Restart a USB controller', 'Перезапуск USB-контроллера')),
        T('Every device on the controller drops off for a few seconds and is found again: the modems on it reconnect, a USB disk on it would be lost.',
          'Все устройства на контроллере отключатся на несколько секунд и определятся заново: модемы переподключатся, а USB-диск потерял бы связь.')];
    if (note) push(lines, '', note);
    let rows = [];
    if (!length(list)) push(lines, '', T('No controller with a modem was found.', 'Контроллер с модемом не найден.'));
    for (let i = 0; i < length(list) && i < 10; i++)
        push(rows, [{text:'♻️ ' + list[i].name + ' · ' + ui.plural(length(list[i].devices), T('device', 'устройство'), T('devices', 'устройства'), T('devices', 'устройств')),
                     callback_data:'puc' + ctlKey(list[i].name)}]);
    push(rows, [{text:T('← Back', '← Назад'), callback_data:'pu'}, {text:T('🏠 Menu', '🏠 Меню'), callback_data:'v:m'}]);
    return {text:ui.joined(lines, '\n'), markup:{inline_keyboard:rows}};
}

function ask(c) {
    let lines = ['❓ ' + ui.B(T('Confirm', 'Подтвердите')),
                 sprintf(T('Restart the USB controller %s? ⚠️ All its devices drop off for a few seconds:',
                           'Перезапустить USB-контроллер %s? ⚠️ На несколько секунд отключатся все его устройства:'), ui.C(c.name))];
    for (let d in c.devices)
        push(lines, '• ' + ui.C(d.usb) + ' · ' + ui.joined([d.product ? ui.esc(d.product) : null, d.vidpid ? '(' + ui.esc(d.vidpid) + ')' : null], ' ') +
                    (d.device_id ? ' · 📶 ' + (d.name ? ui.B(d.name) : T('modem', 'модем')) : ''));
    push(lines, T('The internet through these modems goes for 1–2 minutes. If the bot works through one of them, it is silent for that time.',
                  'Интернет через эти модемы пропадёт на 1–2 минуты. Если связь идёт через один из них, бот на это время замолчит.'));
    let rows = [];
    if (c.blocked) push(lines, '', '⛔ ' + why(c.blocked));
    else {
        // what this page shows is what «Yes» restarts: one token, the last ask page's only
        state.usbAsk = {token:token(), id:c.id, name:c.name, confirm:c.confirm};
        push(rows, [{text:T('✅ Yes, restart', '✅ Да, перезапустить'), callback_data:'puY' + state.usbAsk.token + ':' + ui.stamp(time())},
                     {text:T('✖️ Cancel', '✖️ Отмена'), callback_data:'puc'}]);
    }
    if (c.blocked) push(rows, [{text:T('← Back', '← Назад'), callback_data:'puc'}]);
    return {text:ui.joined(lines, '\n'), markup:{inline_keyboard:rows}};
}

function onPress(p, answer, edit) {
    if (p.kind == 'usb_page') { answer(''); edit(listPage()); return; }
    if (!CONTROL) { answer(T('Control disabled in LuCI', 'Управление отключено в LuCI')); edit(listPage()); return; }
    if (p.kind == 'usb_ctl') { answer(''); edit(ctlPage()); return; }
    if (p.kind == 'usb_ask') {
        let c = null;
        for (let x in controllers()) if (ctlKey(x.name) == p.key) { c = x; break; }
        if (!c) { answer(T('Button expired', 'Кнопка устарела')); edit(ctlPage()); return; }
        answer(''); edit(ask(c)); return;
    }
    // usb_go: this ask page's token, two minutes at most, and the engine's own fingerprint check (devices unchanged
    // since the page)
    // an older page's «Yes» leaves the current one's token alone (the r53 audit)
    let c = state.usbAsk, age = (int(time() / 60) - hex(p.stamp)) & 0xffffff;
    if (!c || c.token != p.token) { answer(T('Button expired', 'Кнопка устарела')); edit(ctlPage()); return; }
    state.usbAsk = null;
    if (age > 2) { answer(T('Button expired', 'Кнопка устарела')); edit(ctlPage()); return; }
    let r = call('usb_rescue_run', {id:c.id, what:'controller', confirm:c.confirm});
    if (r?.result == 'started') {
        answer(T('Restarting', 'Перезапуск'));
        edit({text:'♻️ ' + sprintf(T('The USB controller %s is restarting: the devices are found again in a few seconds, the modems connect in 1–2 minutes.',
                                     'USB-контроллер %s перезапускается: устройства определятся через несколько секунд, модемы подключатся через 1–2 минуты.'), ui.C(c.name)),
              markup:{inline_keyboard:[[{text:T('🔌 USB devices', '🔌 USB-устройства'), callback_data:'pu'}], back()]}});
        return;
    }
    answer(T('Not done', 'Не выполнено'));
    edit(ctlPage('❌ ' + T('Not done: ', 'Не удалось: ') + (why(r?.refused) || T('no answer', 'нет ответа'))));
}

export { parse, onPress };
