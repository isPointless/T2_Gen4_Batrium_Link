/*
 * test.js -- tests of gen4link.js: the golden vectors written by the C protocol
 * test (vectors.txt), fragments, and the Gen4Link client against a simulated device.
 *
 * Run from the project root, with any of:
 *   node clients/js/test/test.js
 *   /System/Library/Frameworks/JavaScriptCore.framework/Versions/Current/Helpers/jsc -m clients/js/test/test.js
 */
import {
    encode, decode, Fragmenter, Reassembler, Gen4Link, Gen4Error,
    MSG, REQ, STATUS, SAMPLE, EVENT, SETTING,
} from '../gen4link.js';

const log = typeof print === 'function' ? print : console.log;
let checks = 0, fails = 0;
function check(cond, what) { checks++; if (!cond) { fails++; log('  FAIL ' + what); } }

/* jsc has no clearTimeout */
if (typeof clearTimeout === 'undefined') {
    const st = setTimeout, dead = new Set();
    let n = 0;
    globalThis.setTimeout = (fn, ms) => { const id = ++n; st(() => { if (!dead.has(id)) fn(); }, ms); return id; };
    globalThis.clearTimeout = (id) => dead.add(id);
}

async function readText(path) {
    if (typeof read === 'function') return read(path);
    const fs = await import('node:fs');
    return fs.readFileSync(path, 'utf8');
}
const hex = (b) => Array.from(b, (x) => x.toString(16).padStart(2, '0')).join('');
const unhex = (s) => new Uint8Array(s.match(/../g).map((h) => parseInt(h, 16)));

/* ------------------------------------------------------------- vectors */

log('golden vectors (written by the C encoder)');
const lines = (await readText('clients/js/test/vectors.txt')).split('\n').filter((l) => l && l[0] !== '#');
const V = {};
for (const l of lines) { const [name, h] = l.split(' '); V[name] = unhex(h); }
check(Object.keys(V).length === 40, 'vector count ' + Object.keys(V).length);

