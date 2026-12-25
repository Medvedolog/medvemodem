/* A stand-in for LuCI around the package's real views: E(), rpc.declare() answered from WORLD, fs.exec() of the
 * helper scripts, poll.add(), and the menu. Nothing reaches a router; a button that would change one changes WORLD. */
window.confirm = function() { return true; };
var E = function(tag, attrs, children) {
  if (tag === 'link') return document.createComment('dashboard.css is inline');   // the views link their stylesheet; here it is on the page
  var el = document.createElement(tag);
  Object.keys(attrs || {}).forEach(function(k) {
    var v = attrs[k];
    if (typeof v === 'function') el.addEventListener(k, v);
    else if (typeof v === 'boolean') { if (v) el.setAttribute(k, ''); }
    else if (v != null) el.setAttribute(k, v);
  });
  (Array.isArray(children) ? children : children == null ? [] : [children]).forEach(function(c) { if (c != null) el.append(c); });
  return el;
};
var L = { resource: function(p) { return 'data:text/css,'; }, url: function(p) { return 'luci:' + p; }, env: {} };
function clone(x) { return x == null ? x : JSON.parse(JSON.stringify(x)); }
function dev(id) { return WORLD.devices.find(function(d) { return d.device_id === id; }) || null; }
function served(d) {
  var o = clone(d);
  if (WORLD.radio[d.device_id]) o.radio_settings = clone(WORLD.radio[d.device_id]);
  if (o.uplink && o.uplink.traffic) {   // a little movement on every poll
    o.uplink.traffic.rx_rate = o.uplink.role === 'carrying' || o.uplink.role === 'limited' ?
      Math.round(Math.max(1000, o.uplink.traffic.rx_rate) * (0.8 + Math.random() * 0.4)) : 0;
    o.uplink.reach.age_s = Math.floor(Date.now() / 1000) % 10;
  }
  return o;
}
function sigHistory(id, range) {
  var now = Math.floor(Date.now() / 1000), step = range === '5m' ? 15 : range === '24h' ? 300 : 60, n = range === '5m' ? 20 : 60;
  var nr = id === 'usb-serial:t99w175a';
  var points = Array.from({ length: n }, function(_, i) {
    var p = { t: now - (n - 1 - i) * step, tech: nr && i >= n / 3 ? 'lte, 5gnr' : 'lte',
      lte_rsrp: (nr ? -89 : -98) + Math.round(4 * Math.sin(i / 3)), lte_sinr: (nr ? 13 : 8) + (i % 5) - 2 };
    if (nr && i >= n / 3) { p.nr_rsrp = -96 + (i % 3); p.nr_sinr = 8 + (i % 4); }
    if (i % 5 === 0) p.carriers = nr ? { 'lte-3': -88, 'lte-7': -101, '5gnr-78': -96 } : { 'lte-7': -97 };
    return p;
  });
  return { device_id: id, range: range, step_s: range === '5m' ? 0 : step, points: points,
    events: nr ? [{ t: points[Math.floor(n / 3)].t, kind: 'tech', detail: 'lte → lte, 5gnr' }] : [] };
}
var PRESETS = { plmn: '25001', at_owner: 'medvemodem',
  ussd: { name: 'MTS', plmn: '25001', codes: [{ title: 'Balance', code: '*100#', checked: true }, { title: 'My number', code: '*111*0887#', checked: false },
    { title: demoT('runtime.ussd.title'), code: '*217#', checked: false }] },
  at: { groups: [{ id: 'info', title: 'About the modem' }, { id: 'hardware', title: 'Temperature and power' }, { id: 'danger', title: 'Dangerous: for reference only' }],
    sets: [{ id: '3gpp', title: 'Standard (3GPP 27.007)', presets: [{ group: 'info', title: 'Model and firmware', command: 'ATI', hazard: 'none', allowed: true },
      { group: 'info', title: 'Operator and technology', command: 'AT+COPS?', hazard: 'none', allowed: true },
      { group: 'danger', title: 'Restart the modem', command: 'AT+CFUN=1,1', hazard: 'reset', allowed: false, why: 'modem restarts belong to the recovery ladder (hazard reset)' }] },
      { id: 'foxconn-sdx55', title: 'Foxconn T99W175 / T77W968 (Qualcomm)', presets: [{ group: 'hardware', title: 'Temperature', command: 'AT^TEMP?', hazard: 'none', allowed: true }] }] } };
