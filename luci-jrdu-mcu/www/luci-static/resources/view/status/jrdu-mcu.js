'use strict';
'require view';
'require fs';
'require poll';

/*
 * Power / PoE status for the Comtrend JRDU4311, read from the MSP430 power
 * MCU with "/usr/sbin/jrdu-mcu status". MCU port pN is front port N+1;
 * front ports 1-7 take PoE in, front port 8 is the PoE out port. Port 8 has
 * no software switch: the MCU's eFuse commands act on the power input and
 * cut power to the whole box, so this page offers no PoE buttons.
 */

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
	load: function() {
		return fs.exec('/usr/sbin/jrdu-mcu', [ 'status' ]);
	},

	update: function(res) {
		var v = parse(res ? res.stdout : ''),
		    ok = (v.fw_ver && !/no ACK/.test(v.fw_ver)),
		    supply = parseInt(v.cur_supply_port, 10),
		    info = document.getElementById('mcu-info'),
		    ports = document.getElementById('mcu-ports'),
		    rows = [];

		if (!info || !ports)
			return;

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
			E('td', { 'class': 'td' }, _('PoE out (always on)'))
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
				E('p', {}, _('Port 8 passes PoE power through whenever the switch is powered; it cannot be switched from software. Only connect PoE-powered (802.3af/at, 48 V) devices to it.'))
			])
		]);

		poll.add(L.bind(function() {
			return fs.exec('/usr/sbin/jrdu-mcu', [ 'status' ]).then(L.bind(this.update, this)).catch(function() {});
		}, this), 10);

		requestAnimationFrame(L.bind(this.update, this, res));
		return node;
	},

	handleSaveApply: null,
	handleSave: null,
	handleReset: null
});
