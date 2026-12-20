/*
 * app.js -- the boat display: screens, what each screen asks the T2 link to poll, the
 * settings, and the connection. Protocol and device state: gen4link.js (Gen4Link).
 * Bluetooth: ble.js (Android app) or Web Bluetooth (website version, view only).
 *
 * Screens: home (boat drawing + one card per part), node (a thruster's details),
 * battery, settings (tabs: basic, display, advanced, updates & kiosk), connect.
 *
 * What the home screen shows is configurable (settings > Display): up to 3 Gen4
 * controllers and the battery, each a card with chosen values (big or small) and, for
 * the controllers, a poll rate per value. Settings that live on the T2 link are only
 * sent with a Save button, and each is read back to confirm the T2 link has it.
 *
 * Source: web/app/*.js, one file per area (this is app/base.js: helpers, what each device
 * can show, the settings kept on this tablet, the state, GPS); tools/build_web.py joins them
 * in the order of its APP_PARTS into app.js, one script with one scope.
 */

const $ = (s) => document.querySelector(s);
const $$ = (s) => Array.from(document.querySelectorAll(s));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let bmsRxT = Date.now();                     /* when the last BMS message came (its age counts on from there) */
const clone = (x) => JSON.parse(JSON.stringify(x));
/* stored JSON that may be damaged: the fallback instead of an app that doesn't start */
function stored(key, fallback) {
    try { const v = JSON.parse(localStorage.getItem(key)); return v === null || v === undefined ? fallback : v; } catch (e) { return fallback; }
}
const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
const STALE_MS = 3000;
const IN_APP = !!window.Native;                 /* Android app; otherwise a browser (website version) */
const MAX_NODES = 3;
document.body.classList.toggle('web', !IN_APP);

/* ---------------------------------------------------------------- what can be shown
 * Values of a Gen4 controller: sigs = the signals polled for it (catalog keys).
 * unit 'P' = the power unit setting (W / kW), 'S' = the speed unit setting. */

const NF = {
    rpm:         { label: 'Speed', unit: 'rpm', sigs: ['rpm'], dec: 0 },
    power:       { label: 'Power', unit: 'P', sigs: ['vbat', 'ibat'] },
    sog:         { label: 'Speed over ground', unit: 'S', sigs: [] },
    trq_act:     { label: 'Torque', unit: 'Nm', sigs: ['trq_act'], dec: 1 },
    trq_dem_pct: { label: 'Demand', unit: '%', sigs: ['trq_dem_pct'], dec: 0 },
    ibat:        { label: 'Battery current', unit: 'A', sigs: ['ibat'], dec: 1 },
    vbat:        { label: 'Battery voltage', unit: 'V', sigs: ['vbat'], dec: 1 },
    i_ac:        { label: 'Motor current', unit: 'A', sigs: ['i_ac'], dec: 0 },
    t_hs:        { label: 'Controller temp.', unit: '°C', sigs: ['t_hs'], dec: 0 },
    t_motor:     { label: 'Motor temp.', unit: '°C', sigs: ['t_motor'], dec: 0 },
    t_motor_est: { label: 'Motor temp. (estimate)', unit: '°C', sigs: ['t_motor_est'], dec: 0 },
    mod:         { label: 'Modulation', unit: '%', sigs: ['mod'], dec: 0 },
};
/* battery values: the Batrium broadcasts them, nothing is polled */
const BF = {
    soc:   { label: 'Charge', unit: '%' },
    power: { label: 'Power out', unit: 'P' },
    out:   { label: 'Current out', unit: 'A' },
    v:     { label: 'Voltage', unit: 'V' },
    tmax:  { label: 'Highest temp.', unit: '°C' },
    tmin:  { label: 'Lowest temp.', unit: '°C' },
    cmin:  { label: 'Lowest cell', unit: 'mV' },
    cmax:  { label: 'Highest cell', unit: 'mV' },
    cdiff: { label: 'Cell spread', unit: 'mV' },
    rem:   { label: 'Remaining', unit: 'Ah' },
    empty: { label: 'Empty in', unit: 'min' },
    sog:   { label: 'Speed over ground', unit: 'S' },
};
/* charger values (TC charger on the battery bus; nothing is polled) */
const CF = {
    a:    { label: 'Charging current', unit: 'A' },
    p:    { label: 'Charging power', unit: 'P' },
    soc:  { label: 'Battery charge (Batrium)', unit: '%' },
    v:    { label: 'Output voltage', unit: 'V' },
    maxa: { label: 'BMS allows', unit: 'A' },
    maxv: { label: 'BMS max. voltage', unit: 'V' },
    to98: { label: 'Time to 98 %', unit: '' },
    at98: { label: '98 % at', unit: '' },
    full: { label: 'Full (Batrium estimate)', unit: '' },
    v12:  { label: 'Victron 12 V voltage', unit: 'V' },
    a12:  { label: 'Victron 12 V current', unit: 'A' },
    s12:  { label: 'Victron 12 V status', unit: '' },
};
/* Victron charge states (Instant Readout) */
const VIC_STATE = { 0: 'off', 1: 'low power', 2: 'fault', 3: 'bulk', 4: 'absorption', 5: 'float', 6: 'storage', 7: 'equalize',
    11: 'power supply', 245: 'starting', 246: 'repeated absorption', 247: 'recondition', 248: 'battery safe' };
