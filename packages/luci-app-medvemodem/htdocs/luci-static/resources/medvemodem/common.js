'use strict';
'require baseclass';

/*
 * What the three MedveModem pages share (spec 25.9.8: one shared module and small views):
 * the version, the words for technologies, operators and levels, the page head, the signal
 * bars and the small formatters. One copy: a version or an operator changed in one place.
 */

/* the stylesheet carries the package version: LuCI versions its own scripts, not an app's
 * <link>, and a browser keeps an old dashboard.css after an upgrade (seen on the bench, 0.7.2) */
var VERSION = '0.16.0-alpha1-r71';	/* = the engine's version */

/* a value as a list: the module has its own (a view's list is not in its scope; r26 broke the icon on this) */
function list(v) { return Array.isArray(v) ? v : v == null || v === '' ? [] : [v]; }
/*
 * The page's words (the owner, 2026-10-23: «исходный английский»): English in _() and N_(), the Russian in
 * po/ru/medvemodem.po, LuCI's language picks it (tools/i18n.py keeps the catalog). Numbers and dates follow the same
 * language: LuCI writes it in <html lang>.
 */
var LANG = (typeof document !== 'undefined' && document.documentElement && document.documentElement.lang) || 'en';
var DEC = (1.5).toLocaleString(LANG).charAt(1) === ',' ? ',' : '.';
/* what the router writes for the operator, in the page's language: the install logs (pkg-install, qmodem-install:
 * --lang=ru|en), the forwarded SMS's heading (sms_forward.lang) */
function langCode() { return String(LANG).split(/[-_]/)[0] === 'ru' ? 'ru' : 'en'; }
function langArg() { return '--lang=' + langCode(); }
/* a number with the language's decimal mark: num(2.5) -> «2,5» in Russian; digits fixes the decimals */
function num(v, digits) {
	var s = digits == null ? String(v) : Number(v).toFixed(digits);
	return DEC === ',' ? s.replace('.', ',') : s;
}
/* Russian plural, kept for the views not yet in _(): plural(2, 'сота', 'соты', 'сот') -> 'соты' */
/* the engine's DNS check says what it found in English (the console stays English, the owner 2026-10-17); the page in
 * the page's language */
function dnsDetail(d) {
	return String(d || '')
		.replace(/^(\S+) does not answer as Cloudflare: (.*)$/, function(m0, a, w) {
			return _('%s response does not match Cloudflare: %s').format(a, w === 'refused' ? _('refusal') : w === 'empty answer' ? _('empty answer') : w); })
		.replace(/^(\S+) answers in (\d+) ms, TCP to it takes (\d+) ms: the answer comes from closer than the server$/, function(m0, a, ms, tcp) {
			return _('%s DNS responded in %s ms vs TCP %s ms: possible DNS hijacking, further check needed').format(a, ms, tcp); })
		.replace(/^(\S+) via (\S+) → (\S+), DoH says (.*)$/, function(m0, n, v, a, t) {
			return _('%s via %s → %s, and DoH says %s').format(n, v, a, t === 'no address' ? _('no address') : t); });
}
/* the engine's reach error (English, for its log) in the page's language; an unknown one as it is */
function reachError(e) {
	var m;

	e = String(e || '');
	return /^answered in under 4 ms/.test(e) ? _('modem responded locally, no cellular network (no SIM or no service)') :
		/^an answer that is not TLS/.test(e) ? _('redirected to carrier portal instead of internet (zero balance or block)') :
		/^the connection was cut right after it opened/.test(e) ? _('connection reset immediately — carrier portal or block (zero balance?)') :
		(m = /^not the internet: only whitelisted sites answer \(([^)]*)\)/.exec(e)) ? _('only the sites of the operator\'s whitelist answer (%s)').format(m[1]) :
		/^not the internet: the plain check passes, but no strict request/.test(e) ? _('no answer to the strict access checks twice in a row, though the simple test passes') :
		/^not the internet: the certificate of/.test(e) ? _('forged certificate: a carrier proxy or the modem itself answers instead of the internet') :
		/^not the internet: /.test(e) ? _('a carrier or modem page answers instead of the internet (zero balance, block or no network)') : CHANHIST_DETAIL[e.toLowerCase()] || e;
}
function plural(n, one, few, many) {
	var a = Math.abs(n) % 100, b = a % 10;
	return a > 10 && a < 20 ? many : b === 1 ? one : b >= 2 && b <= 4 ? few : many;
}
function text(node, value) {
	/* «—» stands for a missing value in a field; a status line with nothing to say stays empty and takes no room
	 * (the owner, 2026-11-09: lone dashes under the settings' buttons) */
	var status = node.getAttribute && node.getAttribute('role') === 'status';
	var next = value == null || value === '' ? (status ? '' : '—') : String(value);
	if (node.textContent !== next) node.textContent = next;
}
/* the privacy switch (spec 25.9.19): identifiers say «hidden» for a screenshot; per browser, the API keeps them
 * (the report is sanitized by the engine, not here) */
function privacy() {
	try { return localStorage.getItem('mm:private') === '1'; } catch (e) { return false; }
}
function secret(node, value) {
	node._mmSecret = value;
	node.classList.add('mm-secret');
	text(node, value && privacy() ? _('hidden', 'privacy') : value);
}
function setPrivacy(on) {
	try { localStorage.setItem('mm:private', on ? '1' : '0'); } catch (e) { /* this page only */ }
	document.documentElement.classList.toggle('mm-private', on);
	Array.prototype.forEach.call(document.querySelectorAll('.mm-secret'), function(n) { text(n, n._mmSecret && on ? _('hidden', 'privacy') : n._mmSecret); });
}
/* ---- the service check and the DNS check, shown alike for a modem and for any channel (spec 25.9.18, 25.9.20) ---- */
var NC_WORD = { ok: _('online'), blocked: _('access denied'), timeout: _('no answer'), dns: _('name not found'), refused: _('connection refused'),
	reset: _('connection reset'), tls: _('TLS error'), cert: _('certificate failed verification'),
	tunnel: _('sent to the router\'s tunnel'), other: _('answer') };
var NC_TONE = { ok: 'ok', blocked: 'err', timeout: 'err', reset: 'err', cert: 'err' };
/* the service names of netcheck.list are the brands; one is said differently in Russian */
var NC_NAME = { wikipedia: _('Wikipedia'), yandex: _('Yandex'), mts: _('MTS'), t2: _('T2 (Tele2)'), megafon: _('MegaFon'), beeline: _('Beeline') };
function ncRows(res) {
	return list(res).map(function(x) {
		var w = NC_WORD[x.verdict] || x.verdict;
		if ((x.verdict === 'other' || x.verdict === 'blocked') && x.code) w += ' (HTTP ' + x.code + ')';
		return E('tr', { 'class': 'mm-nc-' + (NC_TONE[x.verdict] || 'warn') }, [E('td', {}, (NC_NAME[x.id] || x.name) + (x.group === 'list' ? ' · ' + _('for comparison') : x.group === 'known' ? ' · ' + _('usually closed in Russia') : '')),
			E('td', {}, w), E('td', {}, x.verdict === 'timeout' ? '—' : _('%d ms').format(x.ms || 0))]);
	});
}
/* one service's result as a cell of a table over several channels: {text, tone} («Белые списки», 2026-11-12) */
function ncCell(x) {
	if (!x) return { text: '—', tone: '' };
	var w = NC_WORD[x.verdict] || x.verdict;
	if ((x.verdict === 'other' || x.verdict === 'blocked') && x.code) w += ' (HTTP ' + x.code + ')';
	return { text: w, tone: NC_TONE[x.verdict] || 'warn' };
}
function ncName(x) { return (NC_NAME[x.id] || x.name) + (x.group === 'list' ? ' · ' + _('for comparison') : x.group === 'known' ? ' · ' + _('usually closed in Russia') : ''); }
/* where: «this modem», «the wan channel», as the views pass it */
function ncSummary(res, where) {
	res = list(res);
	/* known blocks (the regulator's, a service closed to Russia) and a name the tunnel takes say nothing of whitelists
	 * (the owner, 2026-11-15) */
	res = res.filter(function(x) { return x.verdict !== 'tunnel'; });
	var open = res.filter(function(x) { return x.group === 'open'; }), lst = res.filter(function(x) { return x.group === 'list'; });
	var okOpen = open.filter(function(x) { return x.verdict === 'ok'; }).length, okList = lst.filter(function(x) { return x.verdict === 'ok'; }).length;
	var say = !res.length ? '' : okOpen === open.length && okList === lst.length ? _('All services are reachable via %s.').format(where) :
		!okOpen && okList ? _('Only baseline services respond — likely carrier whitelist mode.') :
		!okOpen && !okList ? _('No services reachable: no internet access via %s.').format(where) :
		_('Some services are unreachable via %s: %s.').format(where, open.filter(function(x) { return x.verdict !== 'ok'; })
			.map(function(x) { return x.name; }).join(', '));
	var known = res.filter(function(x) { return x.group === 'known'; });
	if (known.length && open.length && okOpen)
		say += ' ' + _('Of the services usually closed in Russia %d of %d answered: this is no sign of whitelists.')
			.format(known.filter(function(x) { return x.verdict === 'ok'; }).length, known.length);
	if (res.some(function(x) { return x.verdict === 'cert'; }))
		say += ' ' + _('TLS certificate verification failed: secure connection may be intercepted.');
	return say;
}
function dnsRows(c) {
	var VERDICT = { ok: _('own'), intercepted: _('spoofed'), local: _('the router itself'), unclear: '—' };
	return list((c || {}).resolvers).map(function(r) {
		return E('tr', { 'class': r.verdict === 'intercepted' ? 'mm-nc-err' : '' }, [E('td', { 'class': 'mm-mono' }, r.address),
			E('td', {}, String(r.identity || '')), E('td', { 'class': 'num' }, r.udp_ms >= 0 ? _('%d ms').format(r.udp_ms) : '—'),
			E('td', { 'class': 'num' }, r.tcp_ms >= 0 ? _('%d ms').format(r.tcp_ms) : '—'), E('td', {}, VERDICT[r.verdict] || r.verdict)]);
	});
}
/* the DNS servers that usually answer under an operator's whitelist: Yandex's, and four on every operator of the Belgorod
 * region (the owner, 2026-11-25); the engine's DNS check asks them through each modem (dnscheck.list «answers») */
var WL_DNS = '77.88.8.8, 77.88.8.1 (' + _('Yandex') + '), 188.0.190.35, 217.18.135.118, 81.200.149.162, 95.167.26.10';
/* which of them answered through this modem in the DNS check */
function dnsWhitelist(c) {
	var all = list((c || {}).whitelist_dns);
	if (!all.length) return '';
	var ok = all.filter(function(a) { return a.state === 'ok'; }).map(function(a) {
		return a.address + (typeof a.ms === 'number' ? ' (' + _('%d ms').format(a.ms) + ')' : ''); });
	return ok.length ? _('Under a whitelist, these DNS servers answer through this modem: %s.').format(ok.join(', ')) :
		_('None of the DNS servers that usually work under a whitelist answered through this modem.');
}
function dnsSummary(c) {
	var stub = (c.blocked || {}).state === 'stub', nx = (c.nxdomain || {}).state === 'rewritten';
	return _('Checked %s.').format(new Date((c.at || 0) * 1000).toLocaleString(LANG)) + ' ' +
		((c.intercept || {}).state === 'local' ? _('Router intercepts public DNS traffic locally (1–3 ms, typical for a local proxy or DNS redirect); carrier DNS cannot be tested this way, and this is not carrier hijacking.') + ' ' :
		(c.intercept || {}).state === 'intercepted' ? _('Public DNS responses are being intercepted: %s.').format(dnsDetail(c.intercept.detail)) + ' ' : _('Public DNS servers respond directly.') + ' ') +
		(stub ? _('Blocked sites: redirected to stub page (%s).').format(dnsDetail(c.blocked.detail)) + ' ' : (c.blocked || {}).state === 'ok' ? _('Blocked sites: IP addresses match DoH.') + ' ' : '') +
		(nx ? _('The provider\'s DNS replaces names that do not exist.') + ' ' : '') + (dnsWhitelist(c) ? dnsWhitelist(c) + ' ' : '') +
		' ' + _('"DNS" is query latency; "TCP" is connection latency to the same host. A DNS reply much faster than TCP indicates local or carrier interception.');
}
function dnsTable(body) {
	return E('div', { 'class': 'mm-tablewrap' }, E('table', { 'class': 'mm-table mm-dns-table' }, [
		E('thead', {}, E('tr', {}, [E('th', {}, _('Server')), E('th', {}, _('Who answered')), E('th', { 'class': 'num' }, 'DNS'),
			E('th', { 'class': 'num' }, 'TCP'), E('th', {}, _('Verdict'))])), body]));
}
function ncTable(body) {
	return E('div', { 'class': 'mm-tablewrap', hidden: '' }, E('table', { 'class': 'mm-table mm-nc' }, [
		E('thead', {}, E('tr', {}, [E('th', {}, _('Service')), E('th', {}, _('Result')), E('th', {}, _('Time'))])), body]));
}
/* the helpers' refusals in words */
var NC_ERROR = { busy: _('a check is already running (another tab?)'), 'no curl': _('the router has no curl: install the curl package'),
	'no ca': _('the router has no root certificates: install the ca-bundle package'), 'bad device': _('wrong device name') };
/* an rpcd refusal: the user lacks the ACL group (engineer's tools: luci-app-medvemodem-engineer) */
function failText(e) {
	var m = String(e && e.message || e);
	return /Access denied|Permission denied/i.test(m) ? _('permission denied: LuCI user lacks the luci-app-medvemodem-engineer role') : m;
}
/* ---- shared with dashboard.js (the mockup's pieces) ---- */
function duration(seconds) {
	if (typeof seconds !== 'number' || seconds < 0) return '—';
	var minutes = Math.floor(seconds / 60);
	return minutes < 60 ? _('%d min').format(minutes) : _('%d h %d min').format(Math.floor(minutes / 60), minutes % 60);
}
function bytes(n) {
	if (typeof n !== 'number' || n < 0) return '—';
	var units = [_('B'), _('KB'), _('MB'), _('GB'), _('TB')], i = 0;
	while (n >= 1024 && i < units.length - 1) { n /= 1024; i++; }
	return (i && n < 10 ? num(n, 1) : Math.round(n)) + ' ' + units[i];
}
var TECH_WORDS = { gsm: '2G', gprs: '2G', edge: '2G', umts: '3G', hsdpa: 'H', hsupa: 'H', hspa: 'H', 'hspa-plus': 'H+',
	lte: 'LTE', 'lte-cat-m': 'LTE-M', 'lte-nb-iot': 'NB-IoT', '5gnr': '5G' };
/* ModemManager's access technologies in a phone's words, without repeats: "lte, 5gnr" -> "LTE / 5G" */
function techWords(list_) {
	var out = [];
	(Array.isArray(list_) ? list_ : []).forEach(function(t) { var w = TECH_WORDS[t] || String(t).toUpperCase(); if (out.indexOf(w) < 0) out.push(w); });
	return out.join(' / ');
}
/* the expert's words (the owner, 2026-10-17): LTE with an NR carrier is NSA, NR alone is SA */
function techExact(list_) {
	var t = Array.isArray(list_) ? list_ : [];
	if (t.indexOf('5gnr') >= 0) return t.indexOf('lte') >= 0 ? 'LTE+NR NSA' : 'NR SA';
	return techWords(t);
}
var TECH = [['5gnr', '5G'], ['lte', 'LTE'], ['hspa-plus', 'H+'], ['hspa', 'H'], ['hsupa', 'H'], ['hsdpa', 'H'],
	['umts', '3G'], ['edge', '2G'], ['gprs', '2G'], ['gsm', '2G']];
/*
 * One scale for the signal (r28: a web, a back end and LEDs that disagree help nobody): four zones
 * per measure and technology — words, colour, a meter's fill (a quarter per zone, linear inside it, so the fill
 * never says more than the colour) and the bars of the icon all come from here. NR has its own RSRP cuts (an n78
 * cell at 3.5 GHz reads lower for the same service); RSRQ and SINR are shared.
 */
var CUTS = {
	lte: { rsrp: [-110, -100, -90], rsrq: [-15, -10, -7], sinr: [0, 13, 20] },
	nr: { rsrp: [-115, -105, -95], rsrq: [-15, -10, -7], sinr: [0, 13, 20] }
};
var SPAN = { rsrp: [-140, -60], rsrq: [-20, -3], sinr: [-10, 30] };	/* a meter's two ends */
function cutsOf(kind, rat) { return (CUTS[rat] || CUTS.lte)[kind]; }
function zoneOf(kind, v, rat) { var c = cutsOf(kind, rat); return v < c[0] ? 0 : v < c[1] ? 1 : v < c[2] ? 2 : 3; }
/* a meter's fill in percent: zone z spans [25z, 25z + 25] */
function fillOf(kind, v, rat) {
	var c = cutsOf(kind, rat), s = SPAN[kind], pts = [Math.min(s[0], c[0] - 1), c[0], c[1], c[2], Math.max(s[1], c[2] + 1)];
	if (v <= pts[0]) return 2;
	if (v >= pts[4]) return 100;
	for (var i = 0; i < 4; i++)
		if (v < pts[i + 1]) return Math.max(2, Math.round(25 * i + 25 * (v - pts[i]) / (pts[i + 1] - pts[i])));
	return 100;
}
/* a SINR of exactly 0 next to a decent RSRQ is a firmware's «not measured» (a field finding), not a value */
function sinrOf(carrier) {
	var v = carrier && carrier.snr;
	return typeof v !== 'number' || (v === 0 && typeof carrier.rsrq === 'number' && carrier.rsrq >= -14) ? null : v;
}
/*
 * The icon: four bars, one per RSRP zone (as a phone counts LTE bars by default), and one bar only when the noise
 * is strong (SINR below 0 dB, «заметные помехи»): a strong cell that cannot be heard is no link. Not the worse of
 * the two zones: SINR 0…13 dB («умеренные помехи») is most real links and would cap every icon at two bars.
 * The LTE anchor in NSA, the NR cell in SA.
 */
function signalIcon(mm) {
	var sig = mm.signal || {}, carrier = sig.lte || sig['5g'] || null, rat = sig.lte ? 'lte' : 'nr', tech = list(mm.access_tech), label = '';
	for (var i = 0; i < TECH.length && !label; i++)
		if (tech.indexOf(TECH[i][0]) >= 0) label = TECH[i][1];
	if (sig['5g'] && typeof sig['5g'].rsrp === 'number') label = '5G';	/* an NR carrier, NSA or SA */
	if (!carrier || typeof carrier.rsrp !== 'number') return null;
	var registered = ['home', 'roaming'].indexOf(mm.registration) >= 0 || ['registered', 'connecting', 'connected'].indexOf(mm.state) >= 0;
	var snr = sinrOf(carrier), noisy = snr !== null && zoneOf('sinr', snr, rat) === 0, z = noisy ? 0 : zoneOf('rsrp', carrier.rsrp, rat);
	return { label: registered ? label : '', bars: registered ? z + 1 : 0, zone: z, registered: registered, rsrp: carrier.rsrp, snr: snr, rat: rat,
		noisy: noisy };
}
/* the signal in percent for the basic level (the owner, 2026-11-12: «в базовом не надо писать RSRP/SINR, лучше словом и
 * проценты»): the meters' own fills, the power weighing 0.6 and the noise 0.4, kept inside the quarter of the bars and the
 * words (zone z: 25z…25z+25), so «отличный сигнал» is never 61 % and heavy noise stays in the lowest quarter */
