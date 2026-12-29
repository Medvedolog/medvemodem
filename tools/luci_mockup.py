#!/usr/bin/env python3
"""Build docs/mockups/luci-app-medvemodem-live.html: the package's own LuCI views on a made-up router.

The page carries dashboard.js, modem.js, settings.js, common.js and dashboard.css as they are in the tree, with a
stand-in for LuCI (tools/luci_mockup/runtime.js) answering from three invented modems plus wired WAN (tools/luci_mockup/world.js).
Rebuild after a LuCI change:  python3 tools/luci_mockup.py
A page body without <html> and <head> (for a host that adds its own):  python3 tools/luci_mockup.py --bare OUT.html
"""
import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RES = ROOT / 'packages/luci-app-medvemodem/htdocs/luci-static/resources'
HERE = ROOT / 'tools/luci_mockup'
OUT = ROOT / 'docs/mockups/luci-app-medvemodem-live.html'
REPO = 'https://github.com/Medvedolog/medvemodem'
PO = ROOT / 'packages/luci-app-medvemodem/po/ru/medvemodem.po'
sys.path.insert(0, str(ROOT / 'tools'))
import i18n  # noqa: E402  the package's own catalog reader


def catalog():
    """the Russian catalog as LuCI looks it up: {id: str}, {id + '\\u0002' + n: str}, and the plural formula"""
    header, entries = i18n.read_po(PO)
    tr = {}
    for (mid, plural), strs in entries.items():
        key = i18n.trimws(mid)
        if plural is None:
            if strs and strs[0]:
                tr[key] = strs[0]
        else:
            for n, v in enumerate(strs):
                if v:
                    tr[key + '\u0002' + str(n)] = v
    m = re.search(r'Plural-Forms:[^;]*;\s*(plural=[^\n]*)', header)
    return tr, (m.group(1).strip() if m else 'plural=(n != 1);')


# LuCI's _(), N_() and the subset of String.prototype.format the pages use, before any of them runs; the language from
# ?lang=en (English, no catalog) or Russian, the router's usual one
SHIM = r'''
var MOCK_LANG = /[?&]lang=en\b/.test(location.search) ? 'en' : 'ru';
(function(tr, plural) {
  if (MOCK_LANG === 'en') tr = {};
  var norm = function(s) { return String(s).trim().replace(/[ \t\n]+/g, ' '); };
  var pick = function(n) { return +plural(n); };
  window._ = function(s, c) { return tr[(c != null ? norm(c) + '\u0001' : '') + norm(s)] || s; };   // a context first, as LuCI keys it
  window.N_ = function(n, s, p) { var t = tr[norm(s) + '\u0002' + pick(n)]; return t || (n != 1 ? p : s); };
  String.prototype.format = function() {
    var args = arguments, i = 0;
    return String(this).replace(/%(%|\.(\d+)f|[sd])/g, function(m, k, digits) {
      if (k === '%') return '%';
      var v = args[i++];
      if (k === 'd') return String(isFinite(+v) ? Math.trunc(+v) : 0);
      if (digits) return Number(v).toFixed(+digits);
      return String(v);
    });
  };
  document.documentElement.lang = MOCK_LANG;
})(CATALOG, PLURAL);
'''


def link(href, text, cls='', i18n_key=''):
    """out of the demo: a tab of its own, the page the visitor plays with stays"""
    return (f'<a href="{href}" target="_blank" rel="noopener"' + (f' class="{cls}"' if cls else '') +
            (f' data-demo-i18n="{i18n_key}"' if i18n_key else '') + f'>{text}</a>')


def script_json(value):
    return json.dumps(value, ensure_ascii=False).replace('</', '<\\/')


