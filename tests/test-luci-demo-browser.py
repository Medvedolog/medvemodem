#!/usr/bin/env python3
"""Optional Chromium smoke test of the *generated* offline demo (no router and no network)."""
import os
import re
import shutil
import sys
from pathlib import Path

try:
    from playwright.sync_api import sync_playwright
except ImportError:
    print('SKIP: pip install playwright to run the browser demo checks')
    sys.exit(0)

ROOT = Path(__file__).resolve().parents[1]
HTML = ROOT / 'docs/mockups/luci-app-medvemodem-live.html'
assert HTML.exists(), 'run python3 tools/luci_mockup.py first'


def check(browser, width):
    page = browser.new_page(viewport={'width': width, 'height': 850})
    errors = []
    page.on('pageerror', lambda e: errors.append(str(e)))
    page.on('console', lambda m: errors.append(m.text) if m.type == 'error' else None)
    # set_content avoids file:// and external URLs, and proves no remote dependencies are required.
    page.set_content(HTML.read_text(encoding='utf-8'), wait_until='load')
    page.wait_for_selector('#view .mm-root', timeout=15000)
    assert page.locator('#demo-scenario option').count() == 9
    assert page.locator('#demo-active').inner_text() == 'Ethernet WAN'
    # Regression: the former .mm-btn.is-quiet::after on RU/EN covered the theme
    # button even at 1280px. Exercise a genuine pointer click, not el.click().
    def colors():
        return page.evaluate("""() => ({
          background: getComputedStyle(document.body).backgroundColor,
          card: getComputedStyle(document.querySelector('.mm-card')).backgroundColor,
          theme: document.documentElement.dataset.theme,
          darkmode: document.documentElement.dataset.darkmode,
          palette: document.documentElement.dataset.palette
        })""")
    original = colors()
    assert original['palette'] is None, ('Footstrap is the default palette; 2020 must not be forced', original)
    assert original['theme'] in ('light', 'dark'), original
    assert original['darkmode'] == ('true' if original['theme'] == 'dark' else 'false')
    page.locator('.fx-theme').click(timeout=3000)
    switched = colors()
    assert switched['theme'] != original['theme'], (original, switched)
    assert switched['background'] != original['background'], (original, switched)
    assert switched['card'] != original['card'], (original, switched)
    assert switched['darkmode'] != original['darkmode']
    page.locator('.fx-theme').click(timeout=3000)
    assert colors() == original, (original, colors())
    expected = {
        'wan_down': ('Foxconn T99W175', 'Интернет доступен'),
        'wan_no_internet': ('Foxconn T99W175', 'Интернет доступен'),
        '5g_failure': ('Quectel EP06-E', 'Интернет доступен'),
        'whitelist_backup': ('Ethernet WAN', 'Интернет доступен'),
        'whitelist_tunnel': ('Quectel EP06-E', 'Интернет через Podkop'),
        'podkop_failure': ('Quectel EP06-E', 'Только белые списки'),
        'all_down': ('нет активного канала', 'Интернет недоступен'),
        'normal': ('Ethernet WAN', 'Интернет доступен'),
    }
    for key, (channel, status) in expected.items():
        page.select_option('#demo-scenario', key)
        page.wait_for_timeout(120)
        assert channel in page.locator('#demo-active').inner_text(), (key, channel)
        assert page.locator('#demo-state').inner_text() == status, key
    for view in ('settings', 'whitelist', 'dashboard'):
        page.locator('[data-p="' + view + '"]').click()
        page.wait_for_selector('#view .mm-root', timeout=10000)
        assert page.locator('#view').inner_text().strip(), view
    page.locator('.demo-bottom summary').click()
    page.select_option('#demo-link-wan', 'down')
    assert 'Foxconn T99W175' in page.locator('#demo-active').inner_text()
    page.locator('#demo-reset').click()
    assert page.locator('#demo-active').inner_text() == 'Ethernet WAN'
    # The actual LuCI whitelist helper and settings read the same in-browser model.
    result = page.evaluate('''async () => {
      var before = DEMO.links.ep06;
      var started = JSON.parse((await fsx.exec('/usr/libexec/medvemodem/wl-emulate', ['start','wwan1','5','reset'])).stdout);
      var during = DEMO.links.ep06;
      var stopped = JSON.parse((await fsx.exec('/usr/libexec/medvemodem/wl-emulate', ['stop'])).stdout);
      return { before, started, during, stopped, after: DEMO.links.ep06 };
    }''')
    assert result['started']['active'] is True, result
    assert result['during'] == 'limited' and result['after'] == result['before'], result

    if errors:
        raise AssertionError(f'JS errors @{width}: {errors[:6]}')
    scroll = page.evaluate('document.documentElement.scrollWidth - window.innerWidth')
    if scroll > 3:
        print(f'WARN: @{width} horizontal scroll {scroll}px')
    page.close()
    print(f'PASS: Chromium {width}px, eight scenarios, tabs, custom state/reset')



