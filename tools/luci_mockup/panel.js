/* The scenario controls are outside the real LuCI views; the views still render from their own RPC reads. */
function demoPanelRefresh() {
  var root = document.getElementById('mm-demo');
  if (!root) return;
  var el = function(id) { return document.getElementById(id); };
  var active = demoLink(DEMO.active);
  var tunneled = WORLD.uplink.internet === 'limited' && WORLD.uplink.tunnel && WORLD.uplink.tunnel.ok;
  var text = active ? active.label : 'нет активного канала';
  el('demo-active').textContent = text;
  el('demo-state').textContent = DEMO.status === 'available' ? 'Интернет доступен' :
    tunneled ? 'Интернет через Podkop' : DEMO.status === 'limited' ? 'Только белые списки' : 'Интернет недоступен';
  el('demo-state').className = 'demo-status ' + (DEMO.status === 'available' || tunneled ? 'is-ok' : DEMO.status === 'limited' ? 'is-warn' : 'is-bad');
  var select = el('demo-scenario');
  select.value = DEMO.scenario;
  el('demo-note').textContent = (DEMO_SCENARIOS.find(function(s) { return s.id === DEMO.scenario; }) || {}).note || 'Пользовательские настройки каналов';
  var proxy = el('demo-podkop');
  proxy.checked = DEMO.podkop;
  el('demo-proxy-down').checked = DEMO.proxyDown;
  DEMO_LINKS.forEach(function(link) {
    var s = el('demo-link-' + link.key);
    if (s) s.value = DEMO.links[link.key];
  });
  var probe = demoSite(el('demo-site').value);
  el('demo-probe').textContent = probe.label + ': ' + (probe.accessible ? 'доступен' : 'недоступен') +
    ' · ' + probe.route + ' · ' + probe.reason;
  el('demo-probe').className = 'demo-probe ' + (probe.accessible ? 'is-ok' : 'is-bad');
  el('demo-log').replaceChildren.apply(el('demo-log'), DEMO.log.slice(0, 5).map(function(x) {
    var row = document.createElement('li');
    row.textContent = new Date(x.t * 1000).toLocaleTimeString('ru-RU') + ' · ' + x.detail;
    return row;
  }));
}
function demoPanelInit() {
  var scenario = document.getElementById('demo-scenario');
  DEMO_SCENARIOS.forEach(function(s) {
    var o = document.createElement('option'); o.value = s.id; o.textContent = s.label; scenario.append(o);
  });
  var custom = document.createElement('option'); custom.value = 'custom'; custom.textContent = 'Ручные изменения'; scenario.append(custom);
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
    var sel = document.createElement('select'); sel.id = 'demo-link-' + l.key; sel.setAttribute('aria-label', 'Состояние ' + l.label);
    [{ key: 'ok', label: 'Интернет' }, { key: 'down', label: 'Нет линка' },
     { key: 'no_internet', label: 'Нет интернета' }, { key: 'limited', label: 'Белый список' }].forEach(function(s) {
      var option = document.createElement('option'); option.value = s.key; option.textContent = s.label; sel.append(option);
    });
    sel.addEventListener('change', function() { demoSetMode(l.key, sel.value); go(MOCK_PAGE); });
    label.append(name, sel); controls.append(label);
  });
  document.getElementById('demo-podkop').addEventListener('change', function(ev) {
    DEMO.podkop = ev.target.checked; DEMO.scenario = 'custom'; demoRecompute('Podkop ' + (DEMO.podkop ? 'включён' : 'выключен')); go(MOCK_PAGE);
  });
  document.getElementById('demo-proxy-down').addEventListener('change', function(ev) {
    DEMO.proxyDown = ev.target.checked; DEMO.scenario = 'custom'; demoRecompute('Сервер Podkop ' + (DEMO.proxyDown ? 'не отвечает' : 'восстановлен')); go(MOCK_PAGE);
  });
  document.getElementById('demo-site').addEventListener('change', demoPanelRefresh);
  demoPanelRefresh();
}
