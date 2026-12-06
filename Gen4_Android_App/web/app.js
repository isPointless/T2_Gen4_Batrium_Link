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
 */
(() => {
'use strict';

const $ = (s) => document.querySelector(s);
const $$ = (s) => Array.from(document.querySelectorAll(s));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const clone = (x) => JSON.parse(JSON.stringify(x));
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
    t_hs:        { label: 'Heatsink', unit: '°C', sigs: ['t_hs'], dec: 0 },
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
    soc:  { label: 'Battery charge', unit: '%' },
    v:    { label: 'Output voltage', unit: 'V' },
    maxa: { label: 'BMS allows', unit: 'A' },
    maxv: { label: 'BMS max. voltage', unit: 'V' },
};
const DEFS = { node: NF, battery: BF, charger: CF };
/* poll periods offered; the T2 link polls nothing faster than 200 ms for an app */
const RATES = [200, 500, 1000, 2000, 5000];
/* the bars under a card (and arrows in the drawing): thrust direction from the demand */
const BARS_SIG = 'trq_dem_pct', BARS_MS = 200;

/* ---------------------------------------------------------------- settings (this tablet) */

const DEFAULT_CARDS = () => [
    { type: 'node', id: 3, name: 'BOW THRUSTER', size: 1, mark: 'boegschroef_motor', bars: true, invert: false,
      fields: [{ k: 'rpm', big: 1, ms: 200 }, { k: 'power', big: 1, ms: 200 }] },
    { type: 'node', id: 2, name: 'MAIN THRUSTER', size: 3, mark: 'motor_kader', bars: false, invert: false,
      fields: [{ k: 'rpm', big: 1, ms: 200 }, { k: 'power', big: 1, ms: 200 }, { k: 'sog', big: 1 },
               { k: 'trq_act', big: 0, ms: 200 }, { k: 't_hs', big: 0, ms: 2000 }, { k: 't_motor', big: 0, ms: 2000 }] },
    /* only while the charger is on; then in place of the thrusters if they are off */
    { type: 'charger', name: 'CHARGER', size: 2, mark: 'stuurstand', show: true,
      fields: [{ k: 'a', big: 1 }, { k: 'p', big: 1 }, { k: 'soc', big: 1 }, { k: 'v', big: 0 }, { k: 'maxa', big: 0 }] },
    { type: 'battery', name: 'BATTERY', size: 2, mark: 'accus', show: true,
      fields: [{ k: 'soc', big: 1 }, { k: 'power', big: 1 }, { k: 'out', big: 1 }, { k: 'v', big: 0 }, { k: 'tmax', big: 0 }] },
];
const DEFAULTS = { boatName: 'GEN4 BOAT', pwr: 'kW', spd: 'kmh', gps: true, brightness: -1, t2addr: '', t2name: '', advanced: false };

const cfg = (() => {
    const s = JSON.parse(localStorage.getItem('gen4boat') || '{}');
    const c = Object.assign({}, DEFAULTS, s);
    if (!Array.isArray(c.cards)) {                     /* first start, or settings of app 1.2 */
        c.cards = DEFAULT_CARDS();
        if (s.mainNode) c.cards[1].id = s.mainNode;
        if (s.bowNode) c.cards[0].id = s.bowNode;
        if (s.bowInvert) c.cards[0].invert = true;
    }
    delete c.mainNode; delete c.bowNode; delete c.bowInvert;
    if (!c.cards.some((x) => x.type === 'charger')) {           /* above the battery, as in the drawing */
        const k = c.cards.findIndex((x) => x.type === 'battery');
        c.cards.splice(k < 0 ? c.cards.length : k, 0, DEFAULT_CARDS().find((x) => x.type === 'charger'));
    }
    for (const x of c.cards) for (const f of x.fields) if (f.ms && f.ms < 200) f.ms = 200;   /* 1.3.0 offered 100 ms */
    return c;
})();
const saveCfg = () => localStorage.setItem('gen4boat', JSON.stringify(cfg));
const nodeCards = () => cfg.cards.filter((c) => c.type === 'node');
const unitText = (u) => (u === 'P' ? cfg.pwr : u === 'S' ? (cfg.spd === 'kn' ? 'kn' : 'km/h') : u);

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

/** { v, fresh } of a controller's signal, or null. */
function val(id, key) {
    if (!link || linkState !== 'up') return null;          /* no link: '--', not the last values */
    const vals = link.values.get(id), sig = sigOf.get(key);
    if (!vals || sig === undefined) return null;
    const e = vals.get(sig);
    if (!e || e.value === null || e.value === undefined) return null;
    const fresh = linkState === 'up' && e.ok && Date.now() - (seen.get(id + ':' + key) || 0) < STALE_MS;
    return { v: e.value, fresh };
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

const CHIP = { nolink: 'NO LINK', starting: 'STARTING', off: 'OFF', other: 'NOT GEN4', on: 'ON', warn: 'WARNING', fault: 'FAULT' };

/* ---------------------------------------------------------------- GPS: speed over ground
 * Android: the native Gps object (the tablet's GPS receiver, 1 Hz). Browser: geolocation. */

const gps = { fix: null, t: 0, enabled: null, watch: null, error: '', used: null, visible: null };
window.GPS = {
    onFix(json) { try { gps.fix = JSON.parse(json); gps.t = Date.now(); gps.error = ''; } catch (e) { /* bad fix */ } },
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
    if (!cfg.gps) return;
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
}
function gpsSpeed() {
    if (!cfg.gps || !gps.fix || gps.fix.speed === null || gps.fix.speed === undefined) return null;
    return { v: gps.fix.speed * (cfg.spd === 'kn' ? 1.943844 : 3.6), fresh: Date.now() - gps.t < 5000 };
}

/* ---------------------------------------------------------------- formatting */

function fmt(x, dec) {
    if (x === null || x === undefined || Number.isNaN(x)) return '--';
    if (dec < 0) return '0x' + (x >>> 0).toString(16).toUpperCase().padStart(4, '0');
    return x.toFixed(dec);
}
/* power in the chosen unit */
const fmtP = (w) => (cfg.pwr === 'kW' ? (w / 1000).toFixed(Math.abs(w) >= 9950 ? 0 : 1) : w.toFixed(0));

function setB(el, text, fresh) {
    if (!el) return;
    if (el.textContent !== text) el.textContent = text;
    el.classList.toggle('stale', !fresh);
}
function stateClass(el, st) {
    if (!el) return;
    for (const c of Array.from(el.classList)) if (c.startsWith('s-')) el.classList.remove(c);
    el.classList.add('s-' + st);
}

/** a card value as text: { text, fresh } */
function nodeValue(card, k) {
    let r, text;
    if (k === 'sog') { r = gpsSpeed(); text = r ? r.v.toFixed(1) : '--'; }
    else if (k === 'power') { r = power(card.id); text = r ? fmtP(r.v) : '--'; }
    else { r = val(card.id, NF[k].sigs[0]); text = r ? fmt(r.v, NF[k].dec) : '--'; }
    return { text, fresh: !!(r && r.fresh) };
}
function batValue(k) {
    if (k === 'sog') { const r = gpsSpeed(); return { text: r ? r.v.toFixed(1) : '--', fresh: !!(r && r.fresh) }; }
    const st = bmsState(), b = linkState === 'up' && link && link.bms, fresh = st !== 'off' && st !== 'nolink';
    const has = (bit) => b && (b.have & bit), has2 = (bit) => b && (b.have2 & bit);
    const T = (ok, f) => ({ text: ok ? f() : '--', fresh });
    switch (k) {
    case 'soc':   return T(has(0x20), () => b.soc.toFixed(0));
    case 'power': return T(has(0x10), () => fmtP(-b.current * b.voltage));
    case 'out':   return T(has(0x10), () => (-b.current).toFixed(1));
    case 'v':     return T(has(0x10), () => b.voltage.toFixed(1));
    case 'tmax':  return T(has(0x04), () => String(b.tempMax));
    case 'tmin':  return T(has(0x04), () => String(b.tempMin));
    case 'cmin':  return T(has(0x02), () => String(b.cellMinMv));
    case 'cmax':  return T(has(0x02), () => String(b.cellMaxMv));
    case 'cdiff': return T(has(0x02), () => String(b.cellMaxMv - b.cellMinMv));
    case 'rem':   return T(has2(0x80), () => b.remainingAh.toFixed(0));
    case 'empty': return T(has2(0x10), () => String(b.minToEmpty));
    default:      return { text: '--', fresh: false };
    }
}

function chgValue(k) {
    const b = link && link.bms, on = chargerOn(b) && linkState === 'up';
    const T = (ok, f) => ({ text: ok ? f() : '--', fresh: on });
    switch (k) {
    case 'a':    return T(on, () => b.chgA.toFixed(1));
    case 'p':    return T(on, () => fmtP(b.chgA * b.chgV));
    case 'v':    return T(on, () => b.chgV.toFixed(1));
    case 'soc':  return batValue('soc');
    case 'maxa': return T(on && (b.chgFlags & CHG_FLAG.COMMAND), () => b.chgMaxA.toFixed(1));
    case 'maxv': return T(on && (b.chgFlags & CHG_FLAG.COMMAND), () => b.chgMaxV.toFixed(1));
    default:     return { text: '--', fresh: false };
    }
}

/* Which cards are on the home screen now: the charger only while it is on, and then in
 * place of the thrusters when they are all off (otherwise in addition). */
function visibleCards() {
    const cs = chargerState();
    const chg = cfg.cards.some((c) => c.type === 'charger' && c.show !== false) && cs !== 'off' && cs !== 'nolink';
    const nodesOff = nodeCards().every((c) => !['on', 'warn', 'fault', 'starting'].includes(nodeState(c.id)));
    return cfg.cards.map((c) => (c.type === 'charger' ? chg && c.show !== false
        : c.type === 'battery' ? c.show !== false : !(chg && nodesOff)));
}

/* ---------------------------------------------------------------- the boat drawing
 * An SVG (the default, or one loaded in settings > Display). A card points at an element
 * of it by id ("mark"): that element is outlined in the card's state colour, tapping it
 * opens the card's details, and the leader line runs from it to the card. */

const BOAT_KEY = 'boatSvg';
let boatSvgEl = null, boatDirty = true;

/** parse and clean an SVG text (no scripts, no event handlers, no external links) */
function cleanSvg(text) {
    const doc = new DOMParser().parseFromString(text, 'image/svg+xml');
    const svg = doc.documentElement;
    if (!svg || svg.nodeName.toLowerCase() !== 'svg' || doc.querySelector('parsererror')) return null;
    svg.querySelectorAll('script, foreignObject, iframe, object, embed, a').forEach((e) => e.remove());
    for (const el of [svg, ...svg.querySelectorAll('*')]) {
        for (const a of Array.from(el.attributes)) {
            const n = a.name.toLowerCase(), v = a.value.trim().toLowerCase();
            if (n.startsWith('on')) el.removeAttribute(a.name);
            else if ((n === 'href' || n === 'xlink:href') && !v.startsWith('#') && !v.startsWith('data:image/')) el.removeAttribute(a.name);
        }
    }
    return svg;
}
function boatText() { return localStorage.getItem(BOAT_KEY) || DEFAULT_BOAT_SVG; }

/** ids in the drawing a card can point at */
function boatIds() {
    const svg = cleanSvg(boatText());
    if (!svg) return [];
    return Array.from(svg.querySelectorAll('[id]')).filter((e) => !e.closest('defs, clipPath, mask, title') &&
        e.nodeName !== 'svg').map((e) => e.id);
}

const NS = 'http://www.w3.org/2000/svg';
function buildBoat() {
    const wrap = $('#boat-wrap');
    wrap.innerHTML = '';
    let svg = cleanSvg(boatText()) || cleanSvg(DEFAULT_BOAT_SVG);
    svg = document.importNode(svg, true);
    svg.id = 'boat';
    svg.removeAttribute('width'); svg.removeAttribute('height');
    svg.setAttribute('preserveAspectRatio', 'xMidYMid meet');
    wrap.appendChild(svg);
    boatSvgEl = svg;
    cfg.cards.forEach((c, i) => {
        const rt = cardRt[i];
        if (!rt) return;
        rt.mark = null; rt.arrows = null;
        if (!c.mark) return;
        let el = null;
        try { el = svg.querySelector('#' + CSS.escape(c.mark)); } catch (e) { /* bad id */ }
        if (!el) return;
        el.classList.add('mark');
        rt.mark = el;
        if (c.type === 'battery') addSocBars(el, rt);
        let bb;
        try { bb = el.getBBox(); } catch (e) { return; }
        if (!bb.width && !bb.height) return;
        const parent = el.parentNode, tf = el.getAttribute('transform');
        const hit = document.createElementNS(NS, 'rect');
        const pad = Math.max(10, 0.15 * Math.max(bb.width, bb.height));
        hit.setAttribute('x', bb.x - pad); hit.setAttribute('y', bb.y - pad);
        hit.setAttribute('width', bb.width + 2 * pad); hit.setAttribute('height', bb.height + 2 * pad);
        hit.setAttribute('class', 'hitbox');
        if (tf) hit.setAttribute('transform', tf);
        hit.addEventListener('click', () => openCard(i));
        parent.appendChild(hit);
        if (c.type === 'node' && c.bars) {
            const fs = Math.max(24, bb.height * 1.3), cy = bb.y + bb.height / 2 + fs * 0.35;
            rt.arrows = {};
            for (const [side, x, ch] of [['port', bb.x - fs * 0.9, '◀'], ['stbd', bb.x + bb.width + fs * 0.9, '▶']]) {
                const t = document.createElementNS(NS, 'text');
                t.setAttribute('x', x); t.setAttribute('y', cy); t.setAttribute('text-anchor', 'middle');
                t.setAttribute('font-size', fs); t.setAttribute('class', 'arrow');
                if (tf) t.setAttribute('transform', tf);
                t.textContent = ch;
                parent.appendChild(t);
                rt.arrows[side] = t;
            }
        }
    });
    boatDirty = false;
}

/* Charge bars in the battery mark: each of its rectangles (or the mark itself) gets 5
 * segments, filled bottom-up with the state of charge. Muted colours, red at the bottom
 * to green at the top. They sit outside the mark (its state colour would cover them). */
const SEG_COLORS = ['#a9544f', '#b3824a', '#a69a4c', '#6f9a5c', '#4e9369'];
function addSocBars(mark, rt) {
    el_rects: {
        const rects = mark.tagName.toLowerCase() === 'rect' ? [mark] : Array.from(mark.querySelectorAll('rect'));
        if (!rects.length) break el_rects;
        mark.classList.add('batmark');
        const g = document.createElementNS(NS, 'g');
        const tf = mark.tagName.toLowerCase() === 'rect' ? null : mark.getAttribute('transform');
        if (tf) g.setAttribute('transform', tf);
        if (mark.tagName.toLowerCase() === 'rect' && mark.getAttribute('transform')) g.setAttribute('transform', mark.getAttribute('transform'));
        g.style.pointerEvents = 'none';
        rt.segs = SEG_COLORS.map(() => []);
        for (const r of rects) {
            let bb;
            try { bb = r.getBBox(); } catch (e) { continue; }
            if (!bb.width || !bb.height) continue;
            const padX = bb.width * 0.16, padY = bb.height * 0.06, gap = bb.height * 0.035;
            const h = (bb.height - 2 * padY - 4 * gap) / 5;
            for (let k = 0; k < 5; k++) {
                const s = document.createElementNS(NS, 'rect');
                s.setAttribute('x', bb.x + padX); s.setAttribute('width', bb.width - 2 * padX);
                s.setAttribute('y', bb.y + bb.height - padY - (k + 1) * h - k * gap); s.setAttribute('height', h);
                s.setAttribute('rx', Math.min(4, h / 4));
                s.setAttribute('class', 'socseg off');
                s.setAttribute('fill', SEG_COLORS[k]);
                g.appendChild(s);
                rt.segs[k].push(s);
            }
        }
        mark.parentNode.insertBefore(g, mark.nextSibling);
    }
}
function renderSocBars(rt, b, charging) {
    if (!rt.segs) return;
    const soc = b && (b.have & 0x20) ? Math.max(0, Math.min(100, b.soc)) : null;
    const n = soc === null ? 0 : Math.max(soc > 0 ? 1 : 0, Math.round(soc / 20));
    rt.segs.forEach((list, k) => list.forEach((s) => {
        const cls = 'socseg' + (k < n ? '' : ' off') + (charging && k === n && n < 5 ? ' next' : '');
        if (s.getAttribute('class') !== cls) s.setAttribute('class', cls);
    }));
}

/* leader lines from each mark to its card, staggered so that they don't overlap */
function drawLeaders() {
    const svg = $('#leaders'), base = $('#scr-home').getBoundingClientRect();
    if (!base.width) return;
    const boatRight = $('#boat-wrap').getBoundingClientRect().right - base.left;
    const cardsLeft = $('#cards').getBoundingClientRect().left - base.left;
    let html = '', k = 0;
    const n = cardRt.filter((r) => r && r.mark).length;
    cardRt.forEach((rt, i) => {
        if (!rt || !rt.mark) return;
        const pr = rt.mark.getBoundingClientRect(), cr = rt.el.getBoundingClientRect();
        const x0 = pr.right - base.left + 4, y0 = pr.top + pr.height / 2 - base.top;
        const xm = boatRight + (cardsLeft - boatRight) * (0.25 + 0.5 * (n > 1 ? k / (n - 1) : 0.5));
        const y1 = cr.top + Math.min(36, cr.height / 2) - base.top;
        html += `<path id="ld-${i}" d="M${x0},${y0} H${xm} V${y1} H${cardsLeft}"/>`;
        k++;
    });
    svg.innerHTML = html;
    cardRt.forEach((rt, i) => { if (rt) rt.leader = $('#ld-' + i); });
}

/* ---------------------------------------------------------------- home screen: cards */

let cardRt = [];                 /* per card: { el, vals: {k: <b>}, bars, mark, arrows, leader, socfill } */
let shownKey = '';

function buildHome() {
    const box = $('#cards');
    box.innerHTML = '';
    const vis = visibleCards();
    shownKey = vis.join();
    cardRt = cfg.cards.map((c, i) => {
        if (!vis[i]) return null;
        const el = document.createElement('article');
        el.className = `card size-${c.size || 2}`;
        const big = c.fields.filter((f) => f.big), small = c.fields.filter((f) => !f.big);
        const defs = DEFS[c.type];
        const v = (f, cls) => `<div class="v ${cls}"><b data-f="${f.k}">--</b><i>${esc(unitText(defs[f.k].unit))}</i>` +
            `<s>${esc(defs[f.k].label)}</s>${cls === 'big' && c.type !== 'node' && f.k === 'soc' ? '<div class="socbar"><div class="socfill"></div></div>' : ''}</div>`;
        el.innerHTML = `<div class="banner"></div><header><h2>${esc(c.name)}</h2><span class="chip"></span><span class="more">&#x203A;</span></header>` +
            `<div class="row">${big.map((f) => v(f, 'big')).join('')}` +
            (small.length ? `<div class="v small stack">${small.map((f) => `<div><b data-f="${f.k}">--</b><i>${esc(unitText(defs[f.k].unit))}</i><s>${esc(defs[f.k].label)}</s></div>`).join('')}</div>` : '') +
            `</div>` +
            (c.type === 'node' && c.bars ? `<div class="stripe"><span class="lbl">PORT</span><div class="bars port">${'<span></span>'.repeat(5)}</div>` +
                `<div class="mid"></div><div class="bars stbd">${'<span></span>'.repeat(5)}</div><span class="lbl">STBD</span></div>` : '') +
            (c.type === 'battery' ? '<div class="chg" hidden></div>' : '');
        el.addEventListener('click', () => openCard(i));
        box.appendChild(el);
        const vals = {};
        el.querySelectorAll('b[data-f]').forEach((b) => { vals[b.dataset.f] = b; });
        return { el, vals, socfill: el.querySelector('.socfill'), chg: el.querySelector('.chg'),
                 bars: c.bars ? { port: el.querySelectorAll('.bars.port span'), stbd: el.querySelectorAll('.bars.stbd span') } : null };
    });
    boatDirty = true;
}

/* big figures as large as the card allows */
function sizeCards() {
    cardRt.forEach((rt, i) => {
        if (!rt) return;
        const c = cfg.cards[i], el = rt.el;
        const nBig = c.fields.filter((f) => f.big).length || 1;
        const stack = el.querySelector('.v.stack'), row = el.querySelector('.row');
        const w = el.clientWidth - 40 - (stack ? stack.offsetWidth + 20 : 0);
        /* the room the figures really have: the row (below the title or the fault banner) */
        const h = row ? row.clientHeight : el.clientHeight - 40;
        const big = Math.max(20, Math.min(h * 0.62, w / (nBig * 3.6), 120));
        el.style.setProperty('--big', big.toFixed(0) + 'px');
    });
}

function layoutHome() {
    if (boatDirty) buildBoat();
    sizeCards();
    drawLeaders();
}

function faultBanner(id) {
    const f = (link && link.faults.get(id)) || [];
    if (!f.length) return '';
    const worst = f.slice().sort((a, b) => faultInfo(b).level - faultInfo(a).level)[0];
    return '⚠  ' + faultInfo(worst).message + (f.length > 1 ? `  (+${f.length - 1})` : '');
}

function showState(rt, st, banner) {
    stateClass(rt.el, st); stateClass(rt.mark, st); stateClass(rt.leader, st);
    const chip = rt.el.querySelector('.chip');
    if (chip.textContent !== CHIP[st]) chip.textContent = CHIP[st];
    const b = rt.el.querySelector('.banner');
    if (b.classList.contains('on') !== !!banner) requestAnimationFrame(sizeCards);
    b.classList.toggle('on', !!banner);
    if (banner && b.textContent !== banner) b.textContent = banner;
}

function renderHome() {
    if (visibleCards().join() !== shownKey) { buildHome(); requestAnimationFrame(layoutHome); }
    cfg.cards.forEach((c, i) => {
        const rt = cardRt[i];
        if (!rt) return;
        if (c.type === 'node') {
            const st = nodeState(c.id);
            showState(rt, st, st === 'nolink' ? '' : faultBanner(c.id));
            for (const f of c.fields) { const r = nodeValue(c, f.k); setB(rt.vals[f.k], r.text, r.fresh); }
            if (rt.bars) {
                const d = val(c.id, BARS_SIG);
                const pct = d && d.fresh ? d.v : 0;
                const n = Math.abs(pct) < 1 ? 0 : Math.min(5, Math.ceil(Math.abs(pct) / 20));
                const toStbd = (pct > 0) !== !!c.invert;
                for (const side of ['port', 'stbd']) {
                    const on = n && (side === 'stbd') === toStbd;
                    rt.bars[side].forEach((s, k) => { s.className = on && k < n ? 'b' + k : ''; });
                    if (rt.arrows) rt.arrows[side].classList.toggle('on', !!on);
                }
            }
            return;
        }
        if (c.type === 'charger') {
            const st = chargerState(), b = link && link.bms;
            showState(rt, st, st === 'warn' ? '\u26A0  Charger: ' + chargerFaultText(b.chgStatus) : '');
            for (const f of c.fields) { const r = chgValue(f.k); setB(rt.vals[f.k], r.text, r.fresh); }
            if (rt.socfill) {
                const soc = b && (b.have & 0x20) ? Math.max(0, Math.min(100, b.soc)) : 0;
                rt.socfill.style.width = soc + '%';
            }
            return;
        }
        /* battery */
        const st = bmsState(), b = link && link.bms;
        let alert = '';
        if (st === 'fault') alert = '⚠  Battery not OK (BMS critical)';
        else if (st === 'warn' && chargerOn(b) && (b.chgStatus & CHG_FAULTS)) alert = '⚠  Charger: ' + chargerFaultText(b.chgStatus);
        else if (st === 'warn') alert = '⚠  ' + ((b.ctrl[2] & 0x04) ? 'Discharge limited by the BMS' : 'Charging limited by the BMS');
        showState(rt, st, alert);
        for (const f of c.fields) { const r = batValue(f.k); setB(rt.vals[f.k], r.text, r.fresh); }
        if (rt.socfill) {
            const soc = b && (b.have & 0x20) ? Math.max(0, Math.min(100, b.soc)) : 0;
            rt.socfill.style.width = soc + '%';
            rt.socfill.style.background = soc < 20 ? 'var(--fault)' : soc < 40 ? 'var(--warn)' : 'var(--ok)';
        }
        renderSocBars(rt, b, chargerOn(b) && b.chgA > 0.2);
        const cl = rt.chg;
        if (chargerOn(b) && linkState === 'up') {
            const bad = b.chgStatus & CHG_FAULTS;
            const txt = bad ? `Charger: ${chargerFaultText(b.chgStatus)}`
                : b.chgA > 0.2 ? `⚡ Charging ${b.chgA.toFixed(1)} A at ${b.chgV.toFixed(1)} V` +
                  (b.chgFlags & CHG_FLAG.COMMAND ? `  ·  BMS allows ${b.chgMaxV.toFixed(1)} V, ${b.chgMaxA.toFixed(1)} A` : '')
                : `Charger connected, not charging (${b.chgV.toFixed(1)} V)`;
            if (cl.textContent !== txt) cl.textContent = txt;
            cl.classList.toggle('warn', !!bad);
            cl.hidden = false;
        } else cl.hidden = true;
    });
}

function openCard(i) {
    const c = cfg.cards[i];
    if (!c) return;
    if (c.type !== 'node') show('battery'); else show('node', i);
}

/* ---------------------------------------------------------------- details screens */

/* key "power": battery voltage x battery current; dec -1: hex word */
const NODE_TILES = [
    ['rpm', 'Speed', 'rpm', 0], ['trq_act', 'Torque', 'Nm', 1], ['trq_dem', 'Torque demand', 'Nm', 1],
    ['trq_dem_pct', 'Demand', '%', 1], ['power', 'Power', 'P', 0], ['ibat', 'Battery current', 'A', 1],
    ['vbat', 'Battery voltage', 'V', 1], ['vcap', 'Capacitor voltage', 'V', 1], ['i_ac', 'Motor current', 'A rms', 0],
    ['v_ac', 'Motor voltage', 'V', 1], ['mod', 'Modulation', '%', 0], ['trq_max', 'Max torque', 'Nm', 1],
    ['trq_plim', 'Power limit torque', 'Nm', 1], ['t_hs', 'Heatsink', '°C', 0], ['t_motor', 'Motor', '°C', 0],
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
    setB(batTiles.age, b && b.ageMs !== 0xFFFFFFFF ? (b.ageMs / 1000).toFixed(1) : '--', !!b);

    let html;
    if (!b || !b.present) html = '<div class="none">no data</div>';
    else if (!has(0x80)) html = '<div class="none">control flags not received yet</div>';
    else {
        const on = (x) => (x & 0x01 ? 'on' : 'off');
        html = kv([
            ['Critical', b.ctrl[0] & 0x01 ? 'OK' + (b.ctrl[0] & 0x04 ? ' (precharge)' : '') : 'NOT OK', b.ctrl[0] & 0x01 ? '' : 'bad'],
            ['Charge', on(b.ctrl[1]) + (b.ctrl[1] & 0x04 ? ', limited' : ''), b.ctrl[1] & 0x04 ? 'warn' : ''],
            ['Discharge', on(b.ctrl[2]) + (b.ctrl[2] & 0x04 ? ', limited' : ''), b.ctrl[2] & 0x04 ? 'warn' : ''],
            ['Heating', on(b.ctrl[3])], ['Cooling', on(b.ctrl[4])],
            ['Balancing', (b.ctrl[5] & 0x01 ? 'cells in bypass' : 'no') + (b.ctrl[5] & 0x02 ? ', temp. relief' : '')],
        ].concat(has2(0x10) ? [['Full in', b.minToFull + ' min'], ['Empty in', b.minToEmpty + ' min']] : []));
    }
    lastFlagsHtml = setHtml($('#bat-flags'), html, lastFlagsHtml);

    if (!b || !(b.chgFlags & (CHG_FLAG.STATUS | CHG_FLAG.COMMAND))) html = '<div class="none">not heard (TC charger, 0x18FF50E5)</div>';
    else html = kv([
        ['Output', chargerOn(b) ? `${b.chgV.toFixed(1)} V  ${b.chgA.toFixed(1)} A` : 'no status'],
        ['Status', b.chgStatus & CHG_FAULTS ? chargerFaultText(b.chgStatus) : 'OK', b.chgStatus & CHG_FAULTS ? 'warn' : ''],
        ['BMS allows', b.chgFlags & CHG_FLAG.COMMAND ? `${b.chgMaxV.toFixed(1)} V  ${b.chgMaxA.toFixed(1)} A` : 'no command heard'],
        ['BMS says', b.chgFlags & CHG_FLAG.COMMAND ? (b.chgControl ? 'stop' : 'charge') : '--'],
    ]);
    lastChgHtml = setHtml($('#bat-chg'), html, lastChgHtml);

    const ver = (v) => `${v >> 8}.${String(v & 0xFF).padStart(2, '0')}`;
    if (!b || !b.present) html = '<div class="none">not found on the battery CAN bus</div>';
    else if (b.proto === 2) html = kv([['Protocol', 'Native 2.0'],
        ['Base', '0x' + (b.base >>> 0).toString(16).toUpperCase().padStart(8, '0') + (b.flags & 2 ? ' (found)' : '')],
        ['Hardware', ver(b.hwVersion)], ['Firmware', ver(b.fwVersion)], ['Serial', String(b.serial)]]);
    else html = kv([['Protocol', 'WatchMon CAN v1.4']].concat(has2(0x08) ? [['Shunt', b.shuntTemp + ' °C']] : [],
        has2(0x40) ? [['Supply', b.supplyV.toFixed(2) + ' V'], ['Ambient', b.ambientTemp + ' °C']] : []));
    lastDevHtml = setHtml($('#bat-dev'), html, lastDevHtml);
}

/* ---------------------------------------------------------------- views: what the T2 link polls
 * Per controller, for the screen shown: [signal key, period ms]. A Gen4 answers roughly
 * 100-200 reads per second; settings > Display shows the estimate for the home screen. */

const VIEW_DETAIL = [
    ['rpm', 200], ['trq_act', 200], ['trq_dem', 200], ['trq_dem_pct', 200],
    ['ibat', 200], ['i_ac', 200], ['vbat', 250], ['vcap', 250],
    ['v_ac', 250], ['mod', 250], ['trq_max', 500], ['trq_plim', 1000],
    ['t_hs', 1000], ['t_motor', 1000], ['t_motor_est', 1000],
    ['cb_temp', 1000], ['cb_volt', 1000], ['cb_ibat_mot', 1000], ['cb_ibat_reg', 1000],
    ['drive_state', 500], ['status', 500], ['fault', 1000], ['n_faults', 1000],
];
const VIEW_BACKGROUND = [['rpm', 1000], ['ibat', 1000]];

/** signal -> period for a card on the home screen */
function homeSignals(c) {
    const per = new Map();
    const put = (s, ms) => per.set(s, Math.min(per.get(s) || 1e9, ms));
    for (const f of c.fields) for (const s of (NF[f.k] ? NF[f.k].sigs : [])) put(s, f.ms || 1000);
    if (c.bars) put(BARS_SIG, BARS_MS);
    return per;
}
function viewFor(scr, i) {
    const c = cfg.cards[i];
    if (scr === 'home' || scr === 'settings' || scr === 'map') return [...homeSignals(c)];
    if (scr === 'node') return i === detail ? VIEW_DETAIL.filter(([k]) => cfg.advanced || !ADVANCED_TILES.has(k)) : VIEW_BACKGROUND;
    return VIEW_BACKGROUND;
}

/* bus load: an SDO read is a request and an answer, 8 data bytes each: about 2 x 125 bits */
const BITS_PER_READ = 250, GEN4_READS_OK = 100;
function busEstimate(cards) {
    const kbit = (link && link.settings && link.settings.can) || 250;
    const nodes = cards.filter((c) => c.type === 'node').map((c) => {
        const per = homeSignals(c);
        return { c, reads: [...per.values()].reduce((a, ms) => a + 1000 / ms, 0) };
    });
    const reads = nodes.reduce((a, n) => a + n.reads, 0);
    return { kbit, nodes, reads, pct: 100 * reads * BITS_PER_READ / (kbit * 1000) };
}

/* ---------------------------------------------------------------- settings: T2 link (Save + read back)
 * Rows of settings that live on the T2 link. A change is only marked; "Save" sends the
 * changed ones, then reads the settings back: a row shows "received" only when the T2
 * link reports the new value. Settings that restart it are checked after it is back. */

const T2_BASIC = [
    { n: 'sleep', label: 'Sleep when the thrusters are off', opts: [[1, 'On'], [0, 'Off']] },
    { n: 'sleepidle', label: '… after the thruster bus is quiet for', opts: [[30, '30 s'], [60, '1 min'], [300, '5 min'], [900, '15 min']] },
    { n: 'sleepconn', label: 'Sleep also while this app is connected', opts: [[0, 'No'], [1, 'Yes']] },
    { n: 'chgcheck', label: 'Asleep: look for the shore charger every', sub: 'awake while the charger is on, to read the battery',
      opts: [[0, 'Never'], [3, '3 min'], [5, '5 min'], [10, '10 min'], [15, '15 min']] },
    { n: 'chglisten', label: '… listening for', sub: 'the charger reports every second', opts: [[3, '3 s'], [5, '5 s'], [10, '10 s'], [25, '25 s']] },
];
const KBIT = [[125, '125'], [250, '250'], [500, '500'], [1000, '1000']];
const T2_ADV = [
    { n: 'can', label: 'Thruster CAN bit rate, kbit/s', sub: 'restarts the T2 link', opts: KBIT, restart: true },
    { n: 'bmskbit', label: 'Battery CAN bit rate, kbit/s', sub: 'Batrium and charger share it; restarts the T2 link', opts: KBIT, restart: true },
    { n: 'bmsbase', label: 'Batrium base address', sub: 'hex; 0 = find it; restarts the T2 link', hex: true, restart: true },
    { n: 'pdo', label: 'Values from the controllers\u2019 PDOs', sub: 'reads which TPDOs are enabled when a controller comes online; values that arrive in PDOs are not polled',
      opts: [[1, 'On'], [0, 'Off']] },
    { n: 'quiet', label: 'Silent on the thruster bus while nobody watches', opts: [[1, 'On'], [0, 'Off']] },
    { n: 'bootdelay', label: 'After a start, wait before talking to the controllers', opts: [[0, '0 s'], [5, '5 s'], [10, '10 s'], [20, '20 s'], [30, '30 s']] },
    { n: 'bmswake', label: 'Battery off at sleep: wake when it starts talking, then stay awake', sub: 's. Only for a battery bus that falls silent (Batrium switched off); one that always talks uses the charger check instead. 0 = never', num: [0, 3600] },
    { n: 'timeout', label: 'SDO timeout', sub: 'ms', num: [10, 60000] },
    { n: 'alive', label: 'A controller is offline after', sub: 'ms without a frame', num: [200, 60000] },
    { n: 'probe', label: 'Look for an absent controller every', sub: 'ms; 0 = never', num: [0, 600000] },
    { n: 'ident', label: 'Identification attempts', num: [1, 255] },
    { n: 'fails', label: 'Failures in a row before a value is suspended', num: [1, 100] },
    { n: 'retry', label: 'Read a suspended value again every', sub: 'ms', num: [1000, 3600000] },
    { n: 'faultlist', label: 'Read the fault list when a controller comes online', opts: [[1, 'On'], [0, 'Off']] },
];
const PIN_OFF = 1000000;

class T2Form {
    constructor(box, rows, saveBtn, msg) {
        this.box = box; this.rows = rows; this.saveBtn = saveBtn; this.msg = msg;
        this.pending = new Map();              /* name -> value */
        this.status = new Map();               /* name -> [cls, text] */
        this.verifyAfterRestart = new Map();   /* name -> value */
        box.addEventListener('click', (e) => this.click(e));
        box.addEventListener('change', (e) => this.change(e));
        saveBtn.onclick = () => this.save();
    }
    cur(n) { return linkState === 'up' && link.settings ? link.settings[n] : undefined; }
    shown(n) { return this.pending.has(n) ? this.pending.get(n) : this.cur(n); }
    mark(n, v) {
        if (v === this.cur(n)) this.pending.delete(n); else this.pending.set(n, v);
        this.status.delete(n);
        this.render();
    }
    click(e) {
        const b = e.target.closest('button[data-n]');
        if (!b || b.disabled) return;
        if (b.dataset.off) this.mark(b.dataset.n, PIN_OFF);
        else this.mark(b.dataset.n, +b.dataset.v);
    }
    change(e) {
        const inp = e.target.closest('input[data-n]');
        if (!inp) return;
        const row = this.rows.find((r) => r.n === inp.dataset.n);
        let v;
        if (row.hex) v = parseInt(inp.value.replace(/^0x/i, ''), 16);
        else if (row.pin) { if (!/^\d{6}$/.test(inp.value)) { this.status.set(row.n, ['err', '6 digits']); this.render(); return; } v = parseInt(inp.value, 10); }
        else v = parseInt(inp.value, 10);
        if (Number.isNaN(v) || (row.num && (v < row.num[0] || v > row.num[1]))) {
            this.status.set(row.n, ['err', row.num ? `${row.num[0]}–${row.num[1]}` : 'not a number']);
            this.render();
            return;
        }
        this.mark(row.n, v);
    }
    render() {
        const up = linkState === 'up' && link.settings;
        let html = '';
        for (const r of this.rows) {
            const v = this.shown(r.n), dis = up ? '' : ' disabled';
            let ctl;
            if (r.opts) {
                ctl = `<div class="seg">${r.opts.map(([x, t]) => `<button data-n="${r.n}" data-v="${x}" class="${v === x ? 'on' : ''}"${dis}>${esc(t)}</button>`).join('')}` +
                    (v !== undefined && !r.opts.some(([x]) => x === v) ? `<button class="on" disabled>${esc(String(v))}</button>` : '') + '</div>';
            } else if (r.pin) {
                const shownPin = v === undefined || v === PIN_OFF ? '' : String(v).padStart(6, '0');
                ctl = `<input class="num" data-n="${r.n}" inputmode="numeric" maxlength="6" placeholder="off" value="${shownPin}"${dis}>` +
                    `<button class="btn small" data-n="${r.n}" data-off="1"${dis}>Off</button>`;
            } else if (r.hex) {
                ctl = `<input class="num" data-n="${r.n}" value="${v === undefined ? '' : '0x' + (v >>> 0).toString(16).toUpperCase()}"${dis}>`;
            } else {
                ctl = `<input class="num" data-n="${r.n}" inputmode="numeric" value="${v === undefined ? '' : v}"${dis}>`;
            }
            const st = this.status.get(r.n) || (this.pending.has(r.n) ? ['pend', 'not saved yet'] : null);
            html += `<div class="set${this.pending.has(r.n) ? ' changed' : ''}"><label>${esc(r.label)}${r.sub ? `<small>${esc(r.sub)}</small>` : ''}</label>` +
                `<div class="ctl">${st ? `<span class="${st[0]}">${esc(st[1])}</span>` : ''}${ctl}</div></div>`;
        }
        this.box.innerHTML = html;
        this.saveBtn.disabled = !up || !this.pending.size;
        if (!up) this.msg.textContent = 'Connect to the T2 link to change these.';
        else if (this.pending.size) this.msg.textContent = `${this.pending.size} change(s) not saved yet`;
        else if (!this.msg.dataset.keep) this.msg.textContent = '';
    }
    async save() {
        if (linkState !== 'up' || !this.pending.size) return;
        const items = [...this.pending].sort((a, b) => !!this.row(a[0]).restart - !!this.row(b[0]).restart);
        const restarts = items.filter(([n]) => this.row(n).restart);
        if (restarts.length) {
            const pinOn = items.some(([n, v]) => n === 'blepin' && v !== PIN_OFF);
            if (!await ask('Save and restart?', `${restarts.map(([n]) => this.row(n).label).join(', ')}: the T2 link restarts to use ` +
                'the new value and reconnects by itself.' + (pinOn ? '\n\nWith a PIN, Android asks for it when the app connects again: enter the same 6 digits.' : ''),
            { yes: 'Save' })) return;
        }
        this.saveBtn.disabled = true;
        this.msg.dataset.keep = '1';
        this.msg.textContent = 'Saving…';
        let ok = 0, bad = 0, restarting = false;
        for (const [n, v] of items) {
            try {
                const r = await link.set(n, v);
                if (r.status === STATUS.OK_RESTARTING) {
                    this.status.set(n, ['pend', 'received; checking after the restart']);
                    this.verifyAfterRestart.set(n, v);
                    restarting = true;
                } else if (link.settings[n] === v) { this.status.set(n, ['ok', '✓ received by the T2 link']); ok++; }
                else { this.status.set(n, ['err', `T2 link reports ${link.settings[n]}`]); bad++; }
                this.pending.delete(n);
                if (restarting) break;               /* it is going away */
            } catch (e) { this.status.set(n, ['err', '✗ ' + e.message]); bad++; }
        }
        this.msg.textContent = restarting ? 'The T2 link restarts…' : bad ? `${ok} saved, ${bad} not` : `✓ ${ok} setting(s) saved and confirmed by the T2 link`;
        toast(this.msg.textContent);
        this.render();
        setTimeout(() => { delete this.msg.dataset.keep; }, 8000);
    }
    row(n) { return this.rows.find((r) => r.n === n); }
    /** after a (re)connect: confirm what was sent before a restart */
    verify() {
        for (const [n, v] of this.verifyAfterRestart) {
            this.status.set(n, link.settings[n] === v ? ['ok', '✓ active after the restart'] : ['err', `T2 link reports ${link.settings[n]}`]);
        }
        if (this.verifyAfterRestart.size) toast('T2 link back: settings checked');
        this.verifyAfterRestart.clear();
        for (const [n, v] of this.pending) if (link.settings[n] === v) this.pending.delete(n);
        this.render();
    }
}
const formBasic = new T2Form($('#t2-basic'), T2_BASIC, $('#t2-basic-save'), $('#t2-basic-msg'));
const formAdv = new T2Form($('#t2-adv'), T2_ADV, $('#t2-adv-save'), $('#t2-adv-msg'));

/* ---------------------------------------------------------------- settings: display (cards)
 * Edited as a draft; Save keeps it on the tablet and, in the app, adds the controllers
 * to the T2 link (and removes the ones taken off), confirming each. */

let draft = clone(cfg.cards);
const draftDirty = () => JSON.stringify(draft) !== JSON.stringify(cfg.cards);

function idOptions(i) {
    const used = new Set(draft.filter((c, k) => k !== i && c.type === 'node').map((c) => c.id));
    let html = '';
    for (let id = 1; id <= 127; id++) if (!used.has(id) || id === draft[i].id) html += `<option value="${id}"${id === draft[i].id ? ' selected' : ''}>${id}</option>`;
    return html;
}
function seg(act, i, cur, opts, extra = '') {
    return `<div class="seg">${opts.map(([v, t]) => `<button data-act="${act}" data-i="${i}" data-v="${v}"${extra} class="${String(cur) === String(v) ? 'on' : ''}">${esc(t)}</button>`).join('')}</div>`;
}

function renderCardList() {
    const ids = boatIds();
    const est = busEstimate(draft);
    let html = '';
    draft.forEach((c, i) => {
        const isNode = c.type === 'node', defs = DEFS[c.type];
        const reads = isNode ? est.nodes.find((n) => n.c === c).reads : 0;
        html += `<div class="ced"><div class="head">` +
            `<input class="text" data-act="name" data-i="${i}" value="${esc(c.name)}" maxlength="24">` +
            `<span class="grow note">${isNode ? 'Gen4 controller' : c.type === 'battery' ? 'Batrium battery' : 'TC charger: shown while it is on; in place of the thrusters when they are off'}</span>` +
            `<button class="btn small" data-act="up" data-i="${i}"${i ? '' : ' disabled'}>↑</button>` +
            `<button class="btn small" data-act="down" data-i="${i}"${i < draft.length - 1 ? '' : ' disabled'}>↓</button>` +
            (isNode ? `<button class="btn small" data-act="del" data-i="${i}">Remove</button>`
                    : seg('show', i, c.show === false ? 0 : 1, [[1, 'Shown'], [0, 'Hidden']])) + `</div>` +
            `<div class="props">` +
            (isNode ? `<label>Node ID <select data-act="id" data-i="${i}">${idOptions(i)}</select></label>` : '') +
            `<label>Size ${seg('size', i, c.size || 2, [[1, 'Slim'], [2, 'Normal'], [3, 'Large']])}</label>` +
            `<label>Marks <select data-act="mark" data-i="${i}"><option value="">(nothing)</option>` +
            ids.map((x) => `<option${x === c.mark ? ' selected' : ''}>${esc(x)}</option>`).join('') +
            (c.mark && !ids.includes(c.mark) ? `<option selected>${esc(c.mark)}</option>` : '') + `</select></label>` +
            (isNode ? `<label>Direction bars ${seg('bars', i, c.bars ? 1 : 0, [[1, 'On'], [0, 'Off']])}</label>` : '') +
            `</div><table>` +
            c.fields.map((f, j) => `<tr><td>${esc(defs[f.k].label)} <span class="note">${esc(unitText(defs[f.k].unit))}</span></td>` +
                `<td>${seg('big', i, f.big ? 1 : 0, [[1, 'Big'], [0, 'Small']], ` data-j="${j}"`)}</td>` +
                `<td>${isNode && NF[f.k].sigs.length ? `<select data-act="ms" data-i="${i}" data-j="${j}">` +
                    RATES.map((r) => `<option value="${r}"${r === (f.ms || 1000) ? ' selected' : ''}>every ${r < 1000 ? r + ' ms' : r / 1000 + ' s'}</option>`).join('') + `</select>`
                    : `<span class="note">${f.k === 'sog' ? 'GPS' : c.type === 'charger' ? 'sent by the charger' : 'sent by the battery'}</span>`}</td>` +
                `<td><button class="x" data-act="rmf" data-i="${i}" data-j="${j}">×</button></td></tr>`).join('') +
            `</table><div class="props"><select data-act="addf" data-i="${i}"><option value="">+ add a value…</option>` +
            Object.entries(defs).filter(([k]) => !c.fields.some((f) => f.k === k)).map(([k, d]) => `<option value="${k}">${esc(d.label)}</option>`).join('') +
            `</select>` + (isNode ? `<span class="${reads > GEN4_READS_OK ? 'warn' : 'note'}">about ${reads.toFixed(0)} reads/s from this controller` +
                (reads > GEN4_READS_OK ? ' — more than a Gen4 comfortably answers (about 100/s)' : '') + '</span>' : '') +
            `</div></div>`;
    });
    $('#cardlist').innerHTML = html;
    $('#btn-addnode').disabled = draft.filter((c) => c.type === 'node').length >= MAX_NODES;
    renderBusload(est);
    const dirty = draftDirty();
    $('#disp-save').disabled = !dirty;
    $('#disp-undo').disabled = !dirty;
    if (dirty) $('#disp-msg').textContent = 'Changes not saved yet';
    else if (!$('#disp-msg').dataset.keep) $('#disp-msg').textContent = '';
}

function renderBusload(est) {
    const bar = (pct, warn) => `<div class="bar"><div style="width:${Math.min(100, pct).toFixed(0)}%;background:var(--${warn ? 'warn' : 'ok'})"></div></div>`;
    let html = '';
    for (const n of est.nodes) {
        const pct = 100 * n.reads / GEN4_READS_OK;
        html += `${esc(n.c.name)} (node ${n.c.id}): about <b>${n.reads.toFixed(0)}</b> reads/s` + bar(pct, n.reads > GEN4_READS_OK);
    }
    html += `Thruster CAN bus: about <b>${est.pct.toFixed(1)} %</b> of ${est.kbit} kbit/s from polling` + bar(est.pct * 2, est.pct > 30) +
        '<span class="note">For the home screen; a details screen polls more of one controller while it is open. ' +
        'Values the controllers send by themselves (PDOs) are not polled, so the real load can be lower; their own ' +
        'heartbeats and PDOs come on top. A Gen4 answers about 100–200 reads per second.</span>';
    $('#busload').innerHTML = html;
}

function cardEdit(e, kind) {
    const t = e.target.closest('[data-act]');
    if (!t || (kind === 'click' && t.tagName !== 'BUTTON') || (kind === 'change' && t.tagName === 'BUTTON')) return;
    const i = +t.dataset.i, j = +t.dataset.j, c = draft[i], v = t.dataset.v !== undefined ? t.dataset.v : t.value;
    switch (t.dataset.act) {
    case 'name': c.name = v.trim() || c.name; break;
    case 'up': [draft[i - 1], draft[i]] = [draft[i], draft[i - 1]]; break;
    case 'down': [draft[i + 1], draft[i]] = [draft[i], draft[i + 1]]; break;
    case 'del': draft.splice(i, 1); break;
    case 'show': c.show = v === '1'; break;
    case 'id': c.id = +v; break;
    case 'size': c.size = +v; break;
    case 'mark': c.mark = v; break;
    case 'bars': c.bars = v === '1'; break;
    case 'big': c.fields[j].big = +v; break;
    case 'ms': c.fields[j].ms = +v; break;
    case 'rmf': c.fields.splice(j, 1); break;
    case 'addf': if (v) c.fields.push(c.type === 'node' && NF[v].sigs.length ? { k: v, big: 0, ms: 1000 } : { k: v, big: 0 }); break;
    default: return;
    }
    renderCardList();
}

function addNodeCard() {
    if (draft.filter((c) => c.type === 'node').length >= MAX_NODES) return;
    const used = new Set(draft.filter((c) => c.type === 'node').map((c) => c.id));
    let id = 1;
    while (used.has(id)) id++;
    const k = draft.findIndex((c) => c.type !== 'node');        /* after the other thrusters */
    draft.splice(k < 0 ? draft.length : k, 0, { type: 'node', id, name: 'THRUSTER ' + id, size: 2, mark: '', bars: false, invert: false,
        fields: [{ k: 'rpm', big: 1, ms: 200 }, { k: 'power', big: 1, ms: 200 }] });
    renderCardList();
}

async function saveDisplay() {
    const ids = draft.filter((c) => c.type === 'node').map((c) => c.id);
    if (new Set(ids).size !== ids.length) return ask('Not saved', 'Two cards use the same node ID.', { no: false });
    const before = nodeCards().map((c) => c.id);
    cfg.cards = clone(draft);
    saveCfg();
    buildHome();
    const msg = $('#disp-msg');
    msg.dataset.keep = '1';
    setTimeout(() => { delete msg.dataset.keep; }, 10000);
    $('#disp-save').disabled = true; $('#disp-undo').disabled = true;
    if (!IN_APP || linkState !== 'up') {
        msg.textContent = IN_APP ? 'Saved on this tablet; the T2 link gets the controllers when it connects.' : 'Saved in this browser.';
        return;
    }
    msg.textContent = 'Saved on this tablet; telling the T2 link…';
    const res = await syncNodes(before);
    msg.textContent = res.length ? res.join(' · ') : 'Saved. The T2 link already has these controllers ✓';
    applyViews();
}

/** the T2 link's controllers as the cards want them; texts of what was done */
async function syncNodes(before) {
    const want = nodeCards().map((c) => c.id), out = [];
    for (const id of want) {
        const n = link.nodes.get(id);
        if (n && n.configured) continue;
        try { await link.addNode(id); } catch (e) { out.push(`node ${id}: ✗ ${e.message}`); continue; }
        out.push(link.nodes.get(id) && link.nodes.get(id).configured ? `node ${id} added on the T2 link ✓` : `node ${id}: ✗ not confirmed`);
        try { await link.getFaults(id); } catch (e) { /* not online yet */ }
    }
    for (const id of before) {
        if (want.includes(id)) continue;
        const n = link.nodes.get(id);
        if (!n || !n.configured) continue;
        try { await link.removeNode(id); } catch (e) { out.push(`node ${id}: ✗ ${e.message}`); continue; }
        const m = link.nodes.get(id);
        out.push(!m || !m.configured ? `node ${id} removed from the T2 link ✓` : `node ${id}: ✗ still there`);
    }
    return out;
}

/* ---------------------------------------------------------------- Bluetooth PIN
 * The T2 link pairs only with the PIN (default 654321, README.md). The app answers
 * pairing requests with the PIN it stores (Native.pin()); changing it here changes both. */

async function changePin() {
    if (linkState !== 'up') return ask('Not connected', 'Connect to the T2 link first.', { no: false });
    const a = await ask('Change the Bluetooth PIN', 'New PIN for the T2 link, 6 digits:', { input: true, yes: 'Next' });
    if (a === null) return;
    if (!/^\d{6}$/.test(a)) return ask('Not changed', 'The PIN must be 6 digits.', { no: false });
    const b = await ask('Change the Bluetooth PIN', 'Enter the new PIN again:', { input: true, yes: 'Change' });
    if (b === null) return;
    if (a !== b) return ask('Not changed', 'The two PINs are not the same.', { no: false });
    const v = parseInt(a, 10);
    $('#pin-msg').textContent = 'Sending…';
    try {
        const r = await link.set('blepin', v);
        if (window.Native && Native.setPin) Native.setPin(a);
        pinCheck = v;
        $('#pin-msg').textContent = r.status === STATUS.OK_RESTARTING ? 'Received; the T2 link restarts, checking when it is back…'
            : link.settings.blepin === v ? '\u2713 received by the T2 link' : '\u2717 not confirmed';
        ask('Bluetooth PIN changed', 'The T2 link restarts with the new PIN. This tablet stays paired. Other phones and ' +
            'computers ask for the new PIN the next time they connect.', { no: false });
    } catch (e) { $('#pin-msg').textContent = '\u2717 ' + e.message; }
}
let pinCheck = null;
function verifyPin() {
    if (pinCheck === null || !link.settings) return;
    $('#pin-msg').textContent = link.settings.blepin === pinCheck ? '\u2713 new PIN active on the T2 link' : '\u2717 the T2 link has another PIN';
    pinCheck = null;
}

/* ---------------------------------------------------------------- settings: screen */

function segSet(sel, v) { $$(sel + ' button').forEach((b) => b.classList.toggle('on', b.dataset.v === String(v))); }
let tab = 'basic';

function showTab(name) {
    tab = name;
    $$('#tabs button').forEach((b) => b.classList.toggle('on', b.dataset.tab === name));
    $$('.tab').forEach((t) => { t.hidden = t.id !== 'tab-' + name; });
    if (name === 'basic') formBasic.render();
    if (name === 'advanced') { formAdv.render(); renderDirs(); }
    if (name === 'display') { $('#set-name').value = cfg.boatName; renderCardList(); }
    if (name === 'system') renderUpdates();
    renderSettings();
}

function renderDirs() {
    const bars = cfg.cards.map((c, i) => [c, i]).filter(([c]) => c.type === 'node' && c.bars);
    $('#dirs').innerHTML = bars.length ? bars.map(([c, i]) => `<div class="set"><label>${esc(c.name)} (node ${c.id}): positive demand pushes to</label>` +
        seg('dir', i, c.invert ? 'port' : 'stbd', [['stbd', 'Starboard'], ['port', 'Port']]) + '</div>').join('')
        : '<p class="note">No card with direction bars (settings > Display).</p>';
}

/* the parts that change while the settings are open (the forms are drawn on demand) */
function renderSettings() {
    segSet('#set-pwr', cfg.pwr);
    segSet('#set-spd', cfg.spd);
    segSet('#set-bright', cfg.brightness);
    segSet('#set-gps', cfg.gps ? 1 : 0);
    segSet('#set-adv', cfg.advanced ? 1 : 0);
    const g = gpsSpeed();
    $('#gps-note').textContent = !cfg.gps ? '' : window.Gps && !Gps.allowed() ? 'Location permission not given yet.'
        : gps.enabled === false ? 'The tablet\u2019s location (GPS) is switched off in Android.'
        : gps.error ? 'GPS: ' + gps.error : g && g.fresh ? `GPS fix, ${g.v.toFixed(1)} ${unitText('S')}` : 'Waiting for a GPS fix (needs a view of the sky).';
    const up = linkState === 'up';
    $('#set-conn').textContent = up ? `${cfg.t2name || 'T2 link'} · ${link.info ? link.info.fw : ''}`
        : (cfg.t2addr || webTransport ? `${cfg.t2name || cfg.t2addr}: ${linkText()}` : 'none chosen');
    $('#ver-app').textContent = window.Device ? Device.appVersion() : (typeof WEB_VERSION !== 'undefined' ? WEB_VERSION + ' (website)' : '--');
    $('#ver-fw').textContent = up && link.info ? link.info.fw : 'not connected';
    const fc = $('#fw-check');
    const fct = up ? fwCheck.text || 'checking\u2026' : '--';
    if (fc.textContent !== fct) fc.textContent = fct;
    fc.style.color = up && fwCheck.state === 'bad' ? 'var(--fault)' : up && fwCheck.state === 'ok' ? 'var(--ok)' : '';
    if (tab === 'system') renderKiosk();
    $('#set-bms').textContent = up ? `${link.settings.bmskbit} kbit/s` + (link.bms && link.bms.present ? ', Batrium found' : ', no Batrium heard') : '--';
}

function bindSettings() {
    $$('#tabs button').forEach((b) => b.onclick = () => showTab(b.dataset.tab));
    const local = (sel, f) => $$(sel + ' button').forEach((b) => b.onclick = () => { f(b.dataset.v); saveCfg(); renderSettings(); });
    local('#set-pwr', (v) => { cfg.pwr = v; buildHome(); buildTiles(); });
    local('#set-spd', (v) => { cfg.spd = v; buildHome(); });
    local('#set-bright', (v) => { cfg.brightness = parseFloat(v); applyBrightness(); });
    local('#set-gps', (v) => { cfg.gps = v === '1'; if (cfg.gps) gpsStart(); else gpsStop(); });
    local('#set-adv', (v) => { cfg.advanced = v === '1'; buildTiles(); });
    $('#set-name').onchange = () => { cfg.boatName = $('#set-name').value.trim() || DEFAULTS.boatName; saveCfg(); toast('Boat name saved'); };
    $('#btn-svg').onclick = () => $('#svg-file').click();
    $('#svg-file').onchange = async () => {
        const f = $('#svg-file').files[0];
        $('#svg-file').value = '';
        if (!f) return;
        const text = await f.text();
        if (!cleanSvg(text)) return ask('Not loaded', 'This file is not an SVG drawing.', { no: false });
        try { localStorage.setItem(BOAT_KEY, text); } catch (e) { return ask('Not loaded', 'The drawing is too large to keep.', { no: false }); }
        boatDirty = true;
        renderCardList();
        sendBoatIcon();
        toast('Drawing loaded. Choose under "Marks" what each card points at.');
    };
    $('#btn-svg-reset').onclick = () => { localStorage.removeItem(BOAT_KEY); boatDirty = true; renderCardList(); sendBoatIcon(); toast('Default drawing'); };
    $('#cardlist').addEventListener('click', (e) => cardEdit(e, 'click'));
    $('#cardlist').addEventListener('change', (e) => cardEdit(e, 'change'));
    $('#btn-addnode').onclick = addNodeCard;
    $('#btn-defaults').onclick = () => { draft = DEFAULT_CARDS(); renderCardList(); };
    $('#disp-undo').onclick = () => { draft = clone(cfg.cards); renderCardList(); };
    $('#disp-save').onclick = saveDisplay;
    $('#dirs').addEventListener('click', (e) => {
        const b = e.target.closest('button[data-act=dir]');
        if (!b) return;
        cfg.cards[+b.dataset.i].invert = b.dataset.v === 'port';
        draft = clone(cfg.cards);
        saveCfg(); renderDirs(); toast('Saved on this tablet');
    });
    $('#btn-monreset').onclick = () => {
        if (linkState !== 'up') return toast('Not connected to the T2 link');
        link.resetPolling().then(() => toast('Polling all signals afresh')).catch((e) => toast(e.message));
    };
    $('#btn-choose').onclick = () => chooseLink(true);
    $('#btn-pinchange').onclick = changePin;
}

function applyBrightness() { if (window.Device) Device.setBrightness(cfg.brightness); }

/* ---------------------------------------------------------------- modal */

let modalDone = null;
/** ask(title, text, { yes, no, input }) -> true / false, or the typed text / null with input */
function ask(title, text, o = {}) {
    if (modalDone) modalDone(null);
    $('#modal-title').textContent = title;
    $('#modal-text').textContent = text;
    const inp = $('#modal-input');
    inp.hidden = !o.input;
    inp.value = '';
    $('#modal-progress').hidden = true;
    $('#modal-yes').hidden = false;
    $('#modal-no').hidden = o.no === false;
    $('#modal-yes').textContent = o.yes || 'OK';
    $('#modal-no').textContent = o.no || 'Cancel';
    $('#modal').hidden = false;
    if (o.input) setTimeout(() => inp.focus(), 50);
    return new Promise((resolve) => {
        modalDone = (v) => { modalDone = null; $('#modal').hidden = true; resolve(v); };
        $('#modal-yes').onclick = () => modalDone(o.input ? inp.value : true);
        $('#modal-no').onclick = () => modalDone(o.input ? null : false);
    });
}
function progress(title, text, frac) {
    $('#modal-title').textContent = title;
    $('#modal-text').textContent = text;
    $('#modal-input').hidden = true;
    $('#modal-progress').hidden = false;
    $('#modal-bar').style.width = Math.round(frac * 100) + '%';
    $('#modal-yes').hidden = true;
    $('#modal-no').hidden = true;
    $('#modal').hidden = false;
}
function closeModal() { if (modalDone) modalDone(null); else $('#modal').hidden = true; }

/* ---------------------------------------------------------------- updates
 * Releases of the GitHub repository (Updater.kt): assets *.apk (this app) and *.bin
 * (T2 link firmware). Downloads stay on the tablet; nothing happens without a yes. */

const verOf = (s) => { const m = /(\d+)\.(\d+)\.(\d+)/.exec(s || ''); return m ? [+m[1], +m[2], +m[3]] : null; };
const verCmp = (a, b) => { for (let i = 0; i < 3; i++) if (a[i] !== b[i]) return a[i] - b[i]; return 0; };
const kind = (name) => (/\.apk$/i.test(name) ? 'app' : /\.bin$/i.test(name) ? 'fw' : /\.pmtiles$/i.test(name) ? 'map'
    : /waterways.*\.json\.gz$/i.test(name) ? 'route' : null);
const KIND_LABEL = { app: 'App', fw: 'T2 link firmware', map: 'Map (offline)', route: 'Waterways (routing)' };
let releases = JSON.parse(localStorage.getItem('releases') || '[]');
const dl = new Map();          /* name -> { done, total } while downloading */

function mapInUse() { try { const f = window.BoatMap && BoatMap.file ? BoatMap.file() : ''; return f ? JSON.parse(f).name : ''; } catch (e) { return ''; } }
function downloaded() {
    try { return JSON.parse(window.Updater ? Updater.files() : '[]'); } catch (e) { return []; }
}

function renderUpdates() {
    if (!window.Updater) { $('#rel-list').innerHTML = '<p class="note">Only in the Android app.</p>'; return; }
    $('#upd-folder').textContent = Updater.folder();
    const have = new Map(downloaded().map((f) => [f.name, f]));
    const appV = verOf(Device.appVersion()), fwV = verOf(linkState === 'up' && link.info ? link.info.fw : '');
    const row = (name, label, size, url) => {
        const k = kind(name), f = have.get(name), d = dl.get(name);
        const v = verOf(name);
        const cur = k === 'app' ? appV : fwV;
        const note = v && cur ? (verCmp(v, cur) > 0 ? ' · newer' : verCmp(v, cur) === 0 ? ' · installed' : ' · older') : '';
        let act;
        if (d) act = `<small>${d.total ? Math.round(100 * d.done / d.total) : 0} %</small>`;
        else if (f && (k === 'map' || k === 'route')) act = `<small>${mapInUse() === name || (k === 'route' && window.BoatMap && BoatMap.waterways && BoatMap.waterways() === name) ? 'in use' : 'on the tablet'}</small>` +
                          `<button class="btn small" data-do="rm" data-n="${esc(name)}">Delete</button>`;
        else if (f) act = `<button class="btn small primary" data-do="${k}" data-n="${esc(name)}">${k === 'app' ? 'Install' : 'Flash'}</button>` +
                          `<button class="btn small" data-do="rm" data-n="${esc(name)}">Delete</button>`;
        else act = url ? `<button class="btn small" data-do="dl" data-n="${esc(name)}" data-u="${esc(url)}">Download</button>` : '';
        return `<div class="asset"><span>${esc(label)}<small> ${esc(name)} · ${Math.round(size / 1024)} kB${note}</small></span>${act}</div>`;
    };
    let html = '';
    for (const r of releases) {
        const assets = (r.assets || []).filter((a) => kind(a.name));
        if (!assets.length) continue;
        html += `<div class="rel"><div class="h"><b>${esc(r.name || r.tag_name)}</b><span>${esc((r.published_at || '').slice(0, 10))}${r.prerelease ? ' · pre-release' : ''}</span></div>` +
            assets.map((a) => row(a.name, KIND_LABEL[kind(a.name)], a.size, a.browser_download_url)).join('') + '</div>';
    }
    $('#rel-list').innerHTML = html || '<p class="note">No releases loaded. "Check now" needs internet.</p>';
    const inReleases = new Set(releases.flatMap((r) => (r.assets || []).map((a) => a.name)));
    const local = [...have.values()].filter((f) => kind(f.name) && !inReleases.has(f.name));
    $('#dl-list').innerHTML = local.length ? '<div class="rel"><div class="h"><b>Other files on the tablet</b></div>' +
        local.map((f) => row(f.name, KIND_LABEL[kind(f.name)], f.size, null)).join('') + '</div>' : '';
}

window.UPD = {
    onReleases(json, err) {
        if (err) { toast('GitHub: ' + err); return; }
        try {
            releases = JSON.parse(json).filter((r) => !r.draft).map((r) => ({
                name: r.name, tag_name: r.tag_name, published_at: r.published_at, prerelease: r.prerelease,
                assets: (r.assets || []).map((a) => ({ name: a.name, size: a.size, browser_download_url: a.browser_download_url })),
            }));
            localStorage.setItem('releases', JSON.stringify(releases));
            toast(releases.length ? `${releases.length} release(s) found` : 'No releases on GitHub yet');
        } catch (e) { toast('GitHub: unexpected answer'); }
        renderUpdates();
    },
    onProgress(name, done, total) { dl.set(name, { done, total }); renderUpdates(); },
    onDownloaded(name, ok, err) { dl.delete(name); toast(ok ? `Downloaded ${name}` : `Download failed: ${err}`); renderUpdates(); },
    onInstall(state, text) {
        if (state === 'failed') { closeModal(); ask('Update not installed', text || 'install failed', { no: false }); }
        else if (state === 'done') toast('App updated');
        else if (text) toast(text);
    },
};

async function installApp(name) {
    if (!Updater.canInstall()) {
        if (await ask('Allow updates', 'Android must first allow this app to install updates. Switch on "Allow from this source" on the next page, then come back and press Install again.', { yes: 'Open' }))
            Updater.allowInstalls();
        return;
    }
    if (!await ask('Install the app update?', `${name}\n\nThe app closes and starts again with the new version. Its settings are kept.`, { yes: 'Install' })) return;
    toast('Installing…');
    Updater.installApk(name);
}

async function flashFirmware(name) {
    if (linkState !== 'up') return ask('Not connected', 'Connect to the T2 link first.', { no: false });
    const f = downloaded().find((x) => x.name === name);
    if (!f) return;
    const cur = link.info ? link.info.fw : '?';
    if (!await ask('Update the T2 link?', `${name} (${Math.round(f.size / 1024)} kB)\nnow: ${cur}\n\n` +
        'It takes one to two minutes. Meanwhile the screens show no new values; the thrusters are not affected. ' +
        'At the end the T2 link checks the firmware and restarts. If the new firmware fails to start, it goes back to the old one.', { yes: 'Flash' })) return;
    const img = new Uint8Array(f.size);
    for (let off = 0; off < f.size; off += 49152) img.set(b64decode(Updater.readChunk(name, off, 49152)), off);
    if (img[0] !== 0xE9) return ask('Not firmware', 'This file is not an ESP32 firmware image.', { no: false });
    let fi = null;
    try { fi = await fwImageInfo(img); } catch (e) { /* no crypto.subtle: the T2 link still checks */ }
    if (fi && fi.keyDigest !== FW_KEY_DIGEST)
        return ask('Not sent', fi.keyDigest ? 'This file is signed with another key than the project\u2019s. The T2 link would refuse it.'
            : 'This file is not signed. The T2 link only accepts firmware signed with the project key.', { no: false });
    if (fi && link.info && fi.sha256 && fi.sha256 === link.info.fwSha256)
        if (!await ask('Already installed', 'The T2 link runs exactly this firmware already. Send it anyway?', { yes: 'Send' })) return;
    const t0 = Date.now();
    progress('Updating the T2 link', 'Sending…', 0);
    try { await link.subscribe(SUB.STATE); } catch (e) { /* fewer notifications while sending; not essential */ }
    try {
        const r = await link.updateFirmware(img, (done, total) => {
            const sec = (Date.now() - t0) / 1000, rate = done / Math.max(sec, 0.1);
            progress('Updating the T2 link', `${Math.round(done / 1024)} of ${Math.round(total / 1024)} kB · about ${Math.max(0, Math.round((total - done) / rate))} s left`, done / total);
        });
        closeModal();
        ask('T2 link updated', ((r && r.text) || 'Restarting') + `\nSent in ${Math.round((Date.now() - t0) / 1000)} s. It reconnects by itself.`, { no: false });
    } catch (e) {
        closeModal();
        try { await link.subscribe(SUB.ALL); } catch (x) { /* gone */ }
        ask('Update failed', e.message + '\n\nThe T2 link keeps its current firmware.', { no: false });
    }
}

function bindUpdates() {
    $('#btn-releases').onclick = () => { if (window.Updater) { toast('Asking GitHub…'); Updater.releases(); } };
    const click = async (e) => {
        const b = e.target.closest('button[data-do]');
        if (!b) return;
        const n = b.dataset.n;
        if (b.dataset.do === 'dl') {
            if (kind(n) === 'map') {
                if (Updater.metered && Updater.metered()) return ask('Not over mobile data', 'Maps are large (several hundred MB). Download them over Wi-Fi (at home or in the marina), not over the boat\u2019s 4G.', { no: false });
                if (!await ask('Download the map?', `${n}\n\nThis is a large file; it is used without internet afterwards. The newest map on the tablet is used.`, { yes: 'Download' })) return;
            }
            dl.set(n, { done: 0, total: 0 }); renderUpdates(); Updater.download(b.dataset.u, n);
        }
        else if (b.dataset.do === 'rm') { if (await ask('Delete?', n, { yes: 'Delete' })) { Updater.remove(n); renderUpdates(); } }
        else if (b.dataset.do === 'app') installApp(n);
        else if (b.dataset.do === 'fw') flashFirmware(n);
    };
    $('#rel-list').onclick = click;
    $('#dl-list').onclick = click;
}

/* ---------------------------------------------------------------- kiosk */

function kioskState() { try { return JSON.parse(Device.kioskState()); } catch (e) { return { owner: false, enabled: false, locked: false }; } }

function renderKiosk() {
    if (!window.Device) return;
    const k = kioskState();
    segSet('#set-kiosk', k.enabled ? 1 : 0);
    $('#row-android').hidden = k.locked;
    $('#row-owner').hidden = !k.owner;
    const t = k.owner
        ? 'Full kiosk: this app is the tablet\u2019s home screen; no status bar, no lock screen; the screen stays on while charging. The power button menu still works.'
        : 'Basic kiosk (screen pinning). For a full kiosk, make this app the device owner once over USB: adb shell dpm set-device-owner app.gen4boat.monitor/.AdminReceiver (see FUNCTION_GUIDE.md).';
    if ($('#kiosk-note').textContent !== t) $('#kiosk-note').textContent = t;
}

function bindKiosk() {
    if (!window.Device) return;
    $$('#set-kiosk button').forEach((b) => b.onclick = async () => {
        const on = b.dataset.v === '1';
        if (on) { Device.setKiosk(true, ''); setTimeout(renderSettings, 500); return; }
        const pin = await ask('Leave kiosk mode', 'Enter the kiosk PIN (0000 until you change it).', { input: true, yes: 'Leave' });
        if (pin === null) return;
        if (!Device.setKiosk(false, pin)) toast('Wrong PIN');
        setTimeout(renderSettings, 500);
    });
    $('#btn-pin').onclick = async () => {
        const old = await ask('Change the kiosk PIN', 'Current PIN (0000 until changed):', { input: true, yes: 'Next' });
        if (old === null) return;
        const neu = await ask('Change the kiosk PIN', 'New PIN, 4 to 8 digits:', { input: true, yes: 'Save' });
        if (neu === null) return;
        toast(Device.setKioskPin(old, neu) ? 'PIN changed' : 'Not changed: wrong PIN, or not 4 to 8 digits');
    };
    $('#btn-android').onclick = () => Device.openAndroidSettings();
    $('#btn-owner').onclick = async () => {
        const pin = await ask('Release device owner', 'The app stops being the tablet\u2019s device owner (needed before it can be uninstalled). The kiosk is switched off. Enter the kiosk PIN:', { input: true, yes: 'Release' });
        if (pin === null) return;
        toast(Device.releaseOwner(pin) ? 'Device owner released' : 'Wrong PIN');
        setTimeout(renderSettings, 500);
    };
}

/* ---------------------------------------------------------------- firmware check
 * On connect the T2 link reports the SHA-256 of the key its firmware is signed with and
 * the firmware's own SHA-256 (INFO). The key must be the project's (FW_KEY_DIGEST, built
 * in); the checksum is matched against the firmware files on the tablet. A device
 * running foreign firmware could report anything, so this is a check for mistakes and
 * tampering in the open, not a proof; the proof is that the T2 link only installs updates
 * signed with the project key. */

const fwInfoCache = new Map();          /* file name -> { sha256, keyDigest } */
async function fileFwInfo(name, size) {
    if (fwInfoCache.has(name)) return fwInfoCache.get(name);
    const img = new Uint8Array(size);
    for (let off = 0; off < size; off += 49152) img.set(b64decode(Updater.readChunk(name, off, 49152)), off);
    let info = null;
    try { info = await fwImageInfo(img); } catch (e) { /* no crypto.subtle */ }
    fwInfoCache.set(name, info);
    return info;
}

let fwCheck = { state: 'unknown', text: '' };
let fwWarned = '';
async function checkFirmware() {
    const i = link && link.info;
    if (!i) return;
    const short = (h) => (h || '').slice(0, 8);
    if (i.keyDigest === undefined) fwCheck = { state: 'old', text: 'not reported (firmware before 1.3.1)' };
    else if (/^0+$/.test(i.keyDigest)) fwCheck = { state: 'bad', text: '\u26A0 unsigned firmware' };
    else if (i.keyDigest !== FW_KEY_DIGEST) fwCheck = { state: 'bad', text: `\u26A0 signed with an unknown key (${short(i.keyDigest)})` };
    else fwCheck = { state: 'ok', text: `\u2713 signed with the project key (${short(i.keyDigest)})` };
    if (i.fwSha256) {
        fwCheck.text += ` \u00B7 checksum ${short(i.fwSha256)}`;
        if (window.Updater) {
            for (const f of downloaded().filter((x) => kind(x.name) === 'fw')) {
                const fi = await fileFwInfo(f.name, f.size);
                if (fi && fi.sha256 === i.fwSha256) { fwCheck.text += ` = ${f.name}`; break; }
            }
        }
    }
    if (fwCheck.state === 'bad' && fwWarned !== i.keyDigest) {
        fwWarned = i.keyDigest;
        ask('Unknown T2 link firmware', `The T2 link reports that its firmware is ${fwCheck.text.replace('\u26A0 ', '')}. ` +
            'It is not the firmware of this project, or it was built with another key. Updates from this app will be refused ' +
            'by it. If you didn\u2019t install it yourself, have the T2 link flashed again over USB (README.md).', { no: false });
    }
}

/* ---------------------------------------------------------------- navigation */

function headerChip(st) {
    const c = $('#chip');
    c.hidden = false;
    c.textContent = CHIP[st];
    c.style.background = `var(--${st === 'on' ? 'ok' : st === 'warn' ? 'warn' : st === 'fault' ? 'fault' : st === 'starting' ? 'accent' : 'off'})`;
}

/* ---------------------------------------------------------------- map screen
 * Native map (MapController.kt) under the transparent map area of this page; the cards
 * in a narrow column with their big figures only. Swipe on the boat screen to get here. */

const HAS_MAP = !!(window.BoatMap && BoatMap.show);
let mapCards = [];
window.MAP = {
    onTap(lon, lat) { if (routeMode) routeTo(lon, lat); },
    onFollow(on) { $('#map-follow').hidden = on; requestAnimationFrame(mapHoles); },
    onState(json) {
        let st = {};
        try { st = JSON.parse(json); } catch (e) { /* ignore */ }
        const m = $('#map-msg');
        m.hidden = !!st.map;
        if (!st.map) m.textContent = 'No map on the tablet yet. Settings \u2192 Updates & kiosk: download the map over Wi-Fi ' +
            '(or copy a .pmtiles file into the updates folder over USB).';
    },
};

function buildMapCards() {
    const box = $('#mapcards');
    box.innerHTML = '';
    const vis = visibleCards();
    mapCards = cfg.cards.map((c, i) => {
        if (!vis[i]) return null;
        const big = c.fields.filter((f) => f.big && f.k !== 'sog');
        const defs = DEFS[c.type];
        const el = document.createElement('div');
        el.className = 'mcard';
        el.innerHTML = `<h3>${esc(c.name)}</h3><div class="mv">` + big.map((f) =>
            `<span><b data-f="${f.k}">--</b><i>${esc(unitText(defs[f.k].unit))}</i></span>`).join('') + '</div>';
        el.onclick = () => openCard(i);
        box.appendChild(el);
        const vals = {};
        el.querySelectorAll('b[data-f]').forEach((b) => { vals[b.dataset.f] = b; });
        return { el, vals, key: vis.join() };
    });
}

function renderMap() {
    const key = visibleCards().join();
    if (!mapCards.some(Boolean) || (mapCards.find(Boolean) || {}).key !== key) buildMapCards();
    cfg.cards.forEach((c, i) => {
        const mc = mapCards[i];
        if (!mc) return;
        const st = c.type === 'node' ? nodeState(c.id) : c.type === 'battery' ? bmsState() : chargerState();
        stateClass(mc.el, st);
        for (const [k, b] of Object.entries(mc.vals)) {
            const r = c.type === 'node' ? nodeValue(c, k) : c.type === 'battery' ? batValue(k) : chgValue(k);
            setB(b, r.text, r.fresh);
        }
    });
    const g = gpsSpeed();
    setB($('#sog-badge b'), g ? g.v.toFixed(1) : '--', !!(g && g.fresh));
    if (route && (renderMap.t = (renderMap.t || 0) + 1) % 7 === 0) renderRoute();   /* about once a second */
    const u = unitText('S');
    if ($('#sog-badge i').textContent !== u) $('#sog-badge i').textContent = u;
}

function mapArea() {
    if (!HAS_MAP) return;
    const r = $('#map-area').getBoundingClientRect();
    BoatMap.setArea(r.left, r.top, r.width, r.height);
    mapHoles();
}
/* the page's controls on the map keep their taps (the rest of the area goes to the map) */
function mapHoles() {
    if (!HAS_MAP || screen !== 'map') return;
    const rs = Array.from(document.querySelectorAll('#map-area .hole')).filter((e) => !e.hidden && e.offsetParent).map((e) => {
        const r = e.getBoundingClientRect();
        return [r.left - 4, r.top - 4, r.width + 8, r.height + 8];
    });
    BoatMap.setHoles(JSON.stringify(rs));
}

/* the boat drawing as the map's "me" icon (PNG, bow up; the map turns it with the course) */
function sendBoatIcon() {
    if (!HAS_MAP) return;
    const svg = cleanSvg(boatText()) || cleanSvg(DEFAULT_BOAT_SVG);
    const vb = (svg.getAttribute('viewBox') || '0 0 400 800').split(/[\s,]+/).map(Number);
    const H = 160, W = Math.max(8, Math.round(H * vb[2] / vb[3]));
    svg.setAttribute('width', W); svg.setAttribute('height', H);
    const img = new Image();
    img.onload = () => {
        const cv = document.createElement('canvas');
        cv.width = W; cv.height = H;
        cv.getContext('2d').drawImage(img, 0, 0, W, H);
        BoatMap.setBoatIcon(cv.toDataURL('image/png').split(',')[1]);
    };
    img.src = 'data:image/svg+xml;charset=utf-8,' + encodeURIComponent(new XMLSerializer().serializeToString(svg));
}

/* ---- routing: the shortest way over the waterways, at ROUTE_KMH
 * Tap "Route", then the destination on the map. From the boat's GPS position (or the map
 * centre without a fix). The network (one-way canals included) is a release asset
 * nl-waterways-<date>.json.gz in the updates folder, made by tools/make_waterways.py. */
const ROUTE_KMH = 7;
let waterNet = null, waterNetName = '', routeMode = false, route = null, routeStart = null;

async function loadWaterNet() {
    const name = window.BoatMap && BoatMap.waterways ? BoatMap.waterways() : '';
    if (!name) return null;
    if (waterNet && waterNetName === name) return waterNet;
    const res = await fetch('https://gen4.files/' + encodeURIComponent(name));
    if (!res.ok) throw new Error('waterways file: ' + res.status);
    const text = await new Response(res.body.pipeThrough(new DecompressionStream('gzip'))).text();
    waterNet = new WaterNet(JSON.parse(text));
    waterNetName = name;
    return waterNet;
}

function routeTime(m) {
    const min = Math.round(m / 1000 / ROUTE_KMH * 60);
    return min < 60 ? `${min} min` : `${Math.floor(min / 60)} h ${String(min % 60).padStart(2, '0')}`;
}

function renderRoute() {
    const p = $('#route-panel');
    $('#map-route').classList.toggle('on', routeMode);
    if (routeMode && !route) {
        p.hidden = false;
        if (!routeStart) $('#route-text').innerHTML = gps.fix && Date.now() - gps.t < 10000 ? 'Tap the destination on the map.'
            : 'No GPS position: tap the start, then the destination.';
    } else if (route) {
        p.hidden = false;
        const here = gps.fix && Date.now() - gps.t < 10000 ? [gps.fix.lon, gps.fix.lat] : null;
        const left = here ? WaterNet.along(route, here).left : route.meters;
        const eta = new Date(Date.now() + left / 1000 / ROUTE_KMH * 3600000);
        const t = `<b>${(left / 1000).toFixed(1)} km</b> \u00B7 <b>${routeTime(left)}</b> at ${ROUTE_KMH} km/h \u00B7 arrival ` +
            `${String(eta.getHours()).padStart(2, '0')}:${String(eta.getMinutes()).padStart(2, '0')}` +
            (route.names.length ? `<div class="via">via ${route.names.slice(0, 6).map(esc).join(' \u203A ')}${route.names.length > 6 ? ' \u2026' : ''}</div>` : '');
        if ($('#route-text').innerHTML !== t) $('#route-text').innerHTML = t;
    } else p.hidden = true;
    requestAnimationFrame(mapHoles);
}

async function routeTo(lon, lat) {
    routeMode = false;
    let net;
    try { net = await loadWaterNet(); } catch (e) { toast(e.message); }
    if (!net) { renderRoute(); return ask('No waterways', 'Routing needs the waterway network: Settings \u2192 Updates & kiosk, the release "Map", file nl-waterways-\u2026 (download over Wi-Fi).', { no: false }); }
    let from = gps.fix && Date.now() - gps.t < 10000 ? [gps.fix.lon, gps.fix.lat] : null;
    if (!from && !routeStart) {                       /* no GPS fix (planning): two taps, start and destination */
        routeStart = [lon, lat];
        routeMode = true;
        $('#route-text').innerHTML = 'No GPS position: start set. Now tap the destination.';
        return;
    }
    if (!from) { from = routeStart; routeStart = null; }
    const r = net.route(from, [lon, lat]);
    if (!r) { toast('No way over the water found to there'); renderRoute(); return; }
    route = r;
    BoatMap.setRoute(JSON.stringify(r.coords));
    renderRoute();
}

/* swipe left or right on the boat screen: the map; on the map's cards: back */
function bindSwipe(el, go) {
    let x0 = null, y0 = 0, t0 = 0;
    el.addEventListener('touchstart', (e) => { x0 = e.touches[0].clientX; y0 = e.touches[0].clientY; t0 = Date.now(); }, { passive: true });
    el.addEventListener('touchend', (e) => {
        if (x0 === null) return;
        const dx = e.changedTouches[0].clientX - x0, dy = e.changedTouches[0].clientY - y0;
        x0 = null;
        if (Math.abs(dx) > 120 && Math.abs(dx) > 2 * Math.abs(dy) && Date.now() - t0 < 800) go();
    }, { passive: true });
}

let backTo = 'home';             /* where Back goes from a details screen: the boat or the map */
function show(name, i) {
    if ((name === 'node' || name === 'battery') && (screen === 'home' || screen === 'map')) backTo = screen;
    else if (name === 'home' || name === 'map') backTo = 'home';
    if (name === 'node') {
        detail = i;
        const id = cfg.cards[i].id;                     /* fresh fault list (EMCY keeps it current meanwhile) */
        if (link && linkState === 'up' && link.getFaults) link.getFaults(id).catch(() => {});
    }
    const leaving = screen;
    screen = name;
    document.documentElement.classList.toggle('mapmode', name === 'map');
    if (HAS_MAP && (name === 'map') !== (leaving === 'map')) BoatMap.show(name === 'map');
    $('#btn-map').textContent = name === 'map' ? 'BOAT' : 'MAP';
    $('#btn-map').hidden = !HAS_MAP || !(name === 'home' || name === 'map');
    for (const s of $$('.screen')) s.hidden = s.id !== 'scr-' + name;
    $('#btn-back').hidden = name === 'home' || name === 'map' || (name === 'connect' && !cfg.t2addr && !webTransport);
    $('#btn-settings').hidden = name === 'settings';
    $('#chip').hidden = true;
    const c = cfg.cards[detail];
    $('#title').textContent = name === 'home' || name === 'map' ? cfg.boatName : name === 'node' ? `${c.name} · NODE ${c.id}`
        : { battery: 'BATTERY', settings: 'SETTINGS', connect: 'T2 LINK' }[name];
    if (name !== 'connect' && window.Native) Native.stopScan();
    if (name === 'settings' && leaving !== 'settings') { draft = clone(cfg.cards); showTab(tab); }
    render();
    if (name === 'home') requestAnimationFrame(layoutHome);
    if (name === 'map') { buildMapCards(); requestAnimationFrame(mapArea); }
    applyViews();
}

window.App = {
    back() {
        if (!$('#modal').hidden) return;
        if (screen === 'connect' && !cfg.t2addr) return;
        if (!cfg.t2addr && IN_APP) chooseLink(false);       /* nothing chosen yet: keep looking */
        else if ((screen === 'node' || screen === 'battery') && backTo === 'map') show('map');
        else if (screen !== 'home') show('home');                  /* also from the map */
    },
};

/* ---------------------------------------------------------------- link */

function linkText() {
    if (t2Sleeping) return 'T2 link asleep (thrusters\u2019 CAN bus quiet)';
    switch (linkState) {
    case 'up': return (cfg.t2name || 'T2 link') + (link.info && link.info.holding ? ' · controllers starting' : '');
    case 'syncing': return 'Loading…';
    case 'connecting': return 'Connecting to ' + (cfg.t2name || 'T2 link') + '…';
    case 'searching': return 'Looking for ' + (cfg.t2name || 'the T2 link') + '…' + (linkError ? ' (' + linkError + ')' : '');
    default: return 'Not connected';
    }
}

/* the controllers of the cards must be configured nodes on the T2 link (it stores them).
 * Only the app changes the T2 link; the website only views. */
async function configureNodes() {
    for (const c of nodeCards()) {
        const n = link.nodes.get(c.id);
        if (IN_APP && (!n || !n.configured)) {
            try { await link.addNode(c.id); toast(`Node ${c.id} added on the T2 link`); } catch (e) { console.log('addNode ' + c.id + ': ' + e.message); }
        }
        try { await link.getFaults(c.id); } catch (e) { /* not online yet */ }
    }
}

let viewsBusy = false, viewsAgain = false;
async function applyViews() {
    if (!link || (linkState !== 'up' && linkState !== 'syncing') || !link.request) return;
    if (viewsBusy) { viewsAgain = true; return; }
    viewsBusy = true;
    try {
        do {
            viewsAgain = false;
            for (let i = 0; i < cfg.cards.length; i++) {
                const c = cfg.cards[i];
                if (c.type !== 'node') continue;
                const list = viewFor(screen, i).filter(([k]) => sigOf.has(k));
                const n = link.nodes.get(c.id);
                if (!n || !n.configured) continue;
                try { await link.setView(c.id, list); } catch (e) { console.log(`view ${c.id}: ${e.message}`); }
            }
        } while (viewsAgain);
    } finally { viewsBusy = false; }
}

async function onSynced(l) {
    if (l !== link) return;
    linkState = 'syncing';
    linkError = '';
    t2Sleeping = false;
    sigOf = new Map(l.catalog.filter(Boolean).map((c) => [c.key, c.sig]));
    await configureNodes();
    try { await l.refreshBms(); } catch (e) { /* older T2 link */ }
    linkState = 'up';
    formBasic.verify();
    formAdv.verify();
    verifyPin();
    checkFirmware().catch((e) => console.log('firmware check: ' + e.message));
    await applyViews();
    render();
}

function wire(l) {
    l.on('connect', () => onSynced(l));
    l.on('disconnect', () => { if (l === link) { linkState = 'searching'; render(); } });
    l.on('values', (node, changed) => {
        const t = Date.now();
        for (const c of changed) if (c.ok && c.key) seen.set(node + ':' + c.key, t);
    });
    l.on('sleep', () => { t2Sleeping = true; });
    l.on('ready', () => render());
    l.on('online', () => applyViews());
    l.on('config', () => { if (screen === 'settings') { formBasic.render(); formAdv.render(); } });
    l.on('error', (e) => console.log('gen4link: ' + (e && e.message)));
}

async function startLink(transport) {
    if (link) { const old = link; link = null; try { await old.close(); } catch (e) { /* gone */ } }
    if (!transport) {
        if (!IN_APP) return chooseLink(false);
        if (!cfg.t2addr) return chooseLink(false);
        transport = new AndroidTransport(cfg.t2addr, cfg.t2name);
    }
    const l = new Gen4Link(transport, { autoReconnect: true, reconnectMs: 2000, timeoutMs: 5000 });
    link = l;
    wire(l);
    linkState = 'connecting';
    render();
    while (link === l) {
        try { await l.connect(); return; } catch (e) {
            if (link !== l) return;
            linkError = e.message;
            linkState = 'searching';
            render();
            await sleep(3000);
            if (link === l) linkState = 'connecting';
        }
    }
}

/* choosing a T2 link. App: scan; with none chosen yet, the first one found is taken.
 * Website: the browser's own device chooser (needs a tap). */
const found = new Map();
function chooseLink(manual) {
    chooseLink.manual = manual;
    found.clear();
    $('#found').innerHTML = '';
    show('connect');
    if (!IN_APP) {
        const ok = !!(navigator.bluetooth);
        $('#connect-note').textContent = ok ? 'Tap the button, then choose the T2 link (“Gen4Link-…”) in the list your browser shows.'
            : 'This browser has no Web Bluetooth. Use Chrome or Edge (computer, Android), or Bluefy on an iPhone or iPad.';
        $('#btn-webble').hidden = !ok;
        $('#btn-demo').hidden = false;
        return;
    }
    if (!Device.bluetoothAllowed()) {
        $('#connect-note').textContent = 'This app needs permission to use Bluetooth to reach the T2 link.';
        $('#btn-perm').hidden = false;
        return;
    }
    $('#btn-perm').hidden = true;
    Native.scan();
    clearTimeout(chooseLink.t);
    chooseLink.t = setTimeout(() => {
        if (screen === 'connect' && !found.size) $('#connect-note').textContent =
            'Nothing found yet. Is the T2 link powered and Bluetooth on? On Android 11 and older, Location must be on as well.';
    }, 12000);
}

async function pickWeb() {
    try {
        webTransport = await WebBluetoothTransport.request();
    } catch (e) {
        if (e.name !== 'NotFoundError') toast(e.message);     /* NotFoundError: chooser cancelled */
        return;
    }
    cfg.t2name = webTransport.name || 'T2 link';
    show('home');
    startLink(webTransport);
}

function pick(d) {
    Native.stopScan();
    cfg.t2addr = d.address;
    cfg.t2name = d.name || d.address;
    saveCfg();
    show('home');
    startLink();
}

if (window.BLE) window.BLE.scanListeners.add((d) => {
    if (screen !== 'connect') return;
    const known = found.has(d.address);
    found.set(d.address, d);
    if (!chooseLink.manual && !cfg.t2addr) return pick(d);
    if (known) {
        const b = $(`#found button[data-a="${d.address}"] small`);
        if (b) b.textContent = `${d.address} · ${d.rssi} dBm`;
        return;
    }
    const b = document.createElement('button');
    b.dataset.a = d.address;
    b.innerHTML = '<span></span><small></small>';
    b.querySelector('span').textContent = d.name || 'T2 link';
    b.querySelector('small').textContent = `${d.address} · ${d.rssi} dBm`;
    b.onclick = () => pick(d);
    $('#found').appendChild(b);
});
if (window.BLE) window.BLE.stateListeners.add((s) => { if (!s.bluetoothOn) linkError = 'Bluetooth is off'; });

/* ---------------------------------------------------------------- render loop */

function render() {
    const lk = $('#link');
    lk.className = linkState === 'up' && !t2Sleeping ? 'up' : linkState === 'off' ? '' : 'busy';
    const lt = linkText();
    if ($('#link-text').textContent !== lt) $('#link-text').textContent = lt;
    const g = gpsSpeed(), gi = $('#gps-ind');
    gi.hidden = !cfg.gps;
    const q = gpsQuality();
    const gt = 'GPS' + (gps.used !== null && g && g.fresh ? ' \u00B7 ' + gps.used + ' sat' : '');
    if (gi.textContent !== gt) gi.textContent = gt;
    gi.className = q ? 'q-' + q : '';
    if (screen === 'home') renderHome();
    else if (screen === 'node') renderNode();
    else if (screen === 'battery') renderBattery();
    else if (screen === 'settings') renderSettings();
    else if (screen === 'map') renderMap();
}

/* the tablet's own battery, in the header (app: Device.battery(); browser: Battery API) */
let tabBat = null;
function readTabBat() {
    if (window.Device && Device.battery) { try { tabBat = JSON.parse(Device.battery()); } catch (e) { tabBat = null; } return; }
    if (navigator.getBattery) navigator.getBattery().then((b) => { tabBat = { level: Math.round(b.level * 100), charging: b.charging }; }).catch(() => {});
}
function renderTabBat() {
    const el = $('#tab-bat');
    if (!tabBat || tabBat.level < 0) { el.hidden = true; return; }
    el.hidden = false;
    el.querySelector('.lvl').style.width = tabBat.level + '%';
    el.querySelector('.pct').textContent = tabBat.level + '%';
    el.className = (tabBat.level < 20 ? 'low' : tabBat.level < 40 ? 'mid' : '') + (tabBat.charging ? ' charging' : '');
}

function tick() {
    const d = new Date();
    $('#clock').textContent = d.getHours().toString().padStart(2, '0') + ':' + d.getMinutes().toString().padStart(2, '0');
    render();
}

let toastT;
function toast(text) {
    const t = $('#toast');
    t.textContent = text;
    t.hidden = false;
    clearTimeout(toastT);
    toastT = setTimeout(() => { t.hidden = true; }, 3000);
}

/* ---------------------------------------------------------------- start */

buildTiles();
buildHome();
bindSettings();
bindUpdates();
bindKiosk();
$('#btn-back').onclick = () => window.App.back();
$('#btn-map').onclick = () => show(screen === 'map' ? 'home' : 'map');
$$('.mapbtns [data-z]').forEach((b) => b.onclick = () => BoatMap.zoom(+b.dataset.z));
$('#map-follow').onclick = () => BoatMap.follow();
$('#map-route').onclick = () => { routeMode = !routeMode; renderRoute(); if (routeMode) loadWaterNet().catch(() => {}); };
$('#route-clear').onclick = () => { route = null; routeMode = false; routeStart = null; BoatMap.setRoute(''); renderRoute(); };
if (HAS_MAP) { bindSwipe($('#scr-home'), () => show('map')); bindSwipe($('#mapcards'), () => show('home')); }
window.addEventListener('resize', () => { if (screen === 'map') mapArea(); });
readTabBat();
setInterval(() => { readTabBat(); renderTabBat(); }, 30000);
setTimeout(renderTabBat, 500);
sendBoatIcon();
$('#btn-settings').onclick = () => show('settings');
$('#btn-webble').onclick = pickWeb;
$('#btn-demo').onclick = () => { location.hash = '#demo'; location.reload(); };
$('#btn-perm').onclick = () => {
    Device.askBluetooth();
    const t = setInterval(() => { if (Device.bluetoothAllowed()) { clearInterval(t); chooseLink(chooseLink.manual); } }, 1000);
};
window.addEventListener('resize', () => { if (screen === 'home') layoutHome(); });
$('#about').textContent = `Gen4 Boat ${window.Device ? Device.appVersion() : (typeof WEB_VERSION !== 'undefined' ? WEB_VERSION : '')}` +
    ` — Gen4 thrusters and Batrium battery, read by the T2 link (LilyGO T-2Can) and received over Bluetooth LE.` +
    (IN_APP ? '' : ' Website version: viewing only; the T2 link\u2019s settings are changed in the Android app.');
applyBrightness();
gpsStart();
setInterval(tick, 150);
tick();

/* index.html#demo: made-up values, for working on the screens without a T2 link */
function demo() {
    const keys = ['rpm', 'trq_act', 'trq_dem_pct', 'vbat', 'ibat', 't_hs', 't_motor', 'i_ac', 'mod', 't_motor_est'];
    sigOf = new Map(keys.map((k, i) => [k, i]));
    const node = (id) => ({ id, alive: true, online: true, configured: true, gen4: true, idState: 2, nmt: 5,
        sw: '0705.0015', product: 0x07055023, revision: 0x1002D });
    const ids = nodeCards().map((c) => c.id);
    link = { info: { fw: 't2link demo', holding: false }, settings: { sleep: 1, sleepidle: 60, bootdelay: 10, bmskbit: 500, can: 250, chgcheck: 5, chglisten: 5, sleepconn: 0, blepin: PIN_OFF, pdo: 1, quiet: 1 },
        nodes: new Map(ids.map((id) => [id, node(id)])), faults: new Map(ids.map((id, k) => [id, k === 0 ? [0x45C3] : []])), values: new Map(), bms: null };
    linkState = 'up';
    cfg.t2name = 'Gen4Link-DEMO';
    const put = (id, vals) => {
        const m = new Map();
        for (const [k, v] of Object.entries(vals)) { m.set(sigOf.get(k), { value: v, ok: true }); seen.set(id + ':' + k, Date.now()); }
        link.values.set(id, m);
    };
    const charging = location.hash.includes('charging');      /* #demo-charging: thrusters off, charger on */
    if (charging) for (const n of link.nodes.values()) { n.online = false; n.alive = false; }
    const step = () => {
        const t = Date.now() / 1000;
        window.GPS.onSats(9, 14);
        ids.forEach((id, k) => put(id, k === 1
            ? { rpm: 1850 + 40 * Math.sin(t), trq_act: 42.5, trq_dem_pct: 60, vbat: 51.2, ibat: 58 + 5 * Math.sin(t), t_hs: 34, t_motor: 51, i_ac: 120, mod: 71, t_motor_est: 50 }
            : { rpm: 920, trq_act: 8, trq_dem_pct: 46 * Math.sin(t / 3), vbat: 51.4, ibat: 21, t_hs: 28, t_motor: 30, i_ac: 40, mod: 30, t_motor_est: 30 }));
        window.GPS.onFix(JSON.stringify({ lat: 52.37, lon: 4.9, speed: 1.9 + 0.1 * Math.sin(t / 5), course: 80, acc: 4 }));
        link.bms = { present: true, have: 0xFF, have2: 0xFF, voltage: 51.3, current: -79.5, power: -4078, soc: 76.4, soh: 97,
            remainingAh: 213, nominalAh: 280, cellMinMv: 3195, cellMaxMv: 3214, cellAvgMv: 3205, cellMinNo: 7, cellMaxNo: 12,
            tempMin: 18, tempMax: 24, tempAvg: 21, tempMinNo: 3, tempMaxNo: 9, bypass: 0, ctrl: [1, 1, 1, 0, 0, 0],
            proto: 2, base: 0x1000, flags: 3, hwVersion: 0x102, fwVersion: 0x207, serial: 123456, ageMs: 40,
            chgFlags: charging ? 3 : 0, chgStatus: 0, chgV: 54.6, chgA: 38.5, chgMaxV: 56.0, chgMaxA: 40.0, chgControl: 0,
            minToEmpty: 162, minToFull: 0 };
        if (charging) { link.bms.current = 38.5; link.values.clear(); }
    };
    step();
    setInterval(step, 500);
    show('home');
    const t = location.hash.split(':')[1];              /* #demo:display opens that settings tab */
    if (t) { show('settings'); showTab(t); }
}

if (location.hash.startsWith('#demo')) demo();
else if (IN_APP && cfg.t2addr) { show('home'); startLink(); } else chooseLink(false);
})();
