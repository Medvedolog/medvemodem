/* Browser-only scenario model for the r46 LuCI demo. No network calls, real modem actions or nftables. */
var DEMO_LINKS = [
  { key: 'wan', label: 'Ethernet WAN', device: 'eth0', iface: 'wan', priority: 100 },
  { key: 't99', label: 'Foxconn T99W175 · 5G', device: 'wwan0', iface: 'mm0', id: 'usb-serial:t99w175a', priority: 110 },
  { key: 'ep06', label: 'Quectel EP06-E · LTE', device: 'wwan1', iface: 'mm1', id: 'usb-serial:ep06e000', priority: 120 },
  { key: 'hilink', label: 'Huawei E3372h · HiLink', device: 'eth2', iface: 'mm2', id: 'usb-port:2-1.3', priority: 130 }
];
var DEMO_SCENARIOS = [
  { id: 'normal',
    links: { wan: 'ok', t99: 'ok', ep06: 'ok', hilink: 'limited' } },
  { id: 'wan_down',
    links: { wan: 'down', t99: 'ok', ep06: 'ok', hilink: 'limited' } },
  { id: 'wan_no_internet',
    links: { wan: 'no_internet', t99: 'ok', ep06: 'ok', hilink: 'limited' } },
  { id: '5g_failure',
    links: { wan: 'down', t99: 'no_internet', ep06: 'ok', hilink: 'limited' } },
  { id: 'whitelist_backup',
    links: { wan: 'ok', t99: 'ok', ep06: 'limited', hilink: 'limited' } },
  { id: 'whitelist_tunnel',
    links: { wan: 'down', t99: 'no_internet', ep06: 'limited', hilink: 'limited' } },
  { id: 'podkop_failure',
    links: { wan: 'down', t99: 'no_internet', ep06: 'limited', hilink: 'limited' }, proxyDown: true },
  { id: 'all_down',
    links: { wan: 'down', t99: 'no_internet', ep06: 'no_internet', hilink: 'no_internet' } }
];
var DEMO = { scenario: 'normal', links: {}, proxyDown: false, podkop: true, priority: DEMO_LINKS.map(function(l) { return l.key; }),
  log: [], whitelist: null, rev: 0, active: null, status: 'available' };
