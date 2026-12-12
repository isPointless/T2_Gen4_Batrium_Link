/*
 * ble.js -- the native Bluetooth LE bridge (BleBridge.kt, `Native`) as a gen4link.js
 * transport: open(onFragment, onClose), write(fragment), close().
 *
 * BleBridge calls window.BLE.onState / onData / onWrite / onScan.
 */
'use strict';

const OPEN_TIMEOUT_MS = 15000;

function b64encode(u8) { let s = ''; for (const x of u8) s += String.fromCharCode(x); return btoa(s); }
function b64decode(s) { const b = atob(s), u = new Uint8Array(b.length); for (let i = 0; i < b.length; i++) u[i] = b.charCodeAt(i); return u; }

class AndroidTransport {
    constructor(address, name) {
        this.address = address;
        this.name = name || address;
        this.maxWrite = 20;
        this.writes = new Map();
        this.wid = 0;
        this.opening = null;          /* { resolve, reject, timer } */
        this.isOpen = false;
        AndroidTransport.current = this;
    }

    open(onFragment, onClose) {
        this.onFragment = onFragment;
        this.onClose = onClose;
        return new Promise((resolve, reject) => {
            const timer = setTimeout(() => {
                if (!this.opening) return;
                this.opening = null;
                Native.disconnect();
                reject(new Error('T2 link not reachable'));
            }, OPEN_TIMEOUT_MS);
            this.opening = { resolve, reject, timer };
            Native.connect(this.address);
        });
    }

    /* fast: without response (a firmware update's parts; see BleBridge.writeFast) */
    write(frag, fast) {
        return new Promise((resolve, reject) => {
            const id = (this.wid = (this.wid + 1) & 0x7FFFFFFF);
            this.writes.set(id, { resolve, reject });
            if (fast && Native.writeFast) Native.writeFast(id, b64encode(frag));
            else Native.write(id, b64encode(frag));
        });
    }

    async close() { this.isOpen = false; Native.disconnect(); }

    /* ---- from BleBridge ---- */
    state(s) {
        if (s.state === 'open') {
            this.maxWrite = Math.max(20, s.mtu - 3);
            this.isOpen = true;
            if (this.opening) { clearTimeout(this.opening.timer); this.opening.resolve(); this.opening = null; }
        } else if (s.state === 'idle') {
            for (const w of this.writes.values()) w.reject(new Error('disconnected'));
            this.writes.clear();
            if (this.opening) {
                clearTimeout(this.opening.timer);
                this.opening.reject(new Error(s.error || 'connection failed'));
                this.opening = null;
            } else if (this.isOpen) {
                this.isOpen = false;
                if (this.onClose) this.onClose();
            }
        }
    }
    data(u8) { if (this.onFragment) this.onFragment(u8); }
    written(id, ok, code) {
        const w = this.writes.get(id);
        if (!w) return;
        this.writes.delete(id);
        if (ok) w.resolve();
        else w.reject(new Error(code === -1 || code === -2 ? 'Bluetooth connection lost' : `Bluetooth write failed (status ${code})`));
    }
}

window.BLE = {
    scanListeners: new Set(),
    stateListeners: new Set(),
    onState(json) {
        const s = JSON.parse(json);
        if (AndroidTransport.current) AndroidTransport.current.state(s);
        for (const f of this.stateListeners) f(s);
    },
    /* pairing: the stored PIN didn't work twice; the page asks for it (Native.setPin) */
    onPinNeeded(address) { for (const f of this.pinListeners) f(address); },
    pinListeners: new Set(),
    onData(b64) { if (AndroidTransport.current) AndroidTransport.current.data(b64decode(b64)); },
    onWrite(id, ok, code) { if (AndroidTransport.current) AndroidTransport.current.written(id, ok, code); },
    onScan(json) { const d = JSON.parse(json); for (const f of this.scanListeners) f(d); },
};
