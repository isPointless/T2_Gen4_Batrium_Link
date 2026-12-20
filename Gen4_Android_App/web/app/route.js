/* app/route.js -- route planner and navigator, the speed limit.
 * Part of the display's app.js: tools/build_web.py joins web/app/*.js in the order of
 * its APP_PARTS into one script (one scope). */

/* ---- route planner and navigator
 * Planner (map > Route): every tap on the map adds a pin; the right column shows the pins
 * (coordinates, or the name of one found by searching, leg distance, move up/down, remove). The route runs from the boat's GPS
 * position (without a fix: from pin 1) through all pins in order, over the waterways
 * (one-way stretches only in their direction). With the boat's dimensions set (settings
 * > Maps & navigation) it checks depth, width and height where the data has them, and
 * offers the shortest and a safe route when they differ. Start: the navigator: the cards
 * come back, the panel shows what's left, the next pin, and the arrival. Pins passed
 * within PIN_REACHED_M drop off; off the route for long, it routes again.
 * The networks (nl-waterways-<date>.json.gz, one per region) come with the map. */
const PIN_REACHED_M = 40, OFF_ROUTE_M = 60, OFF_ROUTE_S = 10;
let waterNet = null, waterNetKey = '';
let planner = false, pins = [], planErr = '';
/* the routes on offer ({ route, issues, kind: 'shortest' | 'fits' }) and the one chosen */
let routes = [], routeSel = 0;
const chosen = () => routes[routeSel] || null;
let nav = null;                 /* { route, pinsLeft: [[lon, lat], ...], offSince } while navigating */

const navCfg = () => cfg.nav;
/* the air draft the planner uses: with the margin (settings) on top; deep: the water depth the
 * boat needs, the draft with room under the keel (settings) on top (draft limits use the draft) */
const boatDims = () => { const n = navCfg(), air = +n.air || 0, draft = +n.draft || 0; return { draft, beam: +n.beam || 0, length: +n.length || 0,
    deep: draft > 0 ? Math.round((draft + (+n.keel || 0)) * 100) / 100 : 0,
    air: air > 0 ? Math.round((air + (+n.margin || 0)) * 100) / 100 : 0 }; };
const hasDims = () => { const b = boatDims(); return b.draft > 0 || b.beam > 0 || b.air > 0 || b.length > 0; };
const gpsHere = () => (gps.fix && Date.now() - gps.t < 10000 ? [gps.fix.lon, gps.fix.lat] : null);

let waterNetLoading = null;              /* the load in progress (several callers share it) */
function loadWaterNet() {
    if (!waterNetLoading) waterNetLoading = loadWaterNetNow().finally(() => { waterNetLoading = null; });
    return waterNetLoading;
}
/* a .json.gz of the updates folder, read */
async function fetchGz(name) {
    const res = await fetch('https://gen4.files/' + encodeURIComponent(name));
    if (!res.ok) throw new Error(`file ${name}: ${res.status}`);
    return JSON.parse(await new Response(res.body.pipeThrough(new DecompressionStream('gzip'))).text());
}
async function loadWaterNetNow() {
    let names = [];
    try { names = JSON.parse(window.BoatMap && BoatMap.waterways ? BoatMap.waterways() : '[]'); } catch (e) { names = []; }
    if (!names.length) return null;
    const key = names.join('|');
    if (waterNet && waterNetKey === key) return waterNet;
    const jsons = [];
    for (const name of names) {
        jsons.push(await fetchGz(name));
    }
    waterNet = new WaterNet(jsons);
    waterNetKey = key;
    loadOverrides();
    return waterNet;
}

/* ---- the speed limit where the boat is: the OSM maxspeed of the waterway it is on (within
 * 50 m of it), in km/h as on the Dutch signs; null when unknown */
