/* app/details.js -- the details screens of a thruster and of the battery.
 * Part of the display's app.js: tools/build_web.py joins web/app/*.js in the order of
 * its APP_PARTS into one script (one scope). */

/* ---------------------------------------------------------------- details screens */

/* key "power": battery voltage x battery current; dec -1: hex word */
const NODE_TILES = [
    ['rpm', 'Speed', 'rpm', 0], ['trq_act', 'Torque', 'Nm', 1], ['trq_dem', 'Torque demand', 'Nm', 1],
    ['trq_dem_pct', 'Demand', '%', 1], ['power', 'Power', 'P', 0], ['ibat', 'Battery current', 'A', 1],
    ['vbat', 'Battery voltage', 'V', 1], ['vcap', 'Capacitor voltage', 'V', 1], ['i_ac', 'Motor current', 'A rms', 0],
    ['v_ac', 'Motor voltage', 'V', 1], ['mod', 'Modulation', '%', 0], ['trq_max', 'Max torque', 'Nm', 1],
    ['trq_plim', 'Power limit torque', 'Nm', 1], ['t_hs', 'Controller', '°C', 0], ['t_motor', 'Motor', '°C', 0],
    ['t_motor_est', 'Motor (estimate)', '°C', 0], ['cb_temp', 'Temp. cutback', '', 3],
    ['cb_volt', 'Voltage cutback', '', 3], ['cb_ibat_mot', 'Ibat cutback motor', '', 3],
    ['cb_ibat_reg', 'Ibat cutback regen', '', 3], ['drive_state', 'Drive state', '', 0],
    ['status', 'Statusword', '', -1], ['fault', 'Top fault', '', -1], ['n_faults', 'Active faults', '', 0],
];
/* shown (and polled) only with "Advanced motor parameters" on (settings > Basic) */
const ADVANCED_TILES = new Set(['trq_dem', 'vcap', 'v_ac', 'mod', 'trq_max', 'trq_plim', 't_motor_est',
    'cb_temp', 'cb_volt', 'cb_ibat_mot', 'cb_ibat_reg', 'drive_state', 'status', 'fault']);
const nodeTileDefs = () => NODE_TILES.filter(([k]) => cfg.advanced || !ADVANCED_TILES.has(k));

const BAT_TILES = [
    ['v', 'Voltage', 'V'], ['i', 'Current (+ charge)', 'A'], ['p', 'Power', 'P'], ['soc', 'State of charge', '%'],
    ['soh', 'State of health', '%'], ['rem', 'Remaining', 'Ah'], ['cap', 'Capacity', 'Ah'], ['byp', 'Cells in bypass', ''],
    ['cmin', 'Lowest cell', 'mV'], ['cmax', 'Highest cell', 'mV'], ['cavg', 'Average cell', 'mV'], ['cdiff', 'Cell spread', 'mV'],
    ['tmin', 'Lowest temp.', '°C'], ['tmax', 'Highest temp.', '°C'], ['tavg', 'Average temp.', '°C'], ['age', 'Data age', 's'],
];

function makeTiles(container, defs) {
    const out = {};
    container.innerHTML = '';
    for (const [key, name, unit] of defs) {
        const t = document.createElement('div');
        t.className = 'tile';
        t.innerHTML = `<div class="n"></div><div class="x"><b>--</b><i></i></div>`;
        t.querySelector('.n').textContent = name;
        t.querySelector('i').textContent = unitText(unit);
        container.appendChild(t);
        out[key] = t.querySelector('b');
    }
    return out;
}
let nodeTiles = {}, batTiles = {};
function buildTiles() {
    nodeTiles = makeTiles($('#tiles-node'), nodeTileDefs());
    $('#tiles-node').classList.toggle('few', !cfg.advanced);
    batTiles = makeTiles($('#tiles-bat'), BAT_TILES);
}