def check_locales(browser, width, language):
    """Render the same generated document in each URL-selected language without network navigation.

    This runner has no external navigation permission, so simulate the expression's result.
    The production page still derives MOCK_LANG from ?lang=en on every real navigation.
    """
    html = HTML.read_text(encoding='utf-8')
    detector = "var MOCK_LANG = /[?&]lang=en\\b/.test(location.search) ? 'en' : 'ru';"
    assert html.count(detector) == 1, 'LuCI language selector changed; update locale smoke test'
    assert 'location.pathname + location.search +' in html, 'LuCI mock navigation must preserve ?lang=en'
    html = html.replace(detector, "var MOCK_LANG = '" + language + "';", 1)
    page = browser.new_page(viewport={'width': width, 'height': 850})
    errors = []
    page.on('pageerror', lambda e: errors.append(str(e)))
    page.set_content(html, wait_until='load')
    page.wait_for_selector('#view .mm-root', timeout=15000)
    expected = {
        'en': {'nav': 'Status', 'tab': 'Whitelists', 'title': 'MedveModem test stand',
               'normal': 'All links: WAN primary', 'state': 'Internet via Podkop',
               'note': 'The permitted Podkop server is reachable via EP06.', 'none': 'no active uplink',
               'mode': 'Whitelist only', 'site': 'Yandex', 'theme': ('Light', 'Dark')},
        'ru': {'nav': 'Статус', 'tab': 'Белые списки', 'title': 'Испытательный стенд MedveModem',
               'normal': 'Все каналы: WAN основной', 'state': 'Интернет через Podkop',
               'note': 'через EP06 работает разрешённый сервер Podkop.', 'none': 'нет активного канала',
               'mode': 'Белый список', 'site': 'Яндекс', 'theme': ('Светлая', 'Тёмная')}
    }[language]
    assert page.evaluate('document.documentElement.lang') == language
    assert page.locator('.fx-nav span').first.inner_text() == expected['nav']
    assert page.locator('[data-p="whitelist"]').inner_text() == expected['tab']
    assert page.locator('.demo-heading strong').inner_text() == expected['title']
    assert page.locator('#demo-scenario option').first.inner_text() == expected['normal']
    assert page.locator('section.demo-shell').get_attribute('aria-label') == ('Demo scenarios' if language == 'en' else 'Сценарии демонстрации')
    assert expected['theme'][0] in page.locator('.fx-theme').inner_text() or expected['theme'][1] in page.locator('.fx-theme').inner_text()
    page.locator('.demo-bottom summary').click()
    page.select_option('#demo-scenario', 'whitelist_tunnel')
    assert page.locator('#demo-state').inner_text() == expected['state']
    assert expected['note'] in page.locator('#demo-note').inner_text()
    assert expected['site'] in page.locator('#demo-probe').inner_text()
    assert expected['mode'] in page.locator('#demo-link-wan').inner_text()
    # The demo owns its fabricated SMS and SIM labels, so their sample text should match the language.
    if language == 'en':
        assert page.evaluate('WORLD.devices[1].sim_label.description') == 'LTE, backup 2'
        assert page.evaluate('WORLD.sms[0].text') == 'Test message: your data plan is active.'
    else:
        assert page.evaluate('WORLD.devices[1].sim_label.description') == 'LTE, резерв 2'
    page.select_option('#demo-scenario', 'all_down')
    assert expected['none'] in page.locator('#demo-active').inner_text()
    page.select_option('#demo-link-wan', 'ok')
    assert page.locator('#demo-scenario').input_value() == 'custom'
    assert page.locator('#demo-log li').count() >= 1
    page.locator('[data-p="whitelist"]').click()
    page.wait_for_selector('#view .mm-root', timeout=10000)
    assert page.locator('[data-p="whitelist"]').inner_text() == expected['tab']
    page.locator('.fx-theme').click(timeout=3000)
    assert expected['theme'][0] in page.locator('.fx-theme').inner_text() or expected['theme'][1] in page.locator('.fx-theme').inner_text()
    if language == 'en':
        outer = ' '.join(x.inner_text() for x in page.locator('.fx-bar,.fx-sub,.demo-shell,.fx-note').all())
        assert not re.search(r'[А-Яа-яЁё]', outer), 'untranslated Russian demo chrome: ' + outer[:350]
    assert not errors, f'JS errors in {language}@{width}: {errors[:6]}'
    page.close()
    print(f'PASS: Chromium {language}@{width}px, demo chrome/scenarios/SMS, theme, tabs')


