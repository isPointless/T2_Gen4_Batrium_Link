/*
 * gen4link.js -- client of the Gen4 link data protocol (see ../PROTOCOL.md).
 *
 * No dependencies; an ES module for browsers (website), app web views and
 * JavaScript runtimes. Three layers, each usable on its own:
 *
 *   codec       encode(msg) / decode(bytes): messages <-> plain objects
 *   fragments   Fragmenter / Reassembler: messages <-> BLE-sized fragments
 *   Gen4Link    a client that keeps the device's state (catalog, nodes, selection,
 *               settings, live values, faults) and emits events
 *
 * A transport moves fragments. WebBluetoothTransport is included; a native app's
 * BLE plugin only needs an object with:
 *   open(onFragment(Uint8Array), onClose())  -> Promise   (also again after a lost connection)
 *   write(fragment: Uint8Array, fast)        -> Promise   (write with response; fast: may be without,
 *                                                         for a firmware update's parts)
 *   close()                                  -> Promise
 *
 *   import { Gen4Link, WebBluetoothTransport } from './gen4link.js';
 *   const link = new Gen4Link(await WebBluetoothTransport.request());
 *   link.on('values', (node, values) => ...);
 *   await link.connect();                       // connects (keeps trying), fetches everything
 *   await link.addNode(1);
 *   await link.setSignal(1, 'rpm', 20);
 */

export const VERSION = 1;

export const UUID = {
    service: '7a3c0001-5d0e-4b8f-9b6a-2f6c1e4d8a10',
    request: '7a3c0002-5d0e-4b8f-9b6a-2f6c1e4d8a10',
    event:   '7a3c0003-5d0e-4b8f-9b6a-2f6c1e4d8a10',
};

export const MSG = {
    INFO: 0x01, SIGNAL: 0x02, NODE: 0x03, SELECTION: 0x04, SETTINGS: 0x05,
    SAMPLES: 0x06, FAULTS: 0x07, EMCY: 0x08, EVENT: 0x09, RESULT: 0x0A, BMS: 0x0B, LAYOUT: 0x0C, WIFI: 0x0D,
};

export const REQ = {
    INFO: 0x81, CATALOG: 0x82, NODES: 0x83, SELECTION: 0x84, SETTINGS: 0x85,
    NODE_ADD: 0x86, NODE_DEL: 0x87, SIG_SET: 0x88, SIG_DEL: 0x89, SIG_CLEAR: 0x8A,
    SET: 0x8B, MON_RESET: 0x8C, FAULTS: 0x8D, RESYNC: 0x8E, SUBSCRIBE: 0x8F,
    BMS: 0x90, VIEW: 0x91, VIEW_END: 0x92,
    OTA_BEGIN: 0x93, OTA_DATA: 0x94, OTA_END: 0x95, OTA_ABORT: 0x96, CHG_TEST: 0x97,
    LAYOUT_GET: 0x98, LAYOUT_PUT: 0x99, NAME: 0x9A, WIFI_GET: 0x9B, WIFI_SET: 0x9C,
};
export const OTA_CHUNK_MAX = 960;
const OTA_PART_TRIES = 3;                           /* a firmware part: sent at most this often */
export const LAYOUT_MAX = 3072, LAYOUT_CHUNK = 900, NAME_MAX = 20;
export const WIFI_NETS = 3, WIFI_SSID_MAX = 32, WIFI_PASS_MAX = 64;
/* WIFI flags (also BMS wifiFlags); a network's flags */
export const WIFI_FLAG = { WANTED: 1, ON: 2, CONNECTED: 4 };
export const WIFI_NET_PASS = 1;

export const STATUS = {
    OK: 0, BAD_REQUEST: 1, NODE: 2, SIGNAL: 3, FULL: 4, RANGE: 5, BUSY: 6, STORAGE: 7,
    SETTING: 8, OK_RESTARTING: 9, UPDATE: 10,
};
const STATUS_TEXT = ['ok', 'bad request', 'unknown node', 'unknown signal', 'no room',
    'value out of range', 'busy', 'storing failed', 'unknown setting', 'ok, restarting', 'update failed'];

/* settings by name (console command names) -> protocol id */
export const SETTING = {
    can: 1, timeout: 2, alive: 3, probe: 4, ident: 5, fails: 6, retry: 7,
    faultlist: 8, sleep: 9, sleepidle: 10, bootdelay: 11, bmskbit: 12, bmsbase: 13,
    quiet: 14, bmswake: 15, chgcheck: 16, pdo: 17, chglisten: 18, sleepconn: 19, blepin: 20,
    vickey0: 21, vickey1: 22, vickey2: 23, vickey3: 24,
    /* charger control (since 1.3.4) */
    chgbus: 25, chgv: 26, chga: 27, chglowa: 28, chglowmv: 29, spoof: 30, spoofv: 31, spoofa: 32, chgon: 33, blelock: 34,
    /* since 1.5.0: spoof bursts (charger on CAN A), WiFi for the Batrium's data */
    spoofn: 35, spoofpause: 36, spooftries: 37, wifi: 38,
};
const SETTING_NAME = Object.fromEntries(Object.entries(SETTING).map(([k, v]) => [v, k]));

export const SAMPLE = { OK: 0, NA: 1, TIMEOUT: 2, ABORT: 3, ERROR: 4, SUSPENDED: 0x80 };
const SAMPLE_TEXT = ['ok', 'n/a', 'timeout', 'abort', 'error'];
export const NODE_FLAG = { SEEN: 1, ALIVE: 2, CONFIGURED: 4, ONLINE: 8 };
export const ID_STATE = ['unknown', 'identifying', 'Gen4', 'other', 'no answer'];
export const EVENT = { ONLINE: 1, OFFLINE: 2, READY: 3, SLEEP: 4, CONFIG: 5, LAYOUT: 6 };
export const SUB = { SAMPLES: 1, FAULTS: 2, STATE: 4, BMS: 8, ALL: 15 };
export const BMS_FLAG = { PRESENT: 1, BASE_AUTO: 2 };
/* charger block of BMS: chgFlags, chgStatus bits (as the TC charger sends them) */
export const CHG_FLAG = { STATUS: 1, COMMAND: 2 };
export const CHG_STATUS = { HW_FAIL: 1, OVERTEMP: 2, INPUT: 4, NO_BATTERY: 8, COMM: 16 };
export const CHG_STATUS_TEXT = ['hardware failure', 'over temperature', 'input voltage wrong', 'battery not connected', 'no command from the BMS'];
export const BMS_PROTO = ['unknown', 'WatchMon CAN v1.4', 'Native 2.0', 'WiFi'];
/* charger control block of BMS: ctlFlags */
export const CTL = { BUS_B: 1, ALLOWED: 2, ON: 4, LOW: 8, SPOOF: 16, BATRIUM: 32, TEST: 64, PAUSE: 128 };
export const EMCY_KIND = ['set', 'cleared', 'all cleared'];