function signalPct(icon) {
	if (!icon || !icon.registered || typeof icon.rsrp !== 'number') return null;
	var p = icon.snr === null ? fillOf('rsrp', icon.rsrp, icon.rat) : 0.6 * fillOf('rsrp', icon.rsrp, icon.rat) + 0.4 * fillOf('sinr', icon.snr, icon.rat);
	var z = icon.noisy ? 0 : icon.zone;
	return Math.max(1, Math.round(Math.min(Math.max(p, 25 * z), 25 * z + 25)));
}
/* the operators' own names: Latin in English, as the Russian ones write them in Russian */
var OPS = { '25001': [_('MTS'), '#e30611', '#fff'], '25002': [_('MegaFon'), '#00b956', '#fff'], '25099': [_('Beeline'), '#ffcc00', '#000'],
	'25020': ['T2', '#111', '#fff'], '25011': ['Yota', '#00aeef', '#fff'], '25035': [_('Motiv'), '#e4007c', '#fff'],
	'25039': [_('Rostelecom'), '#7700ff', '#fff'], '25062': [_('T-Mobile'), '#ffdd2d', '#000'], '25050': [_('SberMobile'), '#21a038', '#fff'],
	'25027': [_('Letai'), '#00a0e3', '#fff'], '25008': [_('Vainah'), '#2e7d32', '#fff'], '25701': ['A1', '#e30613', '#fff'],
	'25702': [_('MTS'), '#e30611', '#fff'], '25704': ['life:)', '#ffcd00', '#000'], '40101': ['Beeline', '#ffcc00', '#000'],
	'40102': ['Kcell', '#7b2a90', '#fff'], '40177': ['Tele2', '#111', '#fff'], '40107': ['Altel', '#e2001a', '#fff'],
	'43404': ['Beeline', '#ffcc00', '#000'], '43405': ['Ucell', '#7d2483', '#fff'], '43407': ['Mobiuz', '#e30613', '#fff'] };
/* the operators' Latin names as modems give them in +COPS, for a reading without the network's code */
var OPS_LATIN = { '25001': 'MTS', '25002': 'MegaFon', '25099': 'Beeline', '25020': 'Tele2', '25011': 'Yota', '25035': 'Motiv',
	'25039': 'Rostelecom', '25062': 'T-Mobile', '25050': 'SberMobile', '25027': 'Letai' };
/* simCode: the SIM's own operator (the engine's sim_operator.code). An MVNO's SIM is on another network (the owner,
 * 2026-11-05: Yota's SIM in MegaFon's network, the HiLink said «МегаФон»): the badge names the SIM's operator and a
 * small «in the MegaFon network» beside it */
function opBadge(code, name, simCode) {
	/* another network only when the network's code is known and differs: a reading with a name and no code (a T77W968 under
	 * MedveModem, the owner 2026-11-30: «МегаФон в сети MegaFon MegaFon») is the SIM's own operator */
	var known = /^\d{5,6}$/.test(String(code || '')), sim = simCode ? OPS[String(simCode)] : null;
	var flat = function(x) { return String(x || '').toLowerCase().replace(/[^a-zа-яё0-9]/g, ''); };
	var same = !known && sim && name && [String(sim[0]), OPS_LATIN[String(simCode)] || ''].some(function(n) { return n && flat(name).indexOf(flat(n)) === 0; });
	if (same) code = simCode;	/* no code, the SIM operator's own name: its own network */
	var o = OPS[String(code || '')], so = simCode && String(simCode) !== String(code || '') ? sim : null;
	if (so) {
		var net = o ? o[0] : name || String(code || '');
		return E('span', { 'class': 'mm-op-pair', title: _('SIM: %s · network: %s').format(so[0] + ' (' + simCode + ')',
			net + (code ? ' (' + code + ')' : '')) }, [
			E('span', { 'class': 'mm-op', style: '--op-bg:' + so[1] + ';--op-fg:' + so[2] }, so[0]),
			net ? E('span', { 'class': 'mm-op-net' }, _('in the %s network').format(net)) : '' ]);
	}
	if (!o) return null;
	return E('span', { 'class': 'mm-op', style: '--op-bg:' + o[1] + ';--op-fg:' + o[2], title: (name || o[0]) + ' · ' + code }, o[0]);
}
/* two levels (the owner, 2026-10-23: the middle one was one step too many); a stored «pro» opens as «Detailed» */
var LEVELS = { normal: _('Basic'), expert: _('Detailed') };
var LEVEL_HINT = { normal: _('Essentials only: connection status and hints.'),
	expert: _('Full view: signal metrics, recovery progress, connection details, AT console, services, and identifiers.') };
function level() {
	try { var v = localStorage.getItem('mm:level'); return v === 'pro' ? 'expert' : LEVELS[v] ? v : 'normal'; } catch (e) { return 'normal'; }
}
/* the dense view (a tester, 2026-12-26: «меньше скроллить»; the owner: a switch, not for everyone): this browser's choice, on a
 * wide window only; dashboard.css, html.mm-dense */
function dense() {
	try { return localStorage.getItem('mm:dense') === '1'; } catch (e) { return false; }
}
function setDense(on) {
	try { localStorage.setItem('mm:dense', on ? '1' : '0'); } catch (e) { /* the page works without storage */ }
	document.documentElement.classList.toggle('mm-dense', on);
}
function setLevel(v) {
	try { localStorage.setItem('mm:level', v); } catch (e) { /* the page works without storage */ }
}
var CHEV = '<svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M4 6l4 4 4-4"/></svg>';
function chev() { var s = E('span', { 'class': 'mm-blk-c' }); s.innerHTML = CHEV; return s; }
/* «Modems · Basic ▾»: the head of every MedveModem page */
function pageHead(title, sub, onLevel, here) {
	var lv = level(), menu = E('details', { 'class': 'mm-menu', id: 'mm-level' }), pop = E('div', { 'class': 'mm-pop' });
	var summary = E('summary', { 'class': 'mm-btn', title: _('Interface detail') }, [LEVELS[lv] + ' ']);
	summary.appendChild(chev());
	/* the button sits right on a wide page and left on a phone: the open menu is shifted to stay on screen */
	menu.addEventListener('toggle', function() {
		pop.style.left = '';
		if (!menu.open) return;
		var r = pop.getBoundingClientRect(), room = document.documentElement.clientWidth - 8, shift = 0;
		if (r.right > room) shift = room - r.right;
		if (r.left + shift < 8) shift = 8 - r.left;
		if (shift) pop.style.left = shift + 'px';
	});
	Object.keys(LEVELS).forEach(function(k) {
		pop.appendChild(E('button', { type: 'button', 'class': 'mm-btn is-quiet mm-lv' + (k === lv ? ' is-on' : ''), 'aria-pressed': String(k === lv),
			click: function() { setLevel(k); menu.removeAttribute('open'); summary.firstChild.textContent = LEVELS[k] + ' ';
				Array.prototype.forEach.call(pop.querySelectorAll('.mm-lv'), function(b, i) { var on = Object.keys(LEVELS)[i] === k;
					b.classList.toggle('is-on', on); b.setAttribute('aria-pressed', String(on)); });
				if (onLevel) onLevel(k); } },
			[E('b', {}, LEVELS[k]), E('span', { 'class': 'mm-faint' }, LEVEL_HINT[k])]));
	});
	var tight = dense(), tightBtn = E('button', { type: 'button', 'class': 'mm-btn is-quiet mm-dense-btn', role: 'switch', 'aria-checked': String(tight),
		click: function() { tight = !tight; setDense(tight); tightBtn.setAttribute('aria-checked', String(tight)); } },
		[E('b', {}, _('Compact view')), E('span', { 'class': 'mm-faint' }, _('Less space between the lines and blocks, less scrolling.'))]);
	document.documentElement.classList.toggle('mm-dense', tight);
	pop.appendChild(tightBtn);
	menu.appendChild(summary); menu.appendChild(pop);
	/* «Modems» and «Settings» are LuCI's own menu tabs: no second switch here (bench 2026-10-15) */
	var on = privacy(), priv = E('button', { type: 'button', 'class': 'mm-btn is-quiet mm-privacy', 'aria-pressed': String(on),
		title: _('Replaces IMEI, ICCID, IMSI, phone numbers, IPs, and cell IDs with "hidden" (useful for screenshots)'),
		click: function() { on = !on; priv.setAttribute('aria-pressed', String(on)); text(priv, on ? _('Identifiers hidden') : _('Hide identifiers'));
			setPrivacy(on); if (onLevel) onLevel(level()); } }, on ? _('Identifiers hidden') : _('Hide identifiers'));
	document.documentElement.classList.toggle('mm-private', on);
	var vbar = versionBar(), head = E('div', { 'class': 'mm-head' }, [E('div', {}, [E('h2', {}, title), sub]), E('div', { 'class': 'mm-row' }, [priv, menu]), vbar]);
	head.mmEngine = vbar.mmEngine;
	head.syncLevel = function(k) {
		summary.firstChild.textContent = LEVELS[k] + ' ';
		Array.prototype.forEach.call(pop.querySelectorAll('.mm-lv'), function(b, i) { var on = Object.keys(LEVELS)[i] === k;
			b.classList.toggle('is-on', on); b.setAttribute('aria-pressed', String(on)); });
	};
	return head;
}
/* a version as numbers to order: 0.16.0-alpha1-r68 (the page) or 0.16.0_alpha1-r68 (the engine's package); a stable release
 * after its alphas; anything else (a build from the sources, no answer) has no order */
function verParse(v) {
	var m = /^(\d+)\.(\d+)\.(\d+)(?:[-_](alpha|beta|rc)(\d+))?(?:-r(\d+))?$/.exec(String(v || '').trim());
	return m ? [+m[1], +m[2], +m[3], { alpha: 1, beta: 2, rc: 3 }[m[4]] || 9, +(m[5] || 0), +(m[6] || 0)] : null;
}
function verCmp(a, b) {
	var x = verParse(a), y = verParse(b);
	if (!x || !y) return null;
	for (var i = 0; i < x.length; i++) if (x[i] !== y[i]) return x[i] < y[i] ? -1 : 1;
	return 0;
}
/* the page again with the files the router has now (the owner, 2026-12-21, after podkop-exp 0.8.28): every file of ours
 * this page loaded is asked past the cache and read to its end (a reload would cut it short and the cache keep the old
 * one), then an ordinary reload. Ctrl+F5 does not do it in Chrome for the files LuCI asks after the page's load. */