const vicOn = (b) => !!(b && b.vicFlags);
/* efficiency (calculated): energy per distance, range, time to empty */
const EF = {
    whkm:  { label: 'Energy per distance', unit: 'E' },
    range: { label: 'Range', unit: 'D' },
    tte:   { label: 'Battery empty in', unit: '' },
    pow:   { label: 'Power draw', unit: 'P' },          /* now (W / kW), not energy */
    used:  { label: 'Energy used (trip)', unit: 'kWh' }, /* the trip on, since moving off */
    sog:   { label: 'Speed over ground', unit: 'S' },
    left:  { label: 'Energy left', unit: 'kWh' },
    ratio: { label: 'Energy vs recent (10 min)', unit: '%' },
};
const DEFS = { node: NF, battery: BF, charger: CF, efficiency: EF };
/* efficiency card: energy per distance averaged over about this many seconds (avgS) */
const EFF_TAUS = [10, 15, 20, 30, 45, 60, 90, 120], EFF_TAU_DEF = 60;
/* poll periods offered; the T2 link polls nothing faster than 200 ms for an app */
const RATES = [200, 500, 1000, 2000, 5000];
/* the bars under a card (and arrows in the drawing): thrust direction from the demand */
/* direction bars: from the torque demand (%), or from the actual torque against the highest
 * torque seen (learnt per controller, kept on this tablet: cfg.barsPeak) */
const BARS_SIG = 'trq_dem_pct', BARS_TRQ = 'trq_act', BARS_MS = 200, BARS_PEAK_MIN = 0.5;
const barsSig = (c) => (c.barsSrc === 'trq' ? BARS_TRQ : BARS_SIG);
/* the bars' fill, -100..100 %: the demand, or the torque against its learnt peak */
function barsPct(c) {
    const d = val(c.id, barsSig(c));
    if (!d || !d.fresh) return 0;
    if (c.barsSrc !== 'trq') return d.v;
    const pk = cfg.barsPeak[c.id] || BARS_PEAK_MIN, a = Math.abs(d.v);
    if (a > pk * 1.02) { cfg.barsPeak[c.id] = Math.round(a * 100) / 100; barsDirty = true; }
    return 100 * d.v / Math.max(pk, a);
}
let barsDirty = false;

/* ---------------------------------------------------------------- settings (this tablet) */