export const MAX_MSG = 1024;
const F_FIRST = 0x40, F_FINAL = 0x80, F_SEQ = 0x3F;

/* ------------------------------------------------------------------ utf-8 */

function utf8Encode(s) {
    if (typeof TextEncoder !== 'undefined') return new TextEncoder().encode(s);
    const out = [];
    for (const ch of s) {
        let c = ch.codePointAt(0);
        if (c < 0x80) out.push(c);
        else if (c < 0x800) out.push(0xC0 | (c >> 6), 0x80 | (c & 63));
        else if (c < 0x10000) out.push(0xE0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
        else out.push(0xF0 | (c >> 18), 0x80 | ((c >> 12) & 63), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
    }
    return new Uint8Array(out);
}

function utf8Decode(b) {
    if (typeof TextDecoder !== 'undefined') return new TextDecoder().decode(b);
    let s = '';
    for (let i = 0; i < b.length;) {
        const c = b[i++];
        let cp;
        if (c < 0x80) cp = c;
        else if (c < 0xE0) cp = ((c & 31) << 6) | (b[i++] & 63);
        else if (c < 0xF0) cp = ((c & 15) << 12) | ((b[i++] & 63) << 6) | (b[i++] & 63);
        else cp = ((c & 7) << 18) | ((b[i++] & 63) << 12) | ((b[i++] & 63) << 6) | (b[i++] & 63);
        s += String.fromCodePoint(cp);
    }
    return s;
}

/* ------------------------------------------------------------------ codec */

class Writer {
    constructor() { this.b = []; }
    u8(v) { this.b.push(v & 0xFF); }
    u16(v) { this.u8(v); this.u8(v >> 8); }
    u32(v) { v >>>= 0; this.u8(v); this.u8(v >> 8); this.u8(v >> 16); this.u8(v >>> 24); }
    f32(v) { const d = new DataView(new ArrayBuffer(4)); d.setFloat32(0, v, true); for (let i = 0; i < 4; i++) this.u8(d.getUint8(i)); }
    str(s) { let e = utf8Encode(s || ''); if (e.length > 255) e = e.slice(0, 255); this.u8(e.length); for (const x of e) this.u8(x); }
    bytes() { return new Uint8Array(this.b); }
}

const bytesHex = (u8) => Array.from(u8, (x) => x.toString(16).padStart(2, '0')).join('');
function hexBytes(hex, n) {
    const out = new Uint8Array(n);
    for (let i = 0; i < n && 2 * i + 1 < (hex || '').length; i++) out[i] = parseInt(hex.substr(2 * i, 2), 16);
    return out;
}

class Reader {
    constructor(b) { this.b = b; this.o = 0; }
    need(n) { if (this.o + n > this.b.length) throw new Error('message too short'); }
    u8() { this.need(1); return this.b[this.o++]; }
    i8() { const v = this.u8(); return v > 127 ? v - 256 : v; }
    opt8() { return this.o < this.b.length ? this.b[this.o++] : 0; }
    left() { return this.b.length - this.o; }
    u16() { this.need(2); const v = this.b[this.o] | (this.b[this.o + 1] << 8); this.o += 2; return v; }
    u32() { this.need(4); const b = this.b, o = this.o; this.o += 4; return (b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24)) >>> 0; }
    f32() { this.need(4); const d = new DataView(this.b.buffer, this.b.byteOffset + this.o, 4); this.o += 4; return d.getFloat32(0, true); }
    str() { const n = this.u8(); this.need(n); const s = utf8Decode(this.b.subarray(this.o, this.o + n)); this.o += n; return s; }
    count() { const n = this.u8(); if (n > 48) throw new Error('too many items'); return n; }
}

/** Encode a message object (as returned by decode) into bytes. */
export function encode(m) {
    const w = new Writer();
    w.u8(m.type);
    switch (m.type) {
    case MSG.INFO:
        w.u8(m.version); w.u8(m.nSignals); w.u8(m.maxNodes); w.u8(m.maxSignals); w.u8(m.flags);
        w.u32(m.uptimeMs); w.str(m.fw); w.str(m.board);
        if (m.keyDigest) { for (const x of hexBytes(m.keyDigest, 32)) w.u8(x); for (const x of hexBytes(m.fwSha256, 32)) w.u8(x); }
        break;
    case MSG.SIGNAL:
        w.u8(m.sig); w.u16(m.idx); w.u8(m.sub); w.u8(m.signed ? 1 : 0); w.u8(m.group); w.f32(m.scale);
        w.str(m.key); w.str(m.name); w.str(m.unit); w.str(m.groupName); break;
    case MSG.NODE:
        w.u8(m.id); w.u8(m.flags); w.u8(m.idState); w.u8(m.nmt); w.u8(m.heard);
        w.u32(m.vendor); w.u32(m.product); w.u32(m.revision); w.u32(m.agoMs); w.str(m.sw); break;
    case MSG.SELECTION:
        w.u8(m.node); w.u32(m.resyncMs); w.u8(m.signals.length);
        for (const s of m.signals) { w.u8(s.sig); w.u8(s.state); w.u32(s.periodMs); }
        w.u8(m.flags || 0); break;
    case MSG.BMS:
        w.u8(m.flags); w.u8(m.have); w.u32(m.base); w.u32(m.ageMs);
        for (const k of ['voltage', 'current', 'power', 'soc', 'soh', 'remainingAh', 'nominalAh']) w.f32(m[k]);
        w.u16(m.cellMinMv); w.u16(m.cellMaxMv); w.u16(m.cellAvgMv); w.u8(m.cellMinNo); w.u8(m.cellMaxNo);
        w.u8(m.tempMin); w.u8(m.tempMax); w.u8(m.tempAvg); w.u8(m.tempMinNo); w.u8(m.tempMaxNo);
        w.u8(m.bypass); for (let i = 0; i < 6; i++) w.u8(m.ctrl[i]);
        w.u16(m.hwVersion); w.u16(m.fwVersion); w.u32(m.serial);
        w.u8(m.proto || 0); w.u8(m.have2 || 0); w.u8(m.shuntTemp || 0); w.u8(m.ambientTemp || 0);
        w.u16(m.minToFull || 0); w.u16(m.minToEmpty || 0);
        for (let i = 0; i < 2; i++) w.u8((m.critMon || [0, 0])[i]);
        for (let i = 0; i < 3; i++) w.u8((m.warn || [0, 0, 0])[i]);
        w.f32(m.supplyV || 0);
        w.u8(m.chgFlags || 0); w.u32(m.chgAgeMs === undefined ? 0 : m.chgAgeMs);
        w.f32(m.chgV || 0); w.f32(m.chgA || 0); w.u8(m.chgStatus || 0);
        w.f32(m.chgMaxV || 0); w.f32(m.chgMaxA || 0); w.u8(m.chgControl || 0);
        if (m.vicFlags !== undefined) {
            w.u8(m.vicFlags); w.u32(m.vicAgeMs || 0); w.u8(m.vicState || 0); w.u8(m.vicError || 0);
            w.f32(m.vicV || 0); w.f32(m.vicA || 0); w.u8((m.vicTemp === undefined ? 127 : m.vicTemp) & 0xFF);
            if (m.ctlFlags !== undefined) {
                w.u8(m.ctlFlags); w.u8(m.ctlWhy || 0); w.u8(m.ctlChargeFlags || 0); w.f32(m.ctlV || 0); w.f32(m.ctlA || 0);
                if (m.ctlBursts !== undefined) {
                    w.u8(m.ctlBursts); w.u8(m.wifiFlags || 0); w.u8((m.wifiRssi || 0) & 0xFF); w.u8(m.wifiSlot || 0);
                }
            }
        }
        break;
    case MSG.WIFI:
        w.u8(m.flags); w.u8(m.rssi & 0xFF); w.u8(m.slot); for (const x of m.ip.split('.')) w.u8(+x);
        w.u32(m.packets); w.u32(m.decoded); w.str(m.status); w.u8(m.nets.length);
        for (const n of m.nets) { w.str(n.ssid); w.u8(n.flags); }
        break;
    case REQ.WIFI_GET:
        w.u8(m.reqId); break;
    case REQ.WIFI_SET:
        w.u8(m.reqId); w.u8(m.slot); w.str(m.ssid); w.str(m.pass); break;
    case MSG.SETTINGS:
        w.u8(m.settings.length);
        for (const s of m.settings) { w.u8(s.id); w.u32(s.value); } break;
    case MSG.SAMPLES:
        w.u8(m.node); w.u32(m.tMs); w.u8(m.samples.length);
        for (const s of m.samples) { w.u8(s.sig); w.u8(s.status); w.f32(s.value); } break;
    case MSG.FAULTS:
        w.u8(m.node); w.u8(m.faults.length); for (const f of m.faults) w.u16(f); break;
    case MSG.EMCY:
        w.u8(m.node); w.u8(m.kind); w.u16(m.faultId); w.u16(m.errorCode); w.u8(m.errorReg);
        for (let i = 0; i < 3; i++) w.u8(m.data[i]); break;
    case MSG.EVENT:
        w.u8(m.kind); w.u8(m.node); break;
    case MSG.RESULT:
        w.u8(m.reqId); w.u8(m.status); w.str(m.text); break;
    case MSG.LAYOUT: case REQ.LAYOUT_PUT:
        if (m.data.length > LAYOUT_CHUNK) throw new Error('layout part too large');
        if (m.type === REQ.LAYOUT_PUT) w.u8(m.reqId);
        w.u16(m.total); w.u16(m.offset); w.u16(m.data.length); for (const x of m.data) w.u8(x); break;
    case REQ.INFO: case REQ.CATALOG: case REQ.NODES: case REQ.SETTINGS: case REQ.LAYOUT_GET:
        w.u8(m.reqId); break;
    case REQ.NAME:
        w.u8(m.reqId); w.str(m.name); break;
    case REQ.SELECTION: case REQ.NODE_ADD: case REQ.NODE_DEL: case REQ.SIG_CLEAR:
    case REQ.MON_RESET: case REQ.FAULTS:
        w.u8(m.reqId); w.u8(m.node); break;
    case REQ.SIG_SET:
        w.u8(m.reqId); w.u8(m.node); w.u8(m.sig); w.u32(m.value); break;
    case REQ.SIG_DEL:
        w.u8(m.reqId); w.u8(m.node); w.u8(m.sig); break;
    case REQ.SET:
        w.u8(m.reqId); w.u8(m.setting); w.u32(m.value); break;
    case REQ.RESYNC:
        w.u8(m.reqId); w.u8(m.node); w.u32(m.value); break;
    case REQ.SUBSCRIBE:
        w.u8(m.reqId); w.u8(m.mask); break;
    case REQ.BMS:
        w.u8(m.reqId); break;
    case REQ.VIEW_END:
        w.u8(m.reqId); w.u8(m.node); break;
    case REQ.OTA_BEGIN: case REQ.CHG_TEST:
        w.u8(m.reqId); w.u32(m.value); break;
    case REQ.OTA_DATA:
        if (m.data.length > OTA_CHUNK_MAX) throw new Error('OTA chunk too large');
        w.u8(m.reqId); w.u32(m.offset); w.u16(m.data.length); for (const x of m.data) w.u8(x); break;
    case REQ.OTA_END: case REQ.OTA_ABORT:
        w.u8(m.reqId); break;
    case REQ.VIEW:
        w.u8(m.reqId); w.u8(m.node); w.u8(m.signals.length);
        for (const s of m.signals) { w.u8(s.sig); w.u32(s.periodMs); } break;
    default:
        throw new Error('unknown message type ' + m.type);
    }
    const b = w.bytes();
    if (b.length > MAX_MSG) throw new Error('message too long');
    return b;
}

/** Decode one complete message. Throws on malformed input. Trailing bytes
 *  (fields added by a newer version) are ignored. */
export function decode(bytes) {
    const r = new Reader(bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes));
    const type = r.u8();
    switch (type) {
    case MSG.INFO:
    {
        const m = { type, version: r.u8(), nSignals: r.u8(), maxNodes: r.u8(), maxSignals: r.u8(), flags: r.u8(),
                    uptimeMs: r.u32(), fw: r.str(), board: r.str() };
        if (r.left() >= 64) {                              /* since 1.3: signing key and firmware hash */
            m.keyDigest = bytesHex(r.b.subarray(r.o, r.o + 32)); r.o += 32;
            m.fwSha256 = bytesHex(r.b.subarray(r.o, r.o + 32)); r.o += 32;
        }
        return m;
    }
    case MSG.SIGNAL:
        return { type, sig: r.u8(), idx: r.u16(), sub: r.u8(), signed: (r.u8() & 1) === 1, group: r.u8(),
                 scale: r.f32(), key: r.str(), name: r.str(), unit: r.str(), groupName: r.str() };
    case MSG.NODE:
        return { type, id: r.u8(), flags: r.u8(), idState: r.u8(), nmt: r.u8(), heard: r.u8(),
                 vendor: r.u32(), product: r.u32(), revision: r.u32(), agoMs: r.u32(), sw: r.str() };
    case MSG.SELECTION: {
        const m = { type, node: r.u8(), resyncMs: r.u32(), signals: [] };
        for (let i = r.count(); i > 0; i--) m.signals.push({ sig: r.u8(), state: r.u8(), periodMs: r.u32() });
        m.flags = r.opt8();                       /* appended later: 0 from older devices */
        return m;
    }
    case MSG.BMS: {
        const m = { type, flags: r.u8(), have: r.u8(), base: r.u32(), ageMs: r.u32() };
        for (const k of ['voltage', 'current', 'power', 'soc', 'soh', 'remainingAh', 'nominalAh']) m[k] = r.f32();
        m.cellMinMv = r.u16(); m.cellMaxMv = r.u16(); m.cellAvgMv = r.u16(); m.cellMinNo = r.u8(); m.cellMaxNo = r.u8();
        m.tempMin = r.i8(); m.tempMax = r.i8(); m.tempAvg = r.i8(); m.tempMinNo = r.u8(); m.tempMaxNo = r.u8();
        m.bypass = r.u8(); m.ctrl = [r.u8(), r.u8(), r.u8(), r.u8(), r.u8(), r.u8()];
        m.hwVersion = r.u16(); m.fwVersion = r.u16(); m.serial = r.u32();
        /* appended block (WatchMon CAN v1.4 values), 17 bytes, absent from older devices */
        if (r.left() >= 17) {
            m.proto = r.u8(); m.have2 = r.u8(); m.shuntTemp = r.i8(); m.ambientTemp = r.i8();
            m.minToFull = r.u16(); m.minToEmpty = r.u16();
            m.critMon = [r.u8(), r.u8()]; m.warn = [r.u8(), r.u8(), r.u8()]; m.supplyV = r.f32();
        } else {
            r.o = r.b.length;               /* a partial block counts as absent */
            Object.assign(m, { proto: 0, have2: 0, shuntTemp: 0, ambientTemp: 0, minToFull: 0, minToEmpty: 0,
                               critMon: [0, 0], warn: [0, 0, 0], supplyV: 0 });
        }
        /* appended block 2 (charger), 23 bytes, absent from older devices */
        if (r.left() >= 23) {
            m.chgFlags = r.u8(); m.chgAgeMs = r.u32(); m.chgV = r.f32(); m.chgA = r.f32(); m.chgStatus = r.u8();
            m.chgMaxV = r.f32(); m.chgMaxA = r.f32(); m.chgControl = r.u8();
        } else {
            Object.assign(m, { chgFlags: 0, chgAgeMs: 0, chgV: 0, chgA: 0, chgStatus: 0, chgMaxV: 0, chgMaxA: 0, chgControl: 0 });
        }
        /* appended block 3 (12 V charger, Victron Instant Readout), 16 bytes, since 1.3.2 */
        if (r.left() >= 16) {
            m.vicFlags = r.u8(); m.vicAgeMs = r.u32(); m.vicState = r.u8(); m.vicError = r.u8();
            m.vicV = r.f32(); m.vicA = r.f32(); m.vicTemp = r.i8();
        } else m.vicFlags = 0;
        /* appended block 4 (charger control), 11 bytes, since 1.3.4 */
        if (r.left() >= 11) {
            m.ctlFlags = r.u8(); m.ctlWhy = r.u8(); m.ctlChargeFlags = r.u8(); m.ctlV = r.f32(); m.ctlA = r.f32();
        } else Object.assign(m, { ctlFlags: 0, ctlWhy: 0, ctlChargeFlags: 0, ctlV: 0, ctlA: 0 });
        /* appended block 5 (spoof bursts, WiFi), 4 bytes, since 1.5.0 */
        if (r.left() >= 4) { m.ctlBursts = r.u8(); m.wifiFlags = r.u8(); m.wifiRssi = r.i8(); m.wifiSlot = r.u8(); }
        else Object.assign(m, { ctlBursts: 0, wifiFlags: 0, wifiRssi: 0, wifiSlot: 0 });
        return m;
    }
    case MSG.WIFI: {
        const m = { type, flags: r.u8(), rssi: r.i8(), slot: r.u8(), ip: [r.u8(), r.u8(), r.u8(), r.u8()].join('.'),
                    packets: r.u32(), decoded: r.u32(), status: r.str(), nets: [] };
        const n = r.u8();
        if (n > WIFI_NETS) throw new Error('too many networks');
        for (let i = 0; i < n; i++) m.nets.push({ ssid: r.str(), flags: r.u8() });
        return m;
    }
    case REQ.WIFI_GET:
        return { type, reqId: r.u8() };
    case REQ.WIFI_SET:
        return { type, reqId: r.u8(), slot: r.u8(), ssid: r.str(), pass: r.str() };
    case MSG.SETTINGS: {
        const m = { type, settings: [] };
        for (let i = r.count(); i > 0; i--) m.settings.push({ id: r.u8(), value: r.u32() });
        return m;
    }
    case MSG.SAMPLES: {
        const m = { type, node: r.u8(), tMs: r.u32(), samples: [] };
        for (let i = r.count(); i > 0; i--) m.samples.push({ sig: r.u8(), status: r.u8(), value: r.f32() });
        return m;
    }
    case MSG.FAULTS: {
        const m = { type, node: r.u8(), faults: [] };
        for (let i = r.count(); i > 0; i--) m.faults.push(r.u16());
        return m;
    }
    case MSG.EMCY:
        return { type, node: r.u8(), kind: r.u8(), faultId: r.u16(), errorCode: r.u16(), errorReg: r.u8(),
                 data: [r.u8(), r.u8(), r.u8()] };
    case MSG.EVENT:
        return { type, kind: r.u8(), node: r.u8() };
    case MSG.RESULT:
        return { type, reqId: r.u8(), status: r.u8(), text: r.str() };
    case MSG.LAYOUT: case REQ.LAYOUT_PUT: {
        const m = { type };
        if (type === REQ.LAYOUT_PUT) m.reqId = r.u8();
        m.total = r.u16(); m.offset = r.u16();
        const n = r.u16();
        if (n > LAYOUT_CHUNK) throw new Error('layout part too large');
        r.need(n); m.data = r.b.slice(r.o, r.o + n); r.o += n;
        return m;
    }
    case REQ.INFO: case REQ.CATALOG: case REQ.NODES: case REQ.SETTINGS: case REQ.LAYOUT_GET:
        return { type, reqId: r.u8() };
    case REQ.NAME:
        return { type, reqId: r.u8(), name: r.str() };
    case REQ.SELECTION: case REQ.NODE_ADD: case REQ.NODE_DEL: case REQ.SIG_CLEAR:
    case REQ.MON_RESET: case REQ.FAULTS:
        return { type, reqId: r.u8(), node: r.u8() };
    case REQ.SIG_SET:
        return { type, reqId: r.u8(), node: r.u8(), sig: r.u8(), value: r.u32() };
    case REQ.SIG_DEL:
        return { type, reqId: r.u8(), node: r.u8(), sig: r.u8() };
    case REQ.SET:
        return { type, reqId: r.u8(), setting: r.u8(), value: r.u32() };
    case REQ.RESYNC:
        return { type, reqId: r.u8(), node: r.u8(), value: r.u32() };
    case REQ.SUBSCRIBE:
        return { type, reqId: r.u8(), mask: r.u8() };
    case REQ.BMS:
        return { type, reqId: r.u8() };
    case REQ.VIEW_END:
        return { type, reqId: r.u8(), node: r.u8() };
    case REQ.OTA_BEGIN: case REQ.CHG_TEST:
        return { type, reqId: r.u8(), value: r.u32() };
    case REQ.OTA_DATA: {
        const m = { type, reqId: r.u8(), offset: r.u32() };
        const n = r.u16();
        if (n > OTA_CHUNK_MAX) throw new Error('OTA chunk too large');
        r.need(n); m.data = r.b.slice(r.o, r.o + n); r.o += n;
        return m;
    }
    case REQ.OTA_END: case REQ.OTA_ABORT:
        return { type, reqId: r.u8() };
    case REQ.VIEW: {
        const m = { type, reqId: r.u8(), node: r.u8(), signals: [] };
        for (let i = r.count(); i > 0; i--) m.signals.push({ sig: r.u8(), periodMs: r.u32() });
        return m;
    }
    default:
        throw new Error('unknown message type ' + type);
    }
}