function reloadPastCache() {
	var files = (window.performance && performance.getEntriesByType ? performance.getEntriesByType('resource') : [])
		.map(function(e) { return e.name; })
		.filter(function(n, i, a) { return /\/medvemodem\//.test(n) && /\.(js|css)(\?|$)/.test(n) && a.indexOf(n) === i; });
	return Promise.all(files.map(function(f) {
		return fetch(f, { cache: 'reload' }).then(function(r) { return r.arrayBuffer(); }).catch(function() {});
	})).then(function() { location.reload(); });
}
/* the page and the engine of different versions, said under the page's head: the page older (the browser kept the old
 * files) or newer (the service not restarted after an update, or a rollback); hidden in this tab for this pair. The page
 * gives the engine's version from the status it reads anyway (head.mmEngine). page: the version of the page's own files
 * (the bot's pages, which a reload of another page leaves old), cls: its buttons' class */
function versionBar(page, cls) {
	page = page || VERSION;
	cls = cls || 'mm-btn';
	var bar = E('div', { 'class': 'mm-verbar', role: 'status', hidden: '' }), told = null;
	bar.mmEngine = function(eng) {
		var c = verCmp(page, eng), key = page + '/' + eng;
		if (key === told) return;
		told = key;
		bar.hidden = true;
		if (!c) return;
		try { if (sessionStorage.getItem('mm:verbar') === key) return; } catch (e) {}
		var reload = E('button', { type: 'button', 'class': cls, click: function() { reload.disabled = true; reloadPastCache(); } },
			_('Reload past the cache'));
		var hide = E('button', { type: 'button', 'class': cls + ' is-quiet', click: function() {
			try { sessionStorage.setItem('mm:verbar', key); } catch (e) {}
			bar.hidden = true; } }, _('Hide'));
		bar.replaceChildren(E('span', {}, c < 0 ?
			_('This page (version %s) is older than the MedveModem service (version %s): reload it past the browser cache.').format(page, eng) :
			_('This page (version %s) is newer than the MedveModem service (version %s): restart the service (Settings → Service), or after a rollback reload the page past the cache.').format(page, eng)),
			E('span', { 'class': 'mm-row' }, [reload, hide]));
		bar.classList.toggle('is-newer', c > 0);
		bar.hidden = false;
	};
	return bar;
}
/* four bars with the phone's network label (spec 25.9.10): one bar per zone of the scale above */
function barsNode() {
	var svg = '<svg viewBox="0 0 19 15" aria-hidden="true">' + [0, 1, 2, 3].map(function(i) {
		var h = (i + 1) * 3.75;
		return '<rect class="mm-bar mm-bar-' + (i + 1) + '" x="' + i * 5 + '" y="' + (15 - h) + '" width="3.5" height="' + h + '" rx="1"/>';
	}).join('') + '</svg>';
	var node = E('span', { 'class': 'mm-bars mm-icon', role: 'img', hidden: true }, [E('b', { 'class': 'mm-icon-label' })]);
	node.insertAdjacentHTML('beforeend', svg);
	node.appendChild(E('i', { 'aria-hidden': 'true', hidden: true }, '×'));
	return node;
}
/* hysteresis (the owner, 2026-10-19): a one-bar step shows only when the next reading agrees; a jump of two or more, or
 * losing the network, at once — a signal on the edge of a zone no longer flickers between two pictures */
function setBars(node, icon) {
	node.hidden = !icon;
	if (!icon) return;
	if (icon.registered && typeof node.mmBars === 'number' && Math.abs(icon.bars - node.mmBars) === 1 && node.mmNext !== icon.bars) {
		node.mmNext = icon.bars;
		icon = Object.assign({}, icon, { bars: node.mmBars });
	} else {
		node.mmNext = null;
	}
	node.mmBars = icon.registered ? icon.bars : null;
	text(node.firstChild, icon.label);
	if (!icon.label) node.firstChild.textContent = '';
	node.classList.toggle('mm-unreg', !icon.registered);
	node.classList.toggle('is-low', icon.bars <= 1);
	Array.prototype.forEach.call(node.querySelectorAll('rect'), function(r, i) { r.classList.toggle('on', i < icon.bars); });
	node.lastChild.hidden = icon.registered;
	node.setAttribute('aria-label', icon.registered ? _('Signal: %d of 4').format(icon.bars) : _('Not registered in a network'));
	node.setAttribute('title', _('RSRP %s dBm').format(icon.rsrp) + (icon.snr !== null ? ', ' + _('SINR %s dB').format(icon.snr) : ''));
}
/* «backup»: a working backup channel, told apart from the main one's green (the owner, 2026-10-19) */
var TONE_PILL = { ok: 'is-ok', backup: 'is-backup', warn: 'is-warn', neutral: 'is-idle', err: 'is-err', run: 'is-run', off: 'is-off', paused: 'is-paused' };
/* a section the operator opened or closed stays so; one never touched follows the page's default (UX audit 2026-10-17:
 * not everything open at first) */
function secSaved(key) { try { var v = localStorage.getItem('mm:sec:' + key); return v === 'open' || v === 'closed' ? v : null; } catch (e) { return null; } }
/* tabs wider than the screen (mobile audit r117): «›» at the right edge while more of them is to the right, and the
 * chosen tab scrolled into view; wrap is .mm-tabs-wrap, strip its .mm-tabs */
function tabsHint(wrap, strip) {
	var update = function() { wrap.classList.toggle('is-more', strip.scrollLeft + strip.clientWidth < strip.scrollWidth - 2); };
	strip.addEventListener('scroll', update, { passive: true });
	window.addEventListener('resize', update);
	return function(tab) {
		if (tab && tab.scrollIntoView && strip.scrollWidth > strip.clientWidth) tab.scrollIntoView({ block: 'nearest', inline: 'nearest' });
		update();
		window.setTimeout(update, 0);
	};
}
function secOpen(key, dflt) { var v = secSaved(key); return v ? v === 'open' : dflt !== false; }
function secRemember(key, open) { try { localStorage.setItem('mm:sec:' + key, open ? 'open' : 'closed'); } catch (e) { /* storage is optional */ } }
/* a collapsible card: the whole header opens it, the chevron is its button; node.mmOpen(open) opens or closes it without
 * remembering (the page's own choice: a problem it points at), node.mmSaved says whether the operator chose */
/* the last reply of this browser tab, for an instant first picture while the fresh one comes (the owner, 2026-10-19);
 * sessionStorage: gone with the tab, never shared; a page renders the same without it */
function cacheGet(key) { try { var v = sessionStorage.getItem(key); return v ? JSON.parse(v) : null; } catch (e) { return null; } }
function cacheSet(key, value) { try { sessionStorage.setItem(key, JSON.stringify(value)); } catch (e) { /* storage is optional */ } }
function section(key, title, body, gist, dflt) {
	var open = secOpen(key, dflt), b = E('div', { 'class': 'mm-section mm-sec-b' }, body), g = E('span', { 'class': 'mm-faint mm-sec-gist' }, gist || '');
	var c = E('button', { type: 'button', 'class': 'mm-chev' }), node;
	var show = function(o) { open = o; b.hidden = !open; g.hidden = open; c.setAttribute('aria-expanded', String(open));
		c.setAttribute('aria-label', (open ? _('Collapse: %s') : _('Expand: %s')).format(title));
		/* a card that reads something only when it is looked at (the whitelist mode asks the tunnel managers) */
		if (open && node && node.mmOnOpen) node.mmOnOpen(); };
	var toggle = function() { show(!open); secRemember(key, open); };
	c.addEventListener('click', function(ev) { ev.stopPropagation(); toggle(); });
	c.innerHTML = CHEV;
	show(open);
	var h = E('div', { 'class': 'mm-sec-h mm-sec-click' }, [E('h3', {}, title), E('span', { 'class': 'mm-row' }, [g, c])]);
	h.addEventListener('click', function(ev) { if (!ev.target.closest('button, a, input, select, textarea, label')) toggle(); });
	node = E('section', { 'class': 'mm-card mm-pad mm-section mm-block' }, [h, b]);
	node.mmKey = key; node.mmTitle = title;	/* the card's place on its tab is kept by this key (view/medvemodem/modem.js orderPanel) */
	node.mmOpen = function(o) { if (o !== open) show(o); };
	node.mmIsOpen = function() { return open; };
	/* the collapsed header's short state and counters (the owner, 2026-10-19) */
	node.mmGist = function(t) { if (g.textContent !== (t || '')) g.textContent = t || ''; };
	node.mmSaved = function() { return secSaved(key) !== null; };
	return node;
}

/* the diagnosis chain (served "diagnosis", mm_chain): its links and reasons as people say them; the modem page and the dashboard */
var CHAIN_LINKS = { device: _('Device'), network: _('SIM and network'), session: _('Session'), internet: _('Internet'), dns: 'DNS' };
var CHAIN_WHY = { 'dns-intercepted': _('carrier intercepts queries to third-party DNS servers'),
	'dns-rewritten': _('carrier DNS spoofs NXDOMAIN responses with an IP address'),
	'dns-stub': _('DNS returns a stub IP for blocked sites'), absent: _('the modem is not seen on USB'),
	composition: _('the modem was not fully recognised (no driver or some of its ports)'),
	'service-mode': _('the modem is in service mode'), 'modeswitch-rule': _('a usb-modeswitch rule resets the modem\'s configuration'),
	'sim-missing': _('no SIM card'), 'sim-locked': _('SIM requires PIN'), 'registration-denied': _('the operator refused the registration'),
	searching: _('the modem searches for a network'), 'not-registered': _('the modem is not registered in a network'), 'no-session': _('no session with the operator'),
	'qmi-frame-format-mismatch': _('QMI frame format mismatch between driver and modem (raw-IP / 802.3)'),
	'session-failed': _('the session with the operator does not come up'), whitelist: _('only the sites on the operator\'s whitelist work'),
	'no-answer': _('probe hosts unreachable via this modem'),
	'modem-offline': _('the modem itself is not connected to the internet: open its web page and check mobile data'),
	restricted: _('the operator restricted access and sends to its own page: check the balance or the operator\'s restrictions'), 'dns-failed': _('the router\'s DNS does not answer') };
/* one line for the dashboard's card: «all links fine» or the first broken link and why */
function chainLine(dg) {
	if (!dg || !dg.links) return '';
	var w = dg.warning;
	return dg.ok ? (w ? _('works, a remark on the link “%s”: %s').format(CHAIN_LINKS[w.link] || w.link, CHAIN_WHY[w.reason] || w.reason) :
		dg.standby ? _('all checks passed (standby)') : _('all checks passed')) :
		_('issue at "%s": %s').format(CHAIN_LINKS[dg.link] || dg.link, CHAIN_WHY[dg.reason] || dg.reason);
}
/*
 * Every action button says it is working (the owner, 2026-10-16: «кнопка обновить … вообще не
 * понятно отрабатывает или нет»): a click handler that returns a promise marks its button busy —
 * a spinner, aria-busy, a second click ignored — until the promise settles. The page's own message
 * line says the outcome. The handler's own disabling is left alone.
 */
function busy(fn) {
	return function(ev) {
		var b = ev && ev.currentTarget, r;
		if (b && b.classList && b.classList.contains('is-busy')) return;
		r = fn.apply(this, arguments);
		if (b && b.classList && r && typeof r.then === 'function') {
			b.classList.add('is-busy');
			b.setAttribute('aria-busy', 'true');
			var done = function() { b.classList.remove('is-busy'); b.removeAttribute('aria-busy'); };
			r.then(done, done);
		}
		return r;
	};
}

/* the engine's journal in words: one wording for the modem page and the dashboard's «Event» (2026-10-17) */
function words(value) { return typeof value === 'string' && value !== '--' ? value : ''; }
var REASONS = { session_stuck: _('the connection does not come up'), mm_bearer_stuck: _('ModemManager holds a broken connection'),
	proto_missing: _('the connection protocol\'s package is not installed (resets will not help)'), iface_twin: _('another interface of this modem holds its connection (resets will not help)'), registration_stuck: _('the modem does not register in the network'),
	modem_firmware_hang: _('the modem does not answer'), owner_conflict: _('a conflict of managing services'),
	configuration: _('setup needed'), sim: _('SIM card error'), mm_not_holding: _('ModemManager does not manage the modem'), control_hung: _('the modem\'s control channel is hung'), user_requested: _('started by hand'),
	no_internet: _('connected, but no internet'), no_data_2g: _('the modem fell back to 2G, no data is possible'),
	registration_denied: _('the network refused the registration'), usb_power: _('the modem lacks USB power'),
	ussd_cs_fallback: _('the modem lost the network after a USSD on LTE') };
/* spec 25.9.11: stages named by how hard they hit; the L-number only for logs and the CLI */
/* each step said by what it does and how long the internet is away (user review 2026-10-06: «мягкий»
 * meant nothing); [title, what happens, the pause, asks first]; the L-number stays in logs and the CLI */
var STAGES = {
	observe: [_('Refresh modem info'), _('The modem\'s state is read again.'), _('without breaking the link'), false],
	session: [_('Reconnect internet'), _('Re-establishes the cellular data session.'), _('a break of a few seconds'), false],
	control: [_('Free stuck ports'), _('Clears stale port locks and hands the modem back to its management service.'), _('a break of up to a few seconds'), false],
	radio: [_('Restart the network search'), _('Detaches from the cellular network and re-scans (like airplane mode).'), _('10–30 s outage'), true],
	'soft-reset': [_('Restart modem'), _('The modem is restarted by a command.'), _('a break of 1–2 min'), true],
	rebind: [_('Reload modem driver'), _('The router unbinds the modem\'s driver and binds it again.'), _('a break of up to 1 min'), true],
	'usb-reset': [_('Reconnect the modem over USB'), _('Software-replugs the modem on the USB bus (equivalent to unplugging and re-plugging).'), _('a break of 1–3 min'), true],
	power: [_('Power-cycle USB port'), _('Power-cycles the modem\'s USB port (full power cut on supported hubs).'), _('a break of 1–3 min'), true]
};
/* the device's history (medvemodemd.c, history.c) as a journal line; ⚠ marks what changed the modem or the settings */
var EVENTS = {
	added: [_('Modem found'), ''], reattached: [_('The modem reconnected to USB'), ''], changed: [_('The modem\'s USB composition changed'), ''],
	removed: [_('Modem disconnected from USB'), 'warn'], 'usb-add': [_('Modem connected to USB'), ''], 'usb-remove': [_('Modem disconnected from USB'), 'warn'],
	'driver-bind': [_('The modem\'s driver bound'), ''], 'driver-unbind': [_('The modem\'s driver unbound'), ''], 'mm-add': [_('ModemManager took over the modem'), ''], 'mm-remove': [_('ModemManager released the modem'), 'warn'],
	'mm-state': [_('The modem\'s state changed'), ''], 'mm-kick': [_('The ports handed to ModemManager again'), ''], 'registration-denied': ['⚠ ' + _('The network refused the registration'), ''],
	'port-held': [_('Modem port busy (used by another process)'), 'warn'], 'port-released': [_('Another program released a modem port'), ''],
	'mm-ports-withdrawn': [_('Serial ports withdrawn from ModemManager'), ''],
	'reset-check': [_('Checked after the restart'), ''],
	'gave-up': [_('The automatic recovery did not help'), 'warn'],
	'return-check': [_('Modem return check'), ''],
	'mm-restart': ['⚠ ' + _('ModemManager restart'), 'act'], 'mm-restart-end': [_('ModemManager restart finished'), ''],
	'sim-unlock': ['⚠ ' + _('SIM card unlock'), 'act'],
	'sms-received': [_('SMS received'), 'ok'], 'sms-sent': [_('SMS sending'), ''], 'sms-cnmi-fixed': [_('Incoming SMS were not stored (CNMI 0,0): fixed'), 'warn'],
	'subnet-clash': [_('The modem\'s network clashes with the router\'s or another modem\'s'), 'warn'], 'subnet-moved': [_('The modem moved to a free subnet'), 'ok'],
		'esim-switch': [_('eSIM profile switched; re-registering on the network'), 'ok'],
	'subnet-move-failed': [_('The modem\'s web did not take the new subnet'), 'warn'], 'sms-stuck-dropped': [_('Deleted stuck multipart SMS fragment'), 'warn'], 'at-port-stuck': [_('The AT port hung in the system'), 'warn'], 'at-port-rebind': [_('The hung AT port re-attached to its driver'), 'act'], 'usb-rescue': [_('Last resort by hand: the USB controller or the power line'), 'warn'],
	'session-up': [_('Connection up'), 'ok'], 'session-down': [_('Connection down'), 'warn'], 'session-failed': [_('Connection setup error'), 'warn'],
	'recovery-start': ['⚠ ' + _('Recovery step started'), 'act'], 'recovery-end': [_('Recovery step finished'), ''],
	'hostfix-start': ['⚠ ' + _('Service ports being bound'), 'act'], 'hostfix-end': [_('Service ports bound'), ''],
	'radio-change': ['⚠ ' + _('Network mode and bands changed'), 'act'], 'radio-kept': [_('The network mode change kept'), 'ok'],
	'recovery-no-internet': ['⚠ ' + _('Recovery brought the session up, but there is no internet'), 'warn'],
	'radio-rollback': ['⚠ ' + _('The previous network mode and bands restored'), 'warn'],
	/* r34.1: a native MBIM interface on OpenWrt 25.12 left without the network's DNS (mgr_mbimdns.c) */
	'mbim-dns': [_('The network\'s DNS servers added'), 'act'],
	/* r34.1: the eSIM read with ModemManager letting go of the modem (mgr_esim.c) */
	'esim-takeover': [_('eSIM: ModemManager and the modem'), 'act'],
	/* R14: a modem held in its fastboot loader restarted by the service (mgr_fastboot.c) */
	'fastboot-exit': ['⚠ ' + _('The modem was in its fastboot loader'), 'warn'],
	/* a TTL rule of the operator's on the modem's device, beside MedveModem's own setting (mgr_neighbours.c) */
	'ttl-foreign': ['⚠ ' + _('A TTL rule not from MedveModem'), 'warn'],
	/* the operator sends TTL 1 down: the router online, the LAN not (mgr_ttlin.c) */
	'ttl-in-low': ['⚠ ' + _('The operator sets TTL 1 on incoming packets'), 'warn'],
	/* netifd has not loaded the modem's protocol: the router needs a restart (medvemodemd.c iface_proto_unknown) */
	'proto-unknown': ['⚠ ' + _('Restart the router: its network has not loaded the modem\'s protocol'), 'warn'],
	'radio-guard': ['⚠ ' + _('Cell lock guard'), 'warn'],
	'band-guard': ['⚠ ' + _('Band lock guard'), 'warn'],
	reregister: ['⚠ ' + _('Re-register in the network'), 'act'], 'band-change': [_('Band changed'), ''], 'cell-change': [_('Serving cell changed'), ''], 'ca-change': [_('Carrier aggregation changed'), ''],
	'backend-return': ['⚠ ' + _('The modem returned to ModemManager'), 'act'],
	/* OpenWrt's uqmi/umbim hung on the control port, stopped before the interface is set up again (medvemodemd.c stale_helpers_stop) */
	'helper-stopped': ['⚠ ' + _('Hung process stopped'), 'act'],
	'quota-warn': [_('Traffic limit almost used up'), 'warn'], 'quota-exceeded': [_('Traffic limit used up'), 'warn'],
	ifup: [_('Interface brought up again'), ''], 'settings-follow': [_('The name and settings followed the modem'), ''], moved: [_('The modem was found in another USB port; its old entry was removed'), ''], 'usb-config': ['⚠ ' + _('USB configuration switched'), 'act'], 'usb-config-back': [_('USB mode put back after the reset'), ''],
	'fcc-unlock-on': ['⚠ ' + _('FCC unlock switched on'), 'act'], 'fcc-unlock-off': [_('FCC unlock switched off'), 'act'],
	'fcc-native': [_('FCC unlock without ModemManager'), 'act'],
	frozen: ['⚠ ' + _('Modem management paused by user'), 'act'], unfrozen: [_('Modem management resumed'), 'act'],
	'qmodem-release': [_('Modem taken over from QModem per user setting'), 'act'], 'iface-repair': ['⚠ ' + _('Interface settings repaired'), 'act'],
	/* the interface of the modem that sat in this port before, taken down: it would take this one (medvemodemd.c port_twin_park) */
	'iface-parked': [_('Stopped the interface of the previous modem in this port'), 'act'],
	config: ['⚠ ' + _('Network settings changed'), 'act'],
	internet: [_('Internet via modem'), ''], failover: [_('Traffic switching'), 'warn']
};
/* why a modem was found or came back (the owner, 2026-10-28: «писать причину пере-детекта модема») */
var FOUND_WHY = { start: _('at the engine\'s start'), uevent: _('USB event'), 'rescan request': _('rescan'), returned: _('disconnected and reconnected') };
var INTERNET = { ok: [_('full internet access'), 'ok'], limited: [_('only the operator\'s whitelist answers'), 'warn'], down: [_('no answer'), 'warn'] };
var FAILOVER_WHY = { down: _('no internet, traffic failed over'), limited: _('whitelist only, traffic on another uplink'),
	quota: _('data cap reached, deprioritized'), manual: _('manual uplink (kept deprioritized)'), demoted: _('back online; kept as fallback'),
	back: _('back online, priority restored'), pinned: _('pinned: it alone carries the traffic'), pin: _('waits behind the pinned modem') };
/* why a channel lost the traffic (the engine's failover_reason, r14): the chain's words and failover's own */
var CAUSE_MORE = { recovery: _('the modem was being recovered'), paused: _('switched off by the administrator'),
	'no-link': _('no cable link') };
function causeWords(r) {
	if (!r || !r.code) return '';
	var w = CAUSE_MORE[r.code] || CHAIN_WHY[r.code] || r.code;
	if (r.code === 'session-failed' && r.detail) w += ' (' + r.detail + ')';
	return w;
}
var FOLLOW_WHAT = { modem: _('name'), device: _('connection settings'), esim: _('eSIM settings'), interface: _('interface') };
var RESET_CHECK = { connected: _('the connection is back'), 'radio-on': _('the modem came back with the radio off; it was turned on'),
	'usb-reset': _('no connection for 3 min: the modem is reconnected over USB'), stalled: _('no connection for 3 min; pull the modem out or unplug the router for 15–20 s'),
	'not-back': _('the modem did not come back; pull it out or unplug the router for 15–20 s') };
var GAVE_UP = { replug: _('the modem needs to be replugged'), operator: _('check the balance and the SIM card'),
	gone: _('the modem did not come back after a reset'), back: _('the modem works again') };
/* how far a modem came back after a step or a return to USB (the engine's mgr_recstage.c) */
var BACK_STAGE = { port: _('USB'), sim: _('SIM', 'stage'), network: _('network', 'stage'), ip: _('address', 'stage'), internet: _('internet', 'stage') };
var BACK_STOP = { port: _('the modem did not appear on USB'), sim: _('the SIM card does not answer'), 'sim:absent': _('the modem sees no SIM card'),
	'sim:locked': _('the SIM card asks for its PIN'), network: _('the modem did not register in the network'), ip: _('no address from the operator'),
	internet: _('there is an address but no internet') };
function backStop(at, note) { return BACK_STOP[at + ':' + note] || BACK_STOP[at] || at || ''; }
function backTimes(stages) {
	return ['port', 'sim', 'network', 'ip', 'internet'].filter(function(k) { return typeof (stages || {})[k] === 'number'; })
		.map(function(k) { return BACK_STAGE[k] + ' ' + _('%d s').format(stages[k]); }).join(' → ');
}
/* recovery.check of a device in words, '' for none */
function backWords(c) {
	if (!c || !c.state) return '';
	var t = backTimes(c.stages);
	var stop = c.state === 'stopped' ? backStop(c.at, c.note) : '';
	return (stop ? stop.charAt(0).toUpperCase() + stop.slice(1) : c.state === 'running' ? _('In progress') :
		c.state === 'unused' ? _('The modem is back, its connection is off') : _('The internet is back')) + (t ? ': ' + t : '');
}
var WHO = { luci: _('from the web interface'), cli: _('from the command line'), automatic: _('automatically'), operator: _('by the administrator') };
function eventWords(e) {
	var d = words(e.detail), k = EVENTS[e.kind] || [e.kind, ''], m;
	if ((e.kind === 'recovery-start' || e.kind === 'recovery-end') && (m = /^(\S+)\s+(\S+)(?:\s+(\S+))?/.exec(d))) {
		var stage = (STAGES[m[1]] || [m[1]])[0];
		d = e.kind === 'recovery-start' ? _('“%s”, %s').format(stage, WHO[m[3]] || _('by hand')) + (m[2] !== 'user_requested' ? ' (' + (REASONS[m[2]] || m[2]) + ')' : '')
			: _('“%s” — %s').format(stage, RESULTS[m[2]] || m[2]);
	} else if (e.kind === 'mm-kick') d = d.replace(/^ports reported again \((\d+) of (\d+)\)/, function(m0, a, b) { return _('attempt %s of %s').format(a, b); })
		.replace(/^ModemManager restarted$/, _('ModemManager restarted: it had not taken the modem'));
	else if (e.kind === 'config') d = d.replace(/^firewall reloaded: its rules missed (\S+)$/, function(m0, dev) { return _('the firewall reloaded: its rules had no device %s').format(dev); })
		.replace(/^(\S+ \S+) (\S+)$/, function(m0, a, b) { return _('%s (interface %s)').format(a, b); }).replace(/^bringup/, _('bring-up')).replace(/^apply/, _('applying'))
		.replace(/^release/, _('giving up control')).replace(/^rollback/, _('rollback')).replace(/^repair/, _('repair')).replace(/committed/, _('applied'))
		.replace(/rolled-back/, _('cancelled'));
	else if (e.kind === 'interface-down' || e.kind === 'interface-up') d = d.replace(/^(\S+) by the operator \((.*)\)$/, function(m0, a, b) { return _('%s, manual (%s)').format(a, b); });
	else if (e.kind === 'settings-follow') d = d.replace(/^(\S+): /, function(m0, t) { return (FOLLOW_WHAT[t] || t) + ': '; })
		.replace(/: from parked$/, ': ' + _('the modem came back')).replace(/: from (\S+)$/, function(m0, p) { return ': ' + _('from port %s').format(p); })
		.replace(/: parked, another modem is in this port$/, ': ' + _('put aside, another modem is in this port'));
	else if (e.kind === 'iface-repair') d = d.replace(/device path of this boot/, _('the path to the modem updated')).replace(/joined the wan zone/, _('added to the wan zone'));
	else if (e.kind === 'gave-up') d = GAVE_UP[d] || d;
	else if (e.kind === 'return-check' && (m = /^(\S+) ([a-z]+)(?::([a-z]+))?(?::([a-z]+))?(.*)$/.exec(d))) {
		var sg = {};
		m[5].replace(/([a-z]+)=(\d+)/g, function(m0, a, b) { sg[a] = +b; });
		d = backWords({ state: m[2], at: m[3], note: m[4], stages: sg });
		k = [m[1] === 'return' ? k[0] : _('After “%s”').format((STAGES[m[1]] || [m[1]])[0]), m[2] === 'stopped' ? 'warn' : ''];
	}
	else if (e.kind === 'reset-check') d = RESET_CHECK[d.split(':')[0]] || d;
	else if (e.kind === 'session-up' || e.kind === 'session-down' || e.kind === 'session-failed') d = d ? _('interface %s').format(d) : '';
	else if (e.kind === 'mbim-dns') d = d.replace(/^(\S+): (\d+) from the MBIM session(, netifd refused)?$/, function(m0, i, n, bad) {
		return _('interface %s: %s from the modem\'s connection').format(i, n) + (bad ? ', ' + _('netifd did not accept them') : ''); })
		.replace(/^(\S+): (\d+) from AT\+CGCONTRDP(, netifd refused)?$/, function(m0, i, n, bad) {
		return _('interface %s: %s read from the modem over AT').format(i, n) + (bad ? ', ' + _('netifd did not accept them') : ''); })
		.replace(/^(\S+): the modem reported no DNS servers$/, function(m0, i) { return _('interface %s: the modem reported no DNS servers').format(i); });
	else if (e.kind === 'esim-takeover') d = d.replace(/^ModemManager let go of the modem for its eSIM$/, _('ModemManager let go of the modem to read its eSIM'))
		.replace(/^ModemManager has the modem again$/, _('ModemManager has the modem again'))
		.replace(/^the modem given back to ModemManager$/, _('The modem is given back to ModemManager'))
		.replace(/^ModemManager did not take the modem back$/, _('ModemManager did not take the modem back in 3 minutes'));
	else if (e.kind === 'ttl-in-low') d = d.replace(/^(\d+)$/, function(m0, v) { return _('TTL %s: the devices behind the router get no answers').format(v); });
	else if (e.kind === 'ttl-foreign') d = d.replace(/^(.+) (\d+)$/, function(m0, src, v) { return _('%s, TTL %s').format(src, v); });
	else if (e.kind === 'fcc-native') d = d.replace(/^sent$/, _('sent, the radio turned on')).replace(/^not taken$/, _('the modem did not take it'));
	else if (e.kind === 'fastboot-exit') d = d.replace(/^back (\S+)$/, function(m0, v) { return _('restarted, the modem works again (%s)').format(v); })
		.replace(/^sent$/, _('restart command sent')).replace(/^busy$/, _('another program holds it, left alone'))
		.replace(/^no-answer$/, _('no answer to the restart command')).replace(/^refused$/, _('the restart command was refused'))
		.replace(/^gave-up$/, _('did not leave it after 3 restarts: check the M.2 slot or adapter and the power'))
		.replace(/^off$/, _('the automatic exit is off (fastboot_exit 0)'));
	/* the English tails of these two were shown as they came (the owner, 2026-12-20: «сохранён: the operator») */
	else if (e.kind === 'radio-kept') d = d.replace(/^by the operator$/, _('manually')).replace(/^the connection came back$/, _('the connection came back'));
	else if (e.kind === 'recovery-no-internet') d = '';
	else if (e.kind === 'sms-received') d = d.replace(/^(\d+) new$/, function(m0, n) { return _('new: %s').format(n); });
	else if (e.kind === 'quota-warn' || e.kind === 'quota-exceeded') d = d.replace(/^([\d.]+) of ([\d.]+) GB$/, function(m0, a, b) { return _('%s of %s GB').format(a, b); });
	else if (e.kind === 'backend-return') d = d.replace(/^native interface down, ModemManager may take the modem$/, _('the direct QMI connection stopped, the modem handed to ModemManager'))
		.replace(/^ModemManager took the modem$/, _('ModemManager claimed the modem; connecting via ModemManager'))
		.replace(/^ModemManager did not take the modem$/, _('ModemManager did not claim the modem; reverting to direct mode')).replace(/^bring-up refused$/, _('the connection was not started'));
	else if (e.kind === 'sms-sent') { k = [/^failed/.test(d) ? _('SMS not sent') : d === 'unconfirmed' ? _('SMS: sending not confirmed') : _('SMS sent'), /^(failed|unconfirmed)/.test(d) ? 'warn' : 'ok'];
		d = / at$/.test(d) ? _('through the modem\'s AT port') : ''; }
	else if (e.kind === 'service-restart' || e.kind === 'service-stop') {
		var sv = /^qmodem/.test(d) ? 'QModem' : 'ModemManager', ours = / medvemodem$/.test(d);
		k = e.kind === 'service-stop' ? [_('%s stopped').format(sv), ours ? '' : 'warn'] :
			[ours ? _('%s restarted by MedveModem').format(sv) : _('%s restarted independently (crash or manual)').format(sv), ours ? '' : 'warn'];
		d = ''; }
	else if (e.kind === 'web-login') { k = [d === 'ok' ? _('Logged in to the modem\'s web') : d === 'locked' ? _('The modem\'s web blocked logins for a while') :
			d === 'wrong' ? _('Saved password was rejected by the modem web UI') : _('The modem\'s web asks for a password'), d === 'ok' ? 'ok' : 'warn']; d = ''; }
	else if (e.kind === 'sim-unlock') { k = [d === 'done' ? _('SIM card unlocked') : _('SIM card not unlocked'), d === 'done' ? 'ok' : 'warn']; d = ''; }
	else if (e.kind === 'sms-stuck-dropped') d = d ? _('message No. %s (an incomplete part blocked receiving)').format(d) : '';
	else if (e.kind === 'mm-restart') d = d.replace(/^operator(: )?/, function(m0, sep) { return _('by the administrator') + (sep || ''); })
		.replace(/^engine: no modem taken after (\d+) reports$/, function(m0, n) { return _('automatically: ModemManager took no modem after %s attempts').format(n); });
	else if (e.kind === 'mm-restart-end') d = d.replace(/^started again$/, _('the service started')).replace(/^init script status (\d+)$/, function(m0, c) { return _('start error (code %s)').format(c); });
	else if ((e.kind === 'added' || e.kind === 'reattached') && d) d = FOUND_WHY[d] || (/attachment/.test(d) ? _('USB port changed') : /ports/.test(d) ? _('modem ports changed') : '');
	else if (e.kind === 'internet') { k = [k[0], (INTERNET[d] || ['', ''])[1]]; d = (INTERNET[d] || [d])[0]; }
	else if (e.kind === 'radio-change' && /cell lock/.test(d)) {
		/* a cell lock is no «network mode and bands» change (the owner, 2026-11-03: the lock was not seen in the journal) */
		k = [_('Cell lock'), 'act'];
		d = d.replace(/cell lock (\w+) (\d+) pci (\S+)/, function(m0, rat, ch, pci) { return _('%s, channel %s, PCI %s').format(rat === 'nr' ? '5G' : 'LTE', ch, pci === 'any' ? '—' : pci); })
			.replace(/cell lock off/, _('removed')).replace(/^modes /, _('modes') + ' ').replace(/bands /, _('bands') + ' ');
	}
	else if (/^radio-(change|rollback)$/.test(e.kind) && /(^|; )5g /.test(d))
		/* the FM350's 5G mode (r59): «5g nsa» said in words, the rest as the cell-lock branch does */
		d = d.replace(/(^|; )5g (sa\+nsa|sa|nsa|off)(?=;|$)/, function(m0, sep, nr) {
			var w = _('5G mode');
			return sep + (sep ? w.charAt(0).toLowerCase() + w.slice(1) : w) + ': ' + ({ 'sa+nsa': _('SA and NSA'), 'sa': _('SA only'), 'nsa': _('NSA only'), 'off': _('off', '5G mode') })[nr];
		}).replace(/^modes /, _('modes') + ' ').replace(/(^|; )bands any(?=;|$)/, function(m0, sep) { return sep + _('all bands the modem has'); })
			.replace(/(^|; )bands /, function(m0, sep) { return sep + _('bands') + ' '; });
	else if (e.kind === 'reregister') d = d === 'done' ? _('done') : d === 'failed' ? _('failed') : d === 'at' ? _('over AT') : d;
	else if (/^(band|cell|ca)-change$/.test(e.kind)) d = d.replace(/one carrier/g, _('one carrier'));
	else if (e.kind === 'radio-guard' || e.kind === 'band-guard')
		d = (m = /^no network for (\d+) min$/.exec(d)) ? _('no signal for %s min, reverting pre-lock settings').format(m[1]) :
			d === 'done' ? _('the settings before the lock are back') : _('failed to restore previous settings; stopped retrying');
	else if (e.kind === 'failover' && (m = /^(\S+) (\S+)(?: (\S+))?(?: (\d+)s)?$/.exec(d))) {
		d = _('%s: %s').format(m[2], FAILOVER_WHY[m[1]] || _('its priority restored'));
		if (m[3] && m[3] !== '-') d += ' (' + causeWords({ code: m[3] }) + ')';
		if (m[4]) d += ', ' + _('away for %s').format(duration(+m[4]));
	}
	else if (/^(added|removed|reattached|changed|usb-add|usb-remove|driver-bind|driver-unbind|mm-add|mm-remove|hostfix-)/.test(e.kind)) d = '';
	return [k[0] + (d ? ': ' + d : ''), k[1]];
}
var RESULTS = { succeeded: _('done'), failed: _('failed'), refused: _('denied'), busy: _('busy'), retry: _('try again later'), started: _('started') };

/* an open menu («⋯», «Ещё», the level) closes on a click or a tap outside it and on Escape (bench 2026-10-19: they stayed
 * open over the cards); one listener for the page, bound once */
if (typeof document !== 'undefined' && document.addEventListener && !window.mmMenuCloser) {
	window.mmMenuCloser = true;
	var closeMenus = function(keep) {
		Array.prototype.forEach.call(document.querySelectorAll('details.mm-menu[open], details#mm-level[open]'), function(m) {
			if (!keep || !m.contains(keep)) m.removeAttribute('open');
		});
	};
	document.addEventListener('click', function(ev) { closeMenus(ev.target); }, true);
	document.addEventListener('keydown', function(ev) { if (ev.key === 'Escape') closeMenus(null); });
	/* an opened menu stays inside the screen, 8 px from each edge, wherever its button stands (the owner's phone, r14: the
	   card's «⋯» went off the left edge, the modem page's «Ещё» off the right one) */
	document.addEventListener('toggle', function(ev) {
		var m = ev.target, pop = m && m.matches && m.matches('details.mm-menu') ? m.querySelector(':scope > .mm-pop') : null;
		if (!pop) return;
		pop.style.transform = '';
		if (!m.open) return;
		var r = pop.getBoundingClientRect(), w = document.documentElement.clientWidth || window.innerWidth, dx = 0;
		if (r.right > w - 8) dx = w - 8 - r.right;
		if (r.left + dx < 8) dx = 8 - r.left;
		if (dx) pop.style.transform = 'translateX(' + Math.round(dx) + 'px)';
	}, true);
}

/* a channel that is not a modem by what it is (the owner, 2026-10-25: «проводной wan, pppoe, wan1, tun»): the interface's
 * protocol, its name when it is not plain «wan»; a tunnel's device by its own name */
function wireName(p, dev) {
	var iface = words(p && p.interface), proto = words(p && p.proto), d = words(dev || (p && p.device));
	var KIND = { pppoe: 'PPPoE', pppoa: 'PPPoA', l2tp: 'L2TP', pptp: 'PPTP' };
	if (iface) {
		if (KIND[proto]) return iface === 'wan' ? KIND[proto] : _('%s “%s”').format(KIND[proto], iface);
		return iface === 'wan' ? _('wired WAN') : _('wired WAN “%s”').format(iface);
	}
	if (/^(tun|tap|wg|utun)/.test(d)) return _('tunnel %s').format(d);
	return d || _('not a modem');
}

/* the hottest sensor in a temperature answer: whole degrees, tenths (Huawei ^CHIPTEMP) or thousandths (Fibocom
 * GTSENRDTEMP) are told by size; the command echo and sensor indices below a degree that matters are left out.
 * A sensor's placeholder is no reading (the FM350's ETHERMAL during a reinit gives 32767, -127, -28479; a field
 * report): it read as «32.8 °C» once divided. «+GTSENRDTEMP: <sensor>,<value>» is the value only, its
 * sensor number never a temperature (a placeholder there left «1 °C») */
var TEMP_PLACEHOLDERS = [32767, -32767, -32768, 65535, -127, -28479];
function tempOf(lines) {
	var best = null;
	lines.forEach(function(l) {
		if (/^\s*(AT|ERROR|\+CM[ES] ERROR)/i.test(l)) return;	/* «+CME ERROR: 100» is no 100 °C (audit of r70) */
		var body = String(l).replace(/^[^:]*:/, ''), soc = /^\s*\+GTSENRDTEMP\s*:/i.test(l), zones = /^\s*\+ETHERMAL\s*:/i.test(l);
		if (soc) body = body.replace(/^\s*\d+\s*,/, '');
		/* the FM350's eight fields, the temperature second: the closing 255 read as «25.5 °C» (the bench, 2026-12-22) */
		if (zones) {
			var f = body.replace(/,\s*$/, '').split(',');	/* «<zone>, <t>» too: the zone is no degree */
			if (f.length === 2 || f.length >= 7) body = f[1];
		}
		(body.match(/(?<![\w.])-?\d+(?:\.\d+)?(?![\d.])/g) || []).forEach(function(x) {
			var v = parseFloat(x);
			if (zones && v === 255) return;	/* its closing marker, however many fields came */
			if (v === 255 && /tsens/i.test(l)) return;	/* the HP lt4220's sensor that is not there */
			if (v >= 65000 || TEMP_PLACEHOLDERS.indexOf(v) >= 0) return;	/* 65535: a sensor that is not there */
			/* a flat 0 is a sensor that gave nothing, not a working modem at the freezing point (a tester's FM350,
			 * 2026-11-11: «0 °C» for a day); the next command of the model is asked instead */
			if (v === 0 || (soc && Math.abs(v) < 1000)) return;	/* the SoC sensor speaks in thousandths */
			if (Math.abs(v) >= 1000) v /= 1000; else if (Math.abs(v) >= 150) v /= 10;
			if (v >= -40 && v <= 125 && (best === null || v > best)) best = Math.round(v * 10) / 10;
		});
	});
	return best;
}
/* the model's temperature presets, from the engine's AT presets, in their order: the first that gives a reading wins
 * (the FM350: GTSENRDTEMP, then ETHERMAL — ETHERMAL is silent on a firmware) */
function tempCommands(presets) {
	var out = [];
	list(((presets || {}).at || {}).sets).forEach(function(set) { list(set.presets).forEach(function(p) {
		if (p.allowed && /TEMP|THERMAL/i.test(p.command || '') && out.indexOf(p.command) < 0) out.push(p.command); }); });
	return out;
}
function tempCommand(presets) { return tempCommands(presets)[0] || null; }
/* ask each command in turn until one answers a temperature: { c, cmd, lines, r } of the last asked */
function tempAsk(cmds, ask) {
	var i = 0, last = { c: null, cmd: cmds[0], lines: [], r: null };
	function next() {
		if (i >= cmds.length) return Promise.resolve(last);
		var cmd = cmds[i++];
		return Promise.resolve(ask(cmd)).then(function(r) {
			r = r || {};
			last = { c: !r.refused && r.final === 'OK' ? tempOf(list(r.lines)) : null, cmd: cmd, lines: list(r.lines), r: r };
			return last.c !== null || r.refused ? last : next();
		});
	}
	return next();
}
/* «Температура» automatically (the owner, 2026-10-19): per modem in this browser, { auto, dash } and the last reading
 * { c, t }; the dashboard shows it at «Подробный» and measures it again when it is older than TEMP_EVERY_S */
var TEMP_EVERY_S = 120;
/* a reading: the last one and the 12 h series for the card's small chart (the owner, 2026-10-19), at most a point a
 * minute; the series lives in this browser like the rest, so it has gaps while no page measured */
var TEMP_SPAN_S = 12 * 3600;
/* a lone jump is a sensor's slip (the FM350 gave one 25 within 53–57; three readings
 * in a row settle it): more than 15 °C from a reading under 2 min old is kept only when three in a row agree; false while held */
var TEMP_JUMP = 15, TEMP_JUMP_S = 120, TEMP_CONFIRM = 3;
function tempRecord(id, c) {
	var pr = tempPrefs(id), now0 = Math.floor(Date.now() / 1000);
	if (typeof pr.c === 'number' && pr.t && now0 - pr.t <= TEMP_JUMP_S && Math.abs(c - pr.c) > TEMP_JUMP) {
		var j = pr.j && Math.abs(pr.j.c - c) <= TEMP_JUMP ? pr.j.n + 1 : 1;
		if (j < TEMP_CONFIRM) { tempPrefs(id, { j: { c: c, n: j } }); return false; }
	}
	if (pr.j) tempPrefs(id, { j: null });
	var now = now0, h = list(tempPrefs(id).h).filter(function(p) {
		return Array.isArray(p) && typeof p[0] === 'number' && now - p[0] <= TEMP_SPAN_S; });
	if (!h.length || now - h[h.length - 1][0] >= 60) h.push([now, c]);
	/* ok: the last reading that answered; t moves on a failed try too (the owner, 2026-11-19: a hung T99 kept «measuring») */
	return tempPrefs(id, { c: c, t: now, ok: now, h: h.slice(-720) });
}
/*
 * The series as a chart (the owner, 2026-10-21: «огрызок», then «графики битые»: a reading every 1–2 min jumps a
 * degree or two between sensors and drew a saw): 10-minute buckets, the hottest reading of each (the card shows the
 * hottest sensor too), drawn as the reception history is — a filled step relief, a gap where no page measured. The
 * card's width, a degree axis, the time every 3 h to «сейчас», the lowest and the highest bucket marked, hover names
 * the bucket. null without a reading.
 */
var TEMP_BUCKET_S = 600;
function tempChart(h, width) {
	var now = Math.floor(Date.now() / 1000), start = now - TEMP_SPAN_S, buckets = {};
	list(h).forEach(function(p) {
		if (!Array.isArray(p) || typeof p[1] !== 'number' || now - p[0] > TEMP_SPAN_S) return;
		var k = Math.floor((p[0] - start) / TEMP_BUCKET_S);
		if (!buckets[k] || p[1] > buckets[k].v) buckets[k] = { k: k, v: p[1], t: p[0], n: (buckets[k] ? buckets[k].n : 0) + 1 };
		else buckets[k].n++;
	});
	var bs = Object.keys(buckets).map(function(k) { return buckets[k]; }).sort(function(a, b) { return a.k - b.k; });
	if (!bs.length) return null;
	var NS = 'http://www.w3.org/2000/svg', W = Math.max(260, Math.round(width || 560)), H = 150, L = 40, R = 14, T = 18, B = 22;
	var pw = W - L - R, ph = H - T - B, vals = bs.map(function(b) { return b.v; });
	var mn = Math.min.apply(null, vals), mx = Math.max.apply(null, vals);
	var lo = Math.floor(mn - 2), hi = Math.ceil(mx + 2);
	if (hi - lo < 6) { lo -= Math.ceil((6 - (hi - lo)) / 2); hi = lo + 6; }
	var step = hi - lo > 30 ? 10 : hi - lo > 12 ? 5 : 2;
	var x = function(t) { return L + (t - start) / TEMP_SPAN_S * pw; }, y = function(v) { return T + (hi - v) / (hi - lo) * ph; };
	var bx = function(b) { return x(start + b.k * TEMP_BUCKET_S); }, bw = pw * TEMP_BUCKET_S / TEMP_SPAN_S;
	var svg = document.createElementNS(NS, 'svg');
	svg.setAttribute('width', String(W)); svg.setAttribute('height', String(H));
	svg.setAttribute('class', 'mm-hist-svg mm-temp-chart'); svg.setAttribute('role', 'img');
	svg.setAttribute('aria-label', _('Temperature over 12 hours: from %s to %s °C').format(num(mn), num(mx)));
	function el(name, attrs, txt, parent) {
		var n = document.createElementNS(NS, name);
		Object.keys(attrs).forEach(function(a) { n.setAttribute(a, attrs[a]); });
		if (txt != null) n.textContent = txt;
		(parent || svg).appendChild(n);
		return n;
	}
	var deg = function(v) { return num(Math.round(v * 10) / 10); };
	var hm = function(t) { return new Date(t * 1000).toLocaleTimeString(LANG, { hour: '2-digit', minute: '2-digit' }); };
	for (var v = Math.ceil(lo / step) * step; v <= hi; v += step) {
		el('line', { x1: L, x2: L + pw, y1: y(v).toFixed(1), y2: y(v).toFixed(1), 'class': 'mm-hist-grid' });
		el('text', { x: L - 6, y: (y(v) + 4).toFixed(1), 'text-anchor': 'end', 'class': 'mm-hist-tick' }, v + '°');
	}
	el('line', { x1: L, x2: L + pw, y1: T + ph, y2: T + ph, 'class': 'mm-hist-base' });
	[0, 0.25, 0.5, 0.75, 1].forEach(function(f) {
		el('text', { x: (L + f * pw).toFixed(1), y: H - 4, 'text-anchor': f === 0 ? 'start' : f === 1 ? 'end' : 'middle', 'class': 'mm-hist-tick' },
			f === 1 ? _('now') : hm(start + f * TEMP_SPAN_S));
	});
	/* runs of buckets: steps filled to the baseline. One or two empty buckets (a reading every 2 min that failed while the
	 * AT port was busy) hold the step before them: the owner's r161 screenshot, «ступеньки заливки рвутся». A longer
	 * gap (the page was closed) stays a gap */
	var runs = [], cur = null;
	bs.forEach(function(b) {
		if (!cur || b.k > cur[cur.length - 1].k + 3) { cur = []; runs.push(cur); }
		cur.push(b);
	});
	runs.forEach(function(r) {
		var top = r.map(function(b, i) { var x0 = bx(b), x1 = Math.min(L + pw, x0 + bw);
			return (i ? 'L' + x0.toFixed(1) + ' ' + y(r[i - 1].v).toFixed(1) + 'L' : 'M') + x0.toFixed(1) + ' ' + y(b.v).toFixed(1) +
				'L' + x1.toFixed(1) + ' ' + y(b.v).toFixed(1); }).join('');
		var last = r[r.length - 1], x1 = Math.min(L + pw, bx(last) + bw);
		el('path', { d: top + 'L' + x1.toFixed(1) + ' ' + (T + ph) + 'L' + bx(r[0]).toFixed(1) + ' ' + (T + ph) + 'Z', 'class': 'mm-temp-area' });
		el('path', { d: top, 'class': 'mm-hist-line mm-temp-line' });
	});
	/* the hottest and the coolest bucket, named; the latest as a dot */
	var pMax = bs.filter(function(b) { return b.v === mx; }).pop(), pMin = bs.filter(function(b) { return b.v === mn; }).pop(), last = bs[bs.length - 1];
	function mark(b, word, above) {
		var cx = Math.min(L + pw, bx(b) + bw / 2), cy = y(b.v), anchor = cx > L + pw - 60 ? 'end' : cx < L + 60 ? 'start' : 'middle';
		el('circle', { cx: cx.toFixed(1), cy: cy.toFixed(1), r: 4, 'class': 'mm-hist-dot mm-temp-dot' });
		el('text', { x: cx.toFixed(1), y: (above ? cy - 8 : cy + 15).toFixed(1), 'text-anchor': anchor, 'class': 'mm-hist-label' }, word + ' ' + deg(b.v) + '°');
	}
	if (mx !== mn) { mark(pMax, _('max'), true); mark(pMin, _('min'), false); }
	else mark(last, _('now'), true);
	/* hover: the bucket under the pointer — its time and its hottest reading */
	var cross = el('line', { y1: T, y2: T + ph, 'class': 'mm-hist-cross', visibility: 'hidden' });
	var tip = el('text', { y: T - 6, 'class': 'mm-hist-label mm-temp-tip', visibility: 'hidden' });
	var hit = el('rect', { x: L, y: T, width: pw, height: ph, fill: 'transparent' });
	var show = function(ev) {
		var r = svg.getBoundingClientRect(), px = (ev.clientX - r.left) * (W / (r.width || W)), best = bs[0];
		bs.forEach(function(b) { if (Math.abs(bx(b) + bw / 2 - px) < Math.abs(bx(best) + bw / 2 - px)) best = b; });
		var cx = Math.min(L + pw, bx(best) + bw / 2);
		cross.setAttribute('x1', cx.toFixed(1)); cross.setAttribute('x2', cx.toFixed(1)); cross.setAttribute('visibility', 'visible');
		tip.textContent = hm(start + best.k * TEMP_BUCKET_S) + '–' + hm(start + (best.k + 1) * TEMP_BUCKET_S) + ' · ' + deg(best.v) + ' °C';
		tip.setAttribute('x', cx.toFixed(1)); tip.setAttribute('text-anchor', cx > L + pw - 90 ? 'end' : cx < L + 90 ? 'start' : 'middle');
		tip.setAttribute('visibility', 'visible');
	};
	hit.addEventListener('mousemove', show);
	hit.addEventListener('mouseleave', function() { cross.setAttribute('visibility', 'hidden'); tip.setAttribute('visibility', 'hidden'); });
	return { node: svg, min: mn, max: mx, minAt: pMin.t, maxAt: pMax.t, last: last, points: bs.reduce(function(a, b) { return a + b.n; }, 0) };
}
function tempPrefs(id, set) {
	var k = 'mm:temp:' + id, v = {};
	try { v = JSON.parse(localStorage.getItem(k) || '{}') || {}; } catch (e) { v = {}; }
	if (set) { v = Object.assign(v, set); try { localStorage.setItem(k, JSON.stringify(v)); } catch (e) { /* no storage */ } }
	return v;
}

/* the profile's name for a device whose USB strings say nothing (a UFI stick says «Android», bench 2026-10-19) */
function profileTitle(d, mmd) {
	var s = ((d || {}).profile || {}).title, w = function(v) { return typeof v === 'string' && v !== '--' ? v : ''; };
	if (typeof s !== 'string' || !s) return '';
	if (w((mmd || {}).model) || w((d || {}).model)) return '';
	return !w(d.product) || /^(android|generic|usb|rndis|cdc)\b/i.test(w(d.product)) ? _(s) : '';
}

/*
 * How well MedveModem knows the model (the owner, 2026-10-21): '' for a model with its own
 * profile, else one sentence for the card and the page, which offer the report a new profile is made from. The engine's
 * profile.fit: exact, family (a vendor's profile), generic (by the driver only), ambiguous (two profiles tie); a modem
 * waiting for its mode switch has its own card and is not said twice.
 */
/* the project's issue form for a new modem: the report goes there (.github/ISSUE_TEMPLATE/new-modem.yml, on main) */
/* the public repository, bench builds included: its issues are triaged (docs/ISSUE-TRIAGE.md); the working one is private */
var NEW_MODEM_ISSUE = 'https://github.com/Medvedolog/medvemodem/issues/new?template=new-modem.yml';

/*
 * The connection check in plain words, one place for the card, the table and the modem page (audit r101: «Интернет ·
 * 57 мс», not «Интернет отвечает, 57 мс · проверено только что»). A result older than two of its checks is said as
 * out of date, not green: the main channel is checked every 60 s, a backup every 5 min (UPLINK_PRIMARY_MS,
 * UPLINK_BACKUP_MS). {text, tone: ok|warn|err|idle}, or null when nothing was checked.
 */
/* a check too old to stand for now: the main channel is checked every minute, a backup every few (the external UX review
 * of r43: «Резерв готов» only after a check that still holds) */
/* the interface written for the other composition (the owner's DW5821e, r50 2026-12-09: switched to QMI, mm7 kept proto
 * mbim, netifd's umbim held the port): [interface, its proto, the modem's] or null */
function protoMismatch(d) {
	var s = (d && d.session) || {}, drv = (((d && d.port_roles) || {}).control || {}).driver;
	var qmi = drv === 'qmi_wwan' || drv === 'qmi_wwan_q', mbim = drv === 'cdc_mbim';
	if (s.proto === 'mbim' && qmi) return [s.interface || '', 'MBIM', 'QMI'];
	if (s.proto === 'qmi' && mbim) return [s.interface || '', 'QMI', 'MBIM'];
	return null;
}
/* said the same on the dashboard and the modem page */
function protoMismatchText(m) {
	return _('The interface %s is set up for %s, but the modem is in the %s composition: the session does not come up. MedveModem sets the interface up again by itself; if it does not, press “Connect”.').format(m[0], m[1], m[2]);
}
function reachStale(reach, role) {
	return !!reach && typeof reach.age_s === 'number' && reach.age_s > (role === 'carrying' ? 180 : 660);
}

/* the key of a channel's role the dashboard and the modem's page both show (the r54 audit: the page lacked backup_stale) */
function roleKey(up) {
	up = up || {};
	return up.role === 'limited' && (up.tunnel || {}).ok === true ? 'limited_tunnel' :
		up.role === 'backup_ready' && reachStale(up.reach, up.role) ? 'backup_stale' : up.role;
}
function checkState(reach, role) {
	if (!reach || typeof reach.ok !== 'boolean') return null;
	if (reachStale(reach, role))
		return { text: _('Data out of date · %s').format(reach.age_s < 3600 ? _('%d min').format(Math.round(reach.age_s / 60)) : _('%d h').format(Math.round(reach.age_s / 3600))), tone: 'idle' };
	if (reach.limited) return { text: _('Limited access (whitelist)'), tone: 'warn' };
	if (!reach.ok) return { text: _('Probe timed out'), tone: 'err' };
	return { text: typeof reach.latency_ms === 'number' ? _('Internet · %d ms').format(reach.latency_ms) : _('Internet available'), tone: 'ok' };
}
function knownLess(d) {
	var p = (d || {}).profile, fit = p && p.fit;
	if (!d || d.present === false || d.detection_status !== 'candidate') return '';
	if (!p) return _('Unknown modem model (no profile); only generic features are available.');
	if (fit === 'generic') return _('Recognized by connection type only (generic profile); some features and recovery steps are unavailable.');
	if (fit === 'family') return _('Modem family recognized, but exact model is unknown; some features may behave unexpectedly.');
	if (fit === 'ambiguous') return _('Multiple profiles match this modem; automatic selection failed.');
	return '';
}

/* the data protocol (the owner, 2026-10-30: «колонку типа протокола, mbim, ppp, ndis, rndis, qmi»): a dial-up session's
 * PPP, else the driver of the modem's network interface; '' when neither says */
var PROTO_DRIVERS = [['cdc_mbim', 'MBIM'], ['qmi_wwan', 'QMI'], ['qmi_wwan_q', 'QMI'], ['huawei_cdc_ncm', 'NCM'], ['cdc_ncm', 'NCM'],
	['mhi_net', 'MHI'], ['mtk_t7xx', 'T7XX'], ['rndis_host', 'RNDIS'], ['cdc_ether', 'ECM'], ['ipheth', 'iPhone'], ['option', 'PPP']];
function protoOf(d) {
	var sp = String(((d || {}).session || {}).proto || '');
	if (sp === '3g' || sp === 'ppp') return 'PPP';
	var drivers = (Array.isArray((d || {}).interfaces) ? d.interfaces : []).map(function(i) { return i && i.driver; });
	for (var i = 0; i < PROTO_DRIVERS.length; i++)
		if (drivers.indexOf(PROTO_DRIVERS[i][0]) >= 0) return PROTO_DRIVERS[i][1];
	return '';
}
/* the engine's AT reading (metrics) in ModemManager's terms, for the hero of a modem ModemManager does not own */
var AT_TECH = { lte: ['lte'], 'nr-nsa': ['lte', '5gnr'], nr: ['5gnr'], 'nr-sa': ['5gnr'], umts: ['umts'], hspa: ['hspa'], gsm: ['gsm'], edge: ['edge'] };
function atAsMm(m) {
	if (!m) return null;
	var lte = {}, nr = {}, n = m.nr || {}, sig = {};
	if (typeof m.rsrp_dbm === 'number') lte.rsrp = m.rsrp_dbm;
	if (typeof m.rsrq_db === 'number') lte.rsrq = m.rsrq_db;
	/* a modem's own web (HANDOFF 164) gives the SINR and the RSSI too, and an NSA modem's 5G cell apart */
	/* a UZ801 gives only the RSSI (2026-10-30): shown on its own, as LTE when the modem says LTE or nothing */
	if (typeof m.rssi_dbm === 'number' && (Object.keys(lte).length || !m.access_technology || m.access_technology === 'lte')) lte.rssi = m.rssi_dbm;
	if (typeof m.sinr_db === 'number' && Object.keys(lte).length) lte.snr = m.sinr_db;
	if (typeof n.rsrp_dbm === 'number') nr.rsrp = n.rsrp_dbm;
	if (typeof n.rsrq_db === 'number') nr.rsrq = n.rsrq_db;
	if (typeof n.sinr_db === 'number') nr.snr = n.sinr_db;
	if (Object.keys(lte).length) sig.lte = lte;
	if (Object.keys(nr).length) sig['5g'] = nr;
	/* +COPS in numeric form gives the network's code (25099): the badge names it (bench 2026-10-19, the FM350) */
	var code = /^\d{5,6}$/.test(String(m.operator || '')) ? String(m.operator) : m.operator_code;
	/* a firmware that gives its long and short names in one (a Foxconn T77W968: «MegaFon MegaFon»): said once */
	var twice = /^(.+?)\s+\1$/.exec(String(m.operator || '').trim());
	if (twice) m = Object.assign({}, m, { operator: twice[1] });
	var named = code && OPS[code] ? OPS[code][0] : '';
	/* a reading with an operator is a modem in the network: the bars light up (the owner, 2026-10-20: a HiLink's bars
	 * were grey with an «×», nothing in the reading said «registered») */
	/* a web modem's serving cell in ModemManager's cell shape (the owner's E3372, 2026-10-30: bands, cell, base station
	 * and firmware stayed dashes though its web gave them): the band number, the channel, PCI, the ECI in hex, TAC */
	var band = /^[Bn](\d+)$/.exec(String(m.band || '')), tech = m.access_technology === 'umts' ? 'umts' : m.access_technology === 'gsm' ? 'gsm' : 'lte';
	var ci = typeof m.cell_id === 'number' && m.cell_id > 0 ? m.cell_id.toString(16).toUpperCase() : undefined;
	var cells = band || m.earfcn != null || m.pci != null || ci ? [{ type: tech, serving: true, role: 'serving', band: band ? Number(band[1]) : undefined,
		earfcn: typeof m.earfcn === 'number' ? m.earfcn : undefined, pci: m.pci != null ? String(m.pci) : undefined, ci: ci,
		tac: typeof m.tac === 'number' ? m.tac.toString(16).toUpperCase() : undefined, plmn: code || undefined,
		rsrp: m.rsrp_dbm, rsrq: m.rsrq_db, rssi: m.rssi_dbm, sinr: m.sinr_db, bandwidth: m.bandwidth_mhz }] : undefined;
	var location = code || ci || m.tac != null ? { mcc: code ? String(code).slice(0, 3) : undefined, mnc: code ? String(code).slice(3) : undefined,
		tac: typeof m.tac === 'number' ? m.tac.toString(16).toUpperCase() : undefined, cid: ci } : undefined;
	return { operator: code === m.operator ? named || m.operator : m.operator, operator_code: code,
		cells: cells, location: location, firmware: m.firmware, model: m.model,
		access_tech: AT_TECH[m.access_technology] || (m.access_technology ? [m.access_technology] : []), nr_offered: m.nr_offered,
		registration: m.operator || code ? 'home' : undefined, signal: sig, via_at: true,
		/* a modem's own web names its bands: the primary, the aggregated ones, an NSA modem's 5G (the cards' CA line) */
		bands: [m.band].concat(Array.isArray(m.ca) ? m.ca : [], [n.band]).filter(function(b) { return typeof b === 'string' && b; }),
		band_mhz: typeof m.bandwidth_mhz === 'number' ? m.bandwidth_mhz : undefined,
		/* the FM350's carriers from AT+GTCAINFO? (the engine reads it beside the metrics), in ModemManager's QMI shape */
		ca: m.ca && Array.isArray(m.ca.cells) ? m.ca : undefined };
}
/* a tethering phone's own report (the engine's `phone`, r71) as a reading: its card shows bars and bands as any modem's */
var PHONE_RAT = { LTE: 'lte', LTE_CA: 'lte', NR: 'nr', NR_NSA: 'nr-nsa', UMTS: 'umts', HSPA: 'umts', GSM: 'gsm', EDGE: 'gsm' };
function phoneAsMm(p) {
	var n = (p || {}).network;
	if (!n) return null;
	var nr = n.rat === 'NR', cell = { rsrp_dbm: n.rsrp, rsrq_db: n.rsrq, sinr_db: n.sinr, band: n.band }, ca = n.ca || {};
	return Object.assign(atAsMm(Object.assign({ model: p.model, operator: n.operator, operator_code: n.plmn, access_technology: PHONE_RAT[n.rat],
		earfcn: n.earfcn, pci: n.pci, cell_id: n.ci, tac: n.tac, bandwidth_mhz: n.bw_mhz,
		ca: ca.active === false ? [] : (Array.isArray(ca.bands) ? ca.bands : []).filter(function(b) { return b !== n.band; }) },
		nr ? { nr: cell } : Object.assign({ rssi_dbm: n.rssi }, cell))), { via_at: false, via_phone: true });
}
/* a phone in the channels' table: its battery; a Wi-Fi uplink has no card, so its network too */
function phoneLine(p, whole) {
	var n = (p || {}).network || {}, b = phoneBattery(p).text;
	return [whole && n.operator, whole && n.rat ? techWords(AT_TECH[PHONE_RAT[n.rat]] || []) : '',
		whole && typeof n.rsrp === 'number' ? _('%s dBm').format(num(n.rsrp)) : '', b ? '🔋 ' + b : ''].filter(Boolean).join(' · ');
}
/* «84 % ⚡ · 35 °C» of the phone's battery; warn: running down or hot */
function phoneBattery(p) {
	var b = (p || {}).battery || {}, heat = ((p || {}).thermal || {}).status, out = [];
	if (typeof b.pct === 'number') out.push(num(b.pct) + ' %' + (b.charging ? ' ⚡' : ''));
	if (typeof b.temp_c === 'number') out.push(num(Math.round(b.temp_c)) + ' °C');
	return { text: out.join(' · '), warn: (typeof b.pct === 'number' && b.pct < 20 && !b.charging) || b.temp_c >= 43 ||
		['moderate', 'severe', 'critical', 'emergency', 'shutdown'].indexOf(heat) >= 0 };
}
/* A note in the page's corner (the owner, 2026-10-20: «процесс починки … никак не отображается после нажатия кнопки, и
 * вообще всплывало бы»): one per key, replaced in place; tone ok|warn|err|run; ttl ms, 0 keeps it until replaced */
function toast(key, words, tone, ttl) {
	/* plain DOM: this file is also loaded where LuCI's E() is not passed in */
	var k = String(key).replace(/["\\]/g, ''), box = document.querySelector('.mm-toasts');
	if (!box) {
		box = document.createElement('div');
		box.className = 'mm-toasts'; box.setAttribute('role', 'status'); box.setAttribute('aria-live', 'polite');
		/* inside LuCI's #view, not on <body>: a theme that swaps views without a reload (footstrap) drops it with the
		 * page (footstrap's styling guide, §7); never inside .mm-root, a container query root that would hold a fixed box */
		(document.getElementById('view') || document.body).appendChild(box);
	}
	var t = box.querySelector('[data-key="' + k + '"]');
	if (!words) { if (t) t.remove(); return; }
	if (!t) {
		t = document.createElement('div');
		t.setAttribute('data-key', k);
		var span = document.createElement('span'), x = document.createElement('button');
		span.className = 'mm-toast-text';
		x.type = 'button'; x.className = 'mm-toast-x'; x.setAttribute('aria-label', _('Close')); x.textContent = '×';
		x.addEventListener('click', function() { t.remove(); });
		t.appendChild(span); t.appendChild(x);
		box.appendChild(t);
	}
	t.className = 'mm-toast is-' + (tone || 'run');
	t.firstChild.textContent = words;
	clearTimeout(t.mmTimer);
	if (ttl) t.mmTimer = setTimeout(function() { t.remove(); }, ttl);
	return t;
}

/* the page's files still of two versions after the one fresh fetch (a proxy's or the browser's cache): said, not hidden
 * (the old page used to render silently) */
function staleWarn(viewVersion) {
	setTimeout(function() {
		var t = toast('stale-files', _('Browser cache version mismatch (page %s, shared module %s): reload the page past the cache.')
			.format(viewVersion, VERSION), 'err');
		if (t && !t.querySelector('.mm-stale-reload')) {
			var b = document.createElement('button');
			b.type = 'button'; b.className = 'mm-btn mm-stale-reload'; b.textContent = _('Reload past the cache');
			b.addEventListener('click', function() { b.disabled = true; reloadPastCache(); });
			t.appendChild(b);
		}
	}, 0);
}

/* a recovery step's start and end said in the corner, from the device views a page polls anyway */
var recSeen = {};
function recoveryNotes(devices, nameOf) {
	(devices || []).forEach(function(d) {
		var id = d && d.device_id, r = (d && d.recovery) || {}, name = nameOf ? nameOf(d) : id, was = recSeen[id];
		if (!id) return;
		var running = r.state === 'running', stage = (STAGES[r.current_level] || [r.current_level || _('recovery')])[0];
		var last = list(r.recent).slice(-1)[0] || null, lastKey = last ? last.t + '/' + last.name : '';
		if (running) {
			var p = r.progress || {};
			toast('rec:' + id, _('%s: “%s” — running').format(name, stage) + (p.elapsed_s != null ? ', ' + _('%d s').format(p.elapsed_s) : '') +
				(p.waiting ? ' (' + _('waiting for: %s').format(p.waiting) + ')' : '') + '…', 'run', 0);
		} else if (was && (was.running || was.last !== lastKey) && last && lastKey !== (was && was.last)) {
			var ok = last.result === 'succeeded';
			toast('rec:' + id, _('%s: “%s” — %s').format(name, (STAGES[last.name] || [last.name])[0], ok ? _('done') : _('did not help') +
				(last.detail ? ': ' + last.detail : '')), ok ? 'ok' : 'err', ok ? 8000 : 20000);
		} else if (was && was.running) {
			toast('rec:' + id, _('%s: recovery finished').format(name), 'ok', 8000);
		}
		recSeen[id] = { running: running, last: lastKey };
	});
}

/* A check that may outlast rpcd's ~20 s for a page's call (the service tester, DNS and network checks, a report):
 * started in the background on the router (/usr/libexec/medvemodem/bg), then asked for every 1.5 s. Resolves as
 * fs.exec does, { code, stdout }; an engine without bg gets the plain call. fs is the page's own module. */
var BG = '/usr/libexec/medvemodem/bg';
function execLong(fs, key, cmd, args, maxMs) {
	args = args || [];
	/* a job of its own: a second tab, or a second click before the first answer, no longer takes the first one's
	 * files away (second audit 2026-10-21, R01) */
	key += '-' + (Date.now().toString(36) + Math.random().toString(36).slice(2)).slice(-10).replace(/[^a-z0-9]/g, '0');
	return fs.exec(BG, ['start', key, cmd].concat(args)).then(function(r) {
		if (!r || r.code || String(r.stdout || '').indexOf('started') !== 0)
			return fs.exec(cmd, args);
		var until = Date.now() + (maxMs || 300000);
		return new Promise(function(resolve) {
			(function ask() {
				fs.exec(BG, ['get', key]).then(function(g) {
					var out = String((g && g.stdout) || ''), nl = out.indexOf('\n'), head = nl < 0 ? out : out.slice(0, nl);
					var m = /^done (\d+)(?: (\d+))?/.exec(head), bytes, at;
					if (m) {
						/* the error output comes last, its length in bytes on the first line */
						bytes = new TextEncoder().encode(nl < 0 ? '' : out.slice(nl + 1));
						at = Math.max(0, bytes.length - (+m[2] || 0));
						return resolve({ code: +m[1], stdout: new TextDecoder().decode(bytes.slice(0, at)),
							stderr: new TextDecoder().decode(bytes.slice(at)) });
					}
					if (head === 'none' || Date.now() > until)
						return resolve({ code: 124, stdout: '' });
					window.setTimeout(ask, 1500);
				}, function() {
					if (Date.now() > until)
						return resolve({ code: 124, stdout: '' });
					window.setTimeout(ask, 1500);
				});
			})();
		});
	}, function() { return fs.exec(cmd, args); });
}

/* a banner above the page closes with ×; closed, it stays out of sight while its words stay the same and is listed in
 * the modem's journal with «Show again» (the owner, 2026-10-31: «для всех балунов сверху надо иметь крестик для
 * удаления, пусть они в событиях висят в логе»). Per browser: localStorage mm:dismissed {key: {sig, text, at}} */
var DISMISS_KEY = 'mm:dismissed';
function dismissedAll() {
	try { var v = JSON.parse(localStorage.getItem(DISMISS_KEY) || '{}'); return v && typeof v === 'object' ? v : {}; } catch (e) { return {}; }
}
function dismissedSave(v) { try { localStorage.setItem(DISMISS_KEY, JSON.stringify(v)); } catch (e) { /* the banner just comes back */ } }
/* the banner's words without its × */
function bannerSig(node) {
	var t = '';
	Array.prototype.forEach.call(node.childNodes, function(c) { if (!(c.classList && c.classList.contains('mm-dismiss'))) t += c.textContent; });
	return t.replace(/\s+/g, ' ').trim().slice(0, 400);
}
/* adds the × to a banner node once; key: «<device id or router>:<what>» */
function dismissible(node, key, onChange) {
	if (node.mmDismissKey) return node;
	node.mmDismissKey = key;
	node.classList.add('mm-dismissible');
	node.appendChild(E('button', { type: 'button', 'class': 'mm-dismiss', title: _('Hide this notice'), 'aria-label': _('Hide this notice'), click: function() {
		var v = dismissedAll(), sig = bannerSig(node);
		v[key] = { sig: sig, text: sig, at: Math.floor(Date.now() / 1000) };
		/* at most 50 kept: the oldest go */
		var ks = Object.keys(v).sort(function(a, b) { return (v[a].at || 0) - (v[b].at || 0); });
		while (ks.length > 50) delete v[ks.shift()];
		dismissedSave(v);
		node.hidden = true;
		if (onChange) onChange();
	} }, '×'));
	return node;
}
/* show a banner unless the operator hid these very words */
function bannerShow(node, show) {
	var d = show && node.mmDismissKey ? dismissedAll()[node.mmDismissKey] : null;
	node.hidden = !show || !!(d && d.sig === bannerSig(node));
	return !node.hidden;
}
/* the hidden banners whose key starts with prefix, newest first: [{key, text, at}] */
function dismissedFor(prefix) {
	var v = dismissedAll();
	return Object.keys(v).filter(function(k) { return k.indexOf(prefix) === 0; })
		.map(function(k) { return { key: k, text: v[k].text, at: v[k].at }; }).sort(function(a, b) { return b.at - a.at; });
}
function undismiss(key) { var v = dismissedAll(); delete v[key]; dismissedSave(v); }

/* the speed test's own words (files/usr/libexec/medvemodem/speedtest) in the page's, short: a card shows them on one line
 * (r184: «the upload failed: the server answered with an HTTP error» ran out of the card) */
var SPEED_ERR = [[/could not resolve the server/, _('the server is not found')], [/could not connect to the server/, _('the server does not answer')],
	[/the server answered with an HTTP error/, _('the server refused')], [/the TLS connection failed/, _('the secure connection failed')],
	[/the connection broke/, _('the connection broke')], [/curl is not installed/, _('curl is not installed')],
	[/no such network device|network device went away|network device was made anew/, _('the modem\'s network device is gone')]];
function speedErrWord(e) {
	var s = String(e || '');
	for (var i = 0; i < SPEED_ERR.length; i++) if (SPEED_ERR[i][0].test(s)) return SPEED_ERR[i][1];
	return _('the transfer failed');
}
/* what did not measure, each way: «приём: сервер не ответил», «отдача: …»; '' when both measured */
function speedErr(j) {
	if (!j || typeof j !== 'object') return speedErrWord(j);
	var out = [];
	if ((j.down || {}).error) out.push(_('download: %s').format(speedErrWord(j.down.error)));
	if ((j.up || {}).error) out.push(_('upload: %s').format(speedErrWord(j.up.error)));
	if (!out.length && j.error) out.push(speedErrWord(j.error));
	return out.join('; ');
}

/* a message's text with its web links clickable (the owner, 2026-11-15): http(s) only, the whole address shown as it
 * came (a link in an SMS may be a lure: the reader sees where it goes), a new tab without the page's referrer */
function smsLinked(value) {
	var w = words(value), out = [], re = /https?:\/\/[^\s<>"']+/gi, at = 0, m;
	while ((m = re.exec(w))) {
		var url = m[0].replace(/[.,;:!?»)\]]+$/, '');
		if (m.index > at) out.push(w.slice(at, m.index));
		out.push(E('a', { href: url, target: '_blank', rel: 'noopener noreferrer', 'class': 'mm-link mm-sms-url' }, url));
		at = m.index + url.length;
		re.lastIndex = at;
	}
	if (at < w.length) out.push(w.slice(at));
	return out;
}
/* what a conversation is found by: the number, the contact's name, any message's text (case aside) */
function smsMatches(query, num, name, msgs) {
	var q = String(query || '').trim().toLowerCase();
	if (!q) return true;
	return [num, name].concat(msgs.map(function(m) { return words(m.text); })).some(function(x) {
		return String(x || '').toLowerCase().indexOf(q) >= 0; });
}
/* the one-time code in a message, for the «Код» button (the owner, 2026-10-21, after the second audit: as a phone does):
 * 4–8 digits (also «123-456») next to «код», «code», «пароль», «password»; else the only such group of a short message.
 * An amount (followed by «р», «руб», «₽») or a phone number is not a code. '' for none. */
function smsCode(value) {
	var w = words(value), m, all = [], re = /(^|[^0-9+.,])([0-9]{3}[- ][0-9]{3}|[0-9]{4,8})(?![0-9]|[.,][0-9]|\s*(?:р\b|р\.|руб|₽|rub|%))/gi;
	if (!w) return '';
	while ((m = re.exec(w))) all.push({ code: m[2].replace(/[- ]/g, ''), at: m.index + m[1].length });
	if (!all.length) return '';
	var keyed = all.filter(function(c) {
		return /(код|code|пароль|password|parol|kod)[^0-9]{0,40}$/i.test(w.slice(Math.max(0, c.at - 48), c.at)) ||
			/^[^0-9]{0,24}(код|code)/i.test(w.slice(c.at + c.code.length, c.at + c.code.length + 32));
	});
	if (keyed.length) return keyed[0].code;
	return all.length === 1 && w.length <= 160 && /(код|code|пароль|password|подтвержд|verif|otp)/i.test(w) ? all[0].code : '';
}
/* text to the clipboard; LuCI is mostly opened over http, where navigator.clipboard is missing: a hidden textarea then */
function copyText(t) {
	if (navigator.clipboard && window.isSecureContext)
		return navigator.clipboard.writeText(t);
	return new Promise(function(resolve, reject) {
		var a = E('textarea', { readonly: '', style: 'position:fixed;top:0;left:0;opacity:0' });
		a.value = t;
		document.body.appendChild(a);
		a.select();
		var ok = false;
		try { ok = document.execCommand('copy'); } catch (e) { /* refused */ }
		a.remove();
		ok ? resolve() : reject(new Error('copy refused'));
	});
}
/* an operator's own sender (the owner, 2026-11-15: «подсвечивать чаты/сообщения именно от операторов»): its letter name
 * as the networks write it (letters only: a short number of the operator is not known for sure yet); a bank's or a
 * shop's letter name is not one */
var SMS_OPERATORS = /^(megafon|мегафон|beeline|билайн|mts|mtc|мтс|tele2|t2|yota|motiv|мотив|rostelecom|ростелеком|sbermobile|сбермобайл|t-mobile|tinkoff ?mobile|тинькофф ?мобайл|letai|летай|danycom|volna|волна)$/i;
function smsOperator(sender) {
	var s = words(sender).trim();
	return !!s && SMS_OPERATORS.test(s);
}

/* Manager badges are an optional browser presentation preference, off by default.
 * These only describe the resolved control owner; never infer ownership from
 * the presence of a QModem/ModemManager process elsewhere on the router. */
function ownerBadgesEnabled() {
	try { return localStorage.getItem('mm:owner-badges') === '1'; } catch (e) { return false; }
}
function ownerBadgeInfo(owner) {
	var b = {
		modemmanager: ['MM', 'ModemManager', 'mm'],
		qmodem: ['QM', 'QModem', 'qm'],
		'netifd-qmi': ['MV', 'MedveModem (native QMI)', 'native'],
		'netifd-mbim': ['MV', 'MedveModem (native MBIM)', 'native'],
		'medvemodem-at': ['MV', 'MedveModem (native AT)', 'native'],
		native: ['MV', 'MedveModem (native)', 'native'],
		medvemodem: ['MV', 'MedveModem', 'native'],
	};
	return b[owner] || null;
}
function setOwnerBadge(node, owner) {
	var info = ownerBadgesEnabled() ? ownerBadgeInfo(owner) : null;
	node.hidden = !info;
	if (!info) { node.textContent = ''; node.removeAttribute('title'); return; }
	node.textContent = info[0];
	node.title = info[1];
	node.setAttribute('aria-label', info[1]);
	node.className = 'mm-owner-tag is-' + info[2];
}

/*
 * «Подключить»: what the button does for a device of the engine's `devices`, the same on the main page's card and on the
 * modem's page (a tester, 2026-12-06: after a hot swap the button was on the modem's page and not on the card). '' none,
 * 'create' the interface is made (no interface yet, or ours netifd no longer has: deleted by hand), 'up' ours is switched
 * back on (deactivated). Not offered while a recovery runs, for an interface the user made (handed over on the modem
 * page), under QModem, or with a driver missing.
 */
function connectNeed(d) {
	var sess = d.session || {}, net = sess.netifd || {}, k = d.connection || {};
	if (d.present !== true || sess.state === 'connected' || sess.state === 'connecting' || (d.recovery || {}).state === 'running')
		return '';
	if ((d.owner || {}).control === 'qmodem' || (Array.isArray(d.drivers_missing) && d.drivers_missing.length))
		return '';
	/* a frozen modem is touched by nobody; one in storage or service mode has its own step («Исправить»): not «Connect»
	 * (audit r39) */
	if (d.frozen || (d.detection_status && d.detection_status !== 'candidate'))
		return '';
	if (!k.interface) return words(k.user_interface) ? '' : 'create';
	if (k.managed && net.state === 'missing') return 'create';
	return k.deactivated ? 'up' : '';
}

/*
 * The «⋯» menu of a modem: the same items under the same conditions on the main page's card and on the modem's own page
 * (the owner, 2026-12-06: «выпадающее меню карточки модема на главной и зайдя внутрь модема должны быть идентичны»).
 * s: {present, connected, frozen, deactivated, iface, rank, pinned, speedDev, portKeyed, running}; true = shown.
 */
function modemMenu(s) {
	var on = !!s.present && !s.frozen;
	return {
		reconnect: on && !!s.iface && !s.running,
		/* another modem pinned: neither «make main» nor «pin» here, unpinned on its own card only (the owner, 2026-12-07) */
		main: on && s.rank > 0 && !s.deactivated && !s.pinnedOther,
		pin: !!s.pinned || (on && !!s.iface && !s.pinnedOther),
		pause: on && !!s.iface,
		freeze: !!s.present,
		speed: on && !!s.connected && !!s.speedDev,
		steps: !!s.present,
		/* any modem (Alpha 2): one known by its port forgets the port's, one known by its number only itself */
		forget: true
	};
}

/* «Забыть»: the words of the menu item, its confirm and its answer, by how the modem is known */
/* the engine did what was asked, but its state file was not written (a full flash): the pause or the down holds until
 * the service restarts, and the engine keeps writing it (the r55 audit) */
function unsavedWords(r) {
	return r && r.saved === false ? _('Done, but only until the service restarts: the router\'s storage could not be written. MedveModem keeps trying to save it.') : '';
}
function forgetWords(portKeyed) {
	return portKeyed ? {
		label: _('Forget the modem saved for this port'),
		ask: _('Forget the modem saved for this port? Its name, settings, interface and pause are deleted, together with those of modems that stood in this port before. The modem in the port starts afresh, as if plugged in for the first time.'),
		done: _('The saved modem of this port is forgotten: the modem in it starts afresh.')
	} : {
		label: _('Forget this modem'),
		ask: _('Forget this modem? Its name, settings, interface and pause are deleted. Plugged in again, it starts afresh, as if for the first time.'),
		done: _('The modem is forgotten: plugged in again, it starts afresh.')
	};
}

/* the engine's words (a refusal, a reason) in the reader's language: the modem page and the dashboard's «Подключить» alike
 * (the owner's DW5821e, 2026-12-09: the dashboard showed them in English) */
var WHY = [
	/* the engine's word on a USB composition or a service mode (src/classify.c), shown in English on the Russian page (the
	 * E2E matrix, 2026-12-14: «модем в служебном режиме (storage mode (CD-ROM): usb-modeswitch switches it to a modem)») */
	[/^storage mode \(CD-ROM\): usb-modeswitch switches it to a modem/, _('flash drive mode (CD-ROM): usb-modeswitch switches it into modem mode')],
	[/^installer or storage mode; usb_modeswitch switches it/, _('installer or flash drive mode: usb-modeswitch switches it')],
	[/^Qualcomm emergency download \(EDL\)/, _('Qualcomm emergency download (EDL)')],
	[/^Qualcomm crash dump mode/, _('Qualcomm crash dump mode')],
	[/^fastboot bootloader \(interface ff\/42\/03 without driver\)/, _('fastboot bootloader (interface ff/42/03 without a driver)')],
	[/^(Sierra \S+) firmware download \(QDL\)/, _('%s: firmware download (QDL)')],
	[/^FM350 without working ports, probably after a power sag/, _('the FM350 lost its working ports, probably after a power sag: disconnect it from power and connect it again, then check the power supply or the USB hub')],
	[/^MediaTek boot ROM download mode/, _('MediaTek boot ROM download mode')],
	[/^control channel \(cdc-wdm\) without its network interface/, _('control channel (cdc-wdm) without its network interface')],
	[/^network interface without its control channel \(cdc-wdm\)/, _('network interface without its control channel (cdc-wdm)')],
	[/^router mode: network only \(cdc_ether\/rndis_host\), no control channel/, _('router mode: network only (cdc_ether/rndis_host), no control channel')],
	[/^no validated expected composition for this model/, _('no checked USB composition for this model')],
	/* r33, the owner's T77 page (2026-11-30): the engine's words shown in English */
	[/netifd reports the interface down/, _('the network interface is down')],
	[/ModemManager is running but has not taken this modem/, _('ModemManager has not claimed the modem yet; MedveModem is waiting so the modem does not end up with two managers')],
	/* r33: a modem whose AT is fragile (profile radio.at_fragile) */
	[/AT is fragile: it is read once its connection is set up/, _('this modem is sensitive to AT commands: its signal and settings are read once the connection is set up')],
	[/AT is fragile: it is read once ModemManager has probed it/, _('this modem is sensitive to AT commands: its signal and settings are read once ModemManager has finished probing it')],
	[/takes one AT job at a time/, _('the modem takes one AT request at a time: try again in a few seconds')],
	/* netifd's NO_DEVICE: its interface has no device in its settings, or not the one the modem has now; the modem itself
	 * may well be on the USB (the owner, 2026-11-19: «не надо писать no device если на порту он есть») */
	/* netifd has not loaded the protocol (installed after the boot): before NO_DEVICE, which it also says */
	[/netifd has no protocol handler/, _('the router\'s network has not loaded the modem\'s protocol: it was installed after the router started; restart the router')],
	[/netifd: NO_DEVICE/, _('the network interface is not linked to the modem (its device setting does not match the modem)')],
	[/does not answer USSD/, _('the modem\'s firmware does not answer USSD')],
	/* r34.1: a SIM the network took for SMS only, and no answer on LTE (the owner's bench, 2026-12-01) */
	[/registered the SIM for SMS only/, _('the network registered this SIM for SMS only: USSD is not possible on it')],
	[/on LTE a USSD goes through 3G/, _('no answer: on LTE a USSD goes through 3G, and the network did not answer there')],
	[/cost this modem its registration/, _('the last USSD on LTE cost this modem its network registration (the network refused its switch to 3G)')],
	/* r94: the cell lock, the FM350's GTACT and a HiLink's SMS through its web */
	[/cell lock could not be read/, _('this modem\'s cell lock could not be read')],
	[/a technology this modem cannot lock/, _('this modem cannot lock a cell of this kind')],
	[/cell lock is set over the engine's own AT port/, _('the cell lock is set only over the AT port MedveModem works through')],
	[/needs the cell's PCI/, _('this modem locks only to a cell with its PCI')],
	[/Fibocom keeps its own order/, _('Fibocom has no technology priority setting')],
	[/the modem does not offer this combination/, _('the modem does not support this combination of technologies')],
	[/did not answer AT\+GTACT/, _('the modem did not answer AT+GTACT?')],
	[/the modem has no SIM card/, _('there is no SIM card in the modem')],
	/* r30: the SIM slot of a modem MedveModem holds (mgr_simslot.c) */
	[/firmware refused the switch/, _('modem firmware rejected the request')],
	[/did not confirm the new slot/, _('the modem did not confirm the new slot')],
	[/stayed on the other slot/, _('the modem stayed on the previous slot')],
	[/answered ERROR to the slot query/, _('the modem does not report its active slot')],
	[/the answer did not name the slot/, _('modem response does not include a slot number')],
	[/this slot is in use already/, _('this slot is already in use')],
	[/a SIM slot operation of this modem is running/, _('slot switch is already in progress')],
	[/names no SIM slot command/, _('MedveModem does not support SIM slot switching on this modem')],
	/* the last resort (mgr_usbrescue.c, r180) */
	[/the router's own storage \((\S+) on/, _('the router\'s own storage (%s) is on this controller: restarting it would take the system down')],
	[/a mounted disk \((\S+) on (\S+)\)/, _('a disk is mounted from USB (%s): unmount it first, or its data may be lost')],
	[/where (\S+) \(on \S+\) is connected cannot be told/, _('it is unclear which port the disk %s is on: unmount it first')],
	[/the list of mounts could not be read/, _('the list of mounted disks could not be read: restarting the USB is not safe')],
	[/the devices on the controller changed/, _('the devices on the controller changed: look at the list again and confirm')],
	[/the modem is not on a USB controller/, _('the modem is not on a USB controller')],
	[/a rescue is running/, _('a restart of the USB or of the power is already running')],
	[/no such power line/, _('there is no such power line')],
	[/the controller has no driver to unbind/, _('the controller has no driver that can be restarted')],
	[/the modem is not connected/, _('the modem is not connected')],
	[/the modem has no mobile network/, _('the modem has no mobile network: no signal of an operator')],
	[/the modem's SIM card is not usable/, _('the modem\'s SIM card is not usable (locked or rejected)')],
	[/web wants its password/, _('the modem\'s web page wants its password: set it in «Settings» on this page')],
	[/web locked its logins/, _('the modem\'s web page locked its logins for a while')],
	[/last login to the modem's web failed/, _('the last login to the modem\'s web page failed less than 5 minutes ago')],
	[/keeps its SMS behind its own web/, _('this modem keeps its SMS in its own web page: the storage and the SMS centre are set there')],
	[/an SMS request to the modem's web is running/, _('a request to the modem\'s web page is running; try again in a moment')],
	/* the engine's refusals (English, for its log and ubus) the page had shown as they came */
	[/^device not present$/, _('the modem is not plugged in')],
	[/no AT port of it is known/, _('ModemManager does not drive this modem and its AT port is not found: the modem cannot be restarted')],
	[/^ModemManager is probing the modem$/, _('ModemManager is probing the modem now; try again in a few minutes')],
	[/^an AT job is running on this modem$/, _('an AT command is running on this modem; try again in a moment')],
	[/^port is not on this device any more$/, _('the port is no longer on this modem; the engine is rescanning, try again in a moment')],
	[/^another configuration change is being applied$/, _('other settings are being applied now, try again in a few seconds')],
	[/^the modem is not known to the registry$/, _('the engine does not know this modem (unplugged or removed)')],
	[/^QModem gets only the modems it is handed$/, _('QModem gets only the modems MedveModem hands it')],
	[/^not a USB device$/, _('the modem is not a USB device')],
	[/^cannot write the one-entry usbmode config$/, _('the router could not write the switch rule')],
	[/^cannot start the tool$/, _('the switch tool did not start')],
	[/^ports belong to another device$/, _('the ports belong to another modem')],
	[/^several ModemManager objects claim this device$/, _('ModemManager shows this modem several times')],
	[/session restart does not help/, _('a session restart does not help for this modem')],
	[/no platform power-cycle plugin|nor a switchable USB port/, _('the router cannot switch off the modem\'s USB port')],
	[/USB port of this modem cannot be switched off/, _('the modem\'s USB port cannot be switched off')],
	[/has not left the USB bus and come back/, _('the modem has not come up on USB yet')],
	[/QModem has a section for this modem again \(([^)]*)\); its dial may run/, _('QModem has created a section for this modem again (%s) and may connect it itself: MedveModem manages the modem, better delete QModem\'s section in QModem')],
	[/QModem has a section for this modem again \(([^)]*)\)/, _('QModem has created a section for this modem again (%s); MedveModem manages the modem, QModem\'s section does not get in the way')],
	/* a modem moved from ModemManager to MedveModem: ModemManager holds it until the engine lets it go (the owner's T77W968,
	 * 2026-11-27: the engine's English shown under a Russian title) */
	[/ModemManager took a modem configured for native netifd/, _('ModemManager is still holding the control port of a modem now managed by MedveModem. This usually resolves within a minute as MedveModem takes over.')],
	[/QModem owns this modem/, _('QModem manages the modem; use QModem\'s tools')],
	[/frozen by the operator/, _('the modem management is paused: resume it first')],
	[/QModem still has a section for this modem/, _('the modem is set up in QModem (not MedveModem): delete it there or choose “QModem”')],
	[/QModem manages this modem; choose/, _('QModem manages the modem; for MedveModem to take it, choose another way of management')],
	[/QModem kept its section/, _('QModem did not let the modem go')],
	[/QModem's section names an AT port that is not this modem's/, _('QModem\'s settings for this modem name another modem\'s AT port: commands are not sent')],
	[/QModem's helper is busy/, _('QModem is busy, try again in a minute')],
	[/QModem let go of the modem; the bring-up follows/, _('QModem let the modem go; the connection follows as soon as ModemManager takes it')],
	[/the AT port belongs to ModemManager/, _('the AT port is ModemManager\'s')],
	[/no specific profile matches/, _('the model is not known; steps that break the link are unavailable')],
	[/does not declare this level/, _('this step is not provided for this model')],
	[/says this level does not help/, _('this step does not help this model')],
	[/capabilities are not validated/, _('the steps for this model are not tested')],
	[/only bench-validated capabilities run without an operator/, _('only the steps tested on this model run automatically')],
	[/through ModemManager, which does not own/, _('the step runs through ModemManager, but another service manages the modem')],
	[/^manual recovery required after (\d+) failed/, _('a check by hand is needed: failed attempts in a row: %s')],
	[/^cooling down for (\d+) s/, _('a pause after an error, %s s left')],
	[/^(\d+) modem resets in the last 24 hours did not help/, function(n) { return N_(+n, 'the modem was reset %d time in 24 h without success, the next attempt is later', 'the modem was reset %d times in 24 h without success, the next attempt is later').format(+n); }],
	[/^(\d+) disruptive recoveries in the last 5 minutes/, _('the limit of steps that break the link is reached (in 5 min: %s)')],
	[/another recovery is running/, _('another recovery is running')],
	[/a recovery is running on this modem/, _('a recovery step runs on the modem; try again later')],
	[/an eSIM operation holds this modem/, _('the modem is busy with an eSIM operation; try again later')],
	[/^a bring-up is running$/, _('the modem is being brought up; try again later')],
	[/a configuration change is being applied/, _('settings changes are being applied; try again later')],
	[/the modem has no network interface yet/, _('the modem has no network interface yet: press “Save and connect”')],
	[/netifd did not take the request/, _('the network service (netifd) did not take the request')],
	[/QModem owns this modem; its SMS/, _('QModem manages the modem; SMS are in QModem\'s interface')],
	[/need ModemManager or an AT port of the engine/, _('SMS and USSD work through ModemManager or through the modem\'s AT port, and this modem has neither')],
	[/exchange is running on this modem's AT port/, _('the modem\'s AT port is busy with another SMS/USSD exchange; try again in a few seconds')],
	[/the message is in the modem's storage and the AT port/, _('the message is in the modem\'s storage, and the AT port is unavailable now')],
	[/does not fit 16 parts/, _('the text is longer than 16 SMS parts')],
	[/^the AT port: /, _('the AT port is unavailable:')],
	[/USSD not supported by the network or the modem/, _('USSD is not supported by the network or the modem')],
	[/the network ended the session/, _('the network ended the session')],
	[/the modem refused the request/, _('the modem refused the request')],
	[/the modem did not list its messages over AT/, _('the modem did not list its messages over AT')],
	[/^the number:/, _('number: only digits and “+” at the start, 3 to 20 digits')],
	[/^the text:/, _('text: 1 to 1600 bytes, without control characters')],
	[/does not fit ModemManager's request/, _('the message does not fit ModemManager\'s request')],
	[/a message is being sent/, _('a message is already being sent from the modem')],
	[/a message is being deleted/, _('the message is already being deleted')],
	[/the messages are being read/, _('the messages are being read; try again in a second')],
	[/too many SMS/, _('too many SMS/USSD tasks at once')],
	[/^the code:/, _('code: digits, “*”, “#” and “+”, 2 to 32 characters')],
	[/^the reply:/, _('reply: up to 64 printable characters, without quotes')],
	[/a USSD request is running/, _('a USSD request is already running')],
	[/the AT port belongs to ModemManager/, _('this modem\'s AT port is ModemManager\'s; the console is unavailable (through ModemManager: mmcli)')],
	[/QModem owns this modem's AT ports/, _('QModem manages the modem\'s AT ports')],
	[/no AT port is known/, _('modem AT port is unknown: Settings → AT port → “Find the AT port” (Detailed view)')],
	[/^identity writes are never sent/, _('identifiers (IMEI and so on) are never written')],
	[/^modem restarts belong to the recovery ladder/, _('a modem restart only as a recovery step on the “Diagnostics” tab')],
	[/^composition changes run only as a validated recipe/, _('a USB composition change only by a tested recipe, not from the console')],
	[/^denied by the hazard list/, _('the command is on the hazard list; the “Detailed” level does not lift it')],
	[/^dial, online and prompting commands/, _('dial (ATD) and prompting commands (“>”) do not run from the console')],
	[/^one printable line only/, _('only one line of printable characters')],
	[/^the PIN: 4 to 8 digits/, _('the PIN: 4 to 8 digits')],
	[/^the new PIN: 4 to 8 digits/, _('the new PIN: 4 to 8 digits')],
	[/^the PUK: exactly 8 digits/, _('the PUK: exactly 8 digits')],
	[/^one PIN try left/, _('one PIN try left')],
	[/^one PUK try left/, _('one PUK try left')],
	[/^no tries left/, _('no tries left')],
	[/^the SIM is locked by its PUK/, _('the SIM card is locked: the PUK and a new PIN are needed')],
	[/^the SIM asks for its PIN, not its PUK/, _('the SIM card asks for its PIN, not its PUK')],
	[/^the SIM asks for neither/, _('the SIM card asks for neither the PIN nor the PUK any more')],
	[/^the SIM is unlocked through ModemManager/, _('the SIM card is unlocked through ModemManager, and it does not manage this modem')],
	[/^ModemManager reports no SIM/, _('ModemManager does not see the SIM card in the modem')],
	[/^no SIM card in the modem: a reset brings none/, _('No SIM card in the modem — a reset will not help')],
	[/^the modem reports no SIM card$/, _('the modem reports no SIM card')],
	[/^an unlock of this SIM is running/, _('an unlock of this SIM card is already running')],
	[/^too many unlocks are running/, _('too many unlocks are running')],
	[/^cannot start mmcli/, _('mmcli could not be started')],
	[/^no answer from ModemManager in time/, _('ModemManager did not answer in time')],
	[/IncorrectPassword|Incorrect password/, _('wrong code')],
	/* why a session cannot be set up (netcfg.c): what to do, not the engine's words (an FM350 tester, r135) */
	[/backend native: the modem has no network device/, _('MedveModem cannot connect the modem itself: the modem has no network interface, its network driver is not loaded. Install it in “Drivers and services” on the “Diagnostics” tab (an FM350 needs kmod-usb-net-rndis), then choose “Automatically”.')],
	[/backend native: the modem's AT port is not known yet/, _('MedveModem cannot connect this modem yet: AT port not found. Wait a minute or click “Find the AT port” in Settings → AT port (Detailed view).')],
	[/backend native: no QMI\/MBIM control port and no AT dial recipe/, _('MedveModem cannot connect this modem itself: it has no QMI/MBIM control port and its profile has no AT dial. Choose “Automatically”.')],
	/* netifd's protocol handler gave up (session.reason): ModemManager's failure in words (an LN960 without its SIM, r135) */
	[/gave up; netifd: MM_FAILED_REASON_SIM_MISSING/, _('ModemManager does not see a SIM card in the modem; the connection waits for one')],
	[/gave up; netifd: MM_FAILED_REASON_UNLOCK_REQUIRED/, _('the SIM card is locked with a PIN code: enter it on the “Settings” tab')],
	[/gave up; netifd: MM_FAILED_REASON_SIM_ERROR/, _('ModemManager reports a SIM card error')],
	[/the protocol handler gave up; netifd: (.+)$/, _('the connection was given up by the network service: %s')],
	[/netifd does not know the session's interface/, _('the modem\'s interface is gone from the network settings: “Connect” creates it again')],
	[/^not an AT command/, _('not an AT command (it must start with AT)')],
	[/^empty or longer than 512/, _('empty or longer than 512 characters')],
	[/^a template: the value in <>/, _('a template: the value in <> is yours to choose')],
	[/^documentation only: a dangerous command/, _('for reference only: a dangerous command')],
	[/the same kind of AT job is already running/, _('the console is already running a command on this modem')],
	[/the port did not answer in time/, _('the port did not answer in time')],
	[/^no answer to (.+) within (\d+) ms$/, _('the modem did not answer within the time given (the port may be the wrong one: «Settings» → «AT port»)')],
	[/^busy/, _('the port is busy with another task')],
	[/the port is held by another program[:,]\s*(.+)$/, _('the port is busy with another program: %s; MedveModem does not touch it')],
	[/no answer from the network in time/, _('the network did not answer in time')],
	/* a ZTE stick's web (websig.c, r71) */
	[/takes messages and does not send them/, _('this modem cannot send SMS through its web interface')],
	[/the network did not take the message/, _('the network did not accept the SMS')],
	[/gave no clear answer: the code may have been sent/, _('the modem gave no clear answer: the USSD request may have been sent')],
	[/ModemManager did not answer in time/, _('ModemManager did not answer in time')],
	[/ModemManager did not list the messages/, _('ModemManager did not list the messages')],
	[/not attached/, _('the modem is not connected')],
	[/ModemManager has not taken the modem back/, _('ModemManager has not taken the modem back')],
	[/the session is not connected again/, _('the connection is not restored')],
	[/not all ports of the modem are back/, _('not all the modem\'s ports are back')],
	[/no discovery pass since/, _('the USB rescan failed')],
	[/ModemManager has not been read/, _('ModemManager\'s state is not received yet')],
	[/not usable yet/, _('ModemManager found the modem, but it is not ready yet')],
	[/holds no modem object/, _('ModemManager runs, but did not find the modem')],
	[/^ModemManager does not take the modem after a port report and a USB reset/, _('ModemManager does not take the modem even after a USB reset: see its log (logread -e ModemManager); a modem in MBIM may come up in the QMI USB composition')],
	[/every level of the ladder was tried/, _('all steps ran without result; a check by hand is required')],
	[/control channel is hung: unplug the modem/, _('the modem\'s control channel is hung: unplug the modem or switch the router off at the socket for 15–20 s')],
	[/^registration denied/, _('registration denied: the SIM card is blocked, there is no roaming, or the modem\'s firmware is for another region')],
	[/^carrier restriction/, _('reconnecting did not help: check the balance, the traffic limit and the operator\'s network')],
	[/configuration finding is reported/, _('setup is needed; a restart will not fix it')],
	[/SIM problem is reported/, _('a SIM card error; a restart will not fix it')],
	/* radio settings, stage 2 */
	[/does not offer this combination of technologies/, _('ModemManager does not offer this combination of technologies for this modem')],
	[/a band the modem does not have/, _('the modem does not support the chosen band')],
	[/^read the settings first/, _('the modem\'s settings could not be read: press “Refresh” in the “Network” card and try again')],
	[/radio settings is still running/, _('the previous change has not finished yet')],
	[/the connection did not come back in (\d+) s/, _('the internet through the modem did not come back in %s s')],
	[/taken back by the operator/, _('by your command')],
	[/the change was refused/, _('the modem refused the change, the previous settings are written')],
	/* r34.1: bands ModemManager took that never reached the modem (read back, written twice) */
	[/the modem kept others/, _('ModemManager accepted the bands, but the modem kept the previous ones')],
	[/answered OK but kept its settings/, _('the modem answered OK, but its settings stayed as they were')],
	[/keep at least one band of each kind/, _('keep at least one band of each kind (LTE, 5G, 3G)')],
	[/QModem sets the allowed technologies only/, _('QModem does not set a technology priority')],
	[/mode_pref has no preferred/, _('Quectel has no technology priority setting')],
	[/Quectel: name the bands/, _('for Quectel mark the bands explicitly')],
	[/dialect is not done yet/, _('changing the settings is not done for this model yet')],
	[/generation \(QCFG\) is read only/, _('the change is not done for this Quectel generation yet')],
	[/could not be undone/, _('the change could not have been undone, so it was not made')],
	[/refused the old settings/, _('the modem refused the previous settings')],
	[/the rollback could not start/, _('the rollback did not start')]
];
function why(line) {
	var t = words(line).replace(/^L\d+: /, ''), m;
	for (var i = 0; i < WHY.length; i++)
		if ((m = WHY[i][0].exec(t))) return typeof WHY[i][1] === 'function' ? WHY[i][1](m[1]) : WHY[i][1].format(m[1] || '');
	return t;
}