const DEFAULT_CARDS = () => [
    { type: 'node', id: 3, name: 'BOW THRUSTER', size: 1, mark: 'boegschroef_motor', bars: true, invert: false,
      fields: [{ k: 'rpm', big: 1, ms: 200 }, { k: 'power', big: 1, ms: 200 }] },
    { type: 'node', id: 2, name: 'MAIN THRUSTER', size: 3, mark: 'motor_kader', bars: false, invert: false,
      fields: [{ k: 'rpm', big: 1, ms: 200 }, { k: 'power', big: 1, ms: 200 }, { k: 'sog', big: 1 },
               { k: 'trq_act', big: 0, ms: 200 }, { k: 't_hs', big: 0, ms: 2000 }, { k: 't_motor', big: 0, ms: 2000 }] },
    /* only while the charger is on; then in place of the thrusters if they are off */
    { type: 'charger', name: 'CHARGER', size: 3, mark: 'stuurstand', show: true, est: 1,
      fields: [{ k: 'a', big: 1 }, { k: 'p', big: 1 }, { k: 'soc', big: 1 }, { k: 'to98', big: 1 }, { k: 'at98', big: 0 },
               { k: 'v', big: 0 }, { k: 'maxa', big: 0 }, { k: 's12', big: 0 }, { k: 'v12', big: 0 }, { k: 'a12', big: 0 }] },
    { type: 'battery', name: 'BATTERY', size: 2, mark: 'accus', show: true,
      fields: [{ k: 'soc', big: 1 }, { k: 'power', big: 1 }, { k: 'out', big: 1 }, { k: 'v', big: 0 }, { k: 'tmax', big: 0 }] },
    { type: 'efficiency', name: 'EFFICIENCY', size: 1, mark: '', show: true, charging: false, avgS: EFF_TAU_DEF,
      fields: [{ k: 'whkm', big: 1 }, { k: 'range', big: 1 }, { k: 'tte', big: 1 }, { k: 'pow', big: 0 }, { k: 'left', big: 0 }] },
];
const DEFAULTS = { boatName: 'GEN4 BOAT', pwr: 'kW', spd: 'kmh', gps: true, brightness: -1, t2addr: '', t2name: '', advanced: false,
    nav: { kmh: 7, eta: 'fixed', reroute: true, draft: 0, beam: 0, air: 0, margin: 0.1, keel: 0.2, heading: 'gps' },
    cardFit: 'fit',             /* more cards than fit: 'fit' (smaller) or 'scroll' */
    barsPeak: {},               /* direction bars from torque: the highest torque seen per node ID, Nm */
    sleepMin: 3,                /* screen sleep after this many minutes without touch and without boat activity; 0 = never */
    layers: { names: true, roads: true, bridges: true, buildings: true, landuse: true } };

/* 1.3.6: the charger card gets the charging estimates and the large size (once; marker est).
 * Used for the cards kept here and for a layout from the T2 link (cleanLayout). */
function migrateChargerCard(x) {
    if (x.type !== 'charger' || x.est) return;
    x.est = 1;
    x.size = 3;
    const at = Math.max(0, x.fields.findIndex((f) => f.k === 'soc') + 1);
    for (const [k, big] of [['at98', 0], ['to98', 1]]) if (!x.fields.some((f) => f.k === k)) x.fields.splice(at, 0, { k, big });
}

const cfg = (() => {
    const s = stored('gen4boat', {});
    const c = Object.assign({}, DEFAULTS, s);
    if (!Array.isArray(c.cards)) {                     /* first start, or settings of app 1.2 */
        c.cards = DEFAULT_CARDS();
        if (s.mainNode) c.cards[1].id = s.mainNode;
        if (s.bowNode) c.cards[0].id = s.bowNode;
        if (s.bowInvert) c.cards[0].invert = true;
    }
    delete c.mainNode; delete c.bowNode; delete c.bowInvert;
    c.nav = Object.assign({}, DEFAULTS.nav, s.nav || {});
    c.barsPeak = Object.assign({}, s.barsPeak && typeof s.barsPeak === 'object' ? s.barsPeak : {});
    delete c.nav.courseUp;                                      /* 1.3.3: chosen on the map while navigating */
    for (const x of c.cards) if (x.type === 'charger' && !x.v12) {     /* 1.3.2: the 12 V charger on the charger card */
        x.v12 = 1;
        for (const k of ['s12', 'v12', 'a12']) if (!x.fields.some((f) => f.k === k)) x.fields.push({ k, big: 0 });
    }
    c.layers = Object.assign({}, DEFAULTS.layers, s.layers || {});
    if (!c.cards.some((x) => x.type === 'charger')) {           /* above the battery, as in the drawing */
        const k = c.cards.findIndex((x) => x.type === 'battery');
        c.cards.splice(k < 0 ? c.cards.length : k, 0, DEFAULT_CARDS().find((x) => x.type === 'charger'));
    }
    for (const x of c.cards) for (const f of x.fields) if (f.ms && f.ms < 200) f.ms = 200;   /* 1.3.0 offered 100 ms */
    for (const x of c.cards) migrateChargerCard(x);
    return c;
})();
const saveCfg = () => localStorage.setItem('gen4boat', JSON.stringify(cfg));
const nodeCards = () => cfg.cards.filter((c) => c.type === 'node');
const unitText = (u) => (u === 'P' ? cfg.pwr : u === 'S' ? (cfg.spd === 'kn' ? 'kn' : 'km/h')
    : u === 'E' ? (cfg.spd === 'kn' ? 'Wh/NM' : 'Wh/km') : u === 'D' ? (cfg.spd === 'kn' ? 'NM' : 'km') : u);