/* -------------------------------------------------------------- fragments */

export class Fragmenter {
    constructor() { this.seq = 0; }
    /** Split a message into fragments of at most maxLen bytes (header included). */
    split(msg, maxLen = 20) {
        const room = Math.max(1, maxLen - 1), out = [];
        let off = 0;
        do {
            const n = Math.min(room, msg.length - off);
            const f = new Uint8Array(n + 1);
            f[0] = (this.seq & F_SEQ) | (off === 0 ? F_FIRST : 0) | (off + n === msg.length ? F_FINAL : 0);
            this.seq = (this.seq + 1) & F_SEQ;
            f.set(msg.subarray(off, off + n), 1);
            out.push(f);
            off += n;
        } while (off < msg.length);
        return out;
    }
}

export class Reassembler {
    constructor() { this.parts = []; this.size = 0; this.active = false; this.next = -1; this.dropped = 0; }
    /** Feed one fragment; returns the complete message (Uint8Array) or null. */
    feed(frag) {
        if (frag.length < 1) return null;
        const h = frag[0], seq = h & F_SEQ;
        if (this.next >= 0 && seq !== this.next && this.active) { this.active = false; this.dropped++; }
        this.next = (seq + 1) & F_SEQ;
        if (h & F_FIRST) {
            if (this.active) this.dropped++;
            this.active = true; this.parts = []; this.size = 0;
        } else if (!this.active) {
            return null;
        }
        this.size += frag.length - 1;
        if (this.size > MAX_MSG) { this.active = false; this.dropped++; return null; }
        this.parts.push(frag.slice(1));
        if (!(h & F_FINAL)) return null;
        this.active = false;
        const msg = new Uint8Array(this.size);
        let o = 0;
        for (const p of this.parts) { msg.set(p, o); o += p.length; }
        return msg;
    }
}

