// SPDX-License-Identifier: GPL-3.0-only
// What the engine's answers already hold and the screens did not show (the owner, 2026-12-22): why a modem has no
// internet, the APN and TTL in use, the unread SMS, the SIM slot, a channel's speed now, the DNS check. Closed lists,
// numbers and label()ed words only, as safe.uc has it; nothing is asked of a modem for them.
'use strict';
import { label, reading, stepWord } from './safe.uc';
import { T } from './lang.uc';

// LuCI's words for the same links and reasons (common.js CHAIN_LINKS, CHAIN_WHY)
const LINKS = {device:['device', 'устройство'], network:['SIM and network', 'SIM и сеть'], session:['session', 'сеанс'],
               internet:['internet', 'интернет'], dns:['DNS', 'DNS']};
const REASONS = {
    absent:['the modem is not seen on USB', 'модем не обнаружен на USB'],
    composition:['the modem was not fully recognised (no driver or some of its ports)', 'модем распознан не полностью: отсутствует драйвер или часть портов'],
    'service-mode':['the modem is in service mode', 'модем в служебном режиме'],
    'modeswitch-rule':["a usb-modeswitch rule resets the modem's configuration", 'правило usb-modeswitch сбрасывает конфигурацию модема'],
    'sim-missing':['no SIM card', 'нет SIM-карты'], 'sim-locked':['SIM requires PIN', 'для SIM-карты требуется PIN-код'],
    'registration-denied':['the operator refused the registration', 'оператор отказал в регистрации'],
    searching:['the modem searches for a network', 'модем ищет сеть'],
    'not-registered':['the modem is not registered in a network', 'модем не зарегистрирован в сети'],
    'no-session':['no session with the operator', 'сеанс с оператором не установлен'],
    'qmi-frame-format-mismatch':['QMI frame format mismatch between driver and modem (raw-IP / 802.3)', 'у драйвера и модема разный формат кадров QMI (raw-IP / 802.3)'],
    'session-failed':['the session with the operator does not come up', 'сеанс с оператором не устанавливается'],
    whitelist:["only the sites on the operator's whitelist work", 'доступны только сайты из белого списка оператора'],
    'no-answer':['probe hosts unreachable via this modem', 'проверочные адреса не отвечают через этот модем'],
    restricted:['the operator restricted access: check the balance', 'оператор ограничил доступ — проверьте баланс'],
    'modem-offline':['the modem itself is not connected to the internet: check mobile data on its web page', 'сам модем не подключён к интернету — проверьте мобильные данные в его веб-интерфейсе'],
    'dns-failed':["the router's DNS does not answer", 'DNS роутера не отвечает'],
    'dns-intercepted':['carrier intercepts queries to third-party DNS servers', 'оператор перехватывает запросы к сторонним DNS-серверам'],
    'dns-rewritten':['carrier DNS spoofs NXDOMAIN responses with an IP address', 'DNS оператора возвращает адреса для несуществующих доменов'],
    'dns-stub':['DNS returns a stub IP for blocked sites', 'DNS возвращает адрес заглушки для заблокированных сайтов']};

// the engine's watch: why a modem has no connection (LuCI's words, common.js REASONS)
const WATCH = {session_stuck:['the connection does not come up', 'соединение не устанавливается'],
    mm_bearer_stuck:['ModemManager holds a broken connection', 'ModemManager сохраняет неработающее соединение'],
    registration_stuck:['the modem does not register in the network', 'модем не регистрируется в сети'],
    registration_denied:['the network refused the registration', 'сеть отказала в регистрации'],
    modem_firmware_hang:['the modem does not answer', 'модем не отвечает'],
    control_hung:["the modem's control channel is hung", 'управляющий канал модема завис'],
    mm_not_holding:['ModemManager does not manage the modem', 'ModemManager не управляет модемом'],
    no_internet:['connected, but no internet', 'подключено, но нет интернета'],
    no_data_2g:['the modem fell back to 2G, no data is possible', 'модем переключился на 2G, передача данных недоступна'],
    ussd_cs_fallback:['the modem lost the network after a USSD on LTE', 'модем потерял сеть после USSD в LTE']};
const HANDS = {replug:['Replug the modem or unplug the router for 15–20 seconds.',
                       'Переподключите модем или выключите роутер из розетки на 15–20 секунд.'],
               operator:['Check the balance and the SIM card.', 'Проверьте баланс и SIM-карту.']};