var CELLS = { source: 'modemmanager', serving: { tech: 'lte', pci: 312, earfcn: 1300, band: 3, rsrp: -88, rsrq: -9, ta: 3, cell_id: '1A2B30C' },
  neighbors: [{ tech: 'lte', pci: 41, earfcn: 1300, band: 3, rsrp: -97, rsrq: -12 }, { tech: 'lte', pci: 207, earfcn: 3050, band: 7, rsrp: -104, rsrq: -14 },
    { tech: 'nr', pci: 615, arfcn: 634080, band: 78, rsrp: -96, rsrq: -11 }] };
/* USB topology matches exactly the three simulated modems (WAN is wired, not USB). */
var USBTREE = { at: NOW, kernel_log: true, summary: { connected: 3, disconnected: 0, speed_mbps: 5000 },
  nodes: [
    { path: 'usb2', parent: null, kind: 'controller', bus: 2, speed_mbps: 5000, controller: { driver: 'xhci-hcd' }, interfaces: [], ports: [{ n: 1, child: '2-1' }] },
    { path: '2-1', parent: 'usb2', kind: 'hub', product: 'USB3.0 Hub', speed_mbps: 5000, class_kind: 'hub', interfaces: [], bounce: { hour: {}, state: 'stable' },
      ports: [{ n: 1, child: '2-1.1' }, { n: 2, child: '2-1.2' }, { n: 3, child: '2-1.3' }] },
    { path: '2-1.1', parent: '2-1', kind: 'device', modem: true, device_id: 'usb-serial:t99w175a', name: 'Foxconn T99W175 · 5G', control: 'modemmanager',
      protocol: 'MBIM', vidpid: '05c6:90d5', product: 'T99W175', speed_mbps: 5000, max_power_ma: 896,
      interfaces: [{ n: 0, driver: 'cdc_mbim', nodes: ['wwan0', 'cdc-wdm0'] }, { n: 3, driver: 'option', nodes: ['ttyUSB2'] }],
      roles: [{ node: 'ttyUSB2', role: 'at' }], bounce: { hour: {}, state: 'stable' } },
    { path: '2-1.2', parent: '2-1', kind: 'device', modem: true, device_id: 'usb-serial:ep06e000', name: 'Quectel EP06-E · LTE', control: 'native',
      protocol: 'QMI', vidpid: '2c7c:0306', product: 'EP06-E', speed_mbps: 480,
      interfaces: [{ n: 4, driver: 'qmi_wwan', nodes: ['wwan1', 'cdc-wdm1'] }, { n: 2, driver: 'option', nodes: ['ttyUSB4'] }],
      roles: [{ node: 'ttyUSB4', role: 'at' }], bounce: { hour: {}, state: 'stable' } },
    { path: '2-1.3', parent: '2-1', kind: 'device', modem: true, device_id: 'usb-port:2-1.3', name: 'Huawei E3372h · HiLink', control: 'hilink', protocol: 'ECM',
      vidpid: '12d1:14dc', product: 'E3372h-153', speed_mbps: 480, interfaces: [{ n: 0, driver: 'cdc_ether', nodes: ['eth2'] }], bounce: { hour: {}, state: 'stable' } }
  ], absent: [], events: [] };