/* ------------------------------------------------------------ transports */

/** Web Bluetooth (Chrome / Edge on desktop and Android; on iOS a browser with
 *  Web Bluetooth such as Bluefy). request() must be called from a user gesture. */
export class WebBluetoothTransport {
    static async request(options = {}) {
        if (typeof navigator === 'undefined' || !navigator.bluetooth) throw new Error('Web Bluetooth not available');
        const device = await navigator.bluetooth.requestDevice(options.acceptAll
            ? { acceptAllDevices: true, optionalServices: [UUID.service] }
            : { filters: [{ services: [UUID.service] }], optionalServices: [UUID.service] });
        return new WebBluetoothTransport(device);
    }
    constructor(device) { this.device = device; this.maxWrite = 20; }
    get name() { return this.device.name; }
    async open(onFragment, onClose) {
        this.onFragment = onFragment;
        this.onClose = onClose;
        if (!this.listening) {                 /* once: the handlers call whatever open() set last */
            this.device.addEventListener('gattserverdisconnected', () => this.onClose && this.onClose());
            this.onValue = (e) => {
                const v = e.target.value;
                this.onFragment(new Uint8Array(v.buffer, v.byteOffset, v.byteLength).slice());
            };
            this.listening = true;
        }
        const server = await this.device.gatt.connect();
        const svc = await server.getPrimaryService(UUID.service);
        this.req = await svc.getCharacteristic(UUID.request);
        if (this.evt) this.evt.removeEventListener('characteristicvaluechanged', this.onValue);
        this.evt = await svc.getCharacteristic(UUID.event);
        this.evt.addEventListener('characteristicvaluechanged', this.onValue);   /* one listener, however often opened */
        await this.evt.startNotifications();
    }
    async write(frag, fast) {
        if (fast && this.req.writeValueWithoutResponse) await this.req.writeValueWithoutResponse(frag);
        else if (this.req.writeValueWithResponse) await this.req.writeValueWithResponse(frag);
        else await this.req.writeValue(frag);
    }
    async close() { if (this.device.gatt.connected) this.device.gatt.disconnect(); }
}