var DEMO_HISTORY0 = JSON.stringify(WORLD.history || []);
function demoStamp() { return Math.floor(Date.now() / 1000); }
function demoEvent(kind, detail) {
  var x = { t: demoStamp(), kind: kind, detail: detail };
  DEMO.log.unshift(x);
  DEMO.log = DEMO.log.slice(0, 40);
  WORLD.events.unshift(x);
  WORLD.events = WORLD.events.slice(0, 50);
  return x;
}
function demoLink(key) { return DEMO_LINKS.find(function(l) { return l.key === key; }); }
function demoSetMode(key, value) {
  if (!demoLink(key) || ['ok', 'down', 'no_internet', 'limited'].indexOf(value) < 0) return;
  DEMO.links[key] = value;
  DEMO.scenario = 'custom';
  DEMO.whitelist = null;
  demoRecompute(demoT('event.mode', demoLink(key).label, demoT('mode.' + value)));
}
function demoScenario(id) {
  var s = DEMO_SCENARIOS.find(function(x) { return x.id === id; });
  if (!s) return false;
  DEMO.scenario = id;
  WORLD.devices.forEach(function(d) { delete d.frozen; delete d.connection.deactivated; });
  DEMO.links = Object.assign({}, s.links);
  PODKOP_DEMO.time_s = 240; // one scenario represents time after the hold/clear timers
  DEMO.proxyDown = !!s.proxyDown;
  DEMO.whitelist = null;
  demoRecompute(demoT('scenario.' + id + '.note'));
  return true;
}
function demoReset() {
  DEMO.priority = DEMO_LINKS.map(function(l, i) { l.priority = 100 + i * 10; return l.key; });
  DEMO.podkop = true;
  DEMO.proxyDown = false;
  WORLD.uci.core.core.failover = '1';
  WORLD.uci.core.core.failover_manual = [];
  WORLD.devices.forEach(function(d) { delete d.frozen; delete d.connection.deactivated; });
  DEMO.log = [];
  WORLD.events = [];
  WORLD.history = JSON.parse(DEMO_HISTORY0);
  podkopReset();
  return demoScenario('normal');
}
function demoRecompute(note) {
  var prev = DEMO.active;
  var eligible = DEMO.priority.map(demoLink).filter(function(x) { return x && DEMO.links[x.key] !== 'down' && DEMO.links[x.key] !== 'no_internet' &&
    (!x.id || (function(d) { return d && !d.frozen && !d.connection.deactivated ; })(WORLD.devices.find(function(d) { return d.device_id === x.id; }))); });
  var active = eligible.filter(function(l) { return DEMO.links[l.key] === 'ok'; })[0] ||
    eligible.filter(function(l) { return DEMO.links[l.key] === 'limited'; })[0] || null;
  DEMO.active = active ? active.key : null;
  var state = active ? DEMO.links[active.key] : 'none';
  DEMO.status = state === 'ok' ? 'available' : state === 'limited' ? 'limited' : 'unavailable';
  podkopSync(state);
  var tunneled = state === 'limited' && PODKOP_DEMO.on;
  var paths = DEMO_LINKS.map(function(l) {
    var s = DEMO.links[l.key], d = l.id && WORLD.devices.find(function(x) { return x.device_id === l.id; });
    var up = s !== 'down' && !(d && (d.frozen || d.connection.deactivated || d.session.state === 'disconnected'));
    var limited = up && s === 'limited', ok = up && s === 'ok';
    var role = !up ? 'down' : !ok && !limited ? 'no_internet' : active && active.key === l.key ? (limited ? 'limited' : 'carrying') : limited ? 'backup_limited' : 'backup_ready';
    var reach = { ok: ok, limited: limited, age_s: 2, device: l.device, target: limited ? '77.88.55.242:443' : '1.1.1.1:443',
      latency_ms: (ok || limited) ? (l.key === 'wan' ? 8 : l.key === 't99' ? 31 : l.key === 'ep06' ? 48 : 65) : null };
    var p = { device: l.device, interface: l.iface, device_id: l.id || null, name: l.label, metric: l.priority, kernel_metric: l.priority,
      role: role, reach: reach, network: { default_route: !!active && active.key === l.key, mtu: 1500 } };
    if (d) {
      d.uplink = Object.assign(d.uplink || {}, p, { traffic: (d.uplink || {}).traffic || {} });
      d.connection.metric = l.priority;
      if (s === 'down' || d.connection.deactivated) {
        d.session.state = 'disconnected';
        if (d.session.netifd) { d.session.netifd.up = false; d.session.netifd.state = 'disconnected'; }
      } else if (!d.frozen) {
        d.session.state = 'connected';
        if (d.session.netifd) { d.session.netifd.up = true; d.session.netifd.state = 'connected'; }
      }
      d.health = { state: role === 'no_internet' ? 'degraded' : 'ok' };
    }
    return p;
  });
  var carrier = active && { device: active.device, device_id: active.id || null, name: active.label };
  var wlmode = podkopStatus();
  WORLD.uplink = { internet: DEMO.status, backup_ready: paths.some(function(p) { return p.role === 'backup_ready'; }),
    default_device: active ? active.device : null, carrier: carrier || null, paths: paths, wlmode: wlmode,
    tunnel: state === 'limited' ? { ok: tunneled, via: 'podkop 0.8', outbound: PODKOP_DEMO.server,
      delay_ms: tunneled ? PODKOP_DEMO.delay_ms : null, whole: !PODKOP_DEMO.whole_refused,
      whole_refused: PODKOP_DEMO.whole_refused } : null,
    wired: [{ interface: 'wan', device: 'eth0', name: 'Ethernet WAN', proto: 'dhcp', metric: 100, up: DEMO.links.wan !== 'down',
      ipv4: '192.0.2.10/24', gateway4: '192.0.2.1', dns: ['192.0.2.1'] }],
    services: [{ name: 'podkop', running: DEMO.podkop, restart: true }],
    failover: { enabled: WORLD.uci.core.core.failover !== '0', active: true, manual: [], routes: paths.map(function(p) {
      var failed = p.role === 'down' || p.role === 'no_internet';
      return { device: p.device, metric: p.metric, kernel_metric: p.kernel_metric,
        steered_away: failed, since: failed ? demoStamp() - 12 : null,
        /* the engine's shape: { code } (failover_reason), read by common.js causeWords */
        reason: p.role === 'down' ? { code: 'no-link' } : failed ? { code: 'no-answer' } : null };
    }) } };
  DEMO.rev++;
  if (note) demoEvent('demo', note);
  /* the pages' «Connection history»: a move of the traffic, or no internet at all */
  if (WORLD.history && prev !== DEMO.active) {
    var was = demoLink(prev) || {}, open = WORLD.history.find(function(e) { return e.kind === 'outage' && e.ongoing; });
    if (open && active) { open.ongoing = false; open.recovered = true; open.duration_s = Math.max(1, demoStamp() - open.t);
      open.recovered_dev = active.device; open.recovered_name = active.label; }
    else if (active && prev) WORLD.history.unshift({ kind: 'switch', t: demoStamp(), from_dev: was.device, from_name: was.label, to_dev: active.device,
      to_name: active.label, reason: DEMO.links[prev] === 'ok' ? 'failback' : 'no_answer' });
    if (!active && prev && !open) WORLD.history.unshift({ kind: 'outage', t: demoStamp(), ongoing: true, duration_s: 1, last_dev: was.device, last_name: was.label });
    WORLD.history = WORLD.history.slice(0, 40);
  }
  if (prev && prev !== DEMO.active) demoEvent('failover', (demoLink(prev) || {}).label + ' → ' + (active ? active.label : demoT('state.noChannel')));
  if (typeof demoPanelRefresh === 'function') demoPanelRefresh();
}
function demoSite(name) {
  var sites = {
    yandex: { allowlist: true, viaPodkop: false },
    github: { allowlist: false, viaPodkop: false },
    youtube: { allowlist: false, viaPodkop: true },
    telegram: { allowlist: false, viaPodkop: true },
    proxy: { allowlist: true, viaPodkop: false }
  };
  var s = sites[name] || sites.github, raw = DEMO.active && DEMO.links[DEMO.active], shouldTunnel = DEMO.podkop && (s.viaPodkop || (raw === 'limited' && !s.allowlist));
  var route = shouldTunnel ? 'Podkop 0.8' : demoT('route.direct');
  var accessible = !!raw && raw !== 'no_internet' && (shouldTunnel ? PODKOP_DEMO.on && (raw === 'ok' || s.allowlist || raw === 'limited') :
    raw === 'ok' || raw === 'limited' && s.allowlist);
  if (raw === 'limited' && shouldTunnel && PODKOP_DEMO.on) accessible = true;
  if (name === 'proxy' && DEMO.proxyDown) accessible = false;
  return { label: demoT('site.' + name), route: route, accessible: !!accessible, reason: !raw ? demoT('probe.noChannel') :
    shouldTunnel && !PODKOP_DEMO.on ? demoT('probe.proxyDown') : raw === 'limited' && !accessible ? demoT('probe.notListed') :
    accessible ? demoT(shouldTunnel ? 'probe.tunnel' : 'probe.direct') : demoT('probe.failed') };
}
demoScenario('normal');