/* what the engine keeps for «Connection history» and the traffic chart (invented numbers, the shapes of docs/UBUS-API.md) */
function demoHistory(period) {
  var span = period === 'month' ? 2592000 : period === 'week' ? 604800 : 86400, now = demoStamp();
  var ev = clone(WORLD.history).filter(function(e) { return e.t > now - span; });
  ev.forEach(function(e) { if (e.ongoing) e.duration_s = Math.max(1, now - e.t); });
  var sum = function(f) { return ev.filter(f).reduce(function(n, e) { return n + (e.duration_s || 0); }, 0); };
  var channels = DEMO_LINKS.map(function(l) {
    var drops = ev.filter(function(e) { return e.kind === 'channel' && e.dev === l.device && e.state !== 'limited'; });
    var up = span - drops.reduce(function(n, e) { return n + (e.duration_s || 0); }, 0);
    return { dev: l.device, id: l.id || undefined, name: l.label, up_s: up, observed_s: span, up_pct: 100 * up / span, drops: drops.length };
  });
  return { period: period || 'day', from: now - span, to: now, filter: 'all', total: ev.length, events: ev,
    summary: { observed_s: span, no_internet_s: sum(function(e) { return e.kind === 'outage'; }), no_internet_count: ev.filter(function(e) { return e.kind === 'outage'; }).length,
      wlmode_s: 0, wlmode_count: 0, backup_s: sum(function(e) { return e.kind === 'channel' && e.dev === 'eth0'; }), service_down_s: 0, channels: channels } };
}
function trafHistory(id, range) {
  var now = demoStamp(), step = range === '5m' ? 5 : range === '24h' ? 300 : 60, n = 60, k = id === 'usb-serial:t99w175a' ? 1 : id === 'usb-serial:ep06e000' ? 0.3 : 0.05;
  var points = Array.from({ length: n }, function(_, i) {
    var rx = Math.round(k * (6e6 + 4e6 * Math.sin(i / 4) + (i === 41 ? 7e7 : 0))), tx = Math.round(rx / 8);
    return { t: now - (n - 1 - i) * step, rx_bps: rx, tx_bps: tx, rx_peak_bps: Math.round(rx * 1.4), tx_peak_bps: Math.round(tx * 1.4),
      rx_bytes: Math.round(rx * step / 8), tx_bytes: Math.round(tx * step / 8) };
  });
  var top = function(f) { return points.reduce(function(a, b) { return b[f] > a[f] ? b : a; }); }, all = function(f) { return points.reduce(function(s, p) { return s + p[f]; }, 0); };
  return { device_id: id, range: range, step_s: step, points: points, bytes: { rx: all('rx_bytes'), tx: all('tx_bytes') },
    peak: { rx_bps: top('rx_peak_bps').rx_peak_bps, rx_at: top('rx_peak_bps').t, tx_bps: top('tx_peak_bps').tx_peak_bps, tx_at: top('tx_peak_bps').t } };
}
var ussdState = { state: 'idle' };
var rpc = { declare: function(o) { return function() {
  var a = Array.prototype.slice.call(arguments), id = a[0], d;
  if (o.object === 'uci') {
    var t = WORLD.uci[a[1]] = WORLD.uci[a[1]] || {};
    if (o.method === 'get') return Promise.resolve({ values: clone(t) });
    if (o.method === 'add') { var n = 'cfg0' + (Object.keys(t).length + 4); t[n] = Object.assign({ '.name': n }, a[3] || {}); return Promise.resolve({ section: n }); }
    if (o.method === 'set') { Object.values(WORLD.uci).forEach(function(x) { if (x[a[1]]) Object.assign(x[a[1]], a[2]); }); return Promise.resolve({}); }
    if (o.method === 'delete') { Object.values(WORLD.uci).forEach(function(x) { if (x[a[1]]) { if (a[2]) a[2].forEach(function(k) { delete x[a[1]][k]; }); else delete x[a[1]]; } }); }
    return Promise.resolve({});
  }
  switch (o.method) {
  case 'status': return Promise.resolve(clone(WORLD.status));
  case 'devices': return Promise.resolve({ devices: WORLD.devices.map(served) });
  case 'device': return Promise.resolve(served(dev(id) || { device_id: id, error: 'not found' }));
  case 'uplink': return Promise.resolve(clone(WORLD.uplink));
  case 'metrics': return Promise.resolve(clone(WORLD.metrics[id] || { device_id: id, error: 'no AT port' }));
  case 'events': return Promise.resolve({ events: clone(WORLD.events) });
  case 'signal_history': return Promise.resolve(sigHistory(id, a[1]));
  case 'usbtree': return Promise.resolve(clone(USBTREE));
  case 'usbtree_detail': return Promise.resolve({ path: id, serial: 'MOCK0001', configuration: '1', configurations: '2' });
  case 'presets': return Promise.resolve(Object.assign({ device_id: id }, clone(PRESETS)));
  case 'cells': return Promise.resolve(Object.assign({ device_id: id }, id === 'usb-serial:t99w175a' ? clone(CELLS) : { source: 'none' }));
  case 'channel_history': return Promise.resolve(demoHistory(id));
  case 'traffic_history': return Promise.resolve(trafHistory(id, a[1]));
  case 'radio': return Promise.resolve(WORLD.radio[id] ? { device_id: id, radio_settings: clone(WORLD.radio[id]) } : { device_id: id });
  case 'radio_set': {   // taken at once: the demo has no network to lose
    var rs = WORLD.radio[id], ms = a[1], bs = a[2], list = function(v) { return Array.isArray(v) ? v : typeof v === 'string' ? v.split(/[|, ]+/).filter(Boolean) : null; };
    if (!rs) return Promise.resolve({ device_id: id, refused: 'no radio settings' });
    if (ms && !Array.isArray(ms) && typeof ms === 'object') { if (list(ms.allowed)) rs.modes.allowed = list(ms.allowed); rs.modes.preferred = ms.preferred || null; }
    else if (list(ms) && list(ms).length) rs.modes.allowed = list(ms);
    if (list(bs) && list(bs).length) rs.bands = list(bs).indexOf('any') >= 0 ? rs.supported_bands.slice() : list(bs);
    rs.change = { state: 'kept' };
    return Promise.resolve({ device_id: id, change: { state: 'kept' } });
  }
  case 'radio_confirm': return Promise.resolve({ device_id: id, change: { state: 'kept' } });
  case 'sim_slots': return Promise.resolve(Object.assign({ device_id: id }, id === 'usb-serial:t99w175a' ? clone(WORLD.slots) : { via: 'none', slots: [] }));
  case 'sim_slot': WORLD.slots.active = a[1]; WORLD.slots.slots.forEach(function(x) { x.active = x.id === a[1]; });
    return Promise.resolve(Object.assign({ device_id: id, result: 'done' }, clone(WORLD.slots)));
  case 'esim_status': return Promise.resolve(id === 'usb-serial:t99w175a' ? { device_id: id, action: 'status', ok: true, target: { selected: 'mbim' },
    euicc: { state: 'present', eid: '89000000000000000000000000000001' },
    data: { eidValue: '89000000000000000000000000000001', EUICCInfo2: { freeNVMemory: 300000 } } } :
    { device_id: id, action: 'status', ok: true, euicc: { state: 'absent' } });
  case 'esim_action':
    if (a[1] === 'enable') WORLD.esim.profiles.forEach(function(p) { p.profileState = p.iccid === a[2] ? 'enabled' : 'disabled'; });
    return Promise.resolve(a[1] === 'enable' ? { device_id: id, action: 'enable', ok: true } : { device_id: id, action: a[1], ok: true, data: clone(WORLD.esim.profiles) });
  case 'alerts': return Promise.resolve({ enabled: true, senders: [{ device_id: 'usb-serial:t99w175a', name: 'Foxconn T99W175 · 5G' }], recent: [] });
  case 'sms_list': return Promise.resolve({ device_id: id, path: 'modemmanager', messages: id === 'usb-serial:t99w175a' ? clone(WORLD.sms) : [] });
  case 'sms_send': WORLD.sms.push({ id: WORLD.sms.length + 1, number: a[1], text: a[2], state: 'sent', type: 'submit', epoch: Math.floor(Date.now() / 1000) });
    return Promise.resolve({ device_id: id, ok: true });
  case 'sms_delete': WORLD.sms = WORLD.sms.filter(function(x) { return x.id !== a[1]; }); return Promise.resolve({ device_id: id, ok: true });
  case 'ussd_start': ussdState = { state: 'done', reply: demoT('runtime.ussd.reply') }; return Promise.resolve({ device_id: id, result: 'started' });
  case 'ussd_status': return Promise.resolve(Object.assign({ device_id: id }, ussdState));
  case 'at_command': return Promise.resolve({ device_id: id, port: '/dev/ttyUSB2', ok: true, final: 'OK',
    lines: /TEMP/.test(a[1]) ? ['^TEMP: tsens 41C'] : /COPS/.test(a[1]) ? ['+COPS: 0,0,"MTS RUS",13'] : ['Foxconn', 'T99W175', 'Revision: F0.1.0.0.9.GC.004'] });
  case 'at_history': return Promise.resolve({ device_id: id, commands: [] });
  case 'connect': d = dev(id); if (!d) return Promise.resolve({ device_id: id, result: 'failed', reason: 'not found' });
    d.connection.deactivated = a[1] === false;
    if (a[1] !== false && DEMO.links[DEMO_LINKS.find(function(l) { return l.id === id; }).key] === 'down')
      DEMO.links[DEMO_LINKS.find(function(l) { return l.id === id; }).key] = 'ok';
    demoRecompute(demoT(a[1] === false ? 'event.connect.off' : 'event.connect.on', d.name));
    return Promise.resolve({ device_id: id, result: 'done', interface: d.connection.interface });
  case 'freeze': d = dev(id); if (!d) return Promise.resolve({ device_id: id, result: 'failed' });
    if (a[1]) d.frozen = { who: 'LuCI', at: demoStamp(), was_down: d.session.state === 'disconnected' }; else delete d.frozen;
    demoRecompute(demoT(a[1] ? 'event.freeze.on' : 'event.freeze.off', d.name));
    return Promise.resolve({ device_id: id, result: 'done', frozen: !!a[1] });
  case 'priority': {
    var order = Array.isArray(id) ? id : [], keys = order.map(function(v) {
      var l = DEMO_LINKS.find(function(x) { return x.id === v || 'iface:' + x.iface === v; });
      return l && l.key;
    }).filter(Boolean);
    if (keys.length) {
      DEMO.priority = keys.concat(DEMO.priority.filter(function(k) { return keys.indexOf(k) < 0; }));
      DEMO.priority.forEach(function(k, n) { demoLink(k).priority = 100 + n * 10; });
      demoRecompute(demoT('event.priority'));
    }
    return Promise.resolve({ result: 'done', changed: keys.length });
  }
  case 'recover': return Promise.resolve({ device_id: id, level: a[1], result: 'started' });
  case 'check': case 'bringup': return Promise.resolve({ device_id: id, result: 'started' });
  case 'wlmode': {
    var result = podkopAction(id || 'status');
    if (id !== 'status') { demoRecompute(demoT('event.podkop.mode', id)); }
    return Promise.resolve(result.result ? Object.assign(result, { wlmode: clone(WORLD.uplink.wlmode) }) :
      { wlmode: clone(WORLD.uplink.wlmode) });
  }
  default: return Promise.resolve({ device_id: id, result: 'done' });
  }
}; } };
var bgDone = {};
var fsx = { read: function() { return Promise.resolve(''); }, exec: function(cmd, args) {
  args = args || [];
  if (/\/bg$/.test(cmd)) {
    if (args[0] === 'get') return Promise.resolve({ stdout: bgDone[args[1]] || 'running\n' });
    return fsx.exec(args[2], args.slice(3)).then(function(r) { bgDone[args[1]] = 'done 0 0\n' + (r.stdout || ''); return { stdout: 'started\n' }; });
  }
  var out = function(x) { return Promise.resolve({ code: 0, stdout: typeof x === 'string' ? x : JSON.stringify(x) }); };
  if (/\/service$/.test(cmd)) return out(WORLD.service);
  if (/netcheck$/.test(cmd)) {
    var link = DEMO_LINKS.find(function(l) { return l.device === args[0]; });
    var mode = link && DEMO.links[link.key], full = mode === 'ok', restricted = mode === 'limited';
    return out({ device: args[0], at: demoStamp(), results: [
      { id: 'telegram', name: 'Telegram', group: 'open', verdict: full ? 'ok' : 'timeout', code: full ? 200 : 0, ms: full ? 83 : 8000 },
      { id: 'youtube', name: 'YouTube', group: 'open', verdict: full ? 'ok' : 'timeout', code: full ? 200 : 0, ms: full ? 94 : 8000 },
      { id: 'github', name: 'GitHub', group: 'open', verdict: full ? 'ok' : 'timeout', code: full ? 200 : 0, ms: full ? 80 : 8000 },
      { id: 'yandex', name: 'Yandex', group: 'list', verdict: full || restricted ? 'ok' : 'timeout', code: full || restricted ? 200 : 0, ms: full || restricted ? 32 : 8000 },
      { id: 'vk', name: 'VK', group: 'list', verdict: full || restricted ? 'ok' : 'timeout', code: full || restricted ? 200 : 0, ms: full || restricted ? 45 : 8000 } ] });
  }
  if (/wl-emulate$/.test(cmd)) {
    if (args[0] === 'start') {
      var target = DEMO_LINKS.find(function(l) { return l.device === args[1]; });
      if (!target) return out({ ok: false, error: 'no such device' });
      if (DEMO.whitelist) return out({ ok: false, error: 'already running' });
      DEMO.whitelist = { active: true, device: target.device, key: target.key,
        previous: DEMO.links[target.key], ends: demoStamp() + Math.max(1, Number(args[2]) || 5) * 60, style: args[3] || 'reset' };
      DEMO.links[target.key] = 'limited'; demoRecompute(demoT('event.whitelist.start', target.label));
    } else if (args[0] === 'stop' && DEMO.whitelist) {
      DEMO.links[DEMO.whitelist.key] = DEMO.whitelist.previous;
      DEMO.whitelist = null; demoRecompute(demoT('event.whitelist.stop'));
    }
    if (DEMO.whitelist && demoStamp() >= DEMO.whitelist.ends) {
      DEMO.links[DEMO.whitelist.key] = DEMO.whitelist.previous;
      DEMO.whitelist = null; demoRecompute(demoT('event.whitelist.expired'));
    }
    return out(DEMO.whitelist ? { ok: true, active: true, device: DEMO.whitelist.device,
      left_s: Math.max(0, DEMO.whitelist.ends - demoStamp()), style: DEMO.whitelist.style } : { ok: true, active: false });
  }
  if (/\/wlmode$/.test(cmd)) {
    var answer = podkopHelper(args);
    if (args[0] === 'raise' && answer.ok) demoRecompute(demoT('podkop.directRaised'));
    return out(answer);
  }
  if (/ttl-fix$/.test(cmd)) return out({ wwan0: { ttl: 64, packets: 1234, egress: true } });
  if (/pkg-install$/.test(cmd)) return out({ ok: true, pm: 'apk', openwrt: '25.12.0', supported: true, state: 'idle', components: [
    { id: 'modemmanager', packages: 'modemmanager', kind: 'service', state: 'installed', running: true, version: '1.24.0-r3' },
    { id: 'usb-modeswitch', packages: 'usb-modeswitch', kind: 'tool', state: 'installed' },
    { id: 'qmi_wwan', packages: 'kmod-usb-net-qmi-wwan', kind: 'driver', state: 'loaded' }, { id: 'cdc_mbim', packages: 'kmod-usb-net-cdc-mbim', kind: 'driver', state: 'loaded' },
    { id: 'rndis_host', packages: 'kmod-usb-net-rndis', kind: 'driver', state: 'loaded' }, { id: 'cdc_ether', packages: 'kmod-usb-net-cdc-ether', kind: 'driver', state: 'loaded' }] });
  if (/qmodem-install$/.test(cmd)) return out({ ok: true, version: '3.3.0', installed: true, installed_version: '3.3.0', supported: true, source: true, state: 'idle' });
  if (/apn-update$/.test(cmd)) return out({ ok: true, version: '2026.10.01', count: 3274, source: 'package' });
  if (/sms-forward$/.test(cmd)) return out({ ok: true });
  if (cmd === '/usr/sbin/medvemodem' && args[0] === 'channels') return out(DEMO_LINKS.filter(function(l) {
    return DEMO.links[l.key] !== 'down'; }).map(function(l) { return { interface: l.iface, device: l.device,
      proto: l.key === 'wan' ? 'dhcp' : 'modem', metric: l.priority, dns: ['192.0.2.1'] }; }));
  if (cmd === '/usr/sbin/medvemodem' && args[0] === 'dns-check') return out({ device: args[1], at: Math.floor(Date.now() / 1000),
    resolvers: [{ kind: 'google', address: '8.8.8.8', identity: '74.125.47.140', udp_ms: 18, tcp_ms: 21, verdict: 'ok' }], intercept: { state: 'ok' },
    nxdomain: { state: 'ok' }, blocked: { state: 'ok' } });
  if (cmd === '/usr/sbin/medvemodem') return out({ device: { device_id: 'usb-serial:~0a1b' } });
  return out({ ok: true });
} };
var polls = [], timer = null;
var poll = { add: function(fn) { polls.push(fn); } };
var view = { extend: function(x) { return x; } };
var mm = SOURCES.common({ extend: function(x) { return x; } }, L, E);
var PAGES = { dashboard: demoT('tab.dashboard'), settings: demoT('tab.settings'), whitelist: demoT('tab.whitelist'), modem: demoT('nav.modem') };
var MOCK_PAGE = 'dashboard';
/* The pages read which modem is open from the address. A viewer of an attached file (blob:, about:srcdoc, a sandbox) has no
 * address to write, so the pages get this one, and the browser's own is only a copy of it where it can be. */