/* ---------------------------------------------------------------- client */

export class Gen4Error extends Error {
    constructor(status, text) { super(text || STATUS_TEXT[status] || 'error ' + status); this.status = status; }
}

/**
 * State kept up to date (read it any time):
 *   info       { version, fw, board, nSignals, maxNodes, maxSignals, holding, uptimeMs }
 *   catalog    [ { sig, key, name, unit, idx, sub, scale, signed, group, groupName } ]  (index = sig)
 *   nodes      Map id -> { id, seen, alive, configured, online, gen4, idState, idStateText, nmt,
 *                          vendor, product, revision, sw, agoMs }
 *   selection  Map node -> { resyncMs, signals: Map sig -> { sig, key, periodMs, na, suspended } }
 *   settings   { can, timeout, alive, probe, ident, fails, retry, faultlist, sleep, sleepidle, bootdelay }
 *   values     Map node -> Map sig -> { sig, key, unit, value, status, statusText, ok, suspended, tMs }
 *   faults     Map node -> [ fault ids ]
 *   bms        latest battery state (BMS message), or null
 *
 * Events (on(name, fn)):
 *   values (node, changed[])   samples arrived; changed = the entries of `values` that were updated
 *   faults (node, ids[])       emcy (emcy)          node (node)          event (event)
 *   bms (state)                battery (Batrium) state: voltage, current (+ = charge), soc, cells, temps ...
 *   online (node)  offline (node)  ready ()  sleep ()  config ()  connect ()  disconnect ()
 *   message (raw decoded message)  error (Error)
 */
