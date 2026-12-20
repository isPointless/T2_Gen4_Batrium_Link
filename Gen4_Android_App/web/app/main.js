/* app/main.js -- render loop, screen sleep, start, demo.
 * Part of the display's app.js: tools/build_web.py joins web/app/*.js in the order of
 * its APP_PARTS into one script (one scope). */

/* ---------------------------------------------------------------- render loop */

function render() {
    const lk = $('#link');
    lk.className = linkState === 'up' && !t2Sleeping ? 'up' : linkState === 'off' ? '' : 'busy';
    const lt = linkText();
    if ($('#link-text').textContent !== lt) $('#link-text').textContent = lt;
    const g = gpsSpeed(), gi = $('#gps-ind');
    gi.hidden = !cfg.gps || (cfg.saver && !nav);
    $('#btn-saver').classList.toggle('on', !!cfg.saver);
    const q = gpsQuality();
    const gt = 'GPS' + (gps.used !== null && g && g.fresh ? ' \u00B7 ' + gps.used + ' sat' : '');
    if (gi.textContent !== gt) gi.textContent = gt;
    gi.className = q ? 'q-' + q : '';
    if (screen === 'home') renderHome();
    else if (screen === 'node') renderNode();
    else if (screen === 'battery') renderBattery();
    else if (screen === 'eff') renderEff();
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

/* ---- screen sleep: no touch for cfg.sleepMin minutes and nothing going on on the boat
 * (thrusters off, not charging, not navigating): the screen goes black at the lowest
 * brightness, and the app lets go of the T2 link so that it can sleep too. Every 90 s it
 * looks whether the T2 link is up with something going on (thrusters on, charging):
 * then the screen wakes. A touch wakes it at once. */
let lastTouch = Date.now(), asleep = false, probeT = null;
['pointerdown', 'keydown'].forEach((ev) => document.addEventListener(ev, (e) => {
    lastTouch = Date.now();
    if (asleep) wake();
    else if (dimmed) { undim(); swallowClick = true; e.preventDefault(); e.stopPropagation(); }   /* this touch only revives */
}, true));
document.addEventListener('click', (e) => { if (swallowClick) { swallowClick = false; e.preventDefault(); e.stopPropagation(); } }, true);

/* ---- battery saver (ECO in the header, kept): GPS off (except while navigating) and the
 * screen dims after SAVER_DIM_MS without a touch; the next touch only brightens it again
 * (on the map the native map hands that touch over: MAP.onWake). Screen sleep goes on as set. */
const SAVER_DIM_MS = 30000;
let dimmed = false, swallowClick = false;
function setSaver(on) {
    cfg.saver = on;
    saveCfg();
    if (on && !nav) gpsStop(); else gpsStart();
    if (!on && dimmed) undim();
    toast(on ? 'Battery saver on: GPS off' + (nav ? ' after the route' : '') + ', the screen dims after 30 s' : 'Battery saver off');
    render();
}
function dimCheck() {
    if (!cfg.saver || asleep || dimmed || !IN_APP || Date.now() - lastTouch < SAVER_DIM_MS) return;
    dimmed = true;
    if (window.Device) Device.setBrightness(0.05);
    if (HAS_MAP && BoatMap.setDimmed) BoatMap.setDimmed(true);
}
function undim() {
    dimmed = false;
    lastTouch = Date.now();
    applyBrightness();
    if (HAS_MAP && BoatMap.setDimmed) BoatMap.setDimmed(false);
}
function boatBusy() {
    if (linkState !== 'up') return false;
    if (nav) return true;
    if (chargerOn(link.bms)) return true;
    return nodeCards().some((c) => ['on', 'warn', 'fault', 'starting'].includes(nodeState(c.id)));
}
function sleepCheck() {
    if (asleep || !cfg.sleepMin || !IN_APP) return;
    if (Date.now() - lastTouch < cfg.sleepMin * 60000) return;
    if (boatBusy() || (linkState !== 'up' && linkState !== 'off' && linkState !== 'searching')) return;
    asleep = true;
    $('#sleep').hidden = false;
    if (window.Device) Device.setBrightness(0.01);
    gpsStop();
    letGo();
    probeT = setInterval(probe, 90000);
}
async function letGo() {
    if (link && link.close) { const l = link; link = null; linkState = 'off'; try { await l.close(); } catch (e) { /* gone */ } }
}
async function probe() {
    if (!asleep || link) return;
    startLink();
    for (let i = 0; i < 20 && asleep; i++) {            /* up to 20 s to connect and hear the boat */
        await sleep(1000);
        if (boatBusy()) { wake(); return; }
    }
    if (asleep) letGo();
}
function wake() {
    if (!asleep) return;
    asleep = false;
    lastTouch = Date.now();
    clearInterval(probeT);
    $('#sleep').hidden = true;
    dimmed = false;
    if (HAS_MAP && BoatMap.setDimmed) BoatMap.setDimmed(false);
    applyBrightness();
    gpsStart();
    if (!link && cfg.t2addr) startLink();
}

function tick() {
    if ((tick.n = (tick.n || 0) + 1) % 70 === 0 && barsDirty) { barsDirty = false; saveCfg(); }   /* a new torque peak: kept */
    if (tick.n % 7 === 0) { speedTick(); effTick(); if (screen !== 'map') navTick(); sleepCheck(); dimCheck(); limitTick(); renderSigns(); }
    if (asleep) return;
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
bindNavSettings();
bindUpdates();
bindKiosk();
$('#btn-back').onclick = () => window.App.back();
$('#btn-saver').onclick = () => setSaver(!cfg.saver);
$('#btn-map').onclick = () => show(screen === 'map' ? 'home' : 'map');
$$('.mapbtns [data-z]').forEach((b) => b.onclick = () => BoatMap.zoom(+b.dataset.z));
$('#map-follow').onclick = mapBtnClick;
$('#map-route').onclick = () => {
    closeSearch();
    planner = !planner;                               /* a running navigation goes on meanwhile */
    info = null;
    highlight(null);
    renderInfo();
    renderPlanner();
    if (planner) { loadWaterNet().catch(() => {}); computePlan(); }
};
$('#cards').addEventListener('scroll', () => requestAnimationFrame(drawLeaders), { passive: true });
$('#pinlist').addEventListener('click', plannerClick);
$('#pinlist').addEventListener('pointerdown', pinDown);
$('#pinlist').addEventListener('pointermove', pinMove);
$('#pinlist').addEventListener('pointerup', pinUp);
$('#pinlist').addEventListener('pointercancel', pinUp);
$('#infopanel').addEventListener('click', infoClick);
bindSearch();
$('#route-clear').onclick = () => stopNav();
if (HAS_MAP) { bindSwipe($('#scr-home'), () => show('map')); bindSwipe($('#mapcards'), () => show('home')); }
window.addEventListener('resize', () => { if (screen === 'map') mapArea(); });
readTabBat();
setInterval(() => { readTabBat(); renderTabBat(); }, 30000);
setTimeout(renderTabBat, 500);
sendBoatIcon();
applyMapPrefs();                 /* the map layers chosen in settings */
applyMapPrefs();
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
    (IN_APP ? '' : ' Website version: viewing only (and the Bluetooth PIN); the T2 link\u2019s other settings are changed in the Android app.');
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
    link = { info: { fw: 't2link demo', holding: false }, settings: { sleep: 1, sleepidle: 60, bootdelay: 10, bmskbit: 500, can: 250, chgcheck: 5, chglisten: 5, sleepconn: 0, blepin: 654321, pdo: 1, quiet: 1,
        chgbus: 1, chgv: 576, chga: 250, chglowa: 30, chglowmv: 3500, spoof: 1, spoofv: 0, spoofa: 10, chgon: 5 },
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
            tempMin: 18, tempMax: 24, tempAvg: 21, tempMinNo: 3, tempMaxNo: 9, bypass: 0, ctrl: [1, charging ? 2 : 1, 1, 0, 0, 0],
            proto: 2, base: 0x1000, flags: 3, hwVersion: 0x102, fwVersion: 0x207, serial: 123456, ageMs: 40,
            chgFlags: charging ? 3 : 0, chgStatus: 0, chgV: 54.6, chgA: 38.5, chgMaxV: 56.0, chgMaxA: 40.0, chgControl: 0,
            ctlFlags: charging ? 0x07 : 0x01, ctlWhy: charging ? 0 : 2, ctlChargeFlags: charging ? 2 : 1, ctlV: charging ? 57.6 : 0, ctlA: charging ? 25 : 0,
            minToEmpty: 162, minToFull: 0 };
        if (charging) { link.bms.current = 38.5; link.values.clear();
            Object.assign(link.bms, { vicFlags: 1, vicState: 5, vicError: 0, vicV: 13.62, vicA: 4.2, vicTemp: 24 }); }
    };
    step();
    setInterval(step, 500);
    limitNow = 6;
    show('home');
    const t = location.hash.split(':')[1];              /* #demo:display opens that settings tab */
    if (t) { show('settings'); showTab(t); }
}

if (location.hash.startsWith('#demo')) demo();
else if (IN_APP && cfg.t2addr) { show('home'); startLink(); } else chooseLink(false);