/* ------------------------------------------------------------------- state */

let link = null;                 /* Gen4Link */
let linkState = 'off';           /* off, searching, connecting, syncing, up */
let linkError = '';
let t2Sleeping = false;
let screen = 'home';
let detail = 0;                  /* card index the details screen shows */
let sigOf = new Map();           /* signal key -> catalog index */
const seen = new Map();          /* "node:key" -> local time of the last good sample */
let webTransport = null;         /* website: the chosen device */

/* older than this (or the controller offline, or its last read failed): '--', not the
 * last value. Longer than the slowest rate a card field can have (5 s, RATES) */
const GONE_MS = 12000;

/** { v, fresh } of a controller's signal, or null (shown as '--'). */
function val(id, key) {
    if (!link || linkState !== 'up') return null;          /* no link: '--', not the last values */
    const n = link.nodes.get(id);
    if (!n || !n.online) return null;                      /* controller offline: the same */
    const vals = link.values.get(id), sig = sigOf.get(key);
    if (!vals || sig === undefined) return null;
    const e = vals.get(sig);
    if (!e || !e.ok || e.value === null || e.value === undefined) return null;
    const age = Date.now() - (seen.get(id + ':' + key) || 0);
    if (age >= GONE_MS) return null;
    return { v: e.value, fresh: age < STALE_MS };
}
function power(id) {
    const v = val(id, 'vbat'), i = val(id, 'ibat');
    if (!v || !i) return null;
    return { v: v.v * i.v, fresh: v.fresh && i.fresh };
}

/* Fault texts: faults.js; kept on the tablet too, for a build that might lack them. */
const FAULT_TEXTS = (() => {
    if (Object.keys(FAULTS).length) { try { localStorage.setItem('faults', JSON.stringify(FAULTS)); } catch (e) { /* full */ } return FAULTS; }
    try { return JSON.parse(localStorage.getItem('faults') || '{}'); } catch (e) { return {}; }
})();
function faultInfo(id) {
    return FAULT_TEXTS[id] || { level: 5, code: '', message: 'Fault 0x' + id.toString(16).toUpperCase().padStart(4, '0'), cause: '', action: '' };
}

function nodeState(id) {
    if (linkState !== 'up') return 'nolink';
    if (link.info && link.info.holding) return 'starting';
    const n = link.nodes.get(id);
    if (!n || (!n.alive && !n.online)) return 'off';
    if (n.idState === 3) return 'other';
    if (!n.online) return 'starting';                    /* heard, but not identified / polled yet */
    const f = link.faults.get(n.id) || [];
    if (f.length) return Math.max(...f.map((x) => faultInfo(x).level)) >= 3 ? 'fault' : 'warn';
    return n.online ? 'on' : 'off';
}

/* charger fault bits that matter while it is connected (comm: no command from the BMS) */
const CHG_FAULTS = CHG_STATUS.HW_FAIL | CHG_STATUS.OVERTEMP | CHG_STATUS.INPUT | CHG_STATUS.NO_BATTERY | CHG_STATUS.COMM;
function chargerOn(b) { return !!(b && (b.chgFlags & CHG_FLAG.STATUS)); }
function chargerFaultText(st) { return CHG_STATUS_TEXT.filter((_, i) => st & (1 << i)).join(', '); }

