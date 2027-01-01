'use strict';
'require view';
'require fs';
'require poll';
'require ui';

/*
 * Power / PoE status for the Comtrend JRDU4311, read from the TI power
 * MCU with "/usr/sbin/jrdu-mcu status". MCU port pN is front port N+1;
 * front ports 1-7 take PoE in, front port 8 is the PoE out port, which
 * /usr/sbin/jrdu-poe switches.
 */

var POE = '/usr/sbin/jrdu-poe';

function parse(out) {
	var v = {};

	(out || '').split('\n').forEach(function(line) {
		var m = line.match(/^(\S+)\s+0x[0-9a-f]{2}: (?:[0-9a-f]{2} [0-9a-f]{2}\s+(.*)|(no ACK.*))$/);
		if (m)
			v[m[1]] = (m[2] || m[3] || '').trim();
	});
	return v;
}

function duration(s) {
	var n = parseInt(s, 10);

	if (isNaN(n))
		return s || '-';
	if (n == 0)
		return '-';
	return '%t'.format(n);
}

return view.extend({
	/* One after the other: only one process can talk to the MCU at a time */
	load: function() {
		return fs.exec('/usr/sbin/jrdu-mcu', [ 'status' ]).then(function(mcu) {
			return fs.exec(POE, [ 'status' ]).then(function(poe) {
				return fs.exec(POE, [ 'boot' ]).then(function(boot) {
					mcu.poe = (poe.stdout || '').trim();
					mcu.boot = (boot.stdout || '').trim();
					return mcu;
				});
			});
		});
	},

	poeRun: function(args) {
		ui.hideModal();
		return fs.exec(POE, args).then(function(res) {
			if (res.code)
				ui.addNotification(null, E('p', {}, (res.stderr || _('The command failed.')).trim()), 'error');
		}).catch(function(e) {
			ui.addNotification(null, E('p', {}, e.message), 'error');
		}).then(L.bind(this.load, this)).then(L.bind(this.update, this));
	},

	poeConfirm: function(text, args) {
		ui.showModal(_('PoE out (front port 8)'), [
			E('p', {}, text),
			E('div', { 'class': 'right' }, [
				E('button', { 'class': 'btn', 'click': ui.hideModal }, _('Cancel')), ' ',
				E('button', { 'class': 'btn cbi-button-negative', 'click': ui.createHandlerFn(this, 'poeRun', args) }, _('Continue'))
			])
		]);
	},

	update: function(res) {
		var v = parse(res ? res.stdout : ''),
		    ok = (v.fw_ver && !/no ACK/.test(v.fw_ver)),
		    supply = parseInt(v.cur_supply_port, 10),
		    info = document.getElementById('mcu-info'),
		    ports = document.getElementById('mcu-ports'),
		    poe = document.getElementById('mcu-poe'),
		    boot = document.getElementById('mcu-poe-boot'),
		    rows = [];

		if (!info || !ports)
			return;

		if (res && res.poe && poe)
			poe.textContent = { on: _('on'), off: _('off') }[res.poe] || _('unknown');
		if (res && res.boot && boot && document.activeElement !== boot)
			boot.value = res.boot;

		if (!ok) {
			info.replaceChildren(E('p', { 'class': 'alert-message warning' },
				_('The power MCU does not answer. Output: ') +
				((res && (res.stderr || res.stdout)) || '-')));
			ports.replaceChildren();
			return;
		}

		info.replaceChildren(E('table', { 'class': 'table' }, [
			E('tr', { 'class': 'tr' }, [ E('td', { 'class': 'td left', 'width': '33%' }, _('MCU firmware')), E('td', { 'class': 'td left' }, v.fw_ver) ]),
			E('tr', { 'class': 'tr' }, [ E('td', { 'class': 'td left' }, _('Powered from')), E('td', { 'class': 'td left' }, isNaN(supply) ? '-' : _('front port %d').format(supply + 1)) ]),
			E('tr', { 'class': 'tr' }, [ E('td', { 'class': 'td left' }, _('Supply change interval')), E('td', { 'class': 'td left' }, v.supply_change_interval || '-') ]),
			E('tr', { 'class': 'tr' }, [ E('td', { 'class': 'td left' }, _('Reset flags')), E('td', { 'class': 'td left' }, v.reset_flags || '-') ]),
			E('tr', { 'class': 'tr' }, [ E('td', { 'class': 'td left' }, _('Temperature (not calibrated)')), E('td', { 'class': 'td left' }, v.celsius || '-') ])
		]));

		rows.push(E('tr', { 'class': 'tr table-titles' }, [
			E('th', { 'class': 'th' }, _('Front port')),
			E('th', { 'class': 'th' }, _('PoE in voltage')),
			E('th', { 'class': 'th' }, _('Supplying for')),
			E('th', { 'class': 'th' }, _('Power good for')),
			E('th', { 'class': 'th' }, _('Role'))
		]));

		for (var i = 0; i < 7; i++)
			rows.push(E('tr', { 'class': 'tr' }, [
				E('td', { 'class': 'td' }, String(i + 1)),
				E('td', { 'class': 'td' }, v['p' + i + '_mv'] || '-'),
				E('td', { 'class': 'td' }, duration(v['p' + i + '_supply_s'])),
				E('td', { 'class': 'td' }, duration(v['p' + i + '_pwrgood_s'])),
				E('td', { 'class': 'td' }, i == supply ? E('strong', {}, _('powering the switch')) : _('PoE in'))
			]));

		rows.push(E('tr', { 'class': 'tr' }, [
			E('td', { 'class': 'td' }, '8'),
			E('td', { 'class': 'td' }, '-'),
			E('td', { 'class': 'td' }, '-'),
			E('td', { 'class': 'td' }, '-'),
			E('td', { 'class': 'td' }, _('PoE out: %s').format({ on: _('on'), off: _('off') }[res.poe] || _('unknown')))
		]));

		ports.replaceChildren(E('table', { 'class': 'table' }, rows));
	},

	render: function(res) {
		var node = E([], [
			E('h2', {}, _('Power / PoE')),
			E('div', { 'class': 'cbi-map-descr' },
				_('Readings from the power MCU, refreshed every 10 seconds. Voltages below about 2 V mean nothing is powering that port.')),
			E('div', { 'class': 'cbi-section' }, [ E('div', { 'id': 'mcu-info' }) ]),
			E('div', { 'class': 'cbi-section' }, [ E('h3', {}, _('Ports')), E('div', { 'id': 'mcu-ports' }) ]),
			E('div', { 'class': 'cbi-section' }, [
				E('h3', {}, _('PoE out (front port 8)')),
				E('p', {}, _('While this is on, assume port 8 always carries about 50 V. Only connect PoE-powered (802.3af/at, 48 V) devices to it.')),
				E('p', {}, [ _('Power now'), ': ', E('strong', { 'id': 'mcu-poe' }, '-') ]),
				E('p', {}, [
					E('button', { 'class': 'btn cbi-button-positive', 'click': ui.createHandlerFn(this, 'poeRun', [ 'on' ]) }, _('Turn on')), ' ',
					E('button', { 'class': 'btn cbi-button-negative', 'click': L.bind(this.poeConfirm, this, _('The device on port 8 will lose power. If you reach this page through that device, you will be cut off.'), [ 'off' ]) }, _('Turn off')), ' ',
					E('button', { 'class': 'btn cbi-button-action', 'click': L.bind(this.poeConfirm, this, _('The device on port 8 will lose power for about 5 seconds and then start again.'), [ 'cycle' ]) }, _('Restart device'))
				]),
				E('p', {}, [
					_('After the switch restarts'), ': ',
					E('select', {
						'id': 'mcu-poe-boot', 'class': 'cbi-input-select',
						'change': L.bind(function(ev) { return this.poeRun([ 'boot', ev.target.value ]); }, this)
					}, [ E('option', { 'value': 'on' }, _('on')), E('option', { 'value': 'off' }, _('off')) ])
				])
			])
		]);

		poll.add(L.bind(function() {
			return this.load().then(L.bind(this.update, this)).catch(function() {});
		}, this), 10);

		requestAnimationFrame(L.bind(this.update, this, res));
		return node;
	},

	handleSaveApply: null,
	handleSave: null,
	handleReset: null
});