/*
 * The fast read (r57, the owner 2026-12-15: for aiming an antenna, finding the chain that fell off): the engine's lease
 * (`aim`, mgr_aim.c) on one modem, renewed every 3 s while it lasts, and the page's refresh at the same step. aim is the
 * view's rpc call (id, action, ttl_s); tick refreshes the page; said(state) tells the page where it is.
 */
function fastRead(aim, id, tick, said) {
	var fr = { on: false, until: 0, timer: null, why: '' };
	function done() {
		if (fr.timer) window.clearTimeout(fr.timer);
		fr.timer = null;
		fr.on = false;
		if (said) said(fr);
	}
	function step() {
		fr.timer = null;
		if (!fr.on) return;
		if (Date.now() >= fr.until) { fr.stop(); return; }
		Promise.resolve(aim(id, 'poll', 30)).then(function(r) {
			if (!fr.on) return;
			if (!r || r.active === false) { fr.why = (r && r.reason) || ''; done(); return; }
			return tick();
		}, function() {}).then(function() {
			if (fr.on) { if (said) said(fr); fr.timer = window.setTimeout(step, 3000); }
		});
	}
	fr.start = function(seconds) {
		fr.why = '';
		return Promise.resolve(aim(id, 'start', 30)).then(function(r) {
			if (!r || !r.ok) { fr.why = (r && (r.reason || r.result)) || _('no answer'); done(); return r; }
			fr.on = true;
			fr.until = Date.now() + seconds * 1000;
			if (said) said(fr);
			if (!fr.timer) fr.timer = window.setTimeout(step, 3000);
			return r;
		}, function() { fr.why = _('no answer'); done(); });
	};
	fr.stop = function() {
		var was = fr.on;
		done();
		return was ? Promise.resolve(aim(id, 'stop', 0)).catch(function() {}) : Promise.resolve();
	};
	fr.left = function() { return Math.max(0, Math.round((fr.until - Date.now()) / 1000)); };
	return fr;
}


