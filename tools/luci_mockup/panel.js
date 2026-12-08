/* The scenario controls are outside the real LuCI views; the views still render from their own RPC reads. */
function demoPanelRefresh() {
  var root = document.getElementById('mm-demo');
  if (!root) return;
  demoTranslateMarkup();
  var el = function(id) { return document.getElementById(id); };
  var active = demoLink(DEMO.active);
  var tunneled = WORLD.uplink.internet === 'limited' && WORLD.uplink.tunnel && WORLD.uplink.tunnel.ok;
  var text = active ? active.label : demoT('state.noChannel');
  el('demo-active').textContent = text;
  el('demo-state').textContent = DEMO.status === 'available' ? demoT('state.available') :
    tunneled ? demoT('state.tunneled') : DEMO.status === 'limited' ? demoT('state.limited') : demoT('state.unavailable');
  el('demo-state').className = 'demo-status ' + (DEMO.status === 'available' || tunneled ? 'is-ok' : DEMO.status === 'limited' ? 'is-warn' : 'is-bad');
  var select = el('demo-scenario');
  select.value = DEMO.scenario;
  el('demo-note').textContent = DEMO.scenario === 'custom' ? demoT('stand.custom') : demoT('scenario.' + DEMO.scenario + '.note');
  var proxy = el('demo-podkop');
  proxy.checked = DEMO.podkop;
  el('demo-proxy-down').checked = DEMO.proxyDown;
  el('demo-time').value = String(PODKOP_DEMO.time_s);
  el('demo-direct-order').value = PODKOP_DEMO.sections[0].id === 'direct_ru' ? 'above' : 'below';
  el('demo-direct-enabled').checked = podkopSection('direct_ru').enabled;
  el('demo-timer').textContent = demoT('podkop.timers', podkopConfig().hold_s, podkopConfig().clear_s);
  var state = podkopStatus(), reason = podkopGuard('podkop', podkopConfig().section, podkopConfig().direct);
  el('demo-podkop-state').textContent = demoT('podkop.status', state.on ? state.server : demoT('podkop.inactive'),
    state.on ? state.delay_ms + ' ms' : '—', state.whole_refused || reason || demoT('podkop.guarded'),
    PODKOP_DEMO.reloads);
  PODKOP_DEMO.servers.forEach(function(s, index) {
    var select = el('demo-server-' + index);
    if (select) select.value = s.reach;
  });
  DEMO_LINKS.forEach(function(link) {
    var s = el('demo-link-' + link.key);
    if (s) s.value = DEMO.links[link.key];
  });
  var probe = demoSite(el('demo-site').value);
  el('demo-probe').textContent = probe.label + ': ' + demoT(probe.accessible ? 'probe.ok' : 'probe.bad') +
    ' · ' + probe.route + ' · ' + probe.reason;
  el('demo-probe').className = 'demo-probe ' + (probe.accessible ? 'is-ok' : 'is-bad');
  el('demo-log').replaceChildren.apply(el('demo-log'), DEMO.log.slice(0, 5).map(function(x) {
    var row = document.createElement('li');
    row.textContent = new Date(x.t * 1000).toLocaleTimeString(MOCK_LANG === 'en' ? 'en-US' : 'ru-RU') + ' · ' + x.detail;
    return row;
  }));
}
function demoPanelInit() {
  demoTranslateMarkup();
  var scenario = document.getElementById('demo-scenario');
  DEMO_SCENARIOS.forEach(function(s) {
    var o = document.createElement('option'); o.value = s.id; o.textContent = demoT('scenario.' + s.id + '.label'); scenario.append(o);
  });
  var custom = document.createElement('option'); custom.value = 'custom'; custom.textContent = demoT('stand.custom'); scenario.append(custom);
  scenario.addEventListener('change', function() { if (demoScenario(scenario.value)) go(MOCK_PAGE); });
  document.getElementById('demo-next').addEventListener('click', function() {
    var i = DEMO_SCENARIOS.findIndex(function(s) { return s.id === DEMO.scenario; });
    demoScenario(DEMO_SCENARIOS[(i + 1) % DEMO_SCENARIOS.length].id); go(MOCK_PAGE);
  });
  document.getElementById('demo-reset').addEventListener('click', function() { demoReset(); go('dashboard'); });
  var controls = document.getElementById('demo-links');
  DEMO_LINKS.forEach(function(l) {
    var label = document.createElement('label'); label.className = 'demo-link';
    var name = document.createElement('span'); name.textContent = l.label;
    var sel = document.createElement('select'); sel.id = 'demo-link-' + l.key; sel.setAttribute('aria-label', demoT('mode.aria', l.label));
    ['ok', 'down', 'no_internet', 'limited'].forEach(function(key) {
      var option = document.createElement('option'); option.value = key; option.textContent = demoT('mode.' + key); sel.append(option);
    });
    sel.addEventListener('change', function() { demoSetMode(l.key, sel.value); go(MOCK_PAGE); });
    label.append(name, sel); controls.append(label);
  });
  document.getElementById('demo-podkop').addEventListener('change', function(ev) {
    DEMO.podkop = ev.target.checked; DEMO.scenario = 'custom'; demoRecompute(demoT(DEMO.podkop ? 'event.podkop.on' : 'event.podkop.off')); go(MOCK_PAGE);
  });
  document.getElementById('demo-proxy-down').addEventListener('change', function(ev) {
    DEMO.proxyDown = ev.target.checked; DEMO.scenario = 'custom'; demoRecompute(demoT(DEMO.proxyDown ? 'event.proxy.down' : 'event.proxy.up')); go(MOCK_PAGE);
  });
  var serverPanel = document.getElementById('demo-servers');
  PODKOP_DEMO.servers.forEach(function(s, i) {
    var label = document.createElement('label'), title = document.createElement('strong'), detail = document.createElement('small');
    title.textContent = s.tag;
    detail.textContent = demoT('podkop.latency', s.delay);
    var field = document.createElement('select'); field.id = 'demo-server-' + i;
    field.setAttribute('aria-label', s.tag);
    ['wl', 'normal', 'down'].forEach(function(key) {
      var option = document.createElement('option'); option.value = key; option.textContent = demoT('podkop.reach.' + key);
      field.append(option);
    });
    field.addEventListener('change', function() {
      s.reach = field.value; DEMO.scenario = 'custom';
      demoRecompute(demoT('podkop.serverChanged', s.tag)); go(MOCK_PAGE);
    });
    label.append(title, detail, field); serverPanel.append(label);
  });
  document.getElementById('demo-time').addEventListener('change', function(ev) {
    PODKOP_DEMO.time_s = +ev.target.value; DEMO.scenario = 'custom';
    demoRecompute(demoT('podkop.timeChanged', PODKOP_DEMO.time_s)); go(MOCK_PAGE);
  });
  document.getElementById('demo-direct-order').addEventListener('change', function(ev) {
    var list = PODKOP_DEMO.sections, direct = podkopSection('direct_ru');
    list.splice(list.indexOf(direct), 1);
    if (ev.target.value === 'above') list.unshift(direct); else list.push(direct);
    PODKOP_DEMO.reloads++; DEMO.scenario = 'custom';
    demoRecompute(demoT('podkop.orderChanged')); go(MOCK_PAGE);
  });
  document.getElementById('demo-direct-enabled').addEventListener('change', function(ev) {
    podkopSection('direct_ru').enabled = ev.target.checked; DEMO.scenario = 'custom';
    demoRecompute(demoT('podkop.orderChanged')); go(MOCK_PAGE);
  });
  document.getElementById('demo-site').addEventListener('change', demoPanelRefresh);
  demoPanelRefresh();
}