let limitNow = null, limitT = 0;
function parseSpeed(v) {
    const m = /^\s*(\d+(?:[.,]\d+)?)\s*(km\/h|kmh|knots|kn)?\s*$/i.exec(String(v || ''));
    if (!m) return null;
    const x = parseFloat(m[1].replace(',', '.'));
    return /kn/i.test(m[2] || '') ? Math.round(x * 1.852 * 10) / 10 : x;
}
function limitTick() {
    if (Date.now() - limitT < 3000) return;
    limitT = Date.now();
    const here = gpsHere();
    if (!here) { limitNow = null; return; }
    if (!waterNet) { if (window.BoatMap && BoatMap.waterways && BoatMap.waterways() !== '[]') loadWaterNet().catch(() => {}); return; }
    const sn = waterNet.snap(here);
    limitNow = sn && sn.meters < 50 ? parseSpeed(waterNet.ways[waterNet.edges[sn.edge][3]][2]) : null;
}
function renderSigns() {
    const t = limitNow === null ? '' : String(limitNow).replace('.', ',');
    for (const el of document.querySelectorAll('[data-sign]')) {
        el.hidden = limitNow === null;
        if (el.textContent !== t) el.textContent = t;
        el.classList.toggle('long', t.length > 2);
    }
}

/* clearances the user entered for bridges (kept on the tablet): "lonE6,latE6" -> m */
function loadOverrides() {
    const o = stored('bridgeClr', {});
    if (waterNet) waterNet.overrides = new Map(Object.entries(o));
}
function setOverride(bi, m) {                /* bridge index; m in metres or null = remove */
    const o = stored('bridgeClr', {});
    for (const k of waterNet.twins(bi)) {          /* every point of the same bridge */
        const key = waterNet.bridges[k].key;
        if (m === null) delete o[key]; else o[key] = m;
    }
    localStorage.setItem('bridgeClr', JSON.stringify(o));
    loadOverrides();
}

/* speed for times: the planning speed, or (dynamic) the average speed over ground of the
 * last 5 minutes while moving */
const sogSamples = [];
function noteSpeed() {
    const g = gpsSpeed(), t = gps.t;
    if (!g || !g.fresh) return;
    if (sogSamples.length && sogSamples[sogSamples.length - 1][0] === t) return;
    sogSamples.push([t, g.mps]);
    while (sogSamples.length && t - sogSamples[0][0] > 300000) sogSamples.shift();
}
function routeMps() {
    const plan_ = navCfg().kmh / 3.6;
    if (navCfg().eta !== 'dynamic') return plan_;
    const moving = sogSamples.filter((s) => s[1] > 0.4);
    if (moving.length < 20) return plan_;
    return moving.reduce((a, s) => a + s[1], 0) / moving.length;
}
function routeTime(m) {
    const min = Math.round(m / routeMps() / 60);
    return min < 60 ? `${min} min` : `${Math.floor(min / 60)} h ${String(min % 60).padStart(2, '0')}`;
}
const clock = (ms) => { const d = new Date(Date.now() + ms); return `${String(d.getHours()).padStart(2, '0')}:${String(d.getMinutes()).padStart(2, '0')}`; };
const speedText = () => `${(routeMps() * (cfg.spd === 'kn' ? 1.943844 : 3.6)).toFixed(1)} ${unitText('S')}${navCfg().eta === 'dynamic' ? ' (your speed)' : ''}`;
const fmtKm = (m) => (m < 1000 ? `${Math.round(m)} m` : `${(m / 1000).toFixed(1)} km`);
const ISSUE_TEXT = { depth: 'depth', draft: 'depth', width: 'width', height: 'clearance', bridge: 'bridge clearance', bridgewidth: 'bridge width',
    lockwidth: 'lock width', lockdepth: 'depth over the lock sill', locklength: 'lock length', beam: 'beam limit', length: 'length limit' };
const issueText = (x) => `${x.name}: ${ISSUE_TEXT[x.kind]} ${x.limit} m (your boat: ${['width', 'bridgewidth', 'lockwidth', 'beam'].includes(x.kind) ? boatDims().beam
    : ['length', 'locklength'].includes(x.kind) ? boatDims().length
    : x.kind === 'height' || x.kind === 'bridge' ? boatDims().air + (navCfg().margin ? ' with the margin' : '')
    : x.kind === 'depth' || x.kind === 'lockdepth' ? boatDims().deep + (navCfg().keel ? ' with room under the keel' : '') : boatDims().draft} m)`;