function chanHistDur(sec) {
	var n = Math.max(0, Math.round(Number(sec) || 0));
	if (n < 60) return _('%d s').format(n);
	var m = Math.floor(n / 60), h = Math.floor(m / 60);
	if (h < 1) return _('%d min').format(m);
	return m % 60 ? _('%d h %d min').format(h, m % 60) : _('%d h').format(h);
}

var CHANHIST_SW_WHY = {
	no_answer: _('no answer'),
	limited: _('restricted by operator'),
	pin: _('pinned'),
	manual: _('manual'),
	gone: _('connection lost'),
	failback: _('returned'),
	quota: _('SIM data cap')
};

var CHANHIST_WL_WHY = {
	auto_limited: _('operator whitelist detected'),
	manual: _('by operator'),
	carrier_ok: _('full internet restored'),
	disabled: _('disabled in settings')
};

/* the kernel's and the probe's English words under a drop (the owner, 2026-12-21: «пересадка англ статуса») */
var CHANHIST_DETAIL = {
	'network unreachable': _('network unreachable'), 'no answer': _('no answer'), 'connection timed out': _('no answer in time'),
	'no such device': _('disconnected from USB'), 'connection refused': _('connection refused'), 'host unreachable': _('host unreachable'), 'no route to host': _('host unreachable')
};
function chanHistWhy(w) {
	var k = String(w || '').trim();
	if (/^not the internet: /.test(k) || k === 'intercepted') return reachError(k === 'intercepted' ? 'not the internet: ' : k);
	return CHANHIST_SW_WHY[k.replace(/-/g, '_')] || CHAIN_WHY[k] || CHANHIST_DETAIL[k.toLowerCase()] || k;
}
/* a contact's section has a name of its own: an unnamed one answers to its place in the file, and the SMS recipients lost it when
 * anything above it came or went (the owner, r69 2026-12-22); as files/usr/libexec/medvemodem/contact-names makes them */
