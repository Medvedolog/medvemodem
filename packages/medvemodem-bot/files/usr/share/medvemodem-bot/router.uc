// SPDX-License-Identifier: GPL-3.0-only
// The router itself for the status page: what is read here costs no AT command and no traffic.
'use strict';
import * as fs from 'fs';
import * as uci from 'uci';
import { label } from './safe.uc';
import { state } from './conf.uc';

// the temperatures the engine reads for its alerts (kernel.health): numbers, the level and the modem's id
function serviceTemps(r) {
    let h = r?.kernel?.health, one = (c, level) => (type(c) == 'int' || type(c) == 'double') && c > -60 && c < 200 ? {c:int(c), hot:level == 'hot'} : null, out = {modems:{}};
    out.router = one(h?.router_c, h?.router);
    if (type(h?.modems) == 'object')
        for (let id in h.modems) { let t = one(h.modems[id]?.c, h.modems[id]?.level); if (t) out.modems[id] = t; }
    return out;
}
// for the status only: the interfaces' IPv4 addresses (tailscale0 is not netifd's) and the free space for the settings
function systemRead() {
    let out = {addrs:{}, flash_free_mb:null}, p = fs.popen('ip -4 -o addr show 2>/dev/null; df -k /overlay 2>/dev/null || df -k / 2>/dev/null', 'r');
    if (!p) return out;
    for (let l in split(p.read('all') || '', '\n')) {
        let m = match(l, /^[0-9]+:[ \t]+([A-Za-z0-9_.-]+)[ \t]+inet[ \t]+([0-9]{1,3}(\.[0-9]{1,3}){3})/);
        if (m) { if (!out.addrs[m[1]]) out.addrs[m[1]] = m[2]; continue; }
        m = match(l, /[ \t][0-9]+[ \t]+[0-9]+[ \t]+([0-9]+)[ \t]+[0-9]+%/);
        if (m) out.flash_free_mb = int(int(m[1]) >> 10);
    }
    p.close();
    return out;
}
/* the router itself for «Статус» (the owner, 2026-10-26: «там про
 * роутер много полезного»): the model and the OS, the time up, the load, the free memory, the LAN address, the tunnels */
function routerInfo() {
    let up = split(trim(fs.readfile('/proc/uptime', 64) || ''), ' ')[0], load = split(trim(fs.readfile('/proc/loadavg', 64) || ''), ' ');
    let mem = fs.readfile('/proc/meminfo', 4096) || '', total = match(mem, /MemTotal:[ \t]*([0-9]+)/), free = match(mem, /MemAvailable:[ \t]*([0-9]+)/);
    let os = match(fs.readfile('/etc/openwrt_release', 2048) || '', /DISTRIB_DESCRIPTION='([^'\n]{1,64})'/);
    let lan = null, tunnels = [];
    try { lan = uci.cursor().get('network', 'lan', 'ipaddr'); } catch (e) {}
    for (let n in (fs.lsdir('/sys/class/net') || []))
        if (match(n, /^(tun|wg|awg|tailscale|zt|ppp|l2tp|ipsec)[0-9a-z_-]{0,12}$/)) push(tunnels, n);
    tunnels = slice(sort(tunnels), 0, 8);
    let seen = systemRead(), t = state.cache.status?.temps;
    return {model:label(trim(fs.readfile('/tmp/sysinfo/model', 96) || '')), os:os ? label(replace(os[1], / r[0-9]+-[0-9a-f]+$/, '')) : null,
            uptime_s:up && match(up, /^[0-9]+/) ? int(up) : null, load:length(load) >= 3 && match(join(' ', slice(load, 0, 3)), /^[0-9]{1,4}\.[0-9]{2}( [0-9]{1,4}\.[0-9]{2}){2}$/) ?
                join(' / ', slice(load, 0, 3)) : null,
            mem_total_mb:total ? int(int(total[1]) >> 10) : null, mem_free_mb:free ? int(int(free[1]) >> 10) : null,
            lan:type(lan) == 'string' && match(lan, /^[0-9.]{7,15}$/) ? lan : null, tunnels:map(tunnels, (n) => ({name:n, ip:seen.addrs[n] || null})),
            flash_free_mb:seen.flash_free_mb, cpu:state.cache.status?.health?.cpu, temp:t?.router, temps:t?.modems || {}};
}

// ucode as pinned by OpenWrt 24.10 and 25.12 does not parse `export function` declarations
export { routerInfo, serviceTemps };