const expect = {
    info: { type: MSG.INFO, version: 1, nSignals: 41, maxNodes: 8, maxSignals: 32, flags: 1, uptimeMs: 123456, fw: 'gen4link 1.0', board: 'LilyGO T-2Can' },
    signal: { type: MSG.SIGNAL, sig: 12, idx: 0x4600, sub: 1, signed: true, group: 1, scale: 0.00390625, key: 'slip', name: 'Slip frequency', unit: 'rad/s', groupName: 'motor' },
    node: { type: MSG.NODE, id: 1, flags: 15, idState: 2, nmt: 5, heard: 5, vendor: 0x1E, product: 0x07055023, revision: 0x0001002C, agoMs: 120, sw: '0705.0014' },
    selection: { type: MSG.SELECTION, node: 1, resyncMs: 60000, signals: [{ sig: 3, state: 0, periodMs: 20 }, { sig: 0, state: 0x80, periodMs: 200 }, { sig: 31, state: 1, periodMs: 100 }], flags: 1 },
    settings: { type: MSG.SETTINGS, settings: [{ id: 1, value: 250 }, { id: 2, value: 50 }, { id: 11, value: 10 }] },
    samples: { type: MSG.SAMPLES, node: 2, tMs: 15251, samples: [{ sig: 3, status: 0, value: 1520 }, { sig: 5, status: 0, value: -12.5 }, { sig: 31, status: 1, value: 0 }] },
    faults: { type: MSG.FAULTS, node: 1, faults: [0x5041, 0x4681] },
    emcy: { type: MSG.EMCY, node: 1, kind: 0, faultId: 0x4602, errorCode: 0x4200, errorReg: 1, data: [0x7F, 0, 0xA5] },
    event: { type: MSG.EVENT, kind: EVENT.ONLINE, node: 2 },
    result: { type: MSG.RESULT, reqId: 7, status: STATUS.RANGE, text: 'timeout: 10..60000' },
    req_info: { type: REQ.INFO, reqId: 1 },
    req_catalog: { type: REQ.CATALOG, reqId: 2 },
    req_nodes: { type: REQ.NODES, reqId: 3 },
    req_selection: { type: REQ.SELECTION, reqId: 4, node: 0 },
    req_settings: { type: REQ.SETTINGS, reqId: 5 },
    req_node_add: { type: REQ.NODE_ADD, reqId: 6, node: 2 },
    req_node_del: { type: REQ.NODE_DEL, reqId: 7, node: 2 },
    req_sig_set: { type: REQ.SIG_SET, reqId: 8, node: 1, sig: 3, value: 20 },
    req_sig_del: { type: REQ.SIG_DEL, reqId: 9, node: 1, sig: 3 },
    req_sig_clear: { type: REQ.SIG_CLEAR, reqId: 10, node: 1 },
    req_set: { type: REQ.SET, reqId: 11, setting: SETTING.probe, value: 5000 },
    req_mon_reset: { type: REQ.MON_RESET, reqId: 12, node: 0 },
    req_faults: { type: REQ.FAULTS, reqId: 13, node: 1 },
    req_resync: { type: REQ.RESYNC, reqId: 14, node: 1, value: 60000 },
    bms: { type: MSG.BMS, flags: 3, have: 255, base: 0x00112230, ageMs: 40, voltage: Math.fround(54.1), current: -22.75,
           power: Math.fround(-1230.775), soc: 78.5, soh: 100, remainingAh: 250, nominalAh: 300,
           cellMinMv: 3400, cellMaxMv: 3410, cellAvgMv: 3405, cellMinNo: 7, cellMaxNo: 12,
           tempMin: -5, tempMax: 25, tempAvg: 21, tempMinNo: 3, tempMaxNo: 9, bypass: 2, ctrl: [1, 5, 0, 0, 0, 1],
           hwVersion: 400, fwVersion: 129, serial: 0x12345678,
           proto: 1, have2: 0xF8, shuntTemp: 23, ambientTemp: -3, minToFull: 90, minToEmpty: 300,
           critMon: [2, 0x10], warn: [1, 2, 4], supplyV: 13.5,
           chgFlags: 3, chgAgeMs: 350, chgV: Math.fround(55.2), chgA: 38.5, chgStatus: 2, chgMaxV: 56, chgMaxA: 40, chgControl: 0,
           vicFlags: 0, vicAgeMs: 0, vicState: 0, vicError: 0, vicV: 0, vicA: 0, vicTemp: 0,
           ctlFlags: 0, ctlWhy: 0, ctlChargeFlags: 0, ctlV: 0, ctlA: 0, ctlBursts: 2, wifiFlags: 7, wifiRssi: -61, wifiSlot: 1 },
    req_bms: { type: REQ.BMS, reqId: 15 },
    req_view: { type: REQ.VIEW, reqId: 16, node: 3, signals: [{ sig: 3, periodMs: 100 }, { sig: 0, periodMs: 250 }] },
    req_view_end: { type: REQ.VIEW_END, reqId: 17, node: 0 },
    req_ota_begin: { type: REQ.OTA_BEGIN, reqId: 18, value: 675408 },
    req_ota_data: { type: REQ.OTA_DATA, reqId: 19, offset: 0x1C2, data: new Uint8Array([0xE9, 0x05, 0x02, 0x20, 0xA5]) },
    req_ota_end: { type: REQ.OTA_END, reqId: 20 },
    req_ota_abort: { type: REQ.OTA_ABORT, reqId: 21 },
    layout: { type: MSG.LAYOUT, total: 7, offset: 0, data: new Uint8Array([...'{"v":1}'].map((c) => c.charCodeAt(0))) },
    req_layout_get: { type: REQ.LAYOUT_GET, reqId: 23 },
    req_layout_put: { type: REQ.LAYOUT_PUT, reqId: 24, total: 1000, offset: 900, data: new Uint8Array([...'{"v":1}'].map((c) => c.charCodeAt(0))) },
    req_name: { type: REQ.NAME, reqId: 25, name: 'Panta Rhei' },
    req_chg_test: { type: REQ.CHG_TEST, reqId: 22, value: 30 },
    wifi: { type: MSG.WIFI, flags: 7, rssi: -61, slot: 1, ip: '192.168.4.9', packets: 2963, decoded: 594, status: 'connected',
            nets: [{ ssid: 'Batrium-SYS1234', flags: 1 }, { ssid: 'Boat router', flags: 1 }, { ssid: '', flags: 0 }] },
    req_wifi_get: { type: REQ.WIFI_GET, reqId: 26 },
    req_wifi_set: { type: REQ.WIFI_SET, reqId: 27, slot: 2, ssid: 'Boat router', pass: 'example-pass' },
};
const same = (a, b) => JSON.stringify(a) === JSON.stringify(b);
for (const [name, want] of Object.entries(expect)) {
    let got;
    try { got = decode(V[name]); } catch (e) { check(false, name + ': ' + e.message); continue; }
    check(same(got, want), name + ': decoded ' + JSON.stringify(got));
    check(hex(encode(want)) === hex(V[name]), name + ': encoded differently from C');
}
for (const name of Object.keys(V)) {                   /* truncations are rejected */
    let all = true;
    /* appended later: SELECTION's flags byte, BMS's 17-byte (v1.4), 23-byte (charger), 16-byte (12 V charger) and
     * 11-byte (charger control) blocks */
    const last = name === 'selection' ? V[name].length - 1 : name === 'bms' ? V[name].length - 17 - 23 - 16 - 11 - 4 : V[name].length;
    for (let k = 1; k < last; k++) { try { decode(V[name].subarray(0, k)); all = false; } catch (e) { /* expected */ } }
    check(all, name + ': a truncated message decoded');
}