function contactId() {
	return 'c_' + ('000000000' + Math.floor(Math.random() * 0xffffffffff).toString(16)).slice(-10);
}
/* a modem named as its card names it, when the page knows the card: never «Generic Mobile Broadband Adapter» */
function chanHistName(nameOf, dev, name) {
	return (nameOf && nameOf(dev, name)) || name || dev || '?';
}

/* own: the row stands under its channel's heading, which names the modem already; words: the reasons apart, for columns */
function chanHistRow(e, nameOf, own) {
	var t = e.t ? new Date(e.t * 1000).toLocaleString(LANG) : '—';
	var dur = e.duration_s ? chanHistDur(e.duration_s) : '';
	if (e.kind === 'switch') {
		var why = CHANHIST_SW_WHY[e.reason] || e.reason || '';
		/* «priority» was the engine's word for the operator's own order */
		var det = ['down', 'pin', 'priority', e.reason].indexOf(e.detail) >= 0 ? '' : chanHistWhy(e.detail);
		if (det && det !== why) why = why ? why + ' (' + det + ')' : det;
		return { time: t, event: chanHistName(nameOf, e.from_dev, e.from_name) + ' → ' + chanHistName(nameOf, e.to_dev, e.to_name), reason: why };
	}
	if (e.kind === 'wlmode') {
		var on = e.action === 'on';
		var ev = on ? _('Whitelist mode enabled') : _('Whitelist mode disabled');
		var parts = [];
		if (CHANHIST_WL_WHY[e.reason]) parts.push(CHANHIST_WL_WHY[e.reason]);
		else if (e.reason) parts.push(e.reason);
		if (e.server) parts.push(_('server: %s').format(e.server));
		if (e.signals && e.signals !== e.reason) parts.push(e.signals);
		if (!on && dur) parts.push(_('lasted %s').format(dur));
		else if (on && e.ongoing && dur) parts.push(_('ongoing %s').format(dur));
		return { time: t, event: ev, reason: parts.join(' · ') };
	}
	if (e.kind === 'outage') {
		var ev2 = e.recovered ? _('No internet (restored)') : _('No internet');
		var p2 = [];
		if (dur) p2.push(e.ongoing ? _('ongoing %s').format(dur) : dur);
		if (e.last_name || e.last_dev) p2.push(_('last alive: %s').format(chanHistName(nameOf, e.last_dev, e.last_name)));
		if (e.recovered_name || e.recovered_dev) p2.push(_('back: %s').format(chanHistName(nameOf, e.recovered_dev, e.recovered_name)));
		return { time: t, event: ev2, reason: p2.join(' · ') };
	}
	if (e.kind === 'recovery') {
		var rs = (STAGES[e.level] || [e.level])[0], rw = e.state === 'stopped' ? _('did not help: %s').format(backStop(e.at)) :
			e.state === 'unused' ? _('the connection is off') : typeof e.internet_s === 'number' ? _('the internet is back in %s').format(chanHistDur(e.internet_s)) : _('helped');
		return { time: t, event: own ? rs : chanHistName(nameOf, e.dev, e.name) + ': ' + rs, reason: rw };
	}
	if (e.kind === 'service') {
		return { time: t, event: _('Service was not running'), reason: dur ? _('offline %s').format(dur) : '' };
	}
	/* kind === 'channel' */
	var nm = chanHistName(nameOf, e.dev, e.name);
	var lim = e.state === 'limited';
	var ev3 = own ? (e.recovered ? (lim ? _('Whitelist lifted') : _('Dropped and returned')) : (lim ? _('Whitelist only') : _('No answer'))) :
		e.recovered ? (lim ? _('%s: whitelist lifted').format(nm) : _('%s: dropped and returned').format(nm)) :
		(lim ? _('%s: whitelist only').format(nm) : _('%s: no answer').format(nm));
	var p3 = [], span = dur ? (e.ongoing ? _('ongoing %s').format(dur) : dur) : '';
	if (span && !own) p3.push(span);
	var w1 = chanHistWhy(e.reason), w2 = chanHistWhy(e.detail);
	/* «no answer» beside «disconnected from USB» says less than it: under the heading the detail alone */
	if (w1 && !(own && w2)) p3.push(w1);
	if (w2 && (own || w2 !== w1)) p3.push(w2);
	return { time: t, event: ev3, span: span, reason: p3.join(' · ') };
}

