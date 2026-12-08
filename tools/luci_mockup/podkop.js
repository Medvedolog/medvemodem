/* Offline Podkop 0.8 simulation for the actual MedveModem r46 whitelist view.
 * Faithful to files/usr/libexec/medvemodem/wlmode detect/servers/delay/hints/guard/raise/probe
 * and mgr_wlmode.c. Only fictional subscription labels/tags and latency values are used.
 * There is NO network access, subscription fetching, proxy, UCI change or privileged action. */
var PODKOP_DEMO = {
  sources: [
    { name: 'sub_a', label: 'Demo Subscription · Alpha' },
    { name: 'sub_b', label: 'Demo Subscription · Beta' },
    { name: 'sub_unused', label: 'Demo Subscription · Unused' }
  ],
  servers: [
    { tag: 'sub_a: WL Germany 01', source: 'sub_a', delay: 86, community: true, reach: 'wl' },
    { tag: 'sub_a: NL 02', source: 'sub_a', delay: 46, community: false, reach: 'normal' },
    { tag: 'sub_b: WL Finland 03', source: 'sub_b', delay: 143, community: true, reach: 'wl' },
    { tag: 'sub_b: France 04', source: 'sub_b', delay: 62, community: false, reach: 'normal' },
    { tag: 'sub_b: WL Backup 05', source: 'sub_b', delay: 210, community: false, reach: 'wl' }
  ],
  sections: [
    { id: 'direct_ru', label: 'RU services (direct)', enabled: true, exit: 'direct',
      domains: ['ya.ru', 'yandex.ru', 'gosuslugi.ru', 'max.ru', 'kinopoisk.ru', 'sberbank.ru'] },
    { id: 'main', label: 'Subscription: whitelist bypass', enabled: true, exit: 'servers', native: true,
      tags: ['sub_a: WL Germany 01', 'sub_a: NL 02', 'sub_b: WL Finland 03', 'sub_b: France 04', 'sub_b: WL Backup 05'],
      fallback: ['sub_a: WL Germany 01', 'sub_b: WL Finland 03', 'sub_b: WL Backup 05'], fully_routed_ips: [] },
    { id: 'video', label: 'Streaming & messengers', enabled: true, exit: 'servers', native: false,
      tags: ['sub_a: NL 02', 'sub_b: France 04'], fully_routed_ips: [] }
  ],
  selector: { main: 'main-urltest-out', video: 'video-urltest-out' },
  current: { main: 'sub_a: WL Germany 01', video: 'sub_a: NL 02' },
  on: false, server: '', pinned: '', delay_ms: null, since: 0, manual: false, held_off: false,
  off_why: '', error: '', added: [], profile: false, whole_refused: '', leak: '', reloads: 0,
  time_s: 240, lastLevel: 'ok'
};
function podkopConfig() { return WORLD.uci.wlmode.wlmode; }
function podkopSection(id) { return PODKOP_DEMO.sections.find(function(s) { return s.id === id; }) || null; }
function podkopServer(tag) { return PODKOP_DEMO.servers.find(function(s) { return s.tag === tag; }) || null; }
function podkopHasAccess(server) {
  if (!server || !DEMO.podkop || DEMO.proxyDown || server.reach === 'down') return false;
  var key = DEMO.active, carrier = key && DEMO.links[key];
  return carrier === 'ok' || carrier === 'limited' && server.reach === 'wl';
}
function podkopLatency(tag) {
  var s = podkopServer(tag);
  return podkopHasAccess(s) ? s.delay : null;
}
function podkopDetect() {
  return { ok: true, managers: [{ name: 'podkop', kind: 'podkop-exp', switchable: true,
    sections: PODKOP_DEMO.sections.map(function(x) { return x.id; }),
    labels: PODKOP_DEMO.sections.map(function(x) { return x.label; }),
    direct: PODKOP_DEMO.sections.filter(function(x) { return x.exit === 'direct'; }).map(function(x) { return x.id; }) }] };
}
function podkopServers(section) {
  var s = podkopSection(section);
  if (!s || s.exit !== 'servers') return { ok: false, error: 'no group ' + section + ' in the manager' };
  var chosen = PODKOP_DEMO.on && PODKOP_DEMO.pinned && podkopConfig().section === section ? PODKOP_DEMO.pinned :
    PODKOP_DEMO.selector[section] || '';
  var automatic = chosen === PODKOP_DEMO.selector[section], activeTag = PODKOP_DEMO.on && podkopConfig().section === section ?
    PODKOP_DEMO.server : PODKOP_DEMO.current[section];
  var used = s.tags.map(function(t) { return podkopServer(t); }).filter(Boolean).map(function(x) { return x.source; });
  return { ok: true, group: s.label + '-out', now: chosen, now_name: chosen,
    auto: automatic, auto_now: automatic ? activeTag : '', auto_now_name: automatic ? activeTag : '',
    servers: [PODKOP_DEMO.selector[section]].concat(s.tags),
    names: [PODKOP_DEMO.selector[section]].concat(s.tags.map(function(t) {
      var server = podkopServer(t), source = PODKOP_DEMO.sources.find(function(x) { return x.name === server.source; });
      return (source ? source.label : server.source) + ': ' + t.split(': ').slice(1).join(': ');
    })),
    sources: PODKOP_DEMO.sources.map(function(x) { return { name: x.name, label: x.label, used: used.indexOf(x.name) >= 0 }; }),
    native: !!s.native };
}
/* Mirrors wlmode direct_why(), including the special Podkop leading-direct/block rule. */
function podkopGuard(mgr, section, direct) {
  if (mgr !== 'podkop') return 'missing';
  if (!direct) return 'none';
  var d = podkopSection(direct);
  if (!d) return 'missing';
  if (!d.enabled) return 'off';
  if (d.exit !== 'direct') return 'not_direct';
  for (var i = 0; i < PODKOP_DEMO.sections.length; i++) {
    var s = PODKOP_DEMO.sections[i];
    if (s.id === direct) return '';
    if (s.enabled && s.exit !== 'direct' && s.exit !== 'block') return 'below';
  }
  return 'missing';
}
function podkopRaise(mgr, section, direct) {
  var why = podkopGuard(mgr, section, direct);
  if (why !== 'below') return { ok: false, error: 'the direct section does not stand below: nothing to move' };
  var array = PODKOP_DEMO.sections, d = podkopSection(direct), from = array.indexOf(d);
  array.splice(from, 1);
  var to = array.findIndex(function(x) { return x.enabled && x.exit !== 'direct' && x.exit !== 'block'; });
  if (to < 0) to = 0;
  array.splice(to, 0, d);
  PODKOP_DEMO.reloads++;
  podkopSync(DEMO.active && DEMO.links[DEMO.active]);
  demoEvent('demo', demoT('podkop.directRaised'));
  return { ok: true, to: to, why: podkopGuard(mgr, section, direct) };
}
function podkopSelected() {
  var p = PODKOP_DEMO, cfg = podkopConfig(), section = podkopSection(cfg.section);
  if (!section || section.exit !== 'servers') return null;
  var wanted = Array.isArray(cfg.server) ? cfg.server : cfg.server ? [cfg.server] : [];
  /* A selected set overrides native fallbacks. With no set, Podkop's fallback group runs itself. */
  var candidates = wanted.length ? wanted : section.native ? section.fallback : [];
  if (cfg.mode === 'one') candidates = candidates.slice(0, 1);
  var chosen = candidates.find(function(t) { return podkopLatency(t) != null; });
  return chosen ? { tag: chosen, pinned: wanted.length ? chosen : '', delay_ms: podkopLatency(chosen) } : null;
}
function podkopUndo(reason) {
  var p = PODKOP_DEMO, s = podkopSection(podkopConfig().section);
  if (s && s.fully_routed_ips) p.added.forEach(function(a) {
    var i = s.fully_routed_ips.indexOf(a);
    if (i >= 0) s.fully_routed_ips.splice(i, 1);
  });
  if (p.added.length) p.reloads++;
  p.on = false; p.server = ''; p.pinned = ''; p.delay_ms = null; p.added = []; p.profile = false;
  p.whole_refused = ''; p.leak = ''; p.manual = false;
  p.off_why = reason || 'the carrier is whole again';
}
function podkopApplyWhole() {
  var p = PODKOP_DEMO, c = podkopConfig(), s = podkopSection(c.section);
  if (!p.on || !s) return;
  var need = c.lan === '1' || c.router === '1';
  var why = need && !(c.unguarded === '1' && !c.direct) ? podkopGuard(c.manager, c.section, c.direct) : '';
  if (p.leak && !why) why = 'leak';
  p.whole_refused = why;
  var want = !why && c.lan === '1' ? ['192.168.1.0/24'] : [];
  p.added.forEach(function(a) { var at = s.fully_routed_ips.indexOf(a); if (at >= 0) s.fully_routed_ips.splice(at, 1); });
  p.added = [];
  want.forEach(function(v) {
    if (s.fully_routed_ips.indexOf(v) < 0) { s.fully_routed_ips.push(v); p.added.push(v); }
  });
  p.profile = !why && c.router === '1'; /* podkop uses its local mixed proxy for router tools */
}
function podkopEnable(manual) {
  var p = PODKOP_DEMO, c = podkopConfig();
  if (!DEMO.podkop || c.enabled !== '1') { p.error = 'Podkop or whitelist mode is disabled'; return false; }
  var pick = podkopSelected();
  if (!pick) { p.error = 'No reachable server in the selected subscription group'; podkopUndo('no reachable server'); return false; }
  var same = p.on && p.server === pick.tag && p.manual === !!manual;
  p.on = true; p.server = pick.tag; p.pinned = pick.pinned; p.delay_ms = pick.delay_ms;
  p.since = same ? p.since : demoStamp() - Math.max(0, p.time_s);
  p.manual = !!manual; p.held_off = false; p.error = ''; p.off_why = '';
  podkopApplyWhole();
  return true;
}
function podkopSync(level) {
  var p = PODKOP_DEMO, c = podkopConfig(), limited = level === 'limited', whole = level === 'ok';
  p.lastLevel = level || 'none';
  if (!DEMO.podkop || c.enabled !== '1') {
    if (p.on) podkopUndo('the mode was switched off in the settings');
    return;
  }
  if (p.held_off) {
    if (whole && p.time_s >= Number(c.clear_s || 180)) p.held_off = false;
    else return;
  }
  if (p.on && (p.manual || limited || !whole || p.time_s < Number(c.clear_s || 180))) {
    if (!podkopEnable(p.manual)) p.error = 'No reachable server in the selected subscription group';
    return;
  }
  if (p.on && whole && p.time_s >= Number(c.clear_s || 180)) podkopUndo('the carrier is whole again');
  if (!p.on && limited && c.auto !== '0' && p.time_s >= Number(c.hold_s || 60)) podkopEnable(false);
}
function podkopAction(action) {
  var p = PODKOP_DEMO;
  if (action === 'status') return { wlmode: podkopStatus() };
  if (action === 'on') { p.held_off = false; podkopEnable(true); }
  else if (action === 'off') { podkopUndo('asked by the operator'); p.held_off = true; }
  else if (action === 'auto') { p.manual = false; p.held_off = false; podkopSync(DEMO.active && DEMO.links[DEMO.active]); }
  else return { result: 'failed', reason: 'unknown action' };
  return { result: 'started', wlmode: podkopStatus() };
}
function podkopStatus() {
  var p = PODKOP_DEMO, c = podkopConfig();
  return { enabled: c.enabled === '1', on: p.on, auto: c.auto !== '0', busy: false,
    limited: p.lastLevel === 'limited', manager: c.manager, section: c.section,
    since: p.on ? p.since : 0, server: p.server, label: p.server, delay_ms: p.delay_ms,
    manual: p.manual, held_off: p.held_off, off_why: p.off_why, error: p.error,
    whole_refused: p.whole_refused, leak: p.leak, lan: c.lan === '1', router: c.router === '1' };
}
function podkopProbe() {
  var p = PODKOP_DEMO, cfg = podkopConfig(), hosts = Array.isArray(cfg.probe) ? cfg.probe : [];
  var result = {};
  hosts.forEach(function(h) {
    if (!p.on || !DEMO.active) { result[h] = 'unseen'; return; }
    var d = podkopSection(cfg.direct), direct = d && d.enabled && d.domains.some(function(x) {
      return h === x || h.endsWith('.' + x);
    });
    result[h] = direct && !podkopGuard(cfg.manager, cfg.section, cfg.direct) ? 'direct' :
      p.whole_refused ? 'direct' : 'tunnel';
  });
  if (p.on && !p.whole_refused && (cfg.lan === '1' || cfg.router === '1')) {
    var leaked = hosts.find(function(h) { return result[h] === 'tunnel'; });
    if (leaked) { p.leak = leaked; podkopApplyWhole(); }
  }
  return { ok: true, hosts: result, connections: p.on ? hosts.length : 0 };
}
function podkopHelper(args) {
  var op = args[0], manager = args[1] || 'podkop', c = podkopConfig();
  if (op === 'detect') return podkopDetect();
  if (manager !== 'podkop') return { ok: false, error: 'no such manager' };
  if (op === 'servers') return podkopServers(args[2]);
  if (op === 'delay') return { delay_ms: podkopLatency(args[2]) };
  if (op === 'hints') {
    var hints = {}; PODKOP_DEMO.servers.forEach(function(s) { hints[s.tag] = s.community; });
    return { ok: true, hints: hints };
  }
  if (op === 'guard') return { why: podkopGuard(manager, args[2], args[3] === undefined ? c.direct : args[3]) };
  if (op === 'raise') return podkopRaise(manager, args[2], args[3]);
  if (op === 'probe') return podkopProbe();
  if (op === 'check') { podkopSync(DEMO.active && DEMO.links[DEMO.active]); return { ok: true, ...podkopStatus() }; }
  return { ok: false, error: 'unknown helper action' };
}
function podkopReset() {
  var p = PODKOP_DEMO;
  podkopUndo('reset');
  p.sections.sort(function(a,b) { return ({direct_ru:0, main:1, video:2})[a.id] - ({direct_ru:0, main:1, video:2})[b.id]; });
  p.sections.forEach(function(s) { s.enabled = true; if (s.fully_routed_ips) s.fully_routed_ips = []; });
  p.servers.forEach(function(s) { s.reach = s.tag === 'sub_a: NL 02' || s.tag === 'sub_b: France 04' ? 'normal' : 'wl'; });
  p.current.main = 'sub_a: WL Germany 01'; p.current.video = 'sub_a: NL 02';
  p.selector.main = 'main-urltest-out'; p.selector.video = 'video-urltest-out';
  p.on = false; p.server = ''; p.pinned = ''; p.manual = false; p.held_off = false;
  p.off_why = ''; p.error = ''; p.added = []; p.whole_refused = ''; p.leak = '';
  p.time_s = 240; p.reloads = 0;
  WORLD.uci.wlmode.wlmode = {
    '.name': 'wlmode', enabled: '1', auto: '1', manager: 'podkop', section: 'main',
    mode: 'pool', lan: '1', router: '1', direct: 'direct_ru', unguarded: '0',
    hold_s: '60', clear_s: '180',
    server: ['sub_a: WL Germany 01', 'sub_b: WL Finland 03', 'sub_b: WL Backup 05'],
    probe: ['ya.ru','gosuslugi.ru','max.ru']
  };
}