const NMT = { 0: 'boot-up', 4: 'stopped', 5: 'operational', 0x7F: 'pre-operational' };
let lastFaultsHtml = '', lastIdentHtml = '', lastFlagsHtml = '', lastDevHtml = '', lastChgHtml = '';
function setHtml(el, html, prev) { if (html !== prev) el.innerHTML = html; return html; }
const kv = (rows) => rows.map(([k, v, cls]) => `<span>${esc(k)}</span><span class="${cls || ''}">${esc(v)}</span>`).join('');

function renderNode() {
    const c = cfg.cards[detail];
    if (!c) return;
    const id = c.id, st = nodeState(id);
    headerChip(st);
    for (const [key, , , dec] of nodeTileDefs()) {
        const r = key === 'power' ? power(id) : val(id, key);
        setB(nodeTiles[key], r ? (key === 'power' ? fmtP(r.v) : fmt(r.v, dec)) : '--', !!(r && r.fresh));
    }
    const n = link && link.nodes.get(id);
    const f = link && link.faults.get(id);
    let html;
    if (!link || linkState !== 'up') html = '<div class="none">no connection</div>';
    else if (!f) html = '<div class="none">not read yet</div>';
    else if (!f.length) html = '<div class="none">none</div>';
    else html = f.slice().sort((a, b) => faultInfo(b).level - faultInfo(a).level).map((fid) => {
        const x = faultInfo(fid);
        const col = x.level >= 3 ? 'var(--fault)' : 'var(--warn)';
        return `<div class="f" style="--c:${col}"><div class="h">${esc(x.message)}<small>0x${fid.toString(16).toUpperCase().padStart(4, '0')} ${esc(x.code)} &middot; level ${x.level}</small></div>` +
            (x.cause ? `<p><em>Cause:</em> ${esc(x.cause)}</p>` : '') + (x.action ? `<p><em>Action:</em> ${esc(x.action)}</p>` : '') + '</div>';
    }).join('');
    lastFaultsHtml = setHtml($('#node-faults'), html, lastFaultsHtml);

    html = n ? kv([
        ['Node ID', String(id)],
        ['State', (n.online ? 'online' : n.alive ? 'alive, not polled' : 'offline') + (NMT[n.nmt] ? ', ' + NMT[n.nmt] : '')],
        ['Type', n.gen4 ? 'Gen4' : n.idState === 3 ? 'not a Gen4' : n.idStateText],
        ['Software', n.sw || '?'],
        ['Product', '0x' + (n.product >>> 0).toString(16).toUpperCase().padStart(8, '0')],
        ['Revision', '0x' + ((n.revision >>> 0) & 0xFFFF).toString(16).toUpperCase().padStart(4, '0')],
    ]) : kv([['Node ID', String(id)], ['State', 'not seen on the bus']]);
    lastIdentHtml = setHtml($('#node-ident'), html, lastIdentHtml);
}