export class Gen4Link {
    constructor(transport, options = {}) {
        this.transport = transport;
        /* firstTimeoutMs: the first request after (re)connecting is the first write, which may
         * have the system pair first (someone types the PIN): it gets that long */
        /* otaPartMs: the wait for a firmware part's answer before it is sent again */
        this.options = { timeoutMs: 5000, firstTimeoutMs: 60000, autoReconnect: true, reconnectMs: 2000, otaPartMs: 15000, ...options };
        this.handlers = {};
        this.reasm = new Reassembler();
        this.frag = new Fragmenter();
        this.reqId = 0;
        this.pending = null;            /* { id, resolve, reject, timer } */
        this.queue = Promise.resolve();
        this.connected = false;
        this.connecting = null;         /* the connect loop while it runs (one at a time) */
        this.closed = false;
        this.reset();
    }

    reset() {
        this.info = null;
        this.catalog = [];
        this.nodes = new Map();
        this.selection = new Map();
        this.settings = {};
        this.values = new Map();
        this.faults = new Map();
        this.bms = null;
        this.wifi = null;
    }

    on(name, fn) { (this.handlers[name] = this.handlers[name] || []).push(fn); return () => this.off(name, fn); }
    off(name, fn) { this.handlers[name] = (this.handlers[name] || []).filter((f) => f !== fn); }
    emit(name, ...args) {
        for (const fn of this.handlers[name] || []) {
            try { fn(...args); } catch (e) { if (name !== 'error') this.emit('error', e); }
        }
    }

    /** Connect and load everything (info, catalog, settings, nodes, selection). With
     *  autoReconnect (default) it keeps trying until connected, and connects again whenever
     *  the connection is lost: one loop for both, never two attempts at once (two would close
     *  each other's connection, and a pairing in progress with it). After a failed attempt:
     *  'retry' (error). Resolves when connected; rejects without autoReconnect, or on close(). */
    connect() {
        if (this.connecting) return this.connecting;
        this.connecting = (async () => {
            for (;;) {
                if (this.closed) throw new Error('closed');
                try {
                    await this.transport.open((f) => this.onFragment(f), () => this.onClose());
                    this.connected = true;
                    this.reasm = new Reassembler();
                    await this.sync();
                    this.emit('connect');
                    return;
                } catch (e) {
                    this.connected = false;
                    if (!this.options.autoReconnect || this.closed) throw e;
                    this.emit('retry', e);
                    await new Promise((r) => setTimeout(r, this.options.reconnectMs));
                }
            }
        })().finally(() => { this.connecting = null; });
        return this.connecting;
    }

    async sync() {
        await this.request({ type: REQ.INFO }, this.options.firstTimeoutMs);     /* may wait for pairing */
        await this.refreshCatalog();
        await this.refreshSettings();
        await this.refreshNodes();
        await this.refreshSelection();
    }

    async close() {
        this.closed = true;
        await this.transport.close();
    }

    /* the transport lost the connection: a running connect loop notices (its request fails),
     * otherwise a new one starts */
    onClose() {
        this.connected = false;
        if (this.pending) { clearTimeout(this.pending.timer); this.pending.reject(new Error('disconnected')); this.pending = null; }
        this.emit('disconnect');
        if (this.options.autoReconnect && !this.closed && !this.connecting) this.connect().catch(() => {});
    }

    onFragment(frag) {
        const msg = this.reasm.feed(frag);
        if (!msg) return;
        let m;
        try { m = decode(msg); } catch (e) { this.emit('error', e); return; }
        this.handle(m);
    }

    /* ---- requests: one at a time, answered by RESULT with the same id ---- */

    /* fast: the fragments may go without response (firmware parts: the device answers the whole
     * part, and checks the whole image before using it) */
    request(fields, timeoutMs = this.options.timeoutMs, fast = false) {
        const run = () => new Promise((resolve, reject) => {
            if (!this.connected) { reject(new Error('not connected')); return; }
            this.reqId = (this.reqId + 1) & 0xFF;
            const id = this.reqId;
            const bytes = encode({ ...fields, reqId: id });
            const timer = setTimeout(() => {
                if (this.pending && this.pending.id === id) { this.pending = null; reject(new Error('no answer')); }
            }, timeoutMs);
            this.pending = { id, resolve, reject, timer };
            const max = this.transport.maxWrite || 20;
            (async () => { for (const f of this.frag.split(bytes, max)) await this.transport.write(f, fast); })()
                .catch((e) => { clearTimeout(timer); this.pending = null; reject(e); });
        });
        const p = this.queue.then(run, run);
        this.queue = p.catch(() => {});
        return p.then((res) => {
            if (res.status !== STATUS.OK && res.status !== STATUS.OK_RESTARTING) throw new Gen4Error(res.status, res.text);
            return res;
        });
    }

    sig(keyOrIndex) {
        if (typeof keyOrIndex === 'number') return keyOrIndex;
        const s = this.catalog.find((c) => c && c.key === keyOrIndex);
        if (!s) throw new Gen4Error(STATUS.SIGNAL, 'unknown signal ' + keyOrIndex);
        return s.sig;
    }