{
    const c = 11 + 4;                                                         /* the charger control block, block 5 */
    const old = decode(V.bms.subarray(0, V.bms.length - 17 - 23 - 16 - c));  /* a device from before the v1.4 block */
    check(old.serial === 0x12345678 && old.proto === 0 && old.minToEmpty === 0 && old.chgFlags === 0, 'older BMS message');
    const noChg = decode(V.bms.subarray(0, V.bms.length - 23 - 16 - c));     /* before the charger block */
    check(noChg.proto === 1 && noChg.supplyV === 13.5 && noChg.chgFlags === 0, 'BMS message without the charger block');
    const part = decode(V.bms.subarray(0, V.bms.length - 16 - 5 - c));
    check(part.proto === 1 && part.chgV === 0, 'partial charger block ignored');
    const partVic = decode(V.bms.subarray(0, V.bms.length - 5 - c));
    check(partVic.chgStatus === 2 && partVic.vicFlags === 0, 'partial 12 V charger block ignored');
    const noCtl = decode(V.bms.subarray(0, V.bms.length - c));
    check(noCtl.vicFlags === 0 && noCtl.ctlFlags === 0 && noCtl.ctlV === 0, 'BMS message without the charger control block');
    const partCtl = decode(V.bms.subarray(0, V.bms.length - 4 - 3));
    check(partCtl.ctlFlags === 0, 'partial charger control block ignored');
    const no5 = decode(V.bms.subarray(0, V.bms.length - 4));
    check(no5.ctlBursts === 0 && no5.wifiSlot === 0, 'BMS message without block 5');
    const part5 = decode(V.bms.subarray(0, V.bms.length - 1));
    check(part5.ctlBursts === 0 && part5.wifiFlags === 0, 'partial block 5 ignored');
}

/* ------------------------------------------------------------ fragments */