function renderBattery() {
    const st = bmsState(), b = link && link.bms, fresh = st !== 'off' && st !== 'nolink';
    headerChip(st);
    const has = (bit) => b && (b.have & bit), has2 = (bit) => b && (b.have2 & bit);
    const T = (k, ok, text) => setB(batTiles[k], ok ? text() : '--', fresh);
    T('v', has(0x10), () => b.voltage.toFixed(1));
    T('i', has(0x10), () => b.current.toFixed(1));
    T('p', has(0x10), () => fmtP(b.power));
    T('soc', has(0x20), () => b.soc.toFixed(1));
    T('soh', has2(0x04), () => b.soh.toFixed(0));
    T('rem', has2(0x80), () => b.remainingAh.toFixed(1));
    T('cap', has2(0x80), () => b.nominalAh.toFixed(1));
    T('byp', has(0x08), () => String(b.bypass));
    T('cmin', has(0x02), () => `${b.cellMinMv} #${b.cellMinNo}`);
    T('cmax', has(0x02), () => `${b.cellMaxMv} #${b.cellMaxNo}`);
    T('cavg', has2(0x01), () => String(b.cellAvgMv));
    T('cdiff', has(0x02), () => String(b.cellMaxMv - b.cellMinMv));
    T('tmin', has(0x04), () => `${b.tempMin} #${b.tempMinNo}`);
    T('tmax', has(0x04), () => `${b.tempMax} #${b.tempMaxNo}`);
    T('tavg', has2(0x02), () => String(b.tempAvg));
    /* the age the T2 link reported, plus the time since its message came: it counts up between messages */
    setB(batTiles.age, b && b.ageMs !== 0xFFFFFFFF ? ((b.ageMs + Date.now() - bmsRxT) / 1000).toFixed(1) : '--', !!b);

    let html;
    if (!b || !b.present) html = '<div class="none">no data</div>';
    else if (!has(0x80)) html = '<div class="none">control flags not received yet</div>';
    else {
        const on = (x) => (x & 0x01 ? 'on' : 'off');
        html = kv([
            ['Critical', b.ctrl[0] & 0x01 ? 'OK' + (b.ctrl[0] & 0x04 ? ' (precharge)' : '') : 'NOT OK', b.ctrl[0] & 0x01 ? '' : 'bad'],
            ['Charge relay (bit 0)', on(b.ctrl[1]) + (b.ctrl[1] & 0x04 ? ', limited' : ''), b.ctrl[1] & 0x04 ? 'warn' : ''],
            ['Discharge', on(b.ctrl[2]) + (b.ctrl[2] & 0x04 ? ', limited' : ''), b.ctrl[2] & 0x04 ? 'warn' : ''],
            ['Heating', on(b.ctrl[3])], ['Cooling', on(b.ctrl[4])],
            ['Balancing', (b.ctrl[5] & 0x01 ? 'cells in bypass' : 'no') + (b.ctrl[5] & 0x02 ? ', temp. relief' : '')],
            /* as received, for working out what the Batrium means (critical, charge, discharge, heat, cool, balancing) */
            ['Raw', b.ctrl.slice(0, 6).join('  \u00B7  ')],
        ].concat(b.proto === 2 ? [['Charge byte', `${b.ctrl[1]}: ${chargeOnByT2(b) ? 'charging on' : 'off'} for the T2 link\u2019s charger control`]] : []));
    }
    lastFlagsHtml = setHtml($('#bat-flags'), html, lastFlagsHtml);

    if (!b || !(b.chgFlags & (CHG_FLAG.STATUS | CHG_FLAG.COMMAND))) html = '<div class="none">not heard (TC charger, 0x18FF50E5)</div>';
    else html = kv([
        ['Output', chargerOn(b) ? `${b.chgV.toFixed(1)} V  ${b.chgA.toFixed(1)} A` : 'no status'],
        ['Status', b.chgStatus & CHG_FAULTS ? chargerFaultText(b.chgStatus) : 'OK', b.chgStatus & CHG_FAULTS ? 'warn' : ''],
        ['BMS allows', b.chgFlags & CHG_FLAG.COMMAND ? `${b.chgMaxV.toFixed(1)} V  ${b.chgMaxA.toFixed(1)} A` : 'no command heard'],
        ['BMS says', b.chgFlags & CHG_FLAG.COMMAND ? (b.chgControl ? 'stop' : 'charge') : '--'],
    ].concat(vicOn(b) ? [['12 V charger', `${VIC_STATE[b.vicState] || b.vicState}${b.vicError ? ', error ' + b.vicError : ''}`],
        ['12 V output', `${Number.isFinite(b.vicV) ? b.vicV.toFixed(2) : '--'} V  ${Number.isFinite(b.vicA) ? b.vicA.toFixed(1) : '--'} A` +
            (b.vicTemp !== 127 ? `  ${b.vicTemp} \u00B0C` : '')]] : []));
    if (b && (b.ctlFlags & CTL.BUS_B)) html += kv(chargerControlRows(b));
    else if (b && (b.ctlFlags & CTL.TEST)) html += kv([['Spoof test', 'sending the made-up charger status (Advanced \u2192 Chargers)', 'warn']]);
    else if (b && (b.chgFlags & CHG_FLAG.STATUS) && linkState === 'up' && link.settings.spoof === 1) html += kv(relayHelpRows(b));
    lastChgHtml = setHtml($('#bat-chg'), html, lastChgHtml);

    const ver = (v) => `${v >> 8}.${String(v & 0xFF).padStart(2, '0')}`;
    if (!b || !b.present) html = '<div class="none">not found on the battery CAN bus</div>';
    else if (b.proto === 3) {
        const w = link.wifi, net = w && w.nets && b.wifiSlot ? w.nets[b.wifiSlot - 1] : null;
        html = kv([['Source', 'WiFi: the WatchMon\u2019s broadcasts'],
            ['Network', `${net ? net.ssid : b.wifiSlot ? 'network ' + b.wifiSlot : '--'}${b.wifiFlags & 4 ? `, ${b.wifiRssi} dBm` : ''}`],
            ['Hardware', String(b.hwVersion)], ['Firmware', String(b.fwVersion)]]);
    } else if (b.proto === 2) html = kv([['Protocol', 'Native 2.0'],
        ['Base', '0x' + (b.base >>> 0).toString(16).toUpperCase().padStart(8, '0') + (b.flags & 2 ? ' (found)' : '')],
        ['Hardware', ver(b.hwVersion)], ['Firmware', ver(b.fwVersion)], ['Serial', String(b.serial)]]);
    else html = kv([['Protocol', BMS_PROTO[b.proto] || 'unknown']]);
    lastDevHtml = setHtml($('#bat-dev'), html, lastDevHtml);
}