var demoLocation = { hash: '', search: '', pathname: '', host: 'medve-ax3000', hostname: 'medve-ax3000', origin: 'http://medve-ax3000', protocol: 'http:',
  reload: function() { go(MOCK_PAGE, demoLocation.hash.slice(1) || null); },
  get href() { return this.origin + this.pathname + this.hash; }, set href(v) { demoRoute(String(v)); } };
function demoRoute(href) {
  var m = /medvemodem\/(dashboard|settings|whitelist|modem)(?:#(.*))?$/.exec(href.replace(/^luci:/, ''));
  if (m) go(m[1], m[2] || null);
}
function go(page, hash) {
  MOCK_PAGE = page;
  polls = []; if (timer) clearInterval(timer);
  demoLocation.pathname = '/cgi-bin/luci/admin/modem/medvemodem/' + page;
  demoLocation.hash = hash == null ? '' : '#' + hash;
  if (/^(https?|file):$/.test(location.protocol)) {
    try { history.replaceState(null, '', location.pathname + location.search + demoLocation.hash); } catch (e) { /* a sandbox */ }
  }
  var app = SOURCES[page === 'whitelist' ? 'settings' : page](view, rpc, poll, fsx, L, E, mm, demoLocation);
  document.querySelectorAll('.fx-sub-in span').forEach(function(s) { s.classList.toggle('on', s.getAttribute('data-p') === (page === 'modem' ? 'dashboard' : page)); });
  return Promise.resolve(app.load ? app.load() : null).then(function(data) {
    document.querySelector('#view').replaceChildren(app.render(data));
    window.scrollTo(0, 0);
    timer = setInterval(function() { polls.forEach(function(f) { f(); }); }, 5000);
  });
}
document.addEventListener('click', function(ev) {
  var a = ev.target.closest && ev.target.closest('a[href^="luci:"], [data-p]');
  if (!a) return;
  ev.preventDefault();
  demoRoute(a.getAttribute('href') || 'luci:admin/modem/medvemodem/' + a.getAttribute('data-p'));
});
/* Footstrap palette, but explicit manual dark/light mode. LuCI's stylesheet also reads data-darkmode. */
function demoApplyTheme(mode) {
  mode = mode === 'dark' ? 'dark' : 'light';
  document.documentElement.setAttribute('data-theme', mode);
  document.documentElement.setAttribute('data-darkmode', mode === 'dark' ? 'true' : 'false');
  document.documentElement.setAttribute('data-bs-theme', mode);
  var button = document.querySelector('.fx-theme');
  if (button) {
    button.textContent = demoT(mode === 'dark' ? 'theme.toLight' : 'theme.toDark');
    button.setAttribute('aria-label', demoT(mode === 'dark' ? 'theme.lightAria' : 'theme.darkAria'));
    button.setAttribute('aria-pressed', mode === 'dark' ? 'true' : 'false');
  }
  try { localStorage.setItem('medvemodem-demo-theme', mode); } catch (e) {}
}
demoApplyTheme(document.documentElement.getAttribute('data-theme'));
document.querySelector('.fx-theme').addEventListener('click', function() {
  var mode = document.documentElement.getAttribute('data-theme');
  demoApplyTheme(mode === 'dark' ? 'light' : 'dark');
});
/* the language is chosen by the address: no such button where there is none */
document.querySelector('.fx-lang').hidden = window.top !== window || !/^(https?|file):$/.test(location.protocol);
go('dashboard');
if (typeof demoPanelInit === 'function') demoPanelInit();
