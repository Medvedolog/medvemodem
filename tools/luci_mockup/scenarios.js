/* Browser-only scenario model for the r46 LuCI demo. No network calls, real modem actions or nftables. */
var DEMO_LINKS = [
  { key: 'wan', label: 'Ethernet WAN', device: 'eth0', iface: 'wan', priority: 100 },
  { key: 't99', label: 'Foxconn T99W175 · 5G', device: 'wwan0', iface: 'mm0', id: 'usb-serial:t99w175a', priority: 110 },
  { key: 'ep06', label: 'Quectel EP06-E · LTE', device: 'wwan1', iface: 'mm1', id: 'usb-serial:ep06e000', priority: 120 },
  { key: 'hilink', label: 'Huawei E3372h · HiLink', device: 'eth2', iface: 'mm2', id: 'usb-port:2-1.3', priority: 130 }
];
var DEMO_SCENARIOS = [
  { id: 'normal', label: 'Все каналы: WAN основной', note: 'WAN работает. Модемы находятся в резерве; HiLink ограничен оператором.',
    links: { wan: 'ok', t99: 'ok', ep06: 'ok', hilink: 'limited' } },
  { id: 'wan_down', label: 'Обрыв кабеля WAN', note: 'Нет линка Ethernet; трафик автоматически переходит на T99W175.',
    links: { wan: 'down', t99: 'ok', ep06: 'ok', hilink: 'limited' } },
  { id: 'wan_no_internet', label: 'WAN подключён, но провайдер молчит', note: 'Кабель и DHCP исправны, внешние проверки не проходят. Автопереключение выбирает 5G.',
    links: { wan: 'no_internet', t99: 'ok', ep06: 'ok', hilink: 'limited' } },
  { id: '5g_failure', label: 'WAN и 5G недоступны', note: 'Двойной отказ: EP06-E (QMI) становится основным LTE-каналом.',
    links: { wan: 'down', t99: 'no_internet', ep06: 'ok', hilink: 'limited' } },
  { id: 'whitelist_backup', label: 'Белый список на резервном LTE', note: 'EP06 ограничен оператором, но WAN исправен. Трафик остаётся на WAN, режим Podkop не включается.',
    links: { wan: 'ok', t99: 'ok', ep06: 'limited', hilink: 'limited' } },
  { id: 'whitelist_tunnel', label: 'Все полноценные каналы потеряны', note: 'EP06 и HiLink доступны лишь по белому списку; через EP06 работает разрешённый сервер Podkop.',
    links: { wan: 'down', t99: 'no_internet', ep06: 'limited', hilink: 'limited' } },
  { id: 'podkop_failure', label: 'Сервер Podkop недоступен', note: 'Белый список активен, а прокси-сервер не отвечает. Никакого ложного статуса «интернет работает».',
    links: { wan: 'down', t99: 'no_internet', ep06: 'limited', hilink: 'limited' }, proxyDown: true },
  { id: 'all_down', label: 'Полный отказ всех каналов', note: 'Ни один канал не предоставляет доступ, интернет недоступен; LTE-радиомодули не должны циклически перезапускаться.',
    links: { wan: 'down', t99: 'no_internet', ep06: 'no_internet', hilink: 'no_internet' } }
];
var DEMO = { scenario: 'normal', links: {}, proxyDown: false, podkop: true, priority: DEMO_LINKS.map(function(l) { return l.key; }),
  log: [], whitelist: null, rev: 0, active: null, status: 'available' };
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
  demoRecompute('Канал ' + demoLink(key).label + ': ' + value);
}
function demoScenario(id) {
  var s = DEMO_SCENARIOS.find(function(x) { return x.id === id; });
  if (!s) return false;
  DEMO.scenario = id;
  WORLD.devices.forEach(function(d) { delete d.frozen; delete d.connection.deactivated; });
  DEMO.links = Object.assign({}, s.links);
  DEMO.proxyDown = !!s.proxyDown;
  DEMO.whitelist = null;
  demoRecompute(s.note);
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
  var tunneled = state === 'limited' && DEMO.podkop && !DEMO.proxyDown;
  DEMO.status = state === 'ok' ? 'available' : state === 'limited' ? 'limited' : 'unavailable';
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
  var wlmode = { enabled: true, manager: 'podkop', label: 'Podkop 0.8 · demo-vless-1', server: 'demo-vless-1',
    auto: true, on: tunneled, limited: state === 'limited', since: tunneled ? demoStamp() - 70 : null,
    off_why: tunneled ? '' : 'the carrier is whole again', error: DEMO.proxyDown && state === 'limited' ? 'proxy server unavailable' : '' };
  WORLD.uplink = { internet: DEMO.status, backup_ready: paths.some(function(p) { return p.role === 'backup_ready'; }),
    default_device: active ? active.device : null, carrier: carrier || null, paths: paths, wlmode: wlmode,
    tunnel: state === 'limited' ? { ok: tunneled, via: 'podkop 0.8', outbound: 'demo-vless-1', delay_ms: tunneled ? 89 : null } : null,
    wired: [{ interface: 'wan', device: 'eth0', name: 'Ethernet WAN', proto: 'dhcp', metric: 100, up: DEMO.links.wan !== 'down',
      ipv4: '192.0.2.10/24', gateway4: '192.0.2.1', dns: ['192.0.2.1'] }],
    services: [{ name: 'podkop', running: DEMO.podkop, restart: true }],
    failover: { enabled: WORLD.uci.core.core.failover !== '0', active: true, manual: [], routes: paths.map(function(p) {
      var failed = p.role === 'down' || p.role === 'no_internet';
      return { device: p.device, metric: p.metric, kernel_metric: p.kernel_metric,
        steered_away: failed, since: failed ? demoStamp() - 12 : null,
        reason: p.role === 'down' ? 'no-link' : failed ? 'no-answer' : null };
    }) } };
  DEMO.rev++;
  if (note) demoEvent('demo', note);
  if (prev && prev !== DEMO.active) demoEvent('failover', (demoLink(prev) || {}).label + ' → ' + (active ? active.label : 'нет канала'));
  if (typeof demoPanelRefresh === 'function') demoPanelRefresh();
}
function demoSite(name) {
  var sites = {
    yandex: { label: 'Яндекс', allowlist: true, viaPodkop: false },
    github: { label: 'GitHub', allowlist: false, viaPodkop: false },
    youtube: { label: 'YouTube', allowlist: false, viaPodkop: true },
    telegram: { label: 'Telegram', allowlist: false, viaPodkop: true },
    proxy: { label: 'Сервер Podkop', allowlist: true, viaPodkop: false }
  };
  var s = sites[name] || sites.github, raw = DEMO.active && DEMO.links[DEMO.active], shouldTunnel = DEMO.podkop && (s.viaPodkop || (raw === 'limited' && !s.allowlist));
  var route = shouldTunnel ? 'Podkop 0.8' : 'напрямую';
  var accessible = !!raw && raw !== 'no_internet' && (shouldTunnel ? DEMO.podkop && !DEMO.proxyDown && (raw === 'ok' || s.allowlist || raw === 'limited') :
    raw === 'ok' || raw === 'limited' && s.allowlist);
  if (raw === 'limited' && shouldTunnel && !DEMO.proxyDown && DEMO.podkop) accessible = true;
  if (name === 'proxy' && DEMO.proxyDown) accessible = false;
  return { label: s.label, route: route, accessible: !!accessible, reason: !raw ? 'Нет активного канала' :
    shouldTunnel && DEMO.proxyDown ? 'Сервер Podkop недоступен' : raw === 'limited' && !accessible ? 'Ресурс не входит в белый список оператора' :
    accessible ? (shouldTunnel ? 'Ответ получен через туннель' : 'Прямое соединение работает') : 'Соединение не проходит' };
}
demoScenario('normal');
