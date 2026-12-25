'use strict';
'require view';
'require uci';
'require medvemodem.botcommon as bc';

/*
 * «Telegram-бот» → «Обзор» (r85): what the bot does now, read only, and
 * the three actions that do not change its settings. The first setup is «Мастер настройки», the settings «Настройки».
 */
var el = bc.el, txt = bc.txt, row = bc.row, indicator = bc.indicator, uciGet = bc.uciGet, calls = bc.calls;

return view.extend({
	load: function() {
		return Promise.all([uci.load('medvemodem-bot').then(function() { return true; }, function() { return false; }), bc.readAll()]);
	},

	refresh: function() {
		var self = this;
		if (this.busy) return Promise.resolve();
		this.busy = true;
		this.refreshButton.disabled = true;
		return bc.readAll().then(function(st) { self.apply(st); return self.routesRefresh(); }).finally(function() {
			self.busy = false;
			self.refreshButton.disabled = false;
		});
	},

	apply: function(st) {
		var self = this, bot = st.bot, q = st.queue, t = st.transport, tls = st.tls;
		var enabled = bc.bool(uciGet('main', 'enabled')), admin = uciGet('primary', 'user_id'), done = bc.setupDone(st);
		this.running = !!bot.running;
		/* a direct call that reached a fake-IP went through the router's tunnel: «direct» would be untrue (the owner, 2026-12-21) */
		this.tunnel = !!(t && ((t.poll && t.poll.tunnel === true) || (t.send && t.send.tunnel === true)));
		if (bot.running)
			/* the service named only when it is not running: «работает … служба: работает» said one thing twice (the owner, 2026-12-21) */
			this.botState.set(bot.engine === 'ok' ? 'ok' : 'warn', _('online') + (bot.username ? ' · @' + bot.username : '') + ' · ' +
				_('modems: %s').format(txt(bot.modems, '0')) + (bot.engine === 'ok' ? '' : ' · ' + _('MedveModem service: %s').format(
					txt(({ offline: _('not running'), starting: _('starting') })[bot.engine], _('unknown')))));
		else if (enabled && bot.unanswered === 'timeout') {
			/* busy on its own call to the engine: asked again, not called dead (HANDOFF 199 item 10) */
			this.botState.set('wait', _('running, but busy (timed out); retrying in 15 s'));
			window.clearTimeout(this.again);
			this.again = window.setTimeout(function() { if (!document.hidden) self.refresh(); }, 15000);
		} else if (enabled)
			this.botState.set('bad', _('enabled, not responding — click "Restart bot"'));
		else
			this.botState.set('off', _('disabled', 'bot state'));
		if (!bot.running && bot.unanswered !== 'timeout') this.explain();
		this.tokenState.set(done.token ? 'ok' : 'off', done.token ? _('saved') : _('not set'));
		this.adminState.set(admin ? 'ok' : 'off', admin ? _('assigned (ID %s)').format(admin) : _('not assigned'));
		/* the overview says what needs a look, the rest stays quiet (the owner, 2026-12-20: «статус бота перегружен»):
		   token and administrator only while missing, one Telegram line when commands and sending go the same way, the
		   certificates and the queue only when something is wrong with them */
		this.tokenRow.hidden = !!done.token;
		this.adminRow.hidden = !!admin;
		var poll = bc.safe(t.poll), send = bc.safe(t.send);
		var same = poll.state === 'ok' && send.state === 'ok' && poll.tier === send.tier && poll.tunnel === send.tunnel;
		/* two ways: a row each (the owner, r69 2026-12-22: both in one line were text noise). The lamp says it works, the words
		   the way alone or, when it fails, the failure alone («зачем столько»); the rest is in the title, a conflict in its note */
		var one = !bot.running && !poll.state || same;
		var way = function(lamp, info, polling) {
			var ok = info.state === 'ok';
			lamp.set(ok ? 'ok' : bot.running ? 'bad' : 'off', ok ? bc.routeMessage(info.tier, info.tunnel) : bc.routeState(info.state));
			lamp.title = bc.routeInfo(info, polling);
		};
		this.pollRow.firstChild.textContent = one ? _('Telegram') : _('Commands');
		this.sendRow.hidden = one;
		if (!bot.running && !poll.state) { this.pollState.set('off', _('bot not running')); this.pollState.title = ''; }
		else { way(this.pollState, poll, true); way(this.sendState, send, false); }
		this.tlsRow.hidden = !!tls.ok;
		this.tlsState.set(tls.ok ? 'ok' : 'bad', tls.ok ? _('router certificates and system clock OK') : _('check failed: %s').format(txt(tls.code, _('no answer'))));
		this.queueRow.hidden = !(Number(q.pending) || Number(q.inflight) || Number(q.uncertain) || Number(q.dropped_info) || q.persistence_error);
		this.conflictNote.hidden = !(Number(bc.safe(t.poll).conflicts) > 0);
		this.queueState.textContent = _('queued: %s · sending: %s · unconfirmed: %s · dropped: %s').format(txt(q.pending, '0'), txt(q.inflight, '0'),
			txt(q.uncertain, '0'), txt(q.dropped_info, '0')) + (q.persistence_error ? ' · ' + _('cannot write queue to /tmp!') : '');
		var show = bc.bool(uciGet('main', 'allow_sms_content')), fwd = show && bc.bool(uciGet('main', 'sms_forward')), ctl = bc.bool(uciGet('main', 'allow_control'));
		this.smsState.set(show || ctl ? 'ok' : 'off', _('SMS: %s').format(!show ? _('not shown') : fwd ? _('forwarded') : _('on request')) + ' · ' +
			_('modem management: %s').format(ctl ? _('allowed') : _('view only')));
		/* the first setup, not finished: said on top, with the way to it */
		this.setupNote.hidden = !done.left;
		this.setupWords.textContent = _('Initial setup incomplete (%s of 4 steps remaining).').format(done.left);
	},

	/* the bot's routes with their checks (audit R02, 11.3): what it uses for commands and for sending, each checkable */
	routesRefresh: function() {
		var self = this;
		return calls.routes().then(function(r) {
			r = typeof r === 'object' && r ? r : {};
			var groups = Object.create(null), keys = [];
			[['poll', _('Commands')], ['send', _('Sending')]].forEach(function(k) {
				(Array.isArray(r[k[0]]) ? r[k[0]] : []).forEach(function(x) {
					if (!x || !x.name) return;
					/* A route is the same only when its identity and transport match. Never merge check results. */
					var key = JSON.stringify([x.name, x.kind || '', !!x.auth]);
					if (!groups[key]) { groups[key] = { name: x.name, title: x.title, kind: x.kind, auth: x.auth, roles: {} }; keys.push(key); }
					groups[key].roles[k[0]] = x;
				});
			});
			/* the table holds still while checks run (the owner, 2026-11-16: «дергается в процессе проверок таблица прокси и
			   модемов»): the rows in the order first seen, an opened check stays open across the redraws, fixed columns */
			self.routeOrder = (self.routeOrder || []).filter(function(k) { return groups[k]; });
			keys.forEach(function(k) { if (self.routeOrder.indexOf(k) < 0) self.routeOrder.push(k); });
			keys = self.routeOrder.slice();
			/* rows and checks are kept and updated in place (the owner, 2026-12-20: the table still jumped while a check
			   ran): a redraw changes the words, never the elements, so an opened check and the layout stay put */
			var cache = self.rowCache || (self.rowCache = {});
			var rows = keys.map(function(key) {
				var g = groups[key], active = !!((g.roles.poll && g.roles.poll.current) || (g.roles.send && g.roles.send.current));
				var c = cache[key];
				if (!c) {
					c = cache[key] = { tr: el('tr'), name: el('td', { 'data-title': _('Route') }), kind: el('td', { 'data-title': _('Kind') }),
						cells: [el('td', { 'data-title': _('Commands') }), el('td', { 'data-title': _('Sending') })], roles: {} };
					c.tr.replaceChildren(c.name, c.kind, c.cells[0], c.cells[1]);
				}
				c.tr.className = active ? 'is-current' : '';
				var viaTunnel = g.kind === 'direct' && !!self.tunnel;
				c.name.textContent = bc.routeMessage(g.name, viaTunnel, g.title) + (active ? ' · ' + _('in use') : '');
				c.kind.textContent = (viaTunnel ? _('router tunnel') : (bc.KIND_WORDS[g.kind] || g.kind || '—')) + (g.auth ? ' · ' + _('authenticated') : '');
				['poll', 'send'].forEach(function(role, n) {
					var x = g.roles[role], k = c.roles[role];
					if (!x) {
						if (k || !c.cells[n].firstChild) { c.cells[n].replaceChildren(el('span', { 'class': 'mmb-role-empty' }, ['—'])); delete c.roles[role]; }
						return;
					}
					if (!k) {
						k = c.roles[role] = { lamp: indicator(), full: el('div', { 'class': 'mmb-check-full' }),
							button: el('button', { type: 'button', 'class': 'btn cbi-button-action mmb-probe' }, [_('Check')]) };
						k.summary = el('summary', {}, [k.lamp]);
						k.detail = el('details', { 'class': 'mmb-check-detail', 'data-key': key + '|' + role }, [k.summary, k.full, k.button]);
						k.button.addEventListener('click', function() { k.button.disabled = true; self.probe(role, k.name); });
						c.cells[n].replaceChildren(k.detail);
					}
					k.name = x.name;
					var w = bc.checkWords(x), ch = bc.safe(x.checked);
					/* the answer's time beside OK, the reason beside an error (the owner 2026-11-03: «нет задержки после ОК») */
					k.lamp.set(w[1], w[1] === 'ok' ? _('OK · %d ms').format(ch.latency_ms || 0) :
						w[1] === 'bad' ? _('Error: %s').format(ch.at && ch.transport_reached ? _('token not confirmed') :
							bc.routeState(ch.at ? ch.state : bc.safe(x.failed).state)) :
						w[1] === 'wait' ? (r.probing === x.name ? _('Checking…') : _('Queued…')) : _('Not checked'));
					k.summary.title = w[0];
					k.full.textContent = w[0];
					k.button.disabled = !!x.queued;
				});
				return c.tr;
			});
			Object.keys(cache).forEach(function(k) { if (keys.indexOf(k) < 0) delete cache[k]; });
			/* routes counted, not their checks: a route works when either role answered, fails when a checked one never did */
			function routeCounts() {
				var used = 0, works = 0, fails = 0;
				keys.forEach(function(key) {
					var rs = ['poll', 'send'].map(function(k) { return groups[key].roles[k]; }).filter(Boolean),
						st = rs.map(function(x) { return bc.checkWords(x)[1]; });
					if (rs.some(function(x) { return x.current; })) used++;
					if (st.indexOf('ok') >= 0) works++;
					else if (st.indexOf('bad') >= 0) fails++;
				});
				return _('Routes: %d · in use: %d · working: %d · failing: %d').format(keys.length, used, works, fails);
			}
			/* a check under way: which path and how many wait, the way a phone shows a test's progress */
			var busy = r.probing || Number(r.waiting) > 0;
			self.routesSummary.textContent = busy ? _('Testing: %s · queued: %d').format(r.probing ? bc.routeMessage(r.probing, false,
				(groups[keys.filter(function(k) { return groups[k].name === r.probing; })[0]] || {}).title) : '…', Number(r.waiting) || 0) :
				keys.length ? routeCounts() :
				_('No routes available');
			if (self.probeAll) self.probeAll.disabled = !!(busy || self.probing);
			/* SSClash's or nikki's mixed port to switch on, above the routes */
			var advice = bc.clashAdvice(r.clash);
			self.clashNote.hidden = !advice.length;
			self.clashNote.replaceChildren.apply(self.clashNote, advice.map(function(a) { return el('div', {}, [a]); }));
			/* the body is touched only when the rows themselves change */
			var now = Array.prototype.slice.call(self.routesBody.children);
			if (!rows.length)
				self.routesBody.replaceChildren(el('tr', {}, [el('td', { colspan: 4 }, [self.running ? _('No route to Telegram allowed by current settings.') : _('Bot is not running; routes are visible only while active.')])]));
			else if (now.length !== rows.length || rows.some(function(tr, i) { return now[i] !== tr; }))
				self.routesBody.replaceChildren.apply(self.routesBody, rows);
			return r;
		}).catch(function() {
			self.routesSummary.textContent = _('Routes unavailable');
			self.rowCache = {};
			self.routesBody.replaceChildren(el('tr', {}, [el('td', { colspan: 4 }, [_('Route data unavailable.')])]));
			return {};
		});
	},

	/* a press queues the path in the bot (one check at a time there): another press while one runs joins the queue,
	   the table follows until the queue is empty (the owner 2026-11-03: other paths could not be checked meanwhile) */
	probe: function(kind, name) {
		var self = this;
		this.until = Date.now() + 90000;
		this.probeAll.disabled = true;
		this.routesDetails.open = true;
		if (!this.probing) this.routesSummary.textContent = _('Testing routes…');
		return calls.probe(kind || '', name || '').then(function(r) {
			if (!r || !r.ok) { bc.notify(_('Failed to start check: %s').format(txt(r && r.code, _('nothing to check'))), true); return self.routesRefresh(); }
			if (self.probing) return;
			self.probing = true;
			var poll = function() {
				return self.routesRefresh().then(function(st) {
					if ((st.probing || st.waiting) && Date.now() < self.until)
						return new Promise(function(resolve) { window.setTimeout(resolve, 1500); }).then(poll);
				});
			};
			return poll().finally(function() { self.probing = false; return self.routesRefresh(); });
		}).catch(function() { bc.notify(_('Bot is not running or lacks permissions.'), true); self.probeAll.disabled = false; });
	},

	/* the router says why the bot is not running: the init script's checks, else the bot's last log line */
	explain: function() {
		var self = this;
		return calls.why().then(function(r) {
			r = bc.safe(r);
			if (r.running || !r.code || self.running) return;
			self.botState.set(r.code === 'disabled' ? 'off' : 'bad', _('not running: %s').format(txt(bc.whyWords(r), _('unknown error'))) +
				(r.code === 'exits' && r.last_log ? ' · ' + _('log: %s').format(r.last_log) : ''));
		}).catch(function() {});
	},

	render: function(data) {
		bc.css();
		if (!data[0]) return el('div', { 'class': 'cbi-map' }, [el('h2', {}, [_('MedveModem Telegram bot')]),
			el('p', { 'class': 'alert-message warning' }, [_('Package medvemodem-bot is not installed or its config is unavailable.')])]);
		var self = this;
		['botState', 'tokenState', 'adminState', 'pollState', 'sendState', 'tlsState', 'smsState'].forEach(function(k) { self[k] = indicator(); });
		this.queueState = el('span');
		this.setupWords = el('span');
		this.setupNote = el('div', { 'class': 'alert-message notice mmb-setup-note', hidden: true }, [this.setupWords, ' ',
			el('a', { 'class': 'btn cbi-button-action', href: L.url('admin/modem/medvemodem/bot/setup') }, [_('Open setup wizard')])]);
		this.refreshButton = el('button', { type: 'button', 'class': 'btn cbi-button-neutral' }, [_('Refresh')]);
		this.refreshButton.addEventListener('click', function() { self.refresh(); });
		var restart = el('button', { type: 'button', 'class': 'btn cbi-button-apply' }, [_('Restart bot')]);
		restart.addEventListener('click', function() {
			if (!window.confirm(_('Restart only the bot? Telegram connectivity will drop for a few seconds; modems are unaffected.'))) return;
			restart.disabled = true;
			calls.restart().then(function(r) {
				if (!r || !r.ok) { bc.notify(_('Failed to restart bot: %s').format(txt(r && r.code)), true); return; }
				bc.notify(_('Bot restarted.'));
				window.setTimeout(function() { self.refresh(); }, 4000);
			}).catch(function() { bc.notify(_('No response from bot management service.'), true); })
				.finally(function() { restart.disabled = false; });
		});
		var test = el('button', { type: 'button', 'class': 'btn cbi-button-action' }, [_('Send test message')]);
		test.addEventListener('click', function() {
			test.disabled = true;
			calls.chatTest().then(function(r) {
				bc.notify(r && r.ok ? _('Test message queued.') : _('Cannot send — check settings.'), !(r && r.ok));
			}).catch(function() { bc.notify(_('Bot is not running or lacks permissions.'), true); }).finally(function() { test.disabled = false; });
		});
		var root = el('div', { 'class': 'mm-bot-panel' }, [
			el('h2', {}, [_('MedveModem Telegram bot')]), bc.versionBar(),
			el('p', { 'class': 'description' }, [_('Monitors modems and replies to status commands. Current state is shown below; use "Setup wizard" for initial setup or "Settings" for advanced options.')]),
			this.setupNote,
			this.clashNote = el('div', { 'class': 'alert-message notice mmb-clash-note', hidden: true }),
			el('div', { 'class': 'cbi-section', id: 'mm-bot-overview' }, [
				el('h3', {}, [_('State')]),
				row(_('Bot'), this.botState), this.tokenRow = row(_('Token'), this.tokenState), this.adminRow = row(_('Administrator'), this.adminState),
				this.pollRow = row(_('Telegram'), this.pollState), this.sendRow = row(_('Notifications'), this.sendState), this.tlsRow = row(_('Certificates and clock'), this.tlsState),
				this.queueRow = row(_('Queue'), this.queueState), row(_('Permissions'), this.smsState),
				el('div', { 'class': 'mmb-line' }, [this.refreshButton, restart, test]),
				this.conflictNote = el('p', { 'class': 'alert-message warning mm-bot-conflict', hidden: true }, [_('Telegram error 409: another client is polling updates with this token.')])
			]),
			el('div', { 'class': 'cbi-section', id: 'mm-bot-routes' }, [
				el('h3', {}, [_('Telegram connectivity checks')]),
				el('p', { 'class': 'description' }, [_('Active routes are shown above; expand detailed route checks below if needed.')]),
				this.routesDetails = el('details', { 'class': 'mmb-route-details' }, [
					el('summary', { 'class': 'mmb-route-summary' }, [this.routesSummary = el('span', {}, [_('Loading routes…')])]),
					el('p', { 'class': 'description' }, [_('A passing check confirms Telegram Bot API accepted the token via this route.')]),
					el('div', { 'class': 'mmb-route-scroll' }, [
						el('table', { 'class': 'table mmb-routes' }, [
							el('thead', {}, [el('tr', {}, [el('th', {}, [_('Route')]), el('th', {}, [_('Kind')]),
								el('th', {}, [_('Commands')]), el('th', {}, [_('Sending')])])]),
							this.routesBody = el('tbody')])
					]),
					el('div', { 'class': 'mmb-line' }, [this.probeAll = el('button', { type: 'button', 'class': 'btn cbi-button-action' }, [_('Test all routes')])])
				])
			])
		]);
		this.probeAll.addEventListener('click', function() { self.probe('', ''); });
		this.apply(data[1]);
		this.routesRefresh();
		return root;
	},

	handleSave: null,
	handleSaveApply: null,
	handleReset: null
});
