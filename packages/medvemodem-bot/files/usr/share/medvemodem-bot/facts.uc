// SPDX-License-Identifier: GPL-3.0-only
// What the engine's answers already hold and the screens did not show (the owner, 2026-12-22): why a modem has no
// internet, the APN and TTL in use, the unread SMS, the SIM slot, a channel's speed now, the DNS check. Closed lists,
// numbers and label()ed words only, as safe.uc has it; nothing is asked of a modem for them.
'use strict';
import { label } from './safe.uc';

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
// of the uplink answer: bytes a second by the network device, and the DNS check's remark
function uplinkFacts(raw) {
    let rates = {}, dns = null, k = raw?.dns_check;
    for (let p in (type(raw?.paths) == 'array' ? raw.paths : []))
        if (type(p?.device) == 'string' && (type(p.rx_rate) == 'int' || type(p.tx_rate) == 'int'))
            rates[p.device] = {rx:max(0, int(p.rx_rate || 0)), tx:max(0, int(p.tx_rate || 0))};
    if (type(k) == 'object')
        dns = k.intercept?.state == 'intercepted' ? 'dns-intercepted' : k.nxdomain?.state == 'rewritten' ? 'dns-rewritten' :
              k.blocked?.state == 'stub' ? 'dns-stub' : null;
    let man = raw?.wlmode?.manager;
    return {rates, manager:type(man) == 'string' && match(man, /^[a-z0-9-]{1,24}$/) ? man : null, dns:dns ? {reason:dns, device:label(k.device), at:type(k.at) == 'int' ? k.at : null} : null};
}
// of status.kernel.health: what needs a look, beside the temperatures
function healthFacts(r) {
    let h = r?.kernel?.health || {};
    return {cpu:count(h.cpu_pct, 100), cpu_busy:h.cpu == 'busy', mem_low:h.memory == 'low', mem_mb:count(h.mem_avail_mb, 1048576),
            router_hot:h.router == 'hot'};
}

export { LINKS, REASONS, healthFacts, modemFacts, uplinkFacts };