log('fragments');
{
    const msg = new Uint8Array(700).map((_, i) => (i * 7 + 3) & 0xFF);
    const fr = new Fragmenter(), re = new Reassembler();
    fr.seq = 60;
    for (const size of [2, 20, 23, 182, 244, 512, 1025]) {
        const parts = fr.split(msg, size);
        let got = null;
        parts.forEach((p, i) => { check(p.length <= size, 'fragment too long'); const r = re.feed(p); if (i < parts.length - 1) check(r === null, 'early'); else got = r; });
        check(got && hex(got) === hex(msg), 'size ' + size);
    }
    const parts = fr.split(msg.subarray(0, 100), 20);
    parts.forEach((p, i) => { if (i !== 2) re.feed(p); });
    check(re.dropped === 1, 'gap detected');
}

/* ---------------------------------------------------- simulated device */

log('client against a simulated device');
class SimDevice {
    constructor() {
        this.frag = new Fragmenter();
        this.reasm = new Reassembler();
        this.mtuPayload = 30;                     /* small, to exercise fragmentation */
        this.catalog = [
            { sig: 0, key: 'vbat', name: 'Battery voltage', unit: 'V', idx: 0x5100, sub: 1, signed: false, group: 0, groupName: 'power', scale: 0.0625 },
            { sig: 1, key: 'rpm', name: 'Velocity', unit: 'rpm', idx: 0x606C, sub: 0, signed: true, group: 1, groupName: 'motor', scale: 1 },
            { sig: 2, key: 'cb_ibat_mot', name: 'Battery current motoring cutback', unit: '', idx: 0x4602, sub: 40, signed: false, group: 4, groupName: 'limit', scale: 1.52587890625e-5 },
        ];
        this.settings = { 1: 250, 2: 50, 3: 1500, 4: 2000, 5: 6, 6: 3, 7: 30000, 8: 1, 9: 1, 10: 60, 11: 10 };
        this.nodes = new Map([[1, { flags: 15, idState: 2, sw: '0705.0014' }], [5, { flags: 3, idState: 3, sw: '' }]]);
        this.sel = new Map([[1, new Map([[1, 20]])]]);
        this.requests = [];
        this.layout = new Uint8Array(0);
    }
    open(onFragment, onClose) { this.toClient = onFragment; this.onClose = onClose; return Promise.resolve(); }
    close() { return Promise.resolve(); }
    send(m) { for (const f of this.frag.split(encode(m), this.mtuPayload + 1)) this.toClient(f); }
    async write(f, fast) {
        if (fast) this.fastWrites = (this.fastWrites || 0) + 1;
        const msg = this.reasm.feed(f);
        if (!msg) return;
        const q = decode(msg);
        this.requests.push(q);
        await Promise.resolve();
        const status = this.execute(q);
        if (status >= 0) this.send({ type: MSG.RESULT, reqId: q.reqId, status, text: '' });
    }
    nodeMsg(id) {
        const n = this.nodes.get(id);
        return { type: MSG.NODE, id, flags: n.flags, idState: n.idState, nmt: 5, heard: 1, vendor: 0x1E, product: 0x07055023, revision: 0x2C, agoMs: 10, sw: n.sw };
    }
    selMsg(node) {
        return { type: MSG.SELECTION, node, resyncMs: 0, signals: [...this.sel.get(node)].map(([sig, p]) => ({ sig, state: sig === 2 ? SAMPLE.NA : 0, periodMs: p })) };
    }
    execute(q) {
        switch (q.type) {
        case REQ.INFO: this.send({ type: MSG.INFO, version: 1, nSignals: 3, maxNodes: 8, maxSignals: 32, flags: 1, uptimeMs: 5000, fw: 'sim', board: 'sim board' }); return 0;
        case REQ.CATALOG: for (const c of this.catalog) this.send({ type: MSG.SIGNAL, ...c }); return 0;
        case REQ.SETTINGS: this.send({ type: MSG.SETTINGS, settings: Object.entries(this.settings).map(([id, value]) => ({ id: +id, value })) }); return 0;
        case REQ.NODES: for (const id of this.nodes.keys()) this.send(this.nodeMsg(id)); return 0;
        case REQ.SELECTION: for (const n of this.sel.keys()) if (!q.node || q.node === n) this.send(this.selMsg(n)); return 0;
        case REQ.NODE_ADD: this.nodes.set(q.node, { flags: 4, idState: 0, sw: '' }); this.sel.set(q.node, new Map()); this.send({ type: MSG.EVENT, kind: EVENT.CONFIG, node: 0 }); return 0;
        case REQ.NODE_DEL: if (!this.sel.has(q.node)) return STATUS.NODE; this.nodes.delete(q.node); this.sel.delete(q.node); return 0;
        case REQ.SIG_SET:
            if (!this.sel.has(q.node)) return STATUS.NODE;
            if (q.value < 5) return STATUS.RANGE;
            this.sel.get(q.node).set(q.sig, q.value); return 0;
        case REQ.SET: if (q.setting === 2 && q.value < 10) return STATUS.RANGE; this.settings[q.setting] = q.value; return 0;
        case REQ.MON_RESET: case REQ.VIEW: case REQ.VIEW_END: return 0;
        case REQ.OTA_BEGIN: this.ota = new Uint8Array(q.value); this.otaGot = 0; return 0;
        case REQ.OTA_DATA:
            if (q.offset + q.data.length === this.otaGot) return 0;           /* sent again: already written */
            if (q.offset !== this.otaGot) return STATUS.UPDATE;
            this.ota.set(q.data, q.offset); this.otaGot += q.data.length;
            if (this.loseOtaAnswer && q.offset === this.loseOtaAnswer) { this.loseOtaAnswer = 0; return -1; }   /* its answer lost */
            return 0;
        case REQ.OTA_END: return this.otaGot === this.ota.length ? STATUS.OK_RESTARTING : STATUS.UPDATE;
        case REQ.LAYOUT_GET:
            if (this.noLayout) return STATUS.BAD_REQUEST;
            for (let off = 0; off < this.layout.length; off += 900)
                this.send({ type: MSG.LAYOUT, total: this.layout.length, offset: off, data: this.layout.subarray(off, off + 900) });
            return 0;
        case REQ.LAYOUT_PUT:
            if (q.offset === 0) this.layoutIn = new Uint8Array(q.total);
            this.layoutIn.set(q.data, q.offset);
            if (q.offset + q.data.length === q.total) { this.layout = this.layoutIn; this.send({ type: MSG.EVENT, kind: EVENT.LAYOUT, node: 0 }); }
            return 0;
        default: return STATUS.BAD_REQUEST;
        }
    }
}