function bmsState() {
    if (linkState !== 'up') return 'nolink';
    const b = link.bms;
    if (chargerOn(b) && (b.chgStatus & CHG_FAULTS) && !(b && b.present && (b.have & 0x80) && !(b.ctrl[0] & 0x01))) return 'warn';
    if (!b || !b.present) return chargerOn(b) ? 'on' : 'off';
    if ((b.have & 0x80) && !(b.ctrl[0] & 0x01)) return 'fault';         /* critical: not OK */
    if ((b.ctrl[1] & 0x04) || (b.ctrl[2] & 0x04)) return 'warn';        /* limited */
    return 'on';
}

function chargerState() {
    if (linkState !== 'up') return 'nolink';
    const b = link.bms;
    if (!chargerOn(b)) return 'off';
    return b.chgStatus & CHG_FAULTS ? 'warn' : 'on';
}

/* the charger card: the TC charger's state; a fault of the 12 V charger (Victron, heard only
 * while the TC charger is on) is a warning too */
function chgCardState() {
    const st = chargerState();
    return st === 'on' && vicOn(link.bms) && link.bms.vicError ? 'warn' : st;
}

const CHIP = { nolink: 'NO LINK', starting: 'STARTING UP\u2026', off: 'OFF', other: 'NOT GEN4', on: 'ON', warn: 'WARNING', fault: 'FAULT' };

/* ---------------------------------------------------------------- GPS: speed over ground
 * Android: the native Gps object (the tablet's GPS receiver, 1 Hz). Browser: geolocation. */

const gps = { fix: null, t: 0, enabled: null, watch: null, error: '', used: null, visible: null };
window.GPS = {
    onFix(json) { try { gps.fix = JSON.parse(json); gps.t = Date.now(); gps.error = ''; } catch (e) { return; /* bad fix */ } speedTick(); },
    onState(on) { gps.enabled = on; },
    onSats(used, visible) { gps.used = used; gps.visible = visible; },
};
/** fix quality for the header: 'low' (red), 'mid' (amber), 'high' (green), or '' (no fix).
 *  App: satellites used in the fix (< 5 / 5-7 / 8+). Browser: the stated accuracy. */
function gpsQuality() {
    const g = gpsSpeed();
    if (!g || !g.fresh) return '';
    if (gps.used !== null) return gps.used >= 8 ? 'high' : gps.used >= 5 ? 'mid' : 'low';
    const acc = gps.fix && gps.fix.acc;
    return acc === null || acc === undefined ? 'mid' : acc <= 5 ? 'high' : acc <= 15 ? 'mid' : 'low';
}
function gpsStart() {
    if (!cfg.gps || (cfg.saver && !nav)) return;           /* battery saver: off, unless navigating */
    if (window.Gps) { Gps.start(); return; }
    if (!navigator.geolocation || gps.watch !== null) return;
    gps.watch = navigator.geolocation.watchPosition((p) => window.GPS.onFix(JSON.stringify({
        lat: p.coords.latitude, lon: p.coords.longitude, speed: p.coords.speed, course: p.coords.heading,
        acc: p.coords.accuracy, t: p.timestamp })), (e) => { gps.error = e.message; }, { enableHighAccuracy: true, maximumAge: 1000 });
}
function gpsStop() {
    if (window.Gps) Gps.stop();
    else if (gps.watch !== null) { navigator.geolocation.clearWatch(gps.watch); gps.watch = null; }
    gps.fix = null;
    speedHold.reset();
}
/* the speed over ground, held while the GPS loses it under a bridge (speedhold.js) */
const speedHold = new SpeedHold();
function speedTick() {
    const ok = gps.fix && Number.isFinite(gps.fix.speed) && Date.now() - gps.t < 5000, p = usedPower();
    speedHold.update(Date.now(), ok ? gps.fix.speed : null, gps.t, p ? p.w : null);
}
/** { v (in the speed unit), mps, fresh } or null; not fresh: the last speed, held: shown grey, not
 *  for logging or calculating */
function gpsSpeed() {
    const s = speedHold.cur;
    if (!cfg.gps || !s) return null;
    return { v: s.v * (cfg.spd === 'kn' ? 1.943844 : 3.6), mps: s.v, fresh: s.live };
}