async function computePlan() {
    routes = []; routeSel = 0; planErr = '';
    const here = gpsHere();
    const pts = here ? [here, ...pins] : pins.slice();
    if (pts.length < 2) { renderPlanner(); drawPlan(); return; }
    let net;
    try { net = await loadWaterNet(); } catch (e) { planErr = e.message; }
    if (!net) { planErr = planErr || 'No waterway network on the tablet: Settings → Updates & kiosk, release "Map", nl-waterways-… (over Wi-Fi).'; renderPlanner(); return; }
    const r = net.alternatives(pts, boatDims());
    if (!r || r.failedLeg) { planErr = `No way over the water found to pin ${here ? r.failedLeg : r.failedLeg + 1}.`; renderPlanner(); drawPlan(); return; }
    routes = r;
    /* the one that fits is chosen when it has fewer problems */
    if (routes[1] && routes[1].issues.length < routes[0].issues.length) routeSel = 1;
    renderPlanner();
    drawPlan();
}

function drawPlan() {
    BoatMap.setPins(JSON.stringify(nav ? nav.pinsLeft : pins));
    const c = chosen(), other = routes.length > 1 ? routes[1 - routeSel] : null;
    const r = nav ? nav.route : c ? c.route : null;
    BoatMap.setRoute(r ? JSON.stringify(r.coords) : '');
    if (BoatMap.setAltRoute) BoatMap.setAltRoute(!nav && planner && other ? JSON.stringify(other.route.coords) : '');
}

/* pins keep an id across reorders, for the animation */
const pinId = new WeakMap();
let pinSeq = 0;
const idOf = (p) => { if (!pinId.has(p)) pinId.set(p, ++pinSeq); return pinId.get(p); };

/* after a re-render: each pin row slides from where it was to where it is now (FLIP);
 * the rows that moved light up briefly */
function animatePins(before) {
    for (const row of document.querySelectorAll('#pinlist .pin')) {
        const was = before.get(row.dataset.id);
        if (was === undefined) continue;
        const dy = was - row.getBoundingClientRect().top;
        if (Math.abs(dy) < 2) continue;
        row.style.transition = 'none';
        row.style.transform = `translateY(${dy}px)`;
        row.classList.add('moved');
        requestAnimationFrame(() => requestAnimationFrame(() => {
            row.style.transition = 'transform .35s ease';
            row.style.transform = '';
            setTimeout(() => row.classList.remove('moved'), 900);
        }));
    }
}

/* the planner: title, the pins, the routes and what they pass (scrolls), and the buttons
 * pinned to the bottom right */
function renderPlanner() {
    const box = $('#pinlist');
    const before = new Map(Array.from(box.querySelectorAll('.pin')).map((r) => [r.dataset.id, r.getBoundingClientRect().top]));
    box.hidden = !planner;
    $('#mapcards').hidden = planner;
    $('#map-route').classList.toggle('on', planner);
    if (!planner) { requestAnimationFrame(mapHoles); return; }
    const here = gpsHere(), c = chosen(), plan = c ? c.route : null;
    let html = `<h3>ROUTE PLANNER</h3><p class="note">${pins.length ? 'Tap the map to add more pins.' : 'Tap the map to add pins: the route goes through them in order.'}` +
        `${here ? ' Starts at the boat.' : ' No GPS position: starts at pin 1.'}</p><div class="pscroll"><div class="pins">`;
    pins.forEach((p, i) => {
        const leg = plan && plan.legs ? plan.legs[here ? i : i - 1] : undefined;
        html += `<div class="pin" data-id="${idOf(p)}"><b title="drag to move">${i + 1}</b><span>${p.label ? esc(p.label) : `${p[1].toFixed(4)}, ${p[0].toFixed(4)}`}<small>${leg !== undefined ? fmtKm(leg) : here || i ? '' : 'start'}</small></span>` +
            `<button data-pin="up" data-i="${i}"${i ? '' : ' disabled'}>↑</button><button data-pin="down" data-i="${i}"${i < pins.length - 1 ? '' : ' disabled'}>↓</button>` +
            `<button data-pin="rm" data-i="${i}">×</button></div>`;
    });
    html += '</div><div class="foot">';
    if (planErr) html += `<p class="warn">${esc(planErr)}</p>`;
    if (routes.length) html += routeChoices();
    if (plan) html += routeStats(plan);
    if (c && c.issues.length) {
        html += `<div class="issues"><p class="warn">⚠ Your boat may not fit:</p>` + c.issues.map((x, k) =>
            `<p class="issue">${esc(issueText(x))} <button data-pin="show" data-i="${k}">Show</button></p>`).join('') +
            (routes.length < 2 ? '<p class="note">No route around it found.</p>' : '') + '</div>';
    }
    html += '</div></div>' +
        `<div class="pbar"><button class="btn primary" data-pin="start"${plan ? '' : ' disabled'}>${c && c.issues.length ? 'Start anyway' : 'Start'}</button>` +
        `<button class="btn" data-pin="clear">Clear</button><button class="btn" data-pin="close">Close</button></div>`;
    const sc = box.querySelector('.pscroll'), scroll = sc ? sc.scrollTop : 0;
    box.innerHTML = html;
    box.querySelector('.pscroll').scrollTop = scroll;
    animatePins(before);
    requestAnimationFrame(mapHoles);
}