// the stage a modem did not get past (the engine's mgr_recstage.c)
const STOP = {port:['the modem did not appear on USB', 'модем не появился на USB'], sim:['the SIM card does not answer', 'SIM-карта не отвечает'],
              'sim:absent':['the modem sees no SIM card', 'модем не видит SIM-карту'], 'sim:locked':['the SIM card asks for its PIN', 'SIM-карта требует PIN-код'],
              network:['the modem did not register in the network', 'модем не зарегистрировался в сети'], ip:['no address from the operator', 'оператор не выдал адрес'],
              internet:['there is an address but no internet', 'адрес получен, но интернета нет']};
// the automatic recovery ran out (the engine's health.gave_up, r71): what the message says of it, or null
function gaveUp(raw) {
    let g = raw?.health?.gave_up, i = raw?.connection?.interface;
    if (type(g) != 'object') return null;
    let stop = STOP[g.at + ':' + g.note] || STOP[g.at] || null;
    return {stop, at:time() - (type(g.for_s) == 'int' ? g.for_s : 0), gone:g.hint == 'gone', hint:g.hint == 'operator' ? 'operator' : 'replug', reason:WATCH[g.reason] ? g.reason : null,
            ran:filter(type(g.ran) == 'array' ? slice(g.ran, 0, 8) : [], (s) => type(s) == 'string' && stepWord(s) != null),
            iface:type(i) == 'string' && match(i, /^[A-Za-z0-9_.-]{1,15}$/) ? i : null};
}
// name, operator: label()ed; via: the channel that carries the internet, or null; up: the internet works; clock: when.
// The clock stays true when the message waited for a way out
function gaveUpText(g, name, operator, via, up, clock) {
    let about = filter([operator, g.iface ? T('interface ', 'интерфейс ') + g.iface : null], (x) => length(x));
    let lines = [sprintf(g.gone ? T('❌ «%s»%s did not come back after a reset (%s).', '❌ «%s»%s: модем не вернулся после сброса (%s).') :
                                  T('❌ «%s»%s: the automatic recovery did not help (%s).', '❌ «%s»%s: автоматическое восстановление не помогло (%s).'),
                         name, length(about) ? ' (' + join(', ', about) + ')' : '', clock)];
    if (g.reason) push(lines, T('Reason: ', 'Причина: ') + T(WATCH[g.reason][0], WATCH[g.reason][1]) + '.');
    if (g.stop) push(lines, T('Stopped at: ', 'Где остановился: ') + T(g.stop[0], g.stop[1]) + '.');
    if (length(g.ran)) push(lines, T('Already done: ', 'Уже сделано: ') + join(', ', map(g.ran, stepWord)) + '.');
    push(lines, T(HANDS[g.hint][0], HANDS[g.hint][1]));
    push(lines, up && via ? sprintf(T('The internet goes through «%s».', 'Интернет идёт через «%s».'), via) :
                up ? T('The internet works.', 'Интернет работает.') : T('There is no internet now.', 'Интернета сейчас нет.'));
    return join('\n', lines);
}

function count(v, most) { return type(v) == 'int' && v >= 0 && v <= most ? v : null; }