def script_sources(sources):
    """The views as functions, not strings: an app's file viewer runs inline scripts but forbids new Function (its CSP)."""
    out = []
    for name, src in sources.items():
        args = 'baseclass, L, E' if name == 'common' else 'view, rpc, poll, fs, L, E, mm, location'
        out.append(name + ': function(' + args + ') {\n' + re.sub(r'</(?=script)|<(?=!--)', lambda m: '<\\' + m.group(0)[1:], src) + '\n}')
    return 'var SOURCES = {\n' + ',\n'.join(out) + '\n};'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--bare', metavar='OUT', help='write the page without <html>/<head>/<body> to OUT')
    args = ap.parse_args()
    sources = {'common': (RES / 'medvemodem/common.js').read_text()}
    for name in ('dashboard', 'modem', 'settings'):
        sources[name] = (RES / f'view/medvemodem/{name}.js').read_text()
    version = re.search(r"var VERSION = '([^']+)'", sources['common']).group(1)
    release = f'{REPO}/releases/tag/v{version}'   # the version is written as the public tag is
    css = (RES / 'medvemodem/dashboard.css').read_text()
    # Theme tokens are vendored once from the original visual mockup; the public generator needs no private fixture.
    tr, plural = catalog()
    theme = (HERE / 'theme.css').read_text()
    page = f'''<!doctype html>
<html lang="ru" data-layout="sidebar">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<script>
/* Respect a saved selection before paint, with a safe fallback for local file:// pages. */
(function() {{
  var theme = '';
  try {{ theme = localStorage.getItem('medvemodem-demo-theme') || ''; }} catch (e) {{}}
  if (theme !== 'light' && theme !== 'dark')
    theme = window.matchMedia && window.matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light';
  document.documentElement.setAttribute('data-theme', theme);
  document.documentElement.setAttribute('data-darkmode', theme === 'dark' ? 'true' : 'false');
  document.documentElement.setAttribute('data-bs-theme', theme);
}})();
</script>
<title>MedveModem LuCI {version}</title>
<style>
{theme}
.fx-theme {{ margin-left: auto; }}
.fx-sub-in span[data-p] {{ cursor: pointer; }}
.fx-ver {{ font: 500 11px var(--mm-font-mono); }}
.fx-ver, .fx-git, .demo-ver, .fx-links a {{ color: var(--primary-color-high); text-underline-offset: 2px; }}
.fx-git {{ font-size: 12px; padding-left: 8px; }}
.demo-ver {{ font: 500 11px var(--mm-font-mono); }}
.fx-links {{ padding-bottom: 6px; font-size: 13px; }}
.fx-lang {{ margin-left: 8px; }}
@media (max-width: 600px) {{ .fx-ver {{ display: none; }} .fx-theme, .fx-lang {{ font-size: 12px; padding: 4px 8px; min-height: 0; }} }}
</style>
<style>
{css}
</style>
<style>
{(HERE / 'panel.css').read_text()}
</style>
</head>
<body>
<header class="fx-bar"><div class="fx-bar-in">
  <span class="fx-brand"><span class="fx-logo">◉</span><span class="fx-brand-text">OpenWrt<small class="fx-host">medve-ax3000</small></span></span>
  <nav class="fx-nav" data-demo-i18n-aria="nav.aria" aria-label="Разделы LuCI"><span data-demo-i18n="nav.status">Статус</span><span data-demo-i18n="nav.system">Система</span><span data-demo-i18n="nav.network">Сеть</span><span data-demo-i18n="nav.modem" class="on">Модем</span><span data-demo-i18n="nav.logout">Выйти</span></nav>
  {link(release, 'luci-app-medvemodem ' + version, 'fx-ver')}
  {link(REPO, 'GitHub', 'fx-git')}
  <button type="button" class="fx-theme" aria-label="Переключить тему" aria-pressed="false">Тема</button>
  <button type="button" class="fx-lang" data-demo-i18n-aria="lang.aria" onclick="location.search = MOCK_LANG === 'en' ? '' : '?lang=en'">RU / EN</button>
</div></header>
<nav class="fx-sub"><div class="fx-sub-in"><span data-p="dashboard" data-demo-i18n="tab.dashboard" class="on">Модемы</span><span data-p="settings" data-demo-i18n="tab.settings">Настройки</span><span data-p="whitelist" data-demo-i18n="tab.whitelist">Белые списки</span><span data-demo-i18n="tab.telegram">Telegram-бот</span></div></nav>
<section class="demo-shell" id="mm-demo" data-demo-i18n-aria="stand.aria" aria-label="Сценарии демонстрации">
 <div class="demo-card">
  <div class="demo-top"><div class="demo-heading"><strong data-demo-i18n="stand.title">Испытательный стенд MedveModem</strong><span class="demo-label" data-demo-i18n="stand.badge">Только эмуляция</span>{link(release, version, "demo-ver")}</div>
   <div class="demo-actions"><label for="demo-scenario" data-demo-i18n="stand.scenario">Сценарий:</label><select id="demo-scenario" data-demo-i18n-aria="stand.choose" aria-label="Выбрать сценарий"></select>
    <button id="demo-next" data-demo-i18n="stand.next" type="button">Следующий</button><button id="demo-reset" data-demo-i18n="stand.reset" type="button">Сбросить</button></div></div>
  <div class="demo-main"><strong id="demo-state" class="demo-status">Интернет доступен</strong><span>·</span><span><span data-demo-i18n="stand.active">Активный канал:</span> <b id="demo-active">Ethernet WAN</b></span></div>
  <p class="demo-caption" id="demo-note"></p>
  <details class="demo-bottom"><summary data-demo-i18n="stand.expand">Настроить отказ каналов, Podkop и проверить сайты</summary>
   <div class="demo-links" id="demo-links"></div>
   <div class="demo-line"><label class="demo-check"><input type="checkbox" id="demo-podkop" checked> <span data-demo-i18n="stand.podkop">Podkop 0.8 включён</span></label>
    <label class="demo-check"><input type="checkbox" id="demo-proxy-down"> <span data-demo-i18n="stand.proxyDown">Прокси-сервер не отвечает</span></label></div>
   <fieldset class="demo-podkop-fixture"><legend data-demo-i18n="podkop.title">Подписки Podkop 0.8 и правила direct</legend>
    <div class="demo-line"><label for="demo-time" data-demo-i18n="podkop.time">Прошло с изменения связи:</label>
     <select id="demo-time"><option value="0">0 s</option><option value="30">30 s</option><option value="60">60 s</option>
      <option value="180">180 s</option><option value="240">240 s</option></select>
     <span id="demo-timer" class="demo-caption"></span></div>
    <div class="demo-line"><label for="demo-direct-order" data-demo-i18n="podkop.order">Порядок секции direct:</label>
     <select id="demo-direct-order"><option value="above" data-demo-i18n="podkop.above">Перед прокси</option>
      <option value="below" data-demo-i18n="podkop.below">После прокси (ошибка)</option></select>
     <label class="demo-check"><input type="checkbox" id="demo-direct-enabled" checked>
      <span data-demo-i18n="podkop.directEnabled">Direct включён</span></label></div>
    <div id="demo-servers" class="demo-sub-servers" aria-label="Subscription server reachability"></div>
    <p id="demo-podkop-state" class="demo-caption" role="status"></p>
    <p class="demo-caption" data-demo-i18n="podkop.disclaimer">Это фиктивные подписки. Настоящие адреса, ключи и API Podkop не загружаются.</p>
   </fieldset>
   <div class="demo-line" style="margin-top: 8px"><label for="demo-site" data-demo-i18n="stand.site">Проверить ресурс:</label>
    <select id="demo-site"><option value="yandex" data-demo-i18n="site.yandex">Яндекс</option><option value="github" data-demo-i18n="site.github">GitHub</option><option value="youtube" data-demo-i18n="site.youtube">YouTube</option>
     <option value="telegram" data-demo-i18n="site.telegram">Telegram</option><option value="proxy" data-demo-i18n="site.proxy">Сервер Podkop</option></select></div>
   <p role="status" id="demo-probe" class="demo-probe"></p>
   <div class="demo-caption" data-demo-i18n="stand.disclaimer">Это модель поведения, не проверка реальных сайтов и не настоящий Podkop.</div>
   <p class="demo-caption" data-demo-i18n="stand.log">Журнал изменений сценария:</p><ol id="demo-log" class="demo-log"></ol>
  </details>
 </div>
</section>
<noscript><p class="fx-note"><strong>Скрипты здесь отключены: откройте файл в браузере. Scripts are off here: open the file in a browser.</strong></p></noscript>
<main class="fx-main" id="view"></main>
<p class="fx-note fx-links">{link(REPO, 'GitHub')} · {link(release, 'Релиз ' + version, '', 'stand.release').replace(' data-demo-i18n', f' data-demo-arg="{version}" data-demo-i18n')} · {link(REPO + '#быстрая-установка-ssh', 'Установка', '', 'stand.install')}</p>
<p class="fx-note"><span data-demo-i18n="stand.footnote" data-demo-arg="{version}">Макет с оформлением Footstrap (основная палитра GitHub Primer) из настоящих файлов LuCI версии {version}. Роутер и модемы выдуманы, кнопки меняют только эту страницу.</span>
<span data-demo-i18n="stand.rebuild">Пересобрать:</span> <code>python3 tools/luci_mockup.py</code>.</p>
<script>
var CATALOG = {script_json(tr)}, PLURAL = function(n) {{ var {plural} return plural; }};
{SHIM}
{script_sources(sources)}
{(HERE / 'i18n.js').read_text()}
{(HERE / 'world.js').read_text()}
{(HERE / 'podkop.js').read_text()}
WORLD.status.version = {script_json(version)};
{(HERE / 'scenarios.js').read_text()}
{(HERE / 'panel.js').read_text()}
{(HERE / 'runtime.js').read_text()}
</script>
</body>
</html>
'''
    if args.bare:
        bare = re.sub(r'<!doctype html>\n<html lang="ru"[^>]*>\n<head>\n<meta charset="utf-8">\n<meta name="viewport"[^>]*>\n<script>.*?</script>\n', '', page, flags=re.S)
        bare = bare.replace('</head>\n<body>\n', '').replace('</body>\n</html>\n', '')
        Path(args.bare).write_text(bare)
        print(args.bare)
        return
    OUT.write_text(page)
    print(OUT)


if __name__ == '__main__':
    main()