/* the routes on offer: tap one to choose it (the other is drawn grey on the map) */
function routeChoices() {
    const base = routes[0].route.meters;
    const line = (x, k) => {
        const name = x.kind === 'fits' ? 'Avoids the problems' : routes.length > 1 ? 'Shortest' : 'Route';
        const state = !hasDims() ? '' : x.issues.length
            ? `<span class="warn">⚠ ${x.issues.length} problem${x.issues.length === 1 ? '' : 's'}</span>`
            : '<span class="ok">✓ fits, as far as known</span>';
        return `<button class="ropt${k === routeSel ? ' on' : ''}" data-pin="pick" data-i="${k}"${routes.length < 2 ? ' disabled' : ''}>` +
            `<i></i><span><b>${esc(name)}</b> ${fmtKm(x.route.meters)}${k ? ` (+${fmtKm(x.route.meters - base)})` : ''} · ${routeTime(x.route.meters)}` +
            `${routeEnergy(x.route.meters, routeMps()) ? ` · \u2248 ${Math.round(routeEnergy(x.route.meters, routeMps()).pct)} % battery usage` : ''}` +
            `<small>${state}</small></span></button>`;
    };
    return `<div class="routes">${routes.map(line).join('')}</div><p class="note">at ${speedText()}</p>` + routeBattery(chosen());
}

/* the chosen route's battery use: the logged energy per distance (at this speed when there is
 * enough of it), against the battery's capacity; and what is left on arrival */
function routeBattery(c) {
    const e = c && routeEnergy(c.route.meters, routeMps());
    if (!e) return '<p class="note">Battery usage: not known yet (needs a few km logged with the battery and GPS).</p>';
    const b = linkState === 'up' && link && link.bms, soc = b && b.present && (b.have & 0x20) ? b.soc : null;
    const left = soc === null ? null : soc - e.pct;
    const per = cfg.spd === 'kn' ? 1.852 : 1;
    return `<p class="battuse">Battery usage: <b>\u2248 ${Math.round(e.pct)} %</b> (${(e.wh / 1000).toFixed(1)} kWh)` +
        (left === null ? '' : `, arriving with <b class="${left < 20 ? 'warn' : ''}">\u2248 ${Math.max(0, Math.round(left))} %</b>`) +
        `<small>${(e.whkm * per).toFixed(0)} ${unitText('E')}, from ${e.km.toFixed(0)} km logged ${e.band ? 'at this speed' : 'at all speeds'}` +
        `${e.over > 1.02 ? `, with ${Math.round((e.over - 1) * 100)} % for speeding up and slowing down (as on recent trips)` : ''}; ` +
        'wind, current and stops change it</small></p>' + (left !== null && left < 20 ? '<p class="warn">\u26A0 Less than 20 % left on arrival</p>' : '');
}