// of one modem's record (ubus devices)
function modemFacts(raw) {
    let c = raw?.connection || {}, mm = raw?.modemmanager || {}, dg = raw?.diagnosis, out = {}, own = raw?.owner?.control;
    if (type(dg) == 'object' && dg.ok === false && REASONS[dg.reason])
        out.why = {link:LINKS[dg.link] ? dg.link : null, reason:dg.reason};
    let apn = type(c.apn_in_use) == 'string' && length(trim(c.apn_in_use)) ? c.apn_in_use : c.apn;
    out.apn = type(apn) == 'string' && match(apn, /^[A-Za-z0-9._-]{1,63}$/) ? apn : null;
    out.ttl = c.ttl?.state == 'on' ? count(c.ttl.value, 255) : null;
    out.ttl_low = c.ttl_in?.low === true && c.ttl_in?.state != 'on';
    out.unread = count(raw?.sms?.unread, 9999) || 0;
    let n = type(mm.sim_slots) == 'array' ? length(mm.sim_slots) : 0, via = raw?.profile?.sim_slots?.via;
    if (n > 1) out.slots = {n:min(n, 4), active:count(mm.primary_sim_slot, 4)};
    // by the profile's own command: the slots are read when their page is opened, not here
    else if (type(via) == 'string' && via != 'none' && own != 'modemmanager' && own != 'qmodem') out.slots = {n:2, active:null, native:true};
    // where the chip of an eSIM can be asked at all: not a web modem's, a phone's or QModem's
    out.sim_page = !!out.slots || (raw?.capabilities?.sms?.ok === true && index(['web', 'qmodem'], raw.capabilities.sms.via) < 0 && own != 'qmodem');
    return {facts:out};
}
// a tethering phone's own report (the engine's `phone`, r71), sent by the app on it: the battery, its heat, and the signal
// where a modem's reading would be. The engine drops one older than 45 s, so what is here is current
const PHONE_TECH = {LTE:'lte', LTE_CA:'lte', NR:'nr', NR_NSA:'nr-nsa', UMTS:'umts', HSPA:'hspa', GSM:'gsm', EDGE:'edge'};
const PHONE_HOT = {moderate:true, severe:true, critical:true, emergency:true, shutdown:true};
function phoneFacts(raw) {
    let p = raw?.phone, b = p?.battery, t = b?.temp_c;
    if (type(p) != 'object') return null;
    return {pct:count(b?.pct, 100), charging:b?.charging === true, heat:PHONE_HOT[p.thermal?.status] === true, model:label(p.model),
            c:(type(t) == 'int' || type(t) == 'double') && t > -60 && t < 200 ? int(t) : null};
}
function phoneReading(safe, raw) {
    let n = raw?.phone?.network;
    safe.phone = safe.present ? phoneFacts(raw) : null;
    if (!safe.phone || type(n) != 'object' || raw.modemmanager) return safe;
    let cell = {rsrp_dbm:n.rsrp, sinr_db:n.sinr};
    return reading(safe, {operator:n.operator, operator_code:n.plmn, access_technology:PHONE_TECH[n.rat], ...(n.rat == 'NR' ? {nr:cell} : cell)});
}
// what of a phone is worth a notice now. w: what was told of it, kept by the caller; both ways apart (20 % and 25 %, 43 °C
// and 40 °C) and at most once in 30 minutes a kind, so a loose cable or a value on the line says it once
const PHONE_AGAIN_S = 1800;
function phoneWatch(w, p, now) {
    let out = [], low = p.charging || p.pct == null ? 0 : p.pct < 10 ? 2 : p.pct < 20 ? 1 : p.pct >= 25 ? 0 : min(w.low || 0, 1);
    if (low > (w.low || 0)) {
        // a worse one than was told (below 10 % after below 20 %) does not wait
        if (w.low || !w.lowAt || now - w.lowAt >= PHONE_AGAIN_S || low > (w.told || 0)) { push(out, 'low'); w.low = w.told = low; w.lowAt = now; }
    } else w.low = low;
    let hot = p.heat || p.c != null && p.c >= 43, cool = !p.heat && (p.c == null || p.c <= 40);
    w.hotSeen = hot ? (w.hotSeen || 0) + 1 : 0;	/* two reports in a row, as the engine's own heat alerts */
    if (!w.hot && w.hotSeen >= 2 && (!w.hotAt || now - w.hotAt >= PHONE_AGAIN_S)) { push(out, 'hot'); w.hot = true; w.hotAt = now; }
    else if (w.hot && cool) { push(out, 'cool'); w.hot = false; }
    return out;
}
// of the uplink answer: bytes a second by the network device, and the DNS check's remark
function uplinkFacts(raw) {
    let rates = {}, phones = {}, dns = null, k = raw?.dns_check;
    for (let p in (type(raw?.paths) == 'array' ? raw.paths : []))
        // a phone on Wi-Fi is no device of the list: its channel holds the report
        if (type(p?.device) == 'string' && !p.device_id && p.phone) phones[p.device] = phoneFacts(p);
    for (let p in (type(raw?.paths) == 'array' ? raw.paths : []))
        if (type(p?.device) == 'string' && (type(p.rx_rate) == 'int' || type(p.tx_rate) == 'int'))
            rates[p.device] = {rx:max(0, int(p.rx_rate || 0)), tx:max(0, int(p.tx_rate || 0))};
    if (type(k) == 'object')
        dns = k.intercept?.state == 'intercepted' ? 'dns-intercepted' : k.nxdomain?.state == 'rewritten' ? 'dns-rewritten' :
              k.blocked?.state == 'stub' ? 'dns-stub' : null;
    let man = raw?.wlmode?.manager;
    return {rates, phones, manager:type(man) == 'string' && match(man, /^[a-z0-9-]{1,24}$/) ? man : null, dns:dns ? {reason:dns, device:label(k.device), at:type(k.at) == 'int' ? k.at : null} : null};
}
// of status.kernel.health: what needs a look, beside the temperatures
function healthFacts(r) {
    let h = r?.kernel?.health || {};
    return {cpu:count(h.cpu_pct, 100), cpu_busy:h.cpu == 'busy', mem_low:h.memory == 'low', mem_mb:count(h.mem_avail_mb, 1048576),
            router_hot:h.router == 'hot'};
}

export { gaveUp, gaveUpText, LINKS, REASONS, healthFacts, modemFacts, phoneFacts, phoneReading, phoneWatch, uplinkFacts };
