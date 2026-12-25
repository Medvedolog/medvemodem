#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-only
// The standalone demo is a separate, deliberately deterministic model of the router.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const root = path.join(__dirname, '..');
const context = { console, Date, Math, window: {} };
vm.createContext(context);
for (const name of ['i18n.js', 'world.js', 'podkop.js', 'scenarios.js'])
  vm.runInContext(fs.readFileSync(path.join(root, 'tools', 'luci_mockup', name), 'utf8'), context, { filename: name });
const evalJS = expr => vm.runInContext(expr, context);
const verify = (scenario, active, status, tunnel) => {
  assert.equal(evalJS(`demoScenario(${JSON.stringify(scenario)})`), true);
  assert.equal(evalJS('DEMO.active'), active, scenario);
  assert.equal(evalJS('WORLD.uplink.internet'), status, scenario);
  assert.equal(evalJS('!!(WORLD.uplink.tunnel && WORLD.uplink.tunnel.ok)'), tunnel, scenario);
  const paths = evalJS('WORLD.uplink.paths');
  assert.equal(paths.length, 4, 'four physical channels: WAN plus three modems');
  assert.equal(paths.filter(p => p.network.default_route).length, active ? 1 : 0);
  if (active) assert.equal(paths.find(p => p.network.default_route).device, evalJS(`demoLink(${JSON.stringify(active)}).device`));
};
assert.equal(evalJS('WORLD.devices.length'), 3);
assert.equal(evalJS('WORLD.devices.find(d => d.product === "EP06-E").owner.control'), 'native');
assert.equal(evalJS('WORLD.devices.find(d => d.product === "E3372h-153").owner.control'), 'hilink');
verify('normal', 'wan', 'available', false);
assert.equal(evalJS('WORLD.uplink.failover.routes.some(r => r.steered_away)'), false, 'healthy standby must not be a failover failure');
verify('wan_down', 't99', 'available', false);
verify('wan_no_internet', 't99', 'available', false);
verify('5g_failure', 'ep06', 'available', false);
verify('whitelist_backup', 'wan', 'available', false);
assert.equal(evalJS('WORLD.uplink.paths.find(p => p.device === "wwan1").reach.limited'), true);
verify('whitelist_tunnel', 'ep06', 'limited', true);
assert.equal(evalJS('demoSite("youtube").accessible'), true);
assert.equal(evalJS('demoSite("github").accessible'), true);
verify('podkop_failure', 'ep06', 'limited', false);
assert.equal(evalJS('demoSite("youtube").accessible'), false);
assert.equal(evalJS('demoSite("proxy").accessible'), false);
assert.equal(evalJS('demoSite("yandex").accessible'), true);
verify('all_down', null, 'unavailable', false);
assert.equal(evalJS('demoSite("yandex").accessible'), false);
verify('normal', 'wan', 'available', false);
evalJS('demoSetMode("wan", "down")');
assert.equal(evalJS('DEMO.active'), 't99');
evalJS('demoSetMode("wan", "ok")');
assert.equal(evalJS('DEMO.active'), 'wan');
evalJS('DEMO.priority = ["ep06", "wan", "t99", "hilink"]; demoRecompute("changed order")');
assert.equal(evalJS('DEMO.active'), 'ep06');
evalJS('demoReset()');
assert.equal(evalJS('DEMO.active'), 'wan');
assert.equal(evalJS('DEMO.priority[0]'), 'wan');
// Regression: the stand uses the same RU/EN choice as the real LuCI views.
const ruKeys = evalJS('Object.keys(DEMO_TEXT.ru).sort().join("|")');
const enKeys = evalJS('Object.keys(DEMO_TEXT.en).sort().join("|")');
assert.equal(ruKeys, enKeys, 'every demo-only string must have an English translation');
assert.equal(evalJS('demoT("scenario.wan_down.label")'), 'Обрыв кабеля WAN');
evalJS('MOCK_LANG = "en"; demoScenario("whitelist_tunnel")');
assert.equal(evalJS('demoT("scenario.wan_down.label")'), 'WAN cable disconnected');
assert.equal(evalJS('demoSite("yandex").label'), 'Yandex');
assert.equal(evalJS('demoSite("yandex").route'), 'direct');
assert.match(evalJS('DEMO.log.find(e => e.kind === "demo").detail'), /permitted Podkop server/);
evalJS('MOCK_LANG = "ru"; demoReset()');

const html = fs.readFileSync(path.join(root, 'docs/mockups/luci-app-medvemodem-live.html'), 'utf8');
for (const name of ['data-demo-i18n="tab.whitelist"', 'data-demo-i18n="stand.title"', 'id="mm-demo"', 'id="demo-scenario"', 'id="demo-probe"', 'demoLocation', 'data-p="whitelist"',
                    'Foxconn T99W175', 'Quectel EP06-E', 'Huawei E3372h'])
  assert(html.includes(name), `generated demo missing ${name}`);
assert(!/new Function|\beval\(/.test(html), 'an app\'s file viewer forbids code made from strings');
console.log('PASS: 8 scenarios, 4 links, failover, whitelist/Podkop, reset, generated HTML');
