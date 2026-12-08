#!/usr/bin/env python3
"""Optional Chromium smoke test of the *generated* offline demo (no router and no network)."""
import os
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


def main():
    with sync_playwright() as pw:
        executable = os.environ.get('MM_CHROMIUM') or shutil.which('chromium') or shutil.which('chromium-browser')
        kwargs = {'executable_path': executable} if executable else {}
        browser = pw.chromium.launch(headless=True, args=['--no-sandbox', '--disable-dev-shm-usage'], **kwargs)
        try:
            for width in (1280, 390):
                check(browser, width)
        finally:
            browser.close()


if __name__ == '__main__':
    main()