function chanHistSummary(sum, nameOf) {
	if (!sum) return [];
	var pills = [];
	pills.push(_('No internet: %s (%d)').format(chanHistDur(sum.no_internet_s || 0), Number(sum.no_internet_count) || 0));
	pills.push(_('Whitelist mode: %s').format(chanHistDur(sum.wlmode_s || 0)));
	pills.push(_('On backup: %s').format(chanHistDur(sum.backup_s || 0)));
	if (sum.service_down_s > 0)
		pills.push(_('Service offline: %s').format(chanHistDur(sum.service_down_s)));
	var out = [E('ul', { 'class': 'mm-chanhist-sum' }, pills.map(function(p) { return E('li', {}, p); }))];
	var chs = list(sum.channels);
	/* a row a modem: its name, how long it was up, its drops (the owner, 2026-12-21: «в кучу все модемы одной строкой
	 * не читается») */
	if (chs.length)
		out.push(E('div', { 'class': 'mm-tablewrap' }, E('table', { 'class': 'mm-table mm-chanhist-ch' }, [
			E('thead', {}, E('tr', {}, [E('th', {}, _('Modem')), E('th', { 'class': 'num' }, _('Time connected')), E('th', { 'class': 'num' }, _('Drops'))])),
			E('tbody', {}, chs.map(function(c) {
				var pct = typeof c.up_pct === 'number' ? num(c.up_pct, c.up_pct >= 99.95 ? 0 : 1) + ' %' : '—';
				return E('tr', {}, [E('td', {}, chanHistName(nameOf, c.dev, c.name)), E('td', { 'class': 'num' }, pct),
					E('td', { 'class': 'num' }, String(Number(c.drops) || 0))]);
			}))])));
	return out;
}