/* what the chosen route passes */
function routeStats(plan) {
    const st = waterNet ? waterNet.stats(plan) : null;
    if (!st) return '';
    const show = (x) => (x ? ` <button data-pin="spot" data-lon="${x.lon}" data-lat="${x.lat}">Show</button>` : '');
    return `<div class="stats"><p>${st.bridges} bridge${st.bridges === 1 ? '' : 's'}${st.movable ? ` (${st.movable} opening)` : ''}` +
        `${st.unknown ? `, <span class="warn">${st.unknown} without a known clearance</span>` : ''}</p>` +
        `<p>Lowest fixed bridge: ${st.low ? `<b>${st.low.m} m</b> ${esc(st.low.name)}${show(st.low)}` : 'none known'}</p>` +
        `<p>Narrowest: ${st.narrow ? `<b>${st.narrow.m} m</b> ${esc(st.narrow.name)}${show(st.narrow)}` : 'unknown'}` +
        `</p><p>Shallowest: ${st.shallow ? `<b>${st.shallow.m} m</b> ${esc(st.shallow.name)}${show(st.shallow)}` : 'unknown'}` +
        `${st.shallow && st.depthKnown < 0.995 ? ` (depth known for ${Math.max(1, Math.floor(st.depthKnown * 100))} % of the way)` : ''}</p>` +
        (st.locks && st.locks.length ? `<p>${st.locks.length} lock${st.locks.length === 1 ? '' : 's'}: ` + st.locks.map((i) => {
            const l = waterNet.locks[i], vhf = l.info && l.info.vhf.length ? ` (VHF ${l.info.vhf.join(', ')})` : '';
            return `${esc(l.name || 'lock')}${esc(vhf)}${show(l)}`;
        }).join(' \u00B7 ') + '</p>' : '') + '</div>';
}

/* drag a pin by its number to another place in the list */
let drag = null;
function pinDown(e) {
    const h = e.target.closest('#pinlist .pin b');
    if (!h) return;
    const row = h.closest('.pin');
    e.preventDefault();
    h.setPointerCapture(e.pointerId);
    drag = { row, id: row.dataset.id, y0: e.clientY, from: pins.findIndex((p) => String(idOf(p)) === row.dataset.id) };
    row.classList.add('dragging');
}
function pinMove(e) {
    if (!drag) return;
    const dy = e.clientY - drag.y0;
    drag.row.style.transform = `translateY(${dy}px)`;
    /* the others make room as it passes them */
    const rows = Array.from(document.querySelectorAll('#pinlist .pin')).filter((r) => r !== drag.row);
    const mid = drag.row.getBoundingClientRect().top + drag.row.offsetHeight / 2;
    const h = drag.row.offsetHeight;
    rows.forEach((r, k) => {
        const idx = k >= drag.from ? k + 1 : k;                   /* its index among all rows */
        const rm = r.getBoundingClientRect().top - (parseFloat(r.dataset.shift) || 0) + r.offsetHeight / 2;
        let shift = 0;
        if (idx > drag.from && mid > rm) shift = -h;
        if (idx < drag.from && mid < rm) shift = h;
        r.dataset.shift = shift;
        r.style.transition = 'transform .15s ease';
        r.style.transform = shift ? `translateY(${shift}px)` : '';
    });
}
function pinUp() {
    if (!drag) return;
    const rows = Array.from(document.querySelectorAll('#pinlist .pin')).filter((r) => r !== drag.row);
    const mid = drag.row.getBoundingClientRect().top + drag.row.offsetHeight / 2;
    let to = 0;
    for (const r of rows) {
        const rm = r.getBoundingClientRect().top - (parseFloat(r.dataset.shift) || 0) + r.offsetHeight / 2;
        if (mid > rm) to++;
    }
    const from = drag.from;
    drag.row.classList.remove('dragging');
    drag = null;
    for (const r of document.querySelectorAll('#pinlist .pin')) { r.style.transition = ''; r.style.transform = ''; delete r.dataset.shift; }
    if (from < 0 || to === from) { renderPlanner(); return; }
    const [p] = pins.splice(from, 1);
    pins.splice(to, 0, p);
    renderPlanner();
    drawPlan();
    computePlan();
}

function plannerClick(e) {
    const b = e.target.closest('button[data-pin]');
    if (!b) return;
    const i = +b.dataset.i;
    switch (b.dataset.pin) {
    case 'up': [pins[i - 1], pins[i]] = [pins[i], pins[i - 1]]; computePlan(); break;
    case 'down': [pins[i + 1], pins[i]] = [pins[i], pins[i + 1]]; computePlan(); break;
    case 'rm': pins.splice(i, 1); computePlan(); break;
    case 'show': { const x = chosen() && chosen().issues[i]; if (x) BoatMap.showSpot(x.point[0], x.point[1]); break; }
    case 'spot': BoatMap.showSpot(+b.dataset.lon, +b.dataset.lat); break;
    case 'pick': if (routes[i]) { routeSel = i; renderPlanner(); drawPlan(); } break;
    case 'clear': pins = []; routes = []; routeSel = 0; planErr = ''; drawPlan(); renderPlanner(); break;
    case 'close': planner = false; drawPlan(); renderPlanner(); renderNav(); break;
    case 'start': startNav(); break;
    }
}