def check_podkop(browser, width):
    """Drive the real LuCI whitelist card against the offline Podkop 0.8 helper."""
    page = browser.new_page(viewport={'width': width, 'height': 850})
    errors = []
    page.on('pageerror', lambda e: errors.append(str(e)))
    page.set_content(HTML.read_text(encoding='utf-8'), wait_until='load')
    page.wait_for_selector('#view .mm-root', timeout=15000)
    page.locator('.demo-bottom summary').click()
    assert page.locator('#demo-servers select').count() == 5
    page.select_option('#demo-scenario', 'whitelist_tunnel')
    assert page.evaluate('PODKOP_DEMO.on') is True
    assert 'WL Germany' in page.evaluate('PODKOP_DEMO.server')
    page.select_option('#demo-direct-order', 'below')
    assert page.evaluate('PODKOP_DEMO.whole_refused') == 'below'
    page.locator('[data-p="whitelist"]').click()
    page.wait_for_selector('#mm-wl-sec', timeout=15000)
    assert page.locator('#mm-wl-mgr').input_value() == 'podkop'
    assert page.locator('#mm-wl-sec').input_value() == 'main'
    assert page.locator('#mm-wl-direct').input_value() == 'direct_ru'
    assert page.locator('.mm-wl-server').count() == 5
    assert page.locator('.mm-wl-raise').is_visible(), 'real LuCI raise button should appear for a misordered direct rule'
    assert 'Demo Subscription' in page.locator('.mm-wl-list').inner_text()
    page.locator('.mm-wl-raise').click(timeout=5000)
    page.wait_for_function('PODKOP_DEMO.sections[0].id === "direct_ru"')
    assert page.evaluate('PODKOP_DEMO.whole_refused') == ''
    assert page.evaluate('PODKOP_DEMO.reloads') >= 2
    page.locator('[data-p="dashboard"]').click()
    if not page.locator('.demo-bottom').evaluate('(el) => el.open'):
        page.locator('.demo-bottom summary').click()
    page.select_option('#demo-server-0', 'down')
    assert page.evaluate('PODKOP_DEMO.server') == 'sub_b: WL Finland 03'
    page.select_option('#demo-server-2', 'down')
    assert page.evaluate('PODKOP_DEMO.server') == 'sub_b: WL Backup 05'
    page.select_option('#demo-server-4', 'down')
    assert page.evaluate('PODKOP_DEMO.on') is False
    assert page.evaluate('PODKOP_DEMO.added.length') == 0
    assert not errors, f'Podkop UI JS errors @{width}: {errors[:6]}'
    page.close()
    print(f'PASS: Chromium {width}px, subscription pool, direct guard/raise, failover and release')


def main():
    with sync_playwright() as pw:
        executable = os.environ.get('MM_CHROMIUM') or shutil.which('chromium') or shutil.which('chromium-browser')
        kwargs = {'executable_path': executable} if executable else {}
        browser = pw.chromium.launch(headless=True, args=['--no-sandbox', '--disable-dev-shm-usage'], **kwargs)
        try:
            for width in (1280, 390):
                check(browser, width)
                check_podkop(browser, width)
                for lang in ('ru', 'en'):
                    check_locales(browser, width, lang)
        finally:
            browser.close()


if __name__ == '__main__':
    main()
