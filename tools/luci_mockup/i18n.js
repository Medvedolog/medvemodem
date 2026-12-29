/* Demo-only RU/EN strings. The actual LuCI views use their own _()/N_() catalogue.
 * Keys belong to the standalone test stand; no translation is pushed into router packages. */
var DEMO_PAIRS = {
  "podkop.title": ["Подписки Podkop 0.8 и правила direct","Podkop 0.8 subscriptions and direct rules"],
  "podkop.time": ["Прошло с изменения связи:","Time since link state changed:"],
  "podkop.above": ["Перед прокси","Before proxy rules"],
  "podkop.below": ["После прокси (ошибка)","Below proxy rules (invalid)"],
  "podkop.order": ["Порядок секции direct:","Position of direct rule:"],
  "podkop.directEnabled": ["Direct включён","Direct rule enabled"],
  "podkop.disclaimer": ["Серверы и подписки вымышлены. Настоящие ключи, IP и API Podkop не загружаются.","Subscriptions and servers are fictional. No real credentials, IPs or Podkop API calls are loaded."],
  "podkop.timers": ["Включение после {0} с ограничения; выключение после {1} с восстановления.","Enable after {0}s restricted; disable after {1}s healthy."],
  "podkop.status": ["Выбран: {0} · задержка {1} · direct: {2} · перезапусков маршрутизации: {3}","Selected: {0} · latency {1} · direct: {2} · route reloads: {3}"],
  "podkop.inactive": ["не выбран","not selected"],
  "podkop.guarded": ["защищён","guarded"],
  "podkop.latency": ["Задержка при доступности: {0} мс","Latency if reachable: {0} ms"],
  "podkop.reach.wl": ["Работает при БС","Available under carrier whitelist"],
  "podkop.reach.normal": ["Только без БС","Only with unrestricted internet"],
  "podkop.reach.down": ["Не отвечает","Unreachable"],
  "podkop.serverChanged": ["Сервер подписки {0}: изменён доступ","Subscription server {0}: reachability changed"],
  "podkop.timeChanged": ["Время сценария: {0} с","Scenario time: {0} s"],
  "podkop.orderChanged": ["Условия правила direct изменены","Direct rule conditions changed"],
  "podkop.directRaised": ["Правило direct перемещено выше серверных секций","Direct rule moved above proxy sections"],
  "nav.aria": [
    "Разделы LuCI",
    "LuCI sections"
  ],
  "nav.status": [
    "Статус",
    "Status"
  ],
  "nav.system": [
    "Система",
    "System"
  ],
  "nav.network": [
    "Сеть",
    "Network"
  ],
  "nav.modem": [
    "Модем",
    "Modem"
  ],
  "nav.logout": [
    "Выйти",
    "Log out"
  ],
  "tab.dashboard": [
    "Модемы",
    "Modems"
  ],
  "tab.settings": [
    "Настройки",
    "Settings"
  ],
  "tab.whitelist": [
    "Белые списки",
    "Whitelists"
  ],
  "tab.telegram": [
    "Telegram-бот",
    "Telegram bot"
  ],
  "theme.toLight": [
    "☀ Светлая",
    "☀ Light"
  ],
  "theme.toDark": [
    "☾ Тёмная",
    "☾ Dark"
  ],
  "theme.lightAria": [
    "Включить светлую тему",
    "Switch to light theme"
  ],
  "theme.darkAria": [
    "Включить тёмную тему",
    "Switch to dark theme"
  ],
  "lang.aria": [
    "Переключить язык: русский / английский",
    "Switch language: Russian / English"
  ],
  "stand.aria": [
    "Сценарии демонстрации",
    "Demo scenarios"
  ],
  "stand.title": [
    "Испытательный стенд MedveModem",
    "MedveModem test stand"
  ],
  "stand.badge": [
    "Только эмуляция",
    "Simulation only"
  ],
  "stand.scenario": [
    "Сценарий:",
    "Scenario:"
  ],
  "stand.choose": [
    "Выбрать сценарий",
    "Choose a scenario"
  ],
  "stand.next": [
    "Следующий",
    "Next"
  ],
  "stand.reset": [
    "Сбросить",
    "Reset"
  ],
  "stand.active": [
    "Активный канал:",
    "Active uplink:"
  ],
  "stand.expand": [
    "Настроить отказ каналов, Podkop и проверить сайты",
    "Simulate link failures, configure Podkop and test sites"
  ],
  "stand.podkop": [
    "Podkop 0.8 включён",
    "Podkop 0.8 enabled"
  ],
  "stand.proxyDown": [
    "Прокси-сервер не отвечает",
    "Proxy server unreachable"
  ],
  "stand.site": [
    "Проверить ресурс:",
    "Check site:"
  ],
  "stand.disclaimer": [
    "Это модель поведения, не проверка реальных сайтов и не настоящий Podkop.",
    "This is a behavior simulation, not a real site check or a running Podkop instance."
  ],
  "stand.log": [
    "Журнал изменений сценария:",
    "Scenario event log:"
  ],
  "stand.footnote": [
    "Макет с оформлением Footstrap (основная палитра GitHub Primer) из настоящих файлов LuCI версии {0}. Роутер и модемы выдуманы, кнопки меняют только эту страницу.",
    "Footstrap-styled mockup using the real LuCI files from version {0}. The router and modems are fictional; controls only change this page."
  ],
  "stand.release": [
    "Релиз {0}",
    "Release {0}"
  ],
  "stand.install": [
    "Установка",
    "Install"
  ],
  "stand.rebuild": [
    "Пересобрать:",
    "Rebuild:"
  ],
  "stand.custom": [
    "Ручные изменения",
    "Manual changes"
  ],
  "state.available": [
    "Интернет доступен",
    "Internet available"
  ],
  "state.tunneled": [
    "Интернет через Podkop",
    "Internet via Podkop"
  ],
  "state.limited": [
    "Только белые списки",
    "Whitelist-only access"
  ],
  "state.unavailable": [
    "Интернет недоступен",
    "Internet unavailable"
  ],
  "state.noChannel": [
    "нет активного канала",
    "no active uplink"
  ],
  "mode.ok": [
    "Интернет",
    "Internet"
  ],
  "mode.down": [
    "Нет линка",
    "No link"
  ],
  "mode.no_internet": [
    "Нет интернета",
    "No internet"
  ],
  "mode.limited": [
    "Белый список",
    "Whitelist only"
  ],
  "mode.aria": [
    "Состояние {0}",
    "Status of {0}"
  ],
  "probe.ok": [
    "доступен",
    "reachable"
  ],
  "probe.bad": [
    "недоступен",
    "unreachable"
  ],
  "route.direct": [
    "напрямую",
    "direct"
  ],
  "probe.noChannel": [
    "Нет активного канала",
    "No active uplink"
  ],
  "probe.proxyDown": [
    "Сервер Podkop недоступен",
    "Podkop server unreachable"
  ],
  "probe.notListed": [
    "Ресурс не входит в белый список оператора",
    "Site not allowed by the carrier whitelist"
  ],
  "probe.tunnel": [
    "Ответ получен через туннель",
    "Response received through the tunnel"
  ],
  "probe.direct": [
    "Прямое соединение работает",
    "Direct connection works"
  ],
  "probe.failed": [
    "Соединение не проходит",
    "Connection failed"
  ],
  "site.yandex": [
    "Яндекс",
    "Yandex"
  ],
  "site.github": [
    "GitHub",
    "GitHub"
  ],
  "site.youtube": [
    "YouTube",
    "YouTube"
  ],
  "site.telegram": [
    "Telegram",
    "Telegram"
  ],
  "site.proxy": [
    "Сервер Podkop",
    "Podkop server"
  ],
  "scenario.normal.label": [
    "Все каналы: WAN основной",
    "All links: WAN primary"
  ],
  "scenario.normal.note": [
    "WAN работает. Модемы находятся в резерве; HiLink ограничен оператором.",
    "WAN is online. Modems are on standby; HiLink has carrier restrictions."
  ],
  "scenario.wan_down.label": [
    "Обрыв кабеля WAN",
    "WAN cable disconnected"
  ],
  "scenario.wan_down.note": [
    "Нет линка Ethernet; трафик автоматически переходит на T99W175.",
    "Ethernet link is down; traffic automatically switches to T99W175."
  ],
  "scenario.wan_no_internet.label": [
    "WAN подключён, но провайдер молчит",
    "WAN online but ISP unreachable"
  ],
  "scenario.wan_no_internet.note": [
    "Кабель и DHCP исправны, внешние проверки не проходят. Автопереключение выбирает 5G.",
    "Ethernet and DHCP work, but external reachability tests fail. 5G takes over."
  ],
  "scenario.5g_failure.label": [
    "WAN и 5G недоступны",
    "WAN and 5G unavailable"
  ],
  "scenario.5g_failure.note": [
    "Двойной отказ: EP06-E (QMI) становится основным LTE-каналом.",
    "Two links have failed: the EP06-E (QMI) becomes the primary LTE uplink."
  ],
  "scenario.whitelist_backup.label": [
    "Белый список на резервном LTE",
    "Carrier whitelist on standby LTE"
  ],
  "scenario.whitelist_backup.note": [
    "EP06 ограничен оператором, но WAN исправен. Трафик остаётся на WAN, режим Podkop не включается.",
    "EP06 is carrier-restricted, but WAN works. Traffic remains on WAN; Podkop mode stays off."
  ],
  "scenario.whitelist_tunnel.label": [
    "Все полноценные каналы потеряны",
    "All unrestricted links are lost"
  ],
  "scenario.whitelist_tunnel.note": [
    "EP06 и HiLink доступны лишь по белому списку; через EP06 работает разрешённый сервер Podkop.",
    "EP06 and HiLink have whitelist-only access. The permitted Podkop server is reachable via EP06."
  ],
  "scenario.podkop_failure.label": [
    "Сервер Podkop недоступен",
    "Podkop server unavailable"
  ],
  "scenario.podkop_failure.note": [
    "Белый список активен, а прокси-сервер не отвечает. Никакого ложного статуса «интернет работает».",
    "The carrier whitelist is active but the proxy server does not respond. Do not report false internet availability."
  ],
  "scenario.all_down.label": [
    "Полный отказ всех каналов",
    "All four links failed"
  ],
  "scenario.all_down.note": [
    "Ни один канал не предоставляет доступ, интернет недоступен; LTE-радиомодули не должны циклически перезапускаться.",
    "No uplink can reach the internet; LTE modems must not get stuck in repeated recovery loops."
  ],
  "event.mode": [
    "Канал {0}: {1}",
    "Uplink {0}: {1}"
  ],
  "event.failover": [
    "{0} → {1}",
    "{0} → {1}"
  ],
  "event.podkop.on": [
    "Podkop включён",
    "Podkop enabled"
  ],
  "event.podkop.off": [
    "Podkop выключен",
    "Podkop disabled"
  ],
  "event.proxy.down": [
    "Сервер Podkop не отвечает",
    "Podkop server unreachable"
  ],
  "event.proxy.up": [
    "Сервер Podkop восстановлен",
    "Podkop server restored"
  ],
  "event.connect.on": [
    "Соединение {0} подключено",
    "{0} connected"
  ],
  "event.connect.off": [
    "Соединение {0} выключено",
    "{0} disconnected"
  ],
  "event.freeze.on": [
    "Управление {0} заморожено",
    "{0} management frozen"
  ],
  "event.freeze.off": [
    "Управление {0} восстановлено",
    "{0} management restored"
  ],
  "event.priority": [
    "Приоритет каналов изменён",
    "Uplink priority changed"
  ],
  "event.podkop.mode": [
    "Режим Podkop: {0}",
    "Podkop mode: {0}"
  ],
  "event.whitelist.start": [
    "Эмуляция белого списка на {0}",
    "Whitelist simulation on {0}"
  ],
  "event.whitelist.stop": [
    "Эмуляция белого списка остановлена",
    "Whitelist simulation stopped"
  ],
  "event.whitelist.expired": [
    "Время эмуляции закончилось",
    "Whitelist simulation expired"
  ],
  "runtime.ussd.title": [
    "Остаток трафика",
    "Remaining data"
  ],
  "runtime.ussd.reply": [
    "Баланс: 412,50 ₽. Пакет интернета: 38,4 ГБ до 01.11",
    "Balance: 412.50 RUB. Remaining data: 38.4 GB until Nov 1"
  ],
  "runtime.proxy.primary": [
    "Тестовый VLESS (разрешённый адрес)",
    "Test VLESS (allowed IP)"
  ],
  "runtime.proxy.backup": [
    "Резервный тестовый сервер",
    "Backup test server"
  ],
  "runtime.proxy.name": [
    "Тестовый VLESS",
    "Test VLESS"
  ],
  "runtime.proxy.source": [
    "Демонстрация",
    "Demo"
  ],
  "fixture.reserve1": [
    "5G, резерв 1",
    "5G, backup 1"
  ],
  "fixture.reserve2": [
    "LTE, резерв 2",
    "LTE, backup 2"
  ],
  "fixture.sms1": [
    "Тестовое сообщение: пакет интернета активен.",
    "Test message: your data plan is active."
  ],
  "fixture.sms2": [
    "Демонстрация SMS в MedveModem.",
    "Sample SMS in MedveModem."
  ],
  "fixture.sms3": [
    "Сообщение отправлено",
    "Message sent"
  ]
};
var DEMO_TEXT = {ru:{},en:{}};
Object.keys(DEMO_PAIRS).forEach(function(key) {
  DEMO_TEXT.ru[key] = DEMO_PAIRS[key][0];
  DEMO_TEXT.en[key] = DEMO_PAIRS[key][1];
});
function demoT(key) {
  var language = typeof MOCK_LANG !== 'undefined' && MOCK_LANG === 'en' ? 'en' : 'ru';
  if (!Object.prototype.hasOwnProperty.call(DEMO_TEXT[language], key)) throw new Error('Untranslated demo string: ' + key);
  var value = DEMO_TEXT[language][key];
  var args = Array.prototype.slice.call(arguments, 1);
  return String(value).replace(/\{(\d+)\}/g, function(_, n) { return args[+n] == null ? '' : String(args[+n]); });
}
function demoTranslateMarkup() {
  document.querySelectorAll('[data-demo-i18n]').forEach(function(node) {
    node.textContent = demoT(node.getAttribute('data-demo-i18n'), node.dataset.demoArg || '');
  });
  document.querySelectorAll('[data-demo-i18n-aria]').forEach(function(node) {
    node.setAttribute('aria-label', demoT(node.getAttribute('data-demo-i18n-aria')));
  });
}
