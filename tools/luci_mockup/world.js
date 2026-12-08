/* Invented, non-personal fixtures for the standalone LuCI demonstration.
 * Device/ubus shapes follow the package's real page contracts, not a second UI implementation. */
var NOW = Math.floor(Date.now() / 1000);
var LEVELS = ['observe', 'session', 'control', 'radio', 'soft-reset', 'rebind', 'usb-reset', 'power'];
function ladder(top) {
  return { state: 'idle', recent: [], levels: LEVELS.map(function(name, level) {
    return { level: level, name: name, supported: level <= top || level === 6, automatic: level <= 2 };
  }) };
}
var WORLD = {
  status: { version: '0.16.0-alpha1-r46', modemmanager: { backend: 'available', installed: true, age_s: 2, restart: null },
    self: { pid: 1834, rss_kb: 3277, cpu_pct: 0.9, cpu_window_s: 86000, cpu_pct_since_start: 1.1 } },
  devices: [
    { device_id: 'usb-serial:t99w175a', name: 'Foxconn T99W175 · 5G', present: true, attachment_id: 'usb:2-1.1', product: 'T99W175', imei_key: 'imei', model: 'T99W175',
      modemmanager: { model: 'T99W175', manufacturer: 'Foxconn', operator: 'MTS RUS', operator_code: '25001', access_tech: ['lte', '5gnr'], registration: 'home',
        signal_quality: 82, own_numbers: ['+79000000001'], signal: { rate: 30, lte: { rsrp: -88, rsrq: -9, rssi: -60, snr: 14 }, '5g': { rsrp: -95, rsrq: -11, snr: 9 } } },
      sim_label: { number: '+79000000001', description: demoT('fixture.reserve1') }, owner: { control: 'modemmanager' }, stability: { state: 'stable' }, health: { state: 'ok' },
      ports: { tty: ['/dev/ttyUSB0', '/dev/ttyUSB1', '/dev/ttyUSB2'], control: ['/dev/cdc-wdm0'], net: ['wwan0'] },
      connection: { interface: 'mm0', metric: 110, managed: true, apn: 'internet.mts.ru' },
      session: { state: 'connected', interface: 'wwan0', source: 'modemmanager', since: NOW - 7200,
        netifd: { state: 'connected', up: true, ipv4: true, ipv4_addresses: ['10.187.44.19/30'], gateway4: '10.187.44.17', dns: ['217.118.66.243'], uptime: 7200 } },
      uplink: { device: 'wwan0', role: 'backup_ready', reach: { ok: true, device: 'wwan0', target: '1.1.1.1:443', latency_ms: 31, age_s: 4 },
        traffic: { rx_bytes: 9663676416, tx_bytes: 805306368, rx_rate: 1200, tx_rate: 600, day: { key: 'today', rx_bytes: 2254857830, tx_bytes: 157286400 },
          month: { key: 'month', rx_bytes: 41875931136, tx_bytes: 3221225472 } }, network: { default_route: false, mtu: 1500 } },
      sms: { unread: 2, inbox: 14 }, recovery: ladder(4), last_event: { t: NOW - 1800, kind: 'session-up', detail: 'mm0' } },
    { device_id: 'usb-serial:ep06e000', name: 'Quectel EP06-E · LTE', present: true, attachment_id: 'usb:2-1.2', product: 'EP06-E',
      model: 'EP06-E', owner: { control: 'native' }, stability: { state: 'stable' }, health: { state: 'ok' },
      sim_label: { description: demoT('fixture.reserve2') },
      ports: { tty: ['/dev/ttyUSB3', '/dev/ttyUSB4'], control: ['/dev/cdc-wdm1'], net: ['wwan1'] },
      connection: { interface: 'mm1', metric: 120, managed: true, apn: 'internet' },
      session: { state: 'connected', interface: 'wwan1', source: 'native', since: NOW - 26000,
        netifd: { state: 'connected', up: true, ipv4: true, ipv4_addresses: ['100.81.6.142/29'], gateway4: '100.81.6.141', dns: ['8.8.8.8'], uptime: 26000 } },
      uplink: { device: 'wwan1', role: 'backup_ready', reach: { ok: true, device: 'wwan1', target: '1.1.1.1:443', latency_ms: 48, age_s: 3 },
        traffic: { rx_bytes: 52428800, tx_bytes: 7340032, rx_rate: 1200, tx_rate: 800, day: { key: 'today', rx_bytes: 31457280, tx_bytes: 4194304 } },
        network: { default_route: false, mtu: 1500 } }, recovery: ladder(4) },
    { device_id: 'usb-port:2-1.3', name: 'Huawei E3372h · HiLink', present: true, attachment_id: 'usb:2-1.3', product: 'E3372h-153',
      owner: { control: 'hilink', session: 'device' }, stability: { state: 'stable' }, health: { state: 'ok' },
      connection: { interface: 'mm2', metric: 130 },
      session: { state: 'connected', interface: 'eth2', source: 'hilink', since: NOW - 15000,
        netifd: { state: 'connected', up: true, ipv4: true, ipv4_addresses: ['192.168.8.100/24'], gateway4: '192.168.8.1', uptime: 15000 } },
      uplink: { device: 'eth2', role: 'backup_limited', reach: { ok: false, limited: true, device: 'eth2', age_s: 4, target: '77.88.55.242:443' },
        traffic: { rx_bytes: 12582912, tx_bytes: 1048576, rx_rate: 0, tx_rate: 0, day: { key: 'today', rx_bytes: 12582912, tx_bytes: 1048576 } },
        network: { default_route: false, mtu: 1500 } }, recovery: ladder(2) }
  ],
  metrics: {
    'usb-serial:t99w175a': { source: 'modemmanager', metrics: { operator: '25001', access_technology: '5gnr', rsrp_dbm: -88, rsrq_db: -9, sinr_db: 14, temperature_c: 43,
      ca: { cells: [{ role: 'primary', type: 'lte', band: 3, pci: 312, earfcn: 1300, bandwidth_mhz: 20 },
                   { role: 'secondary', type: 'nr', band: 78, pci: 615, arfcn: 634080, bandwidth_mhz: 100 }] } } },
    'usb-serial:ep06e000': { source: 'at', metrics: { operator: '25020', access_technology: 'lte', rsrp_dbm: -97, rsrq_db: -12, sinr_db: 9, temperature_c: 47,
      ca: { cells: [{ role: 'primary', type: 'lte', band: 7, pci: 366, earfcn: 3400, bandwidth_mhz: 20 },
                   { role: 'secondary', type: 'lte', band: 3, pci: 120, earfcn: 1300, bandwidth_mhz: 15 }] } } },
    'usb-port:2-1.3': { source: 'web', metrics: { operator: '25099', access_technology: 'lte', rsrp_dbm: -109, sinr_db: 2 } }
  },
  service: { enabled: true, running: true, stopped_services: [], others: {
    modemmanager: { installed: true, enabled: true, running: true }, qmodem_network: { installed: false, enabled: false, running: false } } },
  sms: [
    { id: 1, number: 'MTS', text: demoT('fixture.sms1'), state: 'received', type: 'deliver', epoch: NOW - 3600 },
    { id: 2, number: '+79000000002', text: demoT('fixture.sms2'), state: 'received', type: 'deliver', epoch: NOW - 900 },
    { id: 3, number: '+79000000002', text: demoT('fixture.sms3'), state: 'sent', type: 'submit', epoch: NOW - 600 }
  ],
  events: [{ t: NOW - 1800, kind: 'session-up', detail: 'mm0' }, { t: NOW - 7200, kind: 'tech', detail: 'lte → lte, 5gnr' }],
  uci: {
    core: { core: { '.name': 'core', auto_recovery: '1', failover: '1', failover_dns: '1', reach_restricted: ['77.88.55.242:443'], failover_manual: [] } },
    modem: { cfg01: { '.name': 'cfg01', device_id: 'usb-serial:t99w175a', name: 'Foxconn T99W175 · 5G' },
             cfg02: { '.name': 'cfg02', device_id: 'usb-serial:ep06e000', name: 'Quectel EP06-E · LTE' },
             cfg03: { '.name': 'cfg03', device_id: 'usb-port:2-1.3', name: 'Huawei E3372h · HiLink' } },
    sim: {}, ussd: {}, wlmode: { wlmode: { '.name': 'wlmode', enabled: '1', auto: '1', manager: 'podkop', section: 'main',
      mode: 'pool', lan: '1', router: '1', direct: 'direct_ru', unguarded: '0', hold_s: '60', clear_s: '180',
      server: ['sub_a: WL Germany 01', 'sub_b: WL Finland 03', 'sub_b: WL Backup 05'],
      probe: ['ya.ru', 'gosuslugi.ru', 'max.ru'] } }
  }
};
WORLD.uplink = {};