    refreshInfo()      { return this.request({ type: REQ.INFO }); }
    refreshCatalog()   { this.catalog = []; return this.request({ type: REQ.CATALOG }); }
    refreshSettings()  { return this.request({ type: REQ.SETTINGS }); }
    /* the device lists the nodes it has heard or has configured: one it no longer lists
     * (removed, and not heard) is dropped here too, or it would stay "configured" */
    async refreshNodes() {
        const listed = new Set();
        this.nodesListed = listed;
        try {
            const r = await this.request({ type: REQ.NODES });
            for (const id of [...this.nodes.keys()]) if (!listed.has(id)) this.nodes.delete(id);
            return r;
        } finally { if (this.nodesListed === listed) this.nodesListed = null; }
    }
    refreshSelection(node = 0) {
        if (!node) this.selection = new Map();
        return this.request({ type: REQ.SELECTION, node });
    }
    async getFaults(node) { await this.request({ type: REQ.FAULTS, node }); return this.faults.get(node) || []; }

    async addNode(node)         { await this.request({ type: REQ.NODE_ADD, node }); await this.refreshNodes(); return this.refreshSelection(); }
    async removeNode(node)      { await this.request({ type: REQ.NODE_DEL, node }); this.values.delete(node); await this.refreshNodes(); return this.refreshSelection(); }
    async setSignal(node, sig, periodMs) { await this.request({ type: REQ.SIG_SET, node, sig: this.sig(sig), value: periodMs }); return this.refreshSelection(node); }
    async removeSignal(node, sig) { const s = this.sig(sig); await this.request({ type: REQ.SIG_DEL, node, sig: s }); const vals = this.values.get(node); if (vals) vals.delete(s); return this.refreshSelection(node); }
    async clearSignals(node)    { await this.request({ type: REQ.SIG_CLEAR, node }); this.values.delete(node); return this.refreshSelection(node); }
    async setResync(node, ms)   { await this.request({ type: REQ.RESYNC, node, value: ms }); return this.refreshSelection(node); }
    resetPolling(node = 0)      { return this.request({ type: REQ.MON_RESET, node }); }
    subscribe(mask = SUB.ALL)   { return this.request({ type: REQ.SUBSCRIBE, mask }); }
    refreshBms()                { return this.request({ type: REQ.BMS }); }
    /** the made-up charger status to the Batrium for s seconds (0 = stop, at most 60) */
    chargerTest(s)              { return this.request({ type: REQ.CHG_TEST, value: s }); }
    /** Poll only these signals of a node for now (e.g. a details screen): [[key|sig, periodMs], ...].
     *  Not saved; ends with endView(), or when this client disconnects. [] pauses the node. */
    setView(node, list)         { return this.request({ type: REQ.VIEW, node, signals: list.map(([s, p]) => ({ sig: this.sig(s), periodMs: p })) }); }
    endView(node = 0)           { return this.request({ type: REQ.VIEW_END, node }); }

    /** Firmware update over this link: image = Uint8Array of firmware.bin.
     *  onProgress(sent, total). The device checks the image, makes it the boot image
     *  and restarts (it then disconnects: reconnect follows). Throws on failure. */
    async updateFirmware(image, onProgress = () => {}) {
        const total = image.length;
        await this.request({ type: REQ.OTA_BEGIN, value: total });
        try {
            for (let off = 0; off < total; off += OTA_CHUNK_MAX) {
                const data = image.subarray(off, Math.min(total, off + OTA_CHUNK_MAX));
                /* a part whose answer is late or lost (the radio busy) is sent again: the device
                 * takes a part it already has without writing it twice */
                for (let k = 1; ; k++) {
                    try { await this.request({ type: REQ.OTA_DATA, offset: off, data }, this.options.otaPartMs, true); break; }
                    catch (e) { if (k >= OTA_PART_TRIES || !this.connected || e instanceof Gen4Error) throw e; }
                }
                onProgress(off + data.length, total);
            }
            /* the device checks the whole image and its signature now: give it time */
            return await this.request({ type: REQ.OTA_END }, 30000);
        } catch (e) {
            if (this.connected) await this.request({ type: REQ.OTA_ABORT }).catch(() => {});
            throw e;
        }
    }
    /** The display layout stored on the device (text, JSON), or null: none stored, or a
     *  device without layouts (before 1.3.6). */
    async getLayout() {
        const parts = [];
        this.layoutParts = parts;
        try {
            await this.request({ type: REQ.LAYOUT_GET });
        } catch (e) {
            if (e instanceof Gen4Error && e.status === STATUS.BAD_REQUEST) return null;   /* older device */
            throw e;
        } finally { if (this.layoutParts === parts) this.layoutParts = null; }
        if (!parts.length) return null;
        const total = parts[0].total;
        if (total > LAYOUT_MAX) throw new Error('layout too large');
        const buf = new Uint8Array(total);
        let got = 0;
        for (const p of parts) {
            if (p.total !== total || p.offset + p.data.length > total) throw new Error('layout: parts don\u2019t fit');
            buf.set(p.data, p.offset); got += p.data.length;
        }
        if (got !== total) throw new Error('layout incomplete');
        return utf8Decode(buf);
    }
    /** Store the display layout on the device (text; '' deletes it). Every client gets
     *  EVENT LAYOUT ('layout'). */
    async putLayout(text) {
        const b = utf8Encode(text || '');
        if (b.length > LAYOUT_MAX) throw new Gen4Error(STATUS.RANGE, 'layout too large');
        if (!b.length) return this.request({ type: REQ.LAYOUT_PUT, total: 0, offset: 0, data: new Uint8Array(0) });
        let r;
        for (let off = 0; off < b.length; off += LAYOUT_CHUNK)
            r = await this.request({ type: REQ.LAYOUT_PUT, total: b.length, offset: off, data: b.subarray(off, Math.min(b.length, off + LAYOUT_CHUNK)) });
        return r;
    }
    /** The boat name: the device advertises as "Gen4Link_<name>" from now on ('' = its
     *  default name). Up to 20 of A-Z a-z 0-9 space - _. */
    setName(name) { return this.request({ type: REQ.NAME, name: name || '' }); }
    /** WiFi (the Batrium's data): state and the saved networks (names only; passwords are never
     *  sent back): { flags, connected, rssi, slot, ip, packets, decoded, status, nets: [{ ssid, password }] }.
     *  null from a device without WiFi (before 1.5.0). */
    async getWifi() {
        this.wifiMsg = null;
        try { await this.request({ type: REQ.WIFI_GET }); }
        catch (e) { if (e instanceof Gen4Error && e.status === STATUS.BAD_REQUEST) return null; throw e; }
        const m = this.wifiMsg;
        if (!m) return null;
        this.wifi = { ...m, connected: !!(m.flags & WIFI_FLAG.CONNECTED), on: !!(m.flags & WIFI_FLAG.ON),
            nets: m.nets.map((n) => ({ ssid: n.ssid, password: !!(n.flags & WIFI_NET_PASS) })) };
        delete this.wifi.type;
        return this.wifi;
    }
    /** Save network slot (1..3): ssid ('' deletes it), password ('' = an open network, else 8..64).
     *  Sent over the paired, encrypted link; refused while the settings are locked. */
    async setWifi(slot, ssid, pass = '') {
        const n = utf8Encode(ssid || '').length, p = utf8Encode(pass || '').length;
        if (slot < 1 || slot > WIFI_NETS || n > WIFI_SSID_MAX || p > WIFI_PASS_MAX || (p && p < 8))
            throw new Gen4Error(STATUS.RANGE, 'network 1-3; name 1-32, password none or 8-64');
        await this.request({ type: REQ.WIFI_SET, slot, ssid: ssid || '', pass: ssid ? pass || '' : '' });
        return this.getWifi();
    }

