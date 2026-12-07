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