{
    const dev = new SimDevice();
    const link = new Gen4Link(dev, { timeoutMs: 1000 });
    const seen = { values: [], online: [], ready: 0, config: 0, faults: [] };
    link.on('values', (node, ch) => seen.values.push([node, ch]));
    link.on('online', (n) => seen.online.push(n));
    link.on('ready', () => seen.ready++);
    link.on('config', () => seen.config++);
    link.on('faults', (n, f) => seen.faults.push([n, f]));

    await link.connect();
    check(link.info && link.info.board === 'sim board' && link.info.holding, 'info');
    check(link.catalog.length === 3 && link.catalog[1].key === 'rpm' && link.catalog[2].groupName === 'limit', 'catalog');
    check(link.settings.timeout === 50 && link.settings.bootdelay === 10 && link.settings.faultlist === 1, 'settings ' + JSON.stringify(link.settings));
    check(link.nodes.get(1).gen4 && link.nodes.get(1).online && !link.nodes.get(5).gen4 && link.nodes.get(5).idStateText === 'other', 'nodes');
    check(link.selection.get(1).signals.get(1).periodMs === 20 && link.selection.get(1).signals.get(1).key === 'rpm', 'selection');

    await link.setSignal(1, 'vbat', 200);
    check(dev.sel.get(1).get(0) === 200 && link.selection.get(1).signals.get(0).periodMs === 200, 'setSignal by key');
    let err = null;
    try { await link.setSignal(9, 'rpm', 20); } catch (e) { err = e; }
    check(err instanceof Gen4Error && err.status === STATUS.NODE, 'error status: ' + (err && err.message));
    err = null;
    try { await link.setSignal(1, 'nosuch', 20); } catch (e) { err = e; }
    check(err instanceof Gen4Error && err.status === STATUS.SIGNAL, 'unknown key rejected locally');
    err = null;
    try { await link.set('timeout', 5); } catch (e) { err = e; }
    check(err && err.status === STATUS.RANGE, 'setting out of range');
    await link.set('timeout', 80);
    check(dev.settings[2] === 80 && link.settings.timeout === 80, 'setting applied and reloaded');
    await link.resetPolling();
    check(dev.requests.at(-1).type === REQ.MON_RESET && dev.requests.at(-1).node === 0, 'reset polling');
    await link.setView(1, [['rpm', 100], ['vbat', 250]]);
    const vq = dev.requests.at(-1);
    check(vq.type === REQ.VIEW && vq.node === 1 && vq.signals.length === 2 && vq.signals[0].sig === 1 && vq.signals[1].periodMs === 250, 'view request');
    await link.endView(1);
    check(dev.requests.at(-1).type === REQ.VIEW_END && dev.requests.at(-1).node === 1, 'view end');
    let bmsSeen = null;
    link.on('bms', (b) => { bmsSeen = b; });
    dev.send({ ...expect.bms });
    check(bmsSeen && bmsSeen.present && link.bms.soc === 78.5 && link.bms.tempMin === -5, 'bms event');

    await link.addNode(2);
    await new Promise((r) => setTimeout(r, 20));
    check(link.nodes.get(2).configured && link.selection.has(2) && seen.config === 1, 'addNode, config event');
    await link.addNode(3);
    await link.removeNode(3);
    check(!link.nodes.has(3) && !link.selection.has(3), 'removeNode: a node the device no longer lists is dropped');
    dev.nodes.delete(2); dev.sel.delete(2);           /* removed on the device by another client */
    await link.refreshNodes();
    check(!link.nodes.has(2) && link.nodes.has(1), 'refreshNodes drops nodes no longer listed');
    dev.nodes.set(2, { flags: 4, idState: 0, sw: '' }); dev.sel.set(2, new Map());
    await link.refreshNodes(); await link.refreshSelection();

    /* a firmware update whose answer to one part gets lost: that part is sent again, the update
     * completes, nothing is written twice */
    {
        const img = Uint8Array.from({ length: 5000 }, (_, i) => (i * 13) & 0xFF);
        link.options.otaPartMs = 150;
        dev.loseOtaAnswer = 960 * 2;
        const before = dev.requests.length;
        const r = await link.updateFirmware(img);
        const parts = dev.requests.slice(before).filter((q) => q.type === REQ.OTA_DATA).length;
        check(r.status === STATUS.OK_RESTARTING && dev.ota.every((x, i) => x === img[i]), 'update with a lost answer completes');
        check(parts === Math.ceil(5000 / 960) + 1, 'the part with the lost answer sent once more: ' + parts + ' parts');
        check(dev.fastWrites > 0, 'firmware parts written without response');
        const fw0 = dev.fastWrites; await link.refreshSettings();
        check(dev.fastWrites === fw0, 'other requests with response');
        link.options.otaPartMs = 15000;
    }

    /* the display layout: none, stored in parts, read back, older device */
    check(await link.getLayout() === null, 'no layout stored: null');
    let layoutEvents = 0;
    link.on('layout', () => layoutEvents++);
    const big = JSON.stringify({ v: 1, cards: Array.from({ length: 40 }, (_, i) => ({ type: 'node', id: i + 1, name: 'Thruster \u00E9 ' + i })) });
    await link.putLayout(big);
    await new Promise((r) => setTimeout(r, 10));
    check(dev.requests.filter((q) => q.type === REQ.LAYOUT_PUT).length === Math.ceil(dev.layout.length / 900) && layoutEvents === 1, 'layout sent in parts, event');
    check(await link.getLayout() === big, 'layout read back (' + big.length + ' chars)');
    let tooBig = null;
    try { await link.putLayout('x'.repeat(5000)); } catch (e) { tooBig = e; }
    check(tooBig && tooBig.status === STATUS.RANGE, 'layout over 3072 bytes refused');
    dev.noLayout = true;
    check(await link.getLayout() === null, 'older device: null');
    dev.noLayout = false;

    /* pushed events */
    dev.send({ type: MSG.SAMPLES, node: 1, tMs: 100, samples: [{ sig: 1, status: 0, value: 1520 }, { sig: 0, status: 0, value: 48.25 }] });
    dev.send({ type: MSG.SAMPLES, node: 1, tMs: 120, samples: [{ sig: 1, status: SAMPLE.TIMEOUT | SAMPLE.SUSPENDED, value: 0 }, { sig: 2, status: SAMPLE.NA, value: 0 }] });
    dev.send({ type: MSG.EVENT, kind: EVENT.ONLINE, node: 1 });
    dev.send({ type: MSG.EVENT, kind: EVENT.READY, node: 0 });
    dev.send({ type: MSG.FAULTS, node: 1, faults: [0x5041] });
    const v = link.values.get(1);
    check(seen.values.length === 2 && v.get(0).value === 48.25 && v.get(0).unit === 'V', 'values');
    check(v.get(1).value === 1520 && !v.get(1).ok && v.get(1).statusText === 'timeout' && v.get(1).suspended, 'failed read keeps the last value');
    check(v.get(2).statusText === 'n/a' && v.get(2).value === null, 'n/a');
    check(seen.online[0] === 1 && seen.ready === 1 && !link.info.holding, 'online / ready');
    check(seen.faults.length === 1 && link.faults.get(1)[0] === 0x5041, 'faults');

    /* a late answer: the request times out; the stale RESULT (BUSY) then arrives while
     * the next request is waiting, and must not be taken for its answer */
    const keepWrite = dev.write.bind(dev);
    dev.write = async (f) => {
        const msg = new Reassembler().feed(f);
        const q = msg && decode(msg);
        if (q && q.type === REQ.MON_RESET) {
            setTimeout(() => dev.send({ type: MSG.RESULT, reqId: q.reqId, status: STATUS.BUSY, text: '' }), 1200);
            return;
        }
        if (q && q.type === REQ.INFO) {                 /* answered after the stale one */
            setTimeout(() => { dev.execute(q); dev.send({ type: MSG.RESULT, reqId: q.reqId, status: 0, text: '' }); }, 400);
            return;
        }
        return keepWrite(f);
    };
    err = null;
    try { await link.resetPolling(); } catch (e) { err = e; }
    check(err && err.message === 'no answer', 'timeout: ' + (err && err.message));
    err = null;
    try { await link.refreshInfo(); } catch (e) { err = e; }
    check(err === null, 'stale answer taken for the next request: ' + (err && err.message));
    dev.write = keepWrite;

    /* disconnect: reconnects and syncs again */
    let reconnected = 0;
    link.options.reconnectMs = 10;
    link.on('connect', () => reconnected++);
    dev.onClose();
    check(!link.connected, 'disconnected');
    await new Promise((r) => setTimeout(r, 200));
    check(link.connected && reconnected === 1 && link.catalog.length === 3, 'reconnected and synced');

    /* a lost connection during a connect attempt: still one loop (no second connect) */
    let opens = 0;
    const keepOpen = dev.open.bind(dev);
    dev.open = (a, b) => { opens++; return keepOpen(a, b); };
    reconnected = 0;
    dev.onClose();
    dev.onClose();                               /* again while it is reconnecting */
    await new Promise((r) => setTimeout(r, 200));
    check(link.connected && reconnected === 1 && opens === 1, `one reconnect for two losses (${opens} opens, ${reconnected} connects)`);
    await link.close();
}

log(`\n${checks} checks, ${fails} failed`);
if (fails && typeof process !== 'undefined') process.exit(1);
