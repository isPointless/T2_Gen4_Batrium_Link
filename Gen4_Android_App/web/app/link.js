/* app/link.js -- the connection to the T2 link, the header.
 * Part of the display's app.js: tools/build_web.py joins web/app/*.js in the order of
 * its APP_PARTS into one script (one scope). */

/* ---------------------------------------------------------------- navigation */

function headerChip(st) {
    const c = $('#chip');
    c.hidden = false;
    c.textContent = CHIP[st];
    c.style.background = `var(--${st === 'on' ? 'ok' : st === 'warn' ? 'warn' : st === 'fault' ? 'fault' : st === 'starting' ? 'accent' : 'off'})`;
}

/* ---------------------------------------------------------------- link */

function linkText() {
    if (t2Sleeping) return 'T2 link asleep (thrusters\u2019 CAN bus quiet)';
    switch (linkState) {
    case 'up': return (cfg.t2name || 'T2 link') + (link.info && link.info.holding ? ' \u00B7 controllers starting' : '');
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

/* ---------------------------------------------------------------- display layout
 * The cards (and the boat name) are stored on the T2 link (since 1.3.6): every app and
 * the website that connects shows the same. Only the app changes them (Display tab,
 * Save). The app keeps a copy per T2 link, for when it isn't connected and for
 * switching between boats. A T2 link without a layout gets the app's on connecting. */

const LAYOUT_V = 1;
const MARK_RE = /^[A-Za-z0-9_-]{0,40}$/;
const own = (o, k) => Object.prototype.hasOwnProperty.call(o, k);
function layoutText() { return JSON.stringify({ v: LAYOUT_V, boatName: cfg.boatName, cards: cfg.cards }); }
/** a layout from the T2 link, checked and rebuilt from known fields only; null if unusable */
function cleanLayout(o) {
    if (!o || typeof o !== 'object' || o.v !== LAYOUT_V || !Array.isArray(o.cards) || !o.cards.length || o.cards.length > 12) return null;
    const str = (s, max) => (typeof s === 'string' ? s.slice(0, max).trim() : '');
    const cards = [], ids = new Set();
    for (const c of o.cards) {
        if (!c || typeof c !== 'object' || typeof c.type !== 'string' || !own(DEFS, c.type)) return null;
        const defs = DEFS[c.type];
        const x = { type: c.type, name: str(c.name, 24) || c.type.toUpperCase(), size: [1, 2, 3].includes(c.size) ? c.size : 2,
            mark: typeof c.mark === 'string' && MARK_RE.test(c.mark) ? c.mark : '' };
        if (c.type === 'node') {
            if (!Number.isInteger(c.id) || c.id < 1 || c.id > 127 || ids.has(c.id)) return null;
            ids.add(c.id);
            Object.assign(x, { id: c.id, bars: !!c.bars, invert: !!c.invert, barsSrc: c.barsSrc === 'trq' ? 'trq' : 'dem' });
        } else {
            if (cards.some((y) => y.type === c.type)) return null;          /* one battery, charger, efficiency card */
            x.show = c.show !== false;
        }
        if (c.type === 'charger') { x.v12 = 1; if (c.est) x.est = 1; }
        if (c.type === 'efficiency') { x.charging = !!c.charging; x.avgS = EFF_TAUS.includes(c.avgS) ? c.avgS : EFF_TAU_DEF; }
        if (!Array.isArray(c.fields) || c.fields.length > 16) return null;
        x.fields = [];
        for (const f of c.fields) {
            if (!f || typeof f.k !== 'string' || !own(defs, f.k) || x.fields.some((y) => y.k === f.k)) continue;
            const y = { k: f.k, big: f.big ? 1 : 0 };
            if (c.type === 'node' && NF[f.k].sigs.length) y.ms = RATES.includes(f.ms) ? f.ms : 1000;
            x.fields.push(y);
        }
        migrateChargerCard(x);
        cards.push(x);
    }
    if (ids.size > MAX_NODES) return null;
    return { boatName: str(o.boatName, 40) || DEFAULTS.boatName, cards };
}
const layoutKey = () => 'layout:' + (IN_APP ? cfg.t2addr : cfg.t2name);
/* this T2 link's copy of the layout, on this device */
function cacheLayout() {
    try { localStorage.setItem(layoutKey(), JSON.stringify({ boatName: cfg.boatName, cards: cfg.cards })); } catch (e) { /* full */ }
}
function applyLayout(o) {
    cfg.cards = o.cards;
    cfg.boatName = o.boatName;
    saveCfg();
    cacheLayout();
    buildHome();
    if (screen === 'settings' && tab === 'display') { draft = clone(cfg.cards); $('#set-name').value = cfg.boatName; renderCardList(); }
}
/** another T2 link chosen (app): its copy, if there is one */
function useCachedLayout() {
    const o = cleanLayout(Object.assign({ v: LAYOUT_V }, stored(layoutKey(), null)));
    if (o) applyLayout(o);
}
/** This tablet's layout to the T2 link (app only). Pending until the T2 link has it: a
 *  change isn't lost when storing fails (busy, a moment after the last one, another tablet
 *  sending at the same time, the connection gone). It is sent again after 5 s, 10 s, ...
 *  (at most every minute) and on connecting, and the T2 link's older layout doesn't replace
 *  it meanwhile. Not pending any more on a T2 link before 1.3.6 (no layouts). Throws as
 *  putLayout does. */
async function pushLayout(l) {
    cfg.layoutPending = true;
    saveCfg();
    try {
        await l.putLayout(layoutText());
        cfg.layoutPending = false;
        pushLayout.n = 0;
        saveCfg();
    } catch (e) {
        if (e && e.status === STATUS.BAD_REQUEST) { cfg.layoutPending = false; saveCfg(); }
        else {
            pushLayout.n = (pushLayout.n || 0) + 1;
            clearTimeout(pushLayout.t);
            pushLayout.t = setTimeout(() => { if (cfg.layoutPending && l === link && linkState === 'up') syncLayout(l); },
                Math.min(60000, 5000 * pushLayout.n));
        }
        throw e;
    }
}
let layoutBusy = false;
async function syncLayout(l) {
    if (layoutBusy) return;
    layoutBusy = true;
    try {
        if (IN_APP && cfg.layoutPending) {                 /* changed here, not stored there yet: this one wins */
            await pushLayout(l).catch((e) => console.log('layout not stored: ' + e.message));
            return;
        }
        const text = await l.getLayout();
        if (l !== link) return;
        if (text === null) {                               /* none stored (or a T2 link before 1.3.6) */
            if (IN_APP) await pushLayout(l).then(() => toast('Display stored on the T2 link'))
                .catch((e) => console.log('layout not stored: ' + e.message));
            return;
        }
        let o = null;
        try { o = cleanLayout(JSON.parse(text)); } catch (e) { /* not JSON */ }
        if (o) applyLayout(o); else console.log('layout from the T2 link not usable: kept this one');
    } catch (e) { console.log('layout: ' + e.message); } finally { layoutBusy = false; }
}

async function onSynced(l) {
    if (l !== link) return;
    linkState = 'syncing';
    linkError = '';
    t2Sleeping = false;
    sigOf = new Map(l.catalog.filter(Boolean).map((c) => [c.key, c.sig]));
    await syncLayout(l);
    await configureNodes();
    try { await l.refreshBms(); } catch (e) { /* older T2 link */ }
    try { await l.getWifi(); } catch (e) { /* older T2 link */ }
    linkState = 'up';
    for (const f of T2_FORMS) f.verify();
    verifyPin();
    renderLock();
    checkDefaultPin();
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
    l.on('bms', () => { bmsRxT = Date.now(); });
    l.on('layout', () => { if (l === link && linkState === 'up') syncLayout(l).then(() => configureNodes()).then(() => applyViews()); });
    l.on('ready', () => render());
    l.on('online', () => applyViews());
    l.on('config', () => {
        if (screen !== 'settings') return;
        for (const f of T2_FORMS) f.render();
        renderLock();
        if (tab === 'system') renderUpdates();
        if (tab === 'basic') loadWifi();                  /* another client may have changed the networks */
    });
    l.on('error', (e) => console.log('gen4link: ' + (e && e.message)));
}

async function startLink(transport) {
    if (link) { const old = link; link = null; try { await old.close(); } catch (e) { /* gone */ } }
    if (!transport) {
        if (!IN_APP) return chooseLink(false);
        if (!cfg.t2addr) return chooseLink(false);
        transport = new AndroidTransport(cfg.t2addr, cfg.t2name);
    }
    /* gen4link keeps (re)connecting by itself, one attempt at a time; this only shows it */
    const l = new Gen4Link(transport, { reconnectMs: 3000, timeoutMs: 5000 });
    link = l;
    wire(l);
    l.on('retry', (e) => {
        if (l !== link) return;
        linkError = e.message;
        if (!IN_APP) webPairingHelp(e);
        linkState = 'searching';
        render();
    });
    linkState = 'connecting';
    render();
    l.connect().catch(() => { /* closed: another T2 link was chosen */ });
}

/* Website: a connection that fails is nearly always pairing (the browser only says "GATT
 * error" or similar). Explained once per visit. */
function webPairingHelp(e) {
    if (webPairingHelp.shown) return;
    webPairingHelp.shown = true;
    console.log('connect: ' + (e && (e.name + ' ' + e.message)));
    ask('Not connected', 'The T2 link only talks to a paired device. When your computer asks for a code "shown on the device" ' +
        '(the T2 link has no display), enter its Bluetooth PIN: 654321 unless it was changed.\n\n' +
        'Still failing?\n' +
        '\u2022 A wrong PIN is not reported as such: the browser just loses the connection.\n' +
        '\u2022 After 3 wrong PINs the T2 link refuses new pairings for 10 minutes (or until it restarts).\n' +
        '\u2022 If this computer was paired with it before (or its PIN changed since), remove \u201C' + (cfg.t2name || 'Gen4Link-\u2026') +
        '\u201D from the computer\u2019s Bluetooth devices and connect again.\n' +
        '\u2022 The tablet app and the website can be connected at the same time.', { no: false });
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
    useCachedLayout();
    show('home');
    startLink(webTransport);
}

function pick(d) {
    Native.stopScan();
    cfg.t2addr = d.address;
    cfg.t2name = d.name || d.address;
    cfg.layoutPending = false;                           /* an unsent change was for the other one */
    saveCfg();
    useCachedLayout();                                   /* that boat's cards, until it says otherwise */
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
        if (b) b.textContent = `${d.address} \u00B7 ${d.rssi} dBm`;
        return;
    }
    const b = document.createElement('button');
    b.dataset.a = d.address;
    b.innerHTML = '<span></span><small></small>';
    b.querySelector('span').textContent = d.name || 'T2 link';
    b.querySelector('small').textContent = `${d.address} \u00B7 ${d.rssi} dBm`;
    b.onclick = () => pick(d);
    $('#found').appendChild(b);
});
if (window.BLE) window.BLE.stateListeners.add((s) => { if (!s.bluetoothOn) linkError = 'Bluetooth is off'; });
/* the stored Bluetooth PIN didn't pair twice: ask for it (Android's own PIN dialog can't
 * show over the kiosk); the next pairing attempt uses it */
if (window.BLE && window.BLE.pinListeners) window.BLE.pinListeners.add(async () => {
    if (askPin.open) return;
    askPin.open = true;
    try {
        const v = await ask('Bluetooth PIN', `${cfg.t2name || 'The T2 link'} doesn\u2019t accept the stored PIN. Enter its Bluetooth PIN ` +
            '(6 digits; 654321 unless it was changed). After 3 wrong PINs it refuses pairing for 10 minutes.', { input: true, yes: 'Pair' });
        if (v !== null && /^\d{6}$/.test(v.trim()) && window.Native && Native.setPin) { Native.setPin(v.trim()); toast('PIN stored: pairing again'); }
        else if (v !== null) toast('The PIN has 6 digits');
    } finally { askPin.open = false; }
});
function askPin() {}
