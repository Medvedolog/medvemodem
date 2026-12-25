// SPDX-License-Identifier: GPL-3.0-only
// Who is in the home network now: the DHCP leases, the kernel's neighbours and the Wi-Fi stations. Read on the router,
// nothing is sent to a device; the MAC addresses only join the three and are never shown.
'use strict';
import * as fs from 'fs';
import { label } from './safe.uc';
import { state, testPath } from './conf.uc';

const LEASES = testPath('MEDVEMODEM_BOT_LEASES', '/tmp/dhcp.leases'), NEIGH = testPath('MEDVEMODEM_BOT_NEIGH', '');
const MAC = /^[0-9a-f]{2}(:[0-9a-f]{2}){5}$/;

function ipv4(s) { return iptoarr(s) != null && length(iptoarr(s)) == 4; }
function wifiStations() {
    let out = {};
    try {
        for (let o in (state.bus ? state.bus.list('hostapd.*') : []) || []) {
            let r = state.bus.call(o, 'get_clients', {});
            for (let mac in (type(r?.clients) == 'object' ? r.clients : {})) out[lc(mac)] = true;
        }
    } catch (e) {}
    return out;
}
// [{name, ip, wifi, on}], those in the network now first; on: the neighbour answered lately or the station is associated
function clients() {
    let dev = null, by = {}, wifi = wifiStations(), out = [];
    try { dev = state.bus ? state.bus.call('network.interface.lan', 'status', {})?.l3_device : null; } catch (e) { dev = null; }
    if (type(dev) != 'string' || !match(dev, /^[A-Za-z0-9._@-]{1,15}$/)) dev = 'br-lan';
    for (let l in split(fs.readfile(LEASES, 65536) || '', '\n')) {
        let f = split(l, ' '), mac = lc(f[1] || '');
        if (match(mac, MAC) && ipv4(f[2] || '')) by[mac] = {ip:f[2], name:f[3] && f[3] != '*' ? label(f[3]) : null};
    }
    let text = NEIGH ? fs.readfile(NEIGH, 65536) : null, p = NEIGH ? null : fs.popen('ip -4 neigh show dev ' + dev + ' 2>/dev/null', 'r');
    if (p) { text = p.read('all'); p.close(); }
    for (let l in split(text || '', '\n')) {
        let m = match(l, /^([0-9.]{7,15}) .*lladdr ([0-9a-f:]{17}).* (REACHABLE|DELAY|PROBE|STALE|PERMANENT)[ \t]*$/);
        if (!m || !ipv4(m[1])) continue;
        by[m[2]] = by[m[2]] || {ip:m[1], name:null};
        if (m[3] == 'REACHABLE' || m[3] == 'DELAY' || m[3] == 'PROBE') by[m[2]].on = true;
    }
    for (let mac, c in by) push(out, {name:c.name, ip:c.ip, wifi:!!wifi[mac], on:c.on === true || !!wifi[mac]});
    return sort(out, (a, b) => a.on != b.on ? (a.on ? -1 : 1) : (a.name || a.ip) < (b.name || b.ip) ? -1 : 1);
}

export { clients };
