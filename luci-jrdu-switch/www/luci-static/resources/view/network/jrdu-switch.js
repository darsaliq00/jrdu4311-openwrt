'use strict';
'require view';
'require form';
'require fs';
'require uci';

/*
 * Switch features of the RTL8370MB on the Comtrend JRDU4311 that LuCI's
 * generic Network > Switch page does not show. They are swconfig attributes
 * of kmod-switch-rtl8370b, stored in /etc/config/network: globals on the
 * "switch" section of switch0, per-port options on the switch_port sections
 * port_lan1 ... port_lan8 (made by uci-defaults 97-jrdu4311-switch-ports).
 * Front port N is swconfig port N-1. Save & Apply reloads the network, which
 * writes them to the chip.
 */

function swget(args) {
	return L.resolveDefault(fs.exec('/sbin/swconfig', [ 'dev', 'switch0' ].concat(args)), null)
		.then(function(res) { return (res && res.code == 0) ? (res.stdout || '').trim() : null; });
}

function trunkValidate(lo, hi) {
	return function(section_id, value) {
		if (!value)
			return true;
		var ports = value.trim().split(/\s+/);
		for (var i = 0; i < ports.length; i++) {
			var p = +ports[i];
			if (!/^\d+$/.test(ports[i]) || p < lo || p > hi)
				return _('Use front ports %d to %d, separated by spaces').format(lo, hi);
		}
		if (ports.length < 2)
			return _('A group needs at least two ports');
		return true;
	};
}

/* The chip stores trunks as swconfig port numbers (front port - 1). */
function trunkCfgvalue(section_id) {
	var v = uci.get('network', section_id, this.option);
	return v ? v.trim().split(/\s+/).map(function(p) { return String(+p + 1); }).join(' ') : null;
}

function trunkWrite(section_id, value) {
	uci.set('network', section_id, this.option,
		value.trim().split(/\s+/).map(function(p) { return String(+p - 1); }).join(' '));
}

return view.extend({
	load: function() {
		var probes = [];

		for (var n = 0; n < 8; n++) {
			probes.push(swget([ 'port', String(n), 'get', 'link' ]));
			probes.push(swget([ 'port', String(n), 'get', 'loop' ]));
		}

		return Promise.all([ uci.load('network'), Promise.all(probes) ]);
	},

	render: function(data) {
		var probes = data[1],
		    sw = uci.sections('network', 'switch').filter(function(s) { return s.name == 'switch0'; })[0],
		    m, s, o;

		m = new form.Map('network', _('Switch features'),
			_('Extra features of the RTL8370MB switch: IGMP snooping, loop detection, link aggregation, and per-port off switch, rate limits and LED. VLANs and port mirroring are on the Switch page. Save & Apply reloads the network, which may drop connections for a few seconds.'));

		if (!sw) {
			m.description += ' ' + _('No switch0 section was found in /etc/config/network.');
			return m.render();
		}

		s = m.section(form.NamedSection, sw['.name'], 'switch', _('Switch'));
		s.addremove = false;

		o = s.option(form.Flag, 'enable_igmp_snooping', _('IGMP/MLD snooping'),
			_('Send multicast only to ports that asked for it.'));
		o.default = o.disabled;

		o = s.option(form.Flag, 'enable_loop_detect', _('Loop detection'),
			_('Realtek RLDP on the front ports. A port that sees a loop shows "Loop" in the table below.'));
		o.default = o.disabled;

		o = s.option(form.Value, 'trunk0', _('Link aggregation group 1'),
			_('Front ports 1-4 only, for example "1 2". Members need the same VLAN setup.'));
		o.validate = trunkValidate(1, 4);
		o.cfgvalue = trunkCfgvalue;
		o.write = trunkWrite;
		o.rmempty = true;

		o = s.option(form.Value, 'trunk1', _('Link aggregation group 2'),
			_('Front ports 5-8 only, for example "5 6".'));
		o.validate = trunkValidate(5, 8);
		o.cfgvalue = trunkCfgvalue;
		o.write = trunkWrite;
		o.rmempty = true;

		s = m.section(form.GridSection, 'switch_port', _('Ports'),
			_('Rate limits are in kbit/s, rounded down to steps of 8; empty or 0 means no limit. Turning a port off restarts its link when it is turned on again (about 13 s). LED sets the front port LED; front port 8 has none. The red/green status LED is under System > LED Configuration.'));
		s.addremove = false;
		s.anonymous = true;
		s.sortable = false;
		s.filter = function(section_id) {
			return uci.get('network', section_id, 'device') == 'switch0' &&
				/^[0-7]$/.test(uci.get('network', section_id, 'port') || '');
		};

		o = s.option(form.DummyValue, 'port', _('Front port'));
		o.cfgvalue = function(section_id) {
			return String(+uci.get('network', section_id, 'port') + 1);
		};

		o = s.option(form.DummyValue, '_link', _('Link'));
		o.modalonly = false;
		o.cfgvalue = function(section_id) {
			var n = +uci.get('network', section_id, 'port'),
			    link = probes[n * 2],
			    loop = probes[n * 2 + 1],
			    text;

			if (link == null)
				return '-';
			text = /link:up/.test(link) ? (link.match(/speed:(\S+)/) || [ '', 'up' ])[1].replace('baseT', '') : _('down');
			if (loop == '1')
				text += ' / ' + _('Loop');
			return text;
		};

		o = s.option(form.Flag, 'disable', _('Off'));
		o.default = o.disabled;
		o.rmempty = true;

		o = s.option(form.Value, 'igr_rate', _('Ingress limit'));
		o.datatype = 'range(0,1048568)';
		o.placeholder = _('none');
		o.rmempty = true;

		o = s.option(form.Value, 'egr_rate', _('Egress limit'));
		o.datatype = 'range(0,1048568)';
		o.placeholder = _('none');
		o.rmempty = true;

		o = s.option(form.ListValue, 'led', _('LED'));
		o.value('', _('Link/activity'));
		o.value('2', _('Off'));
		o.value('3', _('On'));
		o.value('1', _('Blink'));
		o.rmempty = true;
		o.textvalue = function(section_id) {
			/* Front port 8's LED pin is shared with the link to the CPU */
			if (uci.get('network', section_id, 'port') == '7')
				return _('none');
			return form.ListValue.prototype.textvalue.apply(this, arguments);
		};

		return m.render();
	}
});