/* charger control: block 4 of the BMS message (CTL from gen4link.js) */
const CTL_WHY = ['', 'no charge flags or command from the Batrium', 'the Batrium\u2019s charge flags say off',
    'no charge voltage / current set', 'the Batrium\u2019s command says stop'];
/* the T2 link's rule for the charge flags byte (setting chgon, bit n = value n) */
function chargeOnByT2(b) {
    const on = linkState === 'up' && link.settings && link.settings.chgon !== undefined ? link.settings.chgon : 5;
    return b.ctrl[1] < 8 && ((on >> b.ctrl[1]) & 1) === 1;
}
/* the charger on CAN A (the Batrium commands it): the T2 link's help for its charge relay */
function relayHelpRows(b) {
    const f = b.ctlFlags, tries = (link.settings && link.settings.spooftries) || 0;
    return [['Relay spoof', f & CTL.SPOOF ? `sending (try ${b.ctlBursts} of ${tries})` : f & CTL.PAUSE ? `waiting (try ${b.ctlBursts} of ${tries} done)`
        : b.chgA > 0.2 ? 'not needed: charging' : b.ctlBursts >= tries && tries ? `gave up after ${tries} tries` : 'ready',
    f & (CTL.SPOOF | CTL.PAUSE) ? 'warn' : '']];
}
function chargerControlRows(b) {
    const f = b.ctlFlags;
    return [
        ['Charger on', 'CAN B: the T2 link commands it'],
        ['T2 link says', f & CTL.ON ? `charge ${b.ctlV.toFixed(1)} V  ${b.ctlA.toFixed(1)} A${f & CTL.LOW ? ' (low current)' : ''}` : 'stop',
            f & CTL.ON ? '' : 'warn'],
        ['From', f & CTL.BATRIUM ? 'the Batrium\u2019s own charger command' : 'the settings (Advanced \u2192 Charger control)'],
        ['Batrium allows', f & CTL.ALLOWED ? 'yes' : 'no'],
        ['Made-up status', f & CTL.TEST ? 'test running' : f & CTL.SPOOF ? 'sending (until the charger charges)' : 'no', f & CTL.TEST ? 'warn' : ''],
    ].concat(b.ctlWhy ? [['Not charging', CTL_WHY[b.ctlWhy] || String(b.ctlWhy), 'warn']] : []);
}
