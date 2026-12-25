#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-only
// The generated demo in Chromium: the screens of r61-r70 have data, their buttons answer, nothing is thrown.
'use strict';
const assert = require('node:assert/strict');
const path = require('node:path');
let chromium;
try { ({ chromium } = require('playwright')); } catch (e) { console.log('SKIP: no playwright'); process.exit(0); }
const file = process.argv[2] || path.join(__dirname, '..', 'docs/mockups/luci-app-medvemodem-live.html');
const url = 'file://' + file;
(async () => {
  const b = await chromium.launch(), errors = [];
  const open = async (query = '') => {
    const p = await b.newPage({ viewport: { width: 1200, height: 900 } });
    p.setDefaultTimeout(8000);
    p.on('pageerror', e => errors.push(String(e.stack || e).slice(0, 400)));
    await p.goto(url + query);
    await p.evaluate(() => localStorage.setItem('mm:level', 'pro'));
    return p;
  };
  const history = async () => {
    const p = await open();
    await p.evaluate(() => { demoScenario('wan_down'); return go('dashboard'); });
    await p.locator('.mm-chanhist > summary').click();
    await p.waitForFunction(() => document.querySelectorAll('.mm-chtree-ch').length === 4);
    const t = await p.locator('.mm-chanhist').evaluate(n => n.textContent);
    assert.match(t, /Ethernet WAN → Foxconn T99W175 · 5G/);
    assert.doesNotMatch(t, /no_answer|failback|no-answer/);
    assert.equal(await p.getByText('Disconnect', { exact: true }).count(), 0, 'a string with a context is in Russian too');
    await p.evaluate(() => { demoScenario('all_down'); demoScenario('normal'); });
    const h = await p.evaluate(() => WORLD.history.filter(e => e.kind === 'outage'));
    assert.equal(h.length, 1); assert.equal(h[0].recovered, true);
  };
  const modem = async () => {
    const p = await open();
    await p.evaluate(() => go('modem', 'usb-serial:t99w175a'));
    const tab = t => p.locator('#view [role=tab]', { hasText: t }).first().click();
    await tab('SIM');
    await p.getByRole('button', { name: 'Проверить eSIM' }).click();
    await p.waitForFunction(() => document.querySelectorAll('.mm-esim-table tbody tr').length === 2);
    await p.locator('.mm-esim-table').getByRole('button', { name: 'Включить' }).click();
    await p.waitForFunction(() => WORLD.esim.profiles[1].profileState === 'enabled');
    await tab('Сеть и сигнал');
    await p.waitForFunction(() => /Разрешено\s*LTE \+ 5G/.test(document.querySelector('.mm-rset').innerText));
    await p.locator('.mm-rs-open').click();
    await p.locator('.mm-rs-modes input[value="4g"]').uncheck();
    await p.locator('.mm-rs-edit select').first().selectOption({ index: 0 });   // a priority needs two technologies
    await p.locator('.mm-rs-apply').click();
    await p.locator('.mm-rs-sure').click();
    await p.waitForFunction(() => WORLD.radio['usb-serial:t99w175a'].modes.allowed.join() === '5g');
    await p.waitForFunction(() => /За период принято/.test(document.querySelector('#view').innerText));
    assert.doesNotMatch(await p.locator('#view').innerText(), /Измерений пока нет/);
  };
  const settings = async () => {
    const p = await open();
    await p.evaluate(() => go('settings'));
    await p.locator('#view [role=tab]', { hasText: 'Уведомления' }).click();
    await p.waitForFunction(() => /Admin/.test(document.querySelector('#view').innerText) && /роутер 52 °C/.test(document.querySelector('#view').innerText));
    assert.ok(await p.evaluate(() => String(SOURCES.common).includes("VERSION = '" + WORLD.status.version + "'")));
  };
  const english = async () => {
    const p = await open('?lang=en');
    await p.locator('.mm-chanhist > summary').click();
    await p.waitForFunction(() => document.querySelectorAll('.mm-chtree-ch').length === 4);
    assert.doesNotMatch(await p.locator('#view').evaluate(n => n.innerText), /[а-яё]/i);
  };
  // the file looked at in a messenger or an app, not a browser: no address to write (the owner, 2026-12-24: a modem did not open)
  const viewer = async kind => {
    const p = await b.newPage({ viewport: { width: 390, height: 800 } });
    p.setDefaultTimeout(8000);
    p.on('pageerror', e => errors.push(kind + ' ' + String(e).slice(0, 300)));
    // the owner's phone, 2026-12-24: inline scripts run, a string made into code does not
    await p.route('http://demo.test/', r => r.fulfill({ contentType: 'text/html', headers: { 'content-security-policy': "script-src 'unsafe-inline'" }, body: '<iframe style="width:100%;height:95vh"></iframe>' }));
    await p.goto('http://demo.test/');
    await p.evaluate(([k, h]) => { const i = document.querySelector('iframe');
      if (k === 'blob') i.src = URL.createObjectURL(new Blob([h], { type: 'text/html' }));
      else { i.setAttribute('sandbox', 'allow-scripts'); i.srcdoc = h; } }, [kind, require('fs').readFileSync(file, 'utf8')]);
    const f = p.frameLocator('iframe');
    await f.locator('#view a.mm-open').first().click();
    await f.locator('#view h2, #view h3', { hasText: 'Foxconn T99W175' }).first().waitFor();
    await f.locator('[data-p=whitelist]').click();
    await f.locator('#view h2', { hasText: 'Белые списки' }).waitFor();
  };
  const r = await Promise.allSettled([history(), modem(), settings(), english(), viewer('blob'), viewer('srcdoc')]);
  await b.close();
  r.forEach((x, i) => { if (x.reason) console.log(['history', 'modem', 'settings', 'english', 'blob', 'srcdoc'][i], String(x.reason.message || x.reason).slice(0, 700)); });
  assert.deepEqual(errors, []);
  assert.ok(r.every(x => x.status === 'fulfilled'));
  console.log('PASS: the demo\'s history, eSIM, bands, traffic, alerts; RU and EN');
})().catch(e => { console.error(String(e.message).slice(0, 800)); process.exit(1); });