function startNav() {
    const c = chosen();
    if (!c) return;
    /* a new route after leaving it avoids the problems too when the chosen one did */
    nav = { route: c.route, pinsLeft: pins.slice(), offSince: 0, safe: c.kind === 'fits' || !c.issues.length };
    planner = false;
    renderPlanner();
    drawPlan();
    renderNav();
    BoatMap.follow();
    renderMapBtn();
    gpsStart();                                         /* also with the battery saver on */
}

function stopNav() {
    nav = null;
    if (cfg.saver) gpsStop();
    if (courseUp) { courseUp = false; applyMapPrefs(); }
    drawPlan();
    renderNav();
    renderMapBtn();
}

/* the map's orientation: north up, except while navigating when chosen with the button:
 * not following the boat: "Centre"; following: north up <-> course up (navigating only) */
let courseUp = false, mapFollowing = true;
function renderMapBtn() {
    const b = $('#map-follow');
    const t = !mapFollowing ? '◎ Centre' : nav ? (courseUp ? '⬆ Course up' : 'N North up') : '';
    b.hidden = !t;
    if (b.textContent !== t) b.textContent = t;
    b.classList.toggle('on', mapFollowing && courseUp);
    requestAnimationFrame(mapHoles);
}
function mapBtnClick() {
    if (!mapFollowing) BoatMap.follow();
    else if (nav) { courseUp = !courseUp; applyMapPrefs(); }
    renderMapBtn();
}

async function reroute(here) {
    const net = await loadWaterNet().catch(() => null);
    if (!net || !nav) return;
    const opts = nav.safe && hasDims() ? { blocked: net.blockerFor(boatDims()) } : {};
    const r = net.routeVia([here, ...nav.pinsLeft], opts);
    if (r && !r.failedLeg) { nav.route = r; drawPlan(); toast('New route from here'); }
}

/* about once a second on the map screen (and in the background while navigating) */
function navTick() {
    noteSpeed();
    if (!nav) return;
    const here = gpsHere();
    if (here) {
        while (nav.pinsLeft.length && geoMeters(here, nav.pinsLeft[0]) < PIN_REACHED_M) {
            nav.pinsLeft.shift();
            drawPlan();
            if (!nav.pinsLeft.length) { toast('Arrived'); stopNav(); return; }
            toast('Pin reached');
        }
        const a = WaterNet.along(nav.route, here);
        if (a.off > OFF_ROUTE_M && navCfg().reroute) {
            if (!nav.offSince) nav.offSince = Date.now();
            else if (Date.now() - nav.offSince > OFF_ROUTE_S * 1000) { nav.offSince = 0; reroute(here); }
        } else nav.offSince = 0;
    }
    renderNav();
}

function renderNav() {
    const p = $('#route-panel');
    if (!nav) { p.hidden = true; requestAnimationFrame(mapHoles); return; }
    p.hidden = false;
    const here = gpsHere();
    const left = here ? WaterNet.along(nav.route, here).left : nav.route.meters;
    const next = nav.pinsLeft[0], total = nav.pinsLeft.length;
    const t = `<b>${fmtKm(left)}</b> \u00B7 <b>${routeTime(left)}</b> \u00B7 arrival ${clock(left / routeMps() * 1000)}` +
        `<div class="via">${total > 1 && next ? `next pin 1 of ${total}${here ? ', ' + fmtKm(geoMeters(here, next)) + ' straight' : ''} \u00B7 ` : ''}` +
        `${speedText()}${nav.route.names.length ? ' \u00B7 via ' + nav.route.names.slice(0, 4).map(esc).join(' › ') : ''}</div>`;
    if ($('#route-text').innerHTML !== t) { $('#route-text').innerHTML = t; requestAnimationFrame(mapHoles); }
}