/* the cards of a tab in the operator's order, kept in this browser per tab for every modem (the owner, 2026-11-24: «передвигать
 * вверх вниз и запоминать в браузере»). A tab's top-level card, or a row of two (mm-grid2), moves as one; what is not a card
 * (notes, banners) keeps its place. A card the saved order does not name (a new version's) stays after the card it follows
 * by default. */
function orderKey(n) {
	if (n.mmKey) return n.mmKey;
	if (!n.classList || !n.classList.contains('mm-grid2')) return null;
	var ks = Array.prototype.filter.call(n.children, function(c) { return c.mmKey; }).map(function(c) { return c.mmKey; });
	return ks.length ? ks.join('+') : null;
}
function orderSaved(name) {
	try { var v = JSON.parse(localStorage.getItem('mm:order:' + name) || 'null'); return Array.isArray(v) ? v : null; } catch (e) { return null; }
}
function orderMerge(dflt, saved) {
	if (!saved) return dflt.slice();
	var out = saved.filter(function(k, i) { return dflt.indexOf(k) >= 0 && saved.indexOf(k) === i; });
	dflt.forEach(function(k, i) {
		if (out.indexOf(k) >= 0) return;
		var at = 0;
		for (var j = i - 1; j >= 0; j--) { var p = out.indexOf(dflt[j]); if (p >= 0) { at = p + 1; break; } }
		out.splice(at, 0, k);
	});
	return out;
}
function orderPanel(name, panel) {
	var kids = Array.prototype.slice.call(panel.children), items = {}, slots = [], dflt = [];
	kids.forEach(function(n, i) { var k = orderKey(n); if (k && !items[k]) { items[k] = n; slots.push(i); dflt.push(k); } });
	if (dflt.length < 2) return;
	var place = function(order) {
		var seq = kids.slice();
		order.forEach(function(k, i) { seq[slots[i]] = items[k]; });
		seq.forEach(function(n) { panel.appendChild(n); });
		panel.appendChild(bar);
	};
	var current = function() { return Array.prototype.map.call(panel.children, orderKey).filter(function(k) { return k && items[k]; }); };
	var shown = function(n) { return !n.hidden && (!n.mmKey ? Array.prototype.some.call(n.children, function(c) { return c.mmKey && !c.hidden; }) : true); };
	var save = function(order) {
		try { if (order.join('|') === dflt.join('|')) localStorage.removeItem('mm:order:' + name); else localStorage.setItem('mm:order:' + name, JSON.stringify(order)); }
		catch (e) { /* no storage: the order holds for this view */ }
		reset.hidden = order.join('|') === dflt.join('|');
	};
	var move = function(k, by) {
		var order = current(), i = order.indexOf(k), j = i + by;
		while (j >= 0 && j < order.length && !shown(items[order[j]])) j += by;	/* a hidden card is passed over */
		if (i < 0 || j < 0 || j >= order.length) return;
		order.splice(i, 1); order.splice(j, 0, k);
		place(order); save(order);
	};
	Object.keys(items).forEach(function(k) {
		var n = items[k], secs = n.mmKey ? [n] : Array.prototype.filter.call(n.children, function(c) { return c.mmKey; });
		secs.forEach(function(sec) {
			var row = sec.querySelector('.mm-sec-h > .mm-row');
			if (!row) return;
			row.insertBefore(E('span', { 'class': 'mm-row mm-move' }, [
				E('button', { type: 'button', 'class': 'mm-btn is-quiet mm-move-up', title: _('Move up: %s').format(sec.mmTitle),
					'aria-label': _('Move up: %s').format(sec.mmTitle), click: function(ev) { ev.stopPropagation(); move(k, -1); } }, '↑'),
				E('button', { type: 'button', 'class': 'mm-btn is-quiet mm-move-down', title: _('Move down: %s').format(sec.mmTitle),
					'aria-label': _('Move down: %s').format(sec.mmTitle), click: function(ev) { ev.stopPropagation(); move(k, 1); } }, '↓')]), row.firstChild);
		});
	});
	var edit = E('button', { type: 'button', 'class': 'mm-link mm-order-edit', 'aria-pressed': 'false', click: function() {
		var on = !panel.classList.contains('mm-ordering');
		panel.classList.toggle('mm-ordering', on);
		edit.setAttribute('aria-pressed', String(on));
		edit.textContent = on ? _('Finish ordering') : _('Change the order');
	} }, _('Change the order'));
	var reset = E('button', { type: 'button', 'class': 'mm-link mm-order-reset', hidden: '', click: function() { place(dflt); save(dflt); } }, _('Restore the order'));
	var bar = E('p', { 'class': 'mm-row mm-faint mm-order-bar' }, [edit, reset]);
	var order = orderMerge(dflt, orderSaved(name));
	place(order);
	reset.hidden = order.join('|') === dflt.join('|');
}

return baseclass.extend({
	verCmp: verCmp, reloadPastCache: reloadPastCache, versionBar: versionBar,
	orderPanel: orderPanel,
	fastRead: fastRead,
	smsLinked: smsLinked, smsMatches: smsMatches, smsCode: smsCode, copyText: copyText, smsOperator: smsOperator,
	busy: busy, speedErr: speedErr,
	toast: toast, recoveryNotes: recoveryNotes, execLong: execLong, staleWarn: staleWarn,
	ownerBadgesEnabled: ownerBadgesEnabled, ownerBadgeInfo: ownerBadgeInfo, setOwnerBadge: setOwnerBadge,
	VERSION: VERSION, causeWords: causeWords, wireName: wireName, plural: plural, LANG: LANG, langArg: langArg, langCode: langCode, num: num, CHAIN_LINKS: CHAIN_LINKS, CHAIN_WHY: CHAIN_WHY, dnsDetail: dnsDetail, reachError: reachError, chainLine: chainLine,
	text: text,
	failText: failText,
	duration: duration,
	bytes: bytes,
	TECH_WORDS: TECH_WORDS,
	techWords: techWords,
	techExact: techExact,
	WHY: WHY, why: why, REASONS: REASONS, STAGES: STAGES, EVENTS: EVENTS, FOLLOW_WHAT: FOLLOW_WHAT, WHO: WHO, eventWords: eventWords, RESULTS: RESULTS,
	TECH: TECH,
	signalIcon: signalIcon, signalPct: signalPct,
	CUTS: CUTS,
	cutsOf: cutsOf,
	zoneOf: zoneOf,
	fillOf: fillOf,
	sinrOf: sinrOf,
	OPS: OPS,
	opBadge: opBadge,
	atAsMm: atAsMm, phoneAsMm: phoneAsMm, phoneBattery: phoneBattery, phoneLine: phoneLine,
	protoOf: protoOf,
	LEVELS: LEVELS,
	LEVEL_HINT: LEVEL_HINT,
	level: level,
	setLevel: setLevel,
	CHEV: CHEV,
	chev: chev,
	pageHead: pageHead,
	list: list,
	ncRows: ncRows, ncSummary: ncSummary, ncTable: ncTable, NC_ERROR: NC_ERROR, ncCell: ncCell, ncName: ncName,
	dnsRows: dnsRows, dnsSummary: dnsSummary, dnsTable: dnsTable, WL_DNS: WL_DNS, dnsWhitelist: dnsWhitelist,
	privacy: privacy,
	secret: secret,
	barsNode: barsNode,
	setBars: setBars,
	TONE_PILL: TONE_PILL,
	secOpen: secOpen,
	tabsHint: tabsHint,
	section: section,
	OPS: OPS,
	profileTitle: profileTitle,
	knownLess: knownLess, modemMenu: modemMenu, connectNeed: connectNeed, forgetWords: forgetWords, unsavedWords: unsavedWords,
	checkState: checkState, reachStale: reachStale, roleKey: roleKey, protoMismatch: protoMismatch, protoMismatchText: protoMismatchText,
	NEW_MODEM_ISSUE: NEW_MODEM_ISSUE,
	tempOf: tempOf,
	tempCommand: tempCommand,
	tempCommands: tempCommands,
	tempAsk: tempAsk,
	tempPrefs: tempPrefs,
	tempRecord: tempRecord,
	tempChart: tempChart,
	TEMP_EVERY_S: TEMP_EVERY_S,
	cacheGet: cacheGet,
	cacheSet: cacheSet,
	secRemember: secRemember,
	backStop: backStop, backWords: backWords, contactId: contactId, chanHistDur: chanHistDur, chanHistName: chanHistName, chanHistRow: chanHistRow, chanHistSummary: chanHistSummary,
	dismissible: dismissible, bannerShow: bannerShow, dismissedFor: dismissedFor, undismiss: undismiss
});