    /** set('timeout', 50) or set(2, 50). 'can' restarts the device (status OK_RESTARTING). */
    async set(name, value) {
        const id = typeof name === 'number' ? name : SETTING[name];
        if (!id) throw new Gen4Error(STATUS.SETTING, 'unknown setting ' + name);
        const r = await this.request({ type: REQ.SET, setting: id, value: typeof value === 'boolean' ? +value : value });
        if (r.status === STATUS.OK) await this.refreshSettings();
        return r;
    }

    /* ---- incoming ---- */

    nodeEntry(n) {
        return {
            id: n.id, seen: !!(n.flags & NODE_FLAG.SEEN), alive: !!(n.flags & NODE_FLAG.ALIVE),
            configured: !!(n.flags & NODE_FLAG.CONFIGURED), online: !!(n.flags & NODE_FLAG.ONLINE),
            gen4: n.idState === 2, idState: n.idState, idStateText: ID_STATE[n.idState] || '?',
            nmt: n.nmt, heard: n.heard, vendor: n.vendor, product: n.product, revision: n.revision,
            sw: n.sw, agoMs: n.agoMs === 0xFFFFFFFF ? null : n.agoMs,
        };
    }

    handle(m) {
        this.emit('message', m);
        switch (m.type) {
        case MSG.RESULT:
            if (this.pending && this.pending.id === m.reqId) {
                const p = this.pending;
                this.pending = null;
                clearTimeout(p.timer);
                p.resolve(m);
            }
            return;
        case MSG.INFO:
            this.info = { ...m, holding: !!(m.flags & 1) };
            delete this.info.type;
            return;
        case MSG.SIGNAL: {
            const s = { ...m };
            delete s.type;
            this.catalog[m.sig] = s;
            return;
        }
        case MSG.SETTINGS:
            for (const s of m.settings) this.settings[SETTING_NAME[s.id] || 'setting' + s.id] = s.value;
            return;
        case MSG.NODE: {
            const n = this.nodeEntry(m);
            this.nodes.set(n.id, n);
            if (this.nodesListed) this.nodesListed.add(n.id);
            this.emit('node', n);
            return;
        }
        case MSG.SELECTION: {
            const sig = new Map();
            for (const s of m.signals) {
                sig.set(s.sig, { sig: s.sig, key: this.catalog[s.sig] ? this.catalog[s.sig].key : undefined, periodMs: s.periodMs,
                                 na: (s.state & 0x7F) === SAMPLE.NA, suspended: !!(s.state & SAMPLE.SUSPENDED) });
            }
            this.selection.set(m.node, { resyncMs: m.resyncMs, signals: sig, view: !!(m.flags & 1) });
            return;
        }
        case MSG.BMS: {
            const b = { ...m, present: !!(m.flags & BMS_FLAG.PRESENT) };
            delete b.type;
            this.bms = b;
            this.emit('bms', b);
            return;
        }
        case MSG.SAMPLES: {
            let vals = this.values.get(m.node);
            if (!vals) { vals = new Map(); this.values.set(m.node, vals); }
            const changed = [];
            for (const s of m.samples) {
                const st = s.status & 0x7F, c = this.catalog[s.sig];
                const prev = vals.get(s.sig);
                const v = {
                    sig: s.sig, key: c ? c.key : undefined, unit: c ? c.unit : undefined, status: st, statusText: SAMPLE_TEXT[st] || '?',
                    ok: st === SAMPLE.OK, suspended: !!(s.status & SAMPLE.SUSPENDED), tMs: m.tMs,
                    /* keep the last good value when a read fails */
                    value: st === SAMPLE.OK ? s.value : (prev ? prev.value : null),
                };
                vals.set(s.sig, v);
                changed.push(v);
            }
            this.emit('values', m.node, changed);
            return;
        }
        case MSG.FAULTS:
            this.faults.set(m.node, m.faults);
            this.emit('faults', m.node, m.faults);
            return;
        case MSG.EMCY:
            this.emit('emcy', { ...m, kindText: EMCY_KIND[m.kind] || '?' });
            return;
        case MSG.LAYOUT:
            if (this.layoutParts) this.layoutParts.push(m);
            return;
        case MSG.WIFI:
            this.wifiMsg = m;
            return;
        case MSG.EVENT:
            this.emit('event', m);
            if (m.kind === EVENT.LAYOUT) this.emit('layout');
            if (m.kind === EVENT.ONLINE) this.emit('online', m.node);
            else if (m.kind === EVENT.OFFLINE) this.emit('offline', m.node);
            else if (m.kind === EVENT.READY) { if (this.info) this.info.holding = false; this.emit('ready'); }
            else if (m.kind === EVENT.SLEEP) this.emit('sleep');
            else if (m.kind === EVENT.CONFIG) {
                this.emit('config');
                /* someone changed the configuration: reload, after our own request finished */
                if (!this.pending) this.refreshSelection().then(() => this.refreshSettings()).catch((e) => this.emit('error', e));
            }
            return;
        default:
            return;
        }
    }
}

/** Human-readable text for a status code. */
export function statusText(status) { return STATUS_TEXT[status] || 'error ' + status; }
