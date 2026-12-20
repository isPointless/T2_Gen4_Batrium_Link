/* app/effview.js -- the efficiency details.
 * Part of the display's app.js: tools/build_web.py joins web/app/*.js in the order of
 * its APP_PARTS into one script (one scope).
 *
 * The list on the right chooses what the two graphs show:
 *  - "Recent" (the last EFF_RECENT_H hours under way; usual() in values.js): energy by speed as the boat
 *    does lately, and below it every trip over time as its energy against recent (100 %: the
 *    same; higher: more energy for its speeds; growth on the hull, ...);
 *  - a trip: energy by speed on that trip (bars; a grey bar where it has none: recent; a
 *    line on each bar: recent now), and below it the trip over time: speed, power or
 *    energy per distance (the buttons), zoomed with + / - or two fingers, moved by dragging.
 * One y axis per graph. A tap shows the values there under the graph. */

let effTiles = null, effMode = 'whkm', effMetric = 'spd', effSel = null, effKey = '', effKeys = {};
let effTap = { spd: null, time: null }, effZoom = null, effGeom = null, effCur = null;

const EFF_TILES = [['now', 'Now', 'E'], ['avg', 'Recent (last 10 h)', 'E'], ['ratio', 'Energy vs recent (10 min)', '%'], ['km', 'Logged', 'D']];
const KMH = () => (cfg.spd === 'kn' ? 1 / 1.852 : 1);             /* km/h -> the speed unit */
const PER_D = () => (cfg.spd === 'kn' ? 1.852 : 1);               /* Wh/km -> Wh per distance unit */
const pwrOut = (w) => (cfg.pwr === 'kW' ? w / 1000 : w);
const fix = (v) => (Math.abs(v) < 10 ? v.toFixed(1) : v.toFixed(0));
const fmtDurS = (s) => { const m = Math.round(s / 60); return m < 60 ? `${m} min` : `${Math.floor(m / 60)}:${String(m % 60).padStart(2, '0')} h`; };
const hhmmT = (t) => { const d = new Date(t); return `${String(d.getHours()).padStart(2, '0')}:${String(d.getMinutes()).padStart(2, '0')}`; };
const dayT = (t) => new Date(t).toLocaleDateString('en-GB', { weekday: 'short', day: 'numeric', month: 'short' });
const dateT = (t) => new Date(t).toLocaleDateString('en-GB', { day: 'numeric', month: 'short' });
const pctT = (r) => (r === null ? '--' : `${Math.round(r * 100)} %`);
const num = (v) => (Math.abs(v) >= 100 || Number.isInteger(v) ? v.toFixed(0) : v.toFixed(1));

/* round axis ends around lo..hi, about n lines */
function niceAxis(lo, hi, n = 4) {
    if (!(hi > lo)) hi = lo + 1;
    const raw = (hi - lo) / n, mag = Math.pow(10, Math.floor(Math.log10(raw)));
    const step = [1, 2, 2.5, 5, 10].map((m) => m * mag).find((s) => s >= raw);
    return { lo: Math.floor(lo / step) * step, hi: Math.ceil(hi / step) * step, step };
}
/* a bar with rounded top corners (4 px), standing on the baseline */
function barPath(x, y, w, base) {
    const r = Math.min(4, w / 2, (base - y) / 2);
    if (base - y < 1) return '';
    return `M${x},${base}V${y + r}Q${x},${y} ${x + r},${y}H${x + w - r}Q${x + w},${y} ${x + w},${y + r}V${base}Z`;
}

/* ---------------------------------------------------------------- the screen */

function buildEff() {
    effTiles = makeTiles($('#tiles-eff'), EFF_TILES);
    for (const b of $$('#eff-mode button')) b.onclick = () => { effMode = b.dataset.m; effTap.spd = null; effKey = ''; renderEff(); };
    for (const b of $$('#eff-metric button')) b.onclick = () => { effMetric = b.dataset.m; effTap.time = null; effKey = ''; renderEff(); };
    $('#eff-zin').onclick = () => zoomBy(0.5);
    $('#eff-zout').onclick = () => zoomBy(2);
    $('#eff-zfull').onclick = () => { effZoom = null; effTap.time = null; redrawTime(); };
    $('#eff-spd').onclick = (e) => { effTap.spd = e.clientX - $('#eff-spd').getBoundingClientRect().left; effKey = ''; renderEff(); };
    $('#eff-trips').onclick = (e) => {
        const b = e.target.closest('button[data-i]');
        if (!b) return;
        effSel = b.dataset.i === 'u' ? 'u' : +b.dataset.i;
        effTap = { spd: null, time: null }; effZoom = null; effKey = ''; renderEff();
    };
    timeGestures($('#eff-time'));
    $('#eff-export').onclick = effExport;
    $('#eff-import').onclick = effImport;
}

/* ---- the logs to / from a file (values.js: effExportText, effImportText). App: Android's own
 * file screen (Device.saveFile / openFile, answered by App.fileSaved / fileOpened); website:
 * a download and the browser's file choice */
function effExport() {
    const name = `gen4-efficiency-${(cfg.boatName || 'boat').replace(/[^\w-]+/g, '_')}-${new Date().toISOString().slice(0, 10)}.json`;
    const text = effExportText();
    if (window.Device && Device.saveFile) { Device.saveFile(name, text); return; }
    const a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([text], { type: 'application/json' }));
    a.download = name;
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 10000);
    toast('Log saved as ' + name);
}
function effImport() {
    if (window.Device && Device.openFile) { Device.openFile(); return; }
    const i = document.createElement('input');
    i.type = 'file';
    i.accept = '.json,application/json';
    i.onchange = () => { const f = i.files && i.files[0]; if (f) f.text().then(effImported); };
    i.click();
}
function effImported(text) {
    const r = effImportText(text);
    ask(r.ok ? 'Log imported' : 'Not imported', r.text, { no: false });
    effKey = '';
    render();
}
function effFileDone(ok, msg) {
    if (ok) toast('Log saved' + (msg ? ': ' + msg : ''));
    else if (msg === 'kiosk') ask('Kiosk mode', 'Android\u2019s file screen can\u2019t open while the tablet is locked to this app. ' +
        'Switch kiosk mode off (Settings \u2192 Updates & kiosk), export or import, and switch it on again.', { no: false });
    else if (msg !== 'cancelled') toast('Not done: ' + msg);
}

/* what is chosen: 'u' (recent), -1 (the trip on) or a trip's index. At first: the trip on once
 * it has some minutes, else the last trip, else recent */
function effChosen() {
    if (effSel === -1 && !trip) effSel = null;
    if (typeof effSel === 'number' && effSel >= trips.length) effSel = null;
    if (effSel !== null) return effSel;
    return trip && trip.mov >= TRIP_MIN_S ? -1 : trips.length ? 0 : 'u';
}

function renderEff() {
    if (!effTiles) buildEff();
    const pd = PER_D(), u = usual(), g = gpsSpeed();
    setB(effTiles.now, effLive() ? (eff.whkm * pd).toFixed(0) : '--', effLive());
    setB(effTiles.avg, u.avg ? (u.avg * pd).toFixed(0) : '--', !!u.avg);
    const r = effRatioNow();
    setB(effTiles.ratio, r !== null ? (r * 100).toFixed(0) : '--', r !== null);
    const km = Object.values(eff.bins).reduce((s, x) => s + x.m / 1000, 0);
    setB(effTiles.km, km ? (km / pd).toFixed(km / pd < 10 ? 1 : 0) : '--', km > 0);
    for (const b of $$('#eff-mode button')) b.classList.toggle('on', b.dataset.m === effMode);
    for (const b of $$('#eff-metric button')) b.classList.toggle('on', b.dataset.m === effMetric);

    /* each part redrawn only when what it shows changed (effKey = '': all of them): the list
     * and the graphs with a new point (every 15 s while moving) or another choice; the bars
     * also for the boat's speed (the "now" line) */
    const sel = effChosen();
    const sv = $('#eff-spd'), tv = $('#eff-time');
    const t = sel === 'u' ? null : sel === -1 ? trip : trips[sel];
    const live = sel === -1 || sel === 'u';             /* shows the trip on (it grows) */
    const base = [sel, trips.length, u.key, cfg.spd, cfg.pwr, live ? tripsRev : 0].join();
    const keys = {
        list: [base, tripsRev].join(),
        spd: [base, sv.clientWidth, sv.clientHeight, effMode, live && eff.moving && g && g.fresh ? Math.round(g.mps * 10) : -1].join(),
        time: [base, tv.clientWidth, tv.clientHeight, effMetric].join(),
    };
    if (!effKey) effKeys = {};
    effKey = 'drawn';
    effCur = { sel, t };
    if (keys.list !== effKeys.list) drawTrips(sel);
    if (keys.spd !== effKeys.spd) drawSpeedChart(sv, t, sel);
    if (keys.time !== effKeys.time) redrawTime();
    effKeys = keys;
}

/* ---------------------------------------------------------------- energy by speed */

function drawSpeedChart(svg, t, sel) {
    const W = svg.clientWidth, H = svg.clientHeight, note = $('#eff-spd-note'), u = usual().bands;
    $('#eff-spd-title').textContent = t ? `ENERGY BY SPEED · TRIP ${dayT(t.t0).toUpperCase()}, ${hhmmT(t.t0)}`
        : 'ENERGY BY SPEED · RECENT';
    $('#eff-legend').hidden = !t;
    /* bars: the trip's bands (blue) and, where it has none, recent (grey); or recent */
    const tb = t ? tripBands(t) : {};
    const bars = [];
    for (const k of new Set([...Object.keys(tb), ...Object.keys(u)])) {
        const x = tb[k] && tb[k].m >= 100 ? { ...bandFig(k, tb[k]), kind: 'trip' } : u[k] ? { ...u[k], kind: t ? 'usual' : 'main' } : null;
        if (x) bars.push(x);
    }
    bars.sort((a, b) => a.b - b.b);
    if (!bars.length || W < 50 || H < 50) {
        svg.innerHTML = '';
        note.textContent = 'Fills in while the boat moves (it needs a GPS fix and the battery’s or the thrusters’ power).';
        return;
    }
    const pd = PER_D(), kmh = KMH();
    const val = (x) => (effMode === 'whkm' ? x.whkm * pd : pwrOut(x.w));
    const yTitle = effMode === 'whkm' ? `Energy per distance (${unitText('E')})` : `Mean power (${unitText('P')})`;
    const b0 = bars[0].b, b1 = bars[bars.length - 1].b, n = b1 - b0 + 1;
    const L = 48, R = 10, T = 20, B = 34, pw = W - L - R, ph = H - T - B, slot = pw / n;
    const marks = t ? bars.filter((x) => x.kind === 'trip' && u[x.b]).map((x) => val(u[x.b])) : [];
    const ax = niceAxis(0, Math.max(...bars.map(val), ...marks), ph < 110 ? 2 : ph < 180 ? 3 : 4);   /* lines that fit */
    const y = (v) => T + ph - v / ax.hi * ph;
    let s = `<text class="ax ttl" x="4" y="12">${esc(yTitle)}</text>`;
    for (let v = 0; v <= ax.hi + ax.step / 2; v += ax.step)
        s += `<line class="grid" x1="${L}" x2="${W - R}" y1="${y(v)}" y2="${y(v)}"/><text class="ax" x="${L - 6}" y="${y(v) + 4}" text-anchor="end">${num(v)}</text>`;
    /* x: the speeds at the band edges (labels that fit) */
    const every = Math.max(1, Math.ceil(30 / slot));
    for (let i = 0; i <= n; i++) {
        if ((b0 + i) % every) continue;
        s += `<text class="ax" x="${L + i * slot}" y="${T + ph + 16}" text-anchor="middle">${fix((b0 + i) * EFF_BAND_KMH * kmh)}</text>`;
    }
    s += `<text class="ax ttl" x="${L + pw / 2}" y="${H - 3}" text-anchor="middle">Speed (${esc(unitText('S'))})</text>`;
    let tapped = null;
    if (effTap.spd !== null) tapped = bars.find((x) => x.b === b0 + Math.floor((effTap.spd - L) / slot)) || null;
    const gap = Math.max(2, slot * 0.18);
    for (const x of bars) {
        const bx = L + (x.b - b0) * slot + gap / 2, bw = slot - gap;
        const few = x.kind === 'trip' ? x.km < 0.5 : x.km * 1000 < EFF_BAND_OK_M;
        const cls = 'bar' + (x.kind === 'usual' ? ' usual' : '') + (few ? ' few' : '') + (tapped === x ? ' sel' : '');
        s += `<path class="${cls}" d="${barPath(bx, y(val(x)), bw, T + ph)}"/>`;
        if (x.kind === 'trip' && u[x.b]) {                /* recent now, on the trip's bar */
            const yy = y(val(u[x.b]));
            s += `<line class="mark" x1="${bx - 2}" x2="${bx + bw + 2}" y1="${yy}" y2="${yy}"/>`;
        }
    }
    s += `<line class="base" x1="${L}" x2="${W - R}" y1="${T + ph}" y2="${T + ph}"/>`;
    const g = gpsSpeed();
    if ((sel === -1 || sel === 'u') && eff.moving && g && g.fresh) {   /* now: the boat's speed */
        const xx = L + (g.mps * 3.6 / EFF_BAND_KMH - b0) * slot;
        if (xx >= L && xx <= W - R) s += `<line class="cur" x1="${xx}" x2="${xx}" y1="${T}" y2="${T + ph}"/><text class="ax now" x="${xx + 4}" y="${T + 10}">now</text>`;
    }
    svg.innerHTML = s;
    if (tapped) {
        const span = `${fix(tapped.b * EFF_BAND_KMH * kmh)}–${fix((tapped.b + 1) * EFF_BAND_KMH * kmh)} ${unitText('S')}`;
        const what = tapped.kind === 'trip' ? 'this trip' : 'recent';
        let txt = `${span}, ${what}: ${(tapped.whkm * pd).toFixed(0)} ${unitText('E')}, ${fmtP(tapped.w)} ${unitText('P')} on average` +
            (tapped.est ? ' (estimated)' : '') + (tapped.src === 'older' ? ` (last ${EFF_OLDER_H} h)` : tapped.src === 'all' ? ' (all logged)' : '') + `, ${(tapped.km / pd).toFixed(1)} ${unitText('D')}`;
        if (tapped.kind === 'trip' && u[tapped.b]) txt += ` · recent now ${(u[tapped.b].whkm * pd).toFixed(0)} ${unitText('E')} (${Math.round(tapped.whkm / u[tapped.b].whkm * 100)} %)`;
        note.textContent = txt;
    } else note.textContent = t ? 'Tap a bar for its figures. Grey bars: recent, at speeds this trip didn\u2019t do.'
        : `The last ${EFF_RECENT_H} hours under way (a speed with too little: ${EFF_OLDER_H} hours); faint: less than ${(1 / pd).toFixed(1)} ${unitText('D')} at that speed. Tap a bar for its figures.`;
}

/* ---------------------------------------------------------------- the list */

/* the share of a trip's distance at steady speed (the rest: speeding up, slowing down) */
function steadyShare(t) {
    let st = 0, all = 0;
    t.pts.forEach((p, i) => { const m = p[1] * ptDur(p); all += m; if (isSteady(p, t.pts[i - 1])) st += m; });
    return all > 0 ? Math.round(st / all * 100) : 0;
}

function drawTrips(sel) {
    const pd = PER_D(), u = usual();
    const row = (t, i, on) => {
        const head = `<button data-i="${i}" class="${i === sel ? 'on' : ''}"><span>${esc(dayT(t.t0))}, ${hhmmT(t.t0)}${on ? ' <em>now</em>' : ''}</span>`;
        if (t.mov < 60) return head + '<small>just started</small></button>';
        const avgKmh = t.mov > 0 ? t.m / t.mov * 3.6 : 0, whkm = t.m > 0 ? t.wh / t.m * 1000 : 0, r = tripVsUsual(t);
        return head + `<small>${fmtDurS(t.mov)} · ${(t.m / 1000 / pd).toFixed(1)} ${unitText('D')} · ${(avgKmh * KMH()).toFixed(1)} ${unitText('S')}</small>` +
            `<small>${(whkm * pd).toFixed(0)} ${unitText('E')} · <b class="${r === null ? '' : r > 1.1 ? 'hi' : r < 0.9 ? 'lo' : ''}">${pctT(r)}</b> vs recent</small>` +
            (i === sel && t.rAt !== undefined ? `<small>at the time: <b>${pctT(t.rAt)}</b> vs recent then</small>` : '') +
            (i === sel && t.pts ? `<small>steady: ${steadyShare(t)} % of the way</small>` : '') + '</button>';
    };
    let html = `<button data-i="u" class="${sel === 'u' ? 'on' : ''}"><span>Recent</span>` +
        `<small>${u.fromTrips ? `the last ${fmtDurS(u.s)} under way` : 'all logged (no trips yet)'} · ${u.avg ? (u.avg * pd).toFixed(0) + ' ' + unitText('E') : '--'}</small></button>`;
    if (trip) html += row(trip, -1, true);
    trips.forEach((t, i) => { html += row(t, i, false); });
    if (!trip && !trips.length) html += `<div class="none">No trips yet. A trip is kept from ${(TRIP_MIN_M / 1000 / pd).toFixed(1)} ${unitText('D')} and ` +
        `${TRIP_MIN_S / 60} minutes of moving; it ends after ${TRIP_GAP_S / 60} minutes stopped.</div>`;
    $('#eff-trips').innerHTML = html;
}

/* ---------------------------------------------------------------- over time */

const METRIC = {
    spd: { title: () => `Speed (${unitText('S')})`, v: (p) => p[1] * 3.6 * KMH() },
    pwr: { title: () => `Power (${unitText('P')})`, v: (p) => pwrOut(p[2]) },
    whkm: { title: () => `Energy per distance (${unitText('E')})`, v: (p) => (p[1] > EFF_GO ? p[2] / (p[1] * 3.6) * PER_D() : null), clip: true },
};

/* the series shown: a trip's points (x: s since its start) or the trips' energy against recent
 * (x: their start, ms) */
function timeSeries() {
    const c = effCur || {};
    if (c.sel === 'u') {
        const all = (trip && trip.mov >= TRIP_MIN_S ? [trip] : []).concat(trips);
        const pts = all.map((t) => ({ x: t.t0, y: tripVsUsual(t), t })).filter((p) => p.y !== null).map((p) => ({ ...p, y: p.y * 100 })).reverse();
        return { trend: true, pts, title: 'TRIPS OVER TIME · ENERGY VS RECENT', yTitle: 'Energy vs recent (%)' };
    }
    const t = c.t;
    if (!t) return { pts: [], title: 'TRIP' };
    if (!t.pts) return { pts: [], old: true, title: `TRIP ${dayT(t.t0).toUpperCase()}, ${hhmmT(t.t0)}` };
    const m = METRIC[effMetric];
    const pts = t.pts.map((p, i) => ({ x: p[0], y: m.v(p), d: ptDur(p), p, st: isSteady(p, t.pts[i - 1]) })).filter((p) => p.y !== null && Number.isFinite(p.y));
    return { trend: false, t, pts, clip: m.clip, title: c.sel === -1 ? 'THIS TRIP' : `TRIP ${dayT(t.t0).toUpperCase()}, ${hhmmT(t.t0)}`, yTitle: m.title() };
}

function redrawTime() {
    const svg = $('#eff-time'), note = $('#eff-time-note'), S = timeSeries();
    $('#eff-time-title').textContent = S.title;
    $('#eff-metric').hidden = !!S.trend;
    $('#eff-zoom').hidden = S.pts.length < 2;
    const W = svg.clientWidth, H = svg.clientHeight;
    if (S.pts.length < 2 || W < 50 || H < 50) {
        svg.innerHTML = ''; effGeom = null;
        note.textContent = S.old ? `Of trips older than the last ${TRIP_FULL}, only the figures per speed are kept (the bars above), not the graph over time.`
            : S.trend ? 'Each trip as a dot, once there are trips with enough speeds known.'
            : (effCur && effCur.t) ? 'A point every 15 s of moving: the graph shows from the second.'
            : trips.length ? 'Choose a trip in the list.' : 'A trip shows here once one is logged.';
        return;
    }
    let full = [S.pts[0].x, S.pts[S.pts.length - 1].x];
    if (S.trend) { const pad = Math.max(86400000, (full[1] - full[0]) * 0.04); full = [full[0] - pad, full[1] + pad]; }   /* whole dots at the ends */
    const minSpan = S.trend ? 86400000 : 60;
    let [a, b] = effZoom || full;
    if (b - a < minSpan) { const c = (a + b) / 2; a = c - minSpan / 2; b = c + minSpan / 2; }
    const L = 48, R = 10, T = 20, B = 34, pw = W - L - R, ph = H - T - B;
    effGeom = { L, pw, a, b, full, minSpan };
    const xOf = (v) => L + (v - a) / (b - a) * pw;
    const vis = S.pts.filter((p) => p.x >= a && p.x <= b);
    const ys = vis.map((p) => p.y).sort((p, q) => p - q);
    const nl = ph < 110 ? 2 : ph < 180 ? 3 : 4;
    const ax = S.trend ? niceAxis(Math.min(90, ...ys), Math.max(110, ...ys), nl)
        : niceAxis(0, ((S.clip ? ys[Math.floor(ys.length * 0.95)] : ys[ys.length - 1]) || 1) * 1.05, nl);
    const yOf = (v) => T + ph - (Math.min(Math.max(v, ax.lo), ax.hi) - ax.lo) / (ax.hi - ax.lo) * ph;
    let s = `<defs><clipPath id="eff-clip"><rect x="${L}" y="0" width="${pw}" height="${H}"/></clipPath></defs>`;
    s += `<text class="ax ttl" x="4" y="12">${esc(S.yTitle)}</text>`;
    for (let v = ax.lo; v <= ax.hi + ax.step / 2; v += ax.step)
        s += `<line class="grid" x1="${L}" x2="${W - R}" y1="${yOf(v)}" y2="${yOf(v)}"/><text class="ax" x="${L - 6}" y="${yOf(v) + 4}" text-anchor="end">${num(v)}</text>`;
    s += `<line class="base" x1="${L}" x2="${W - R}" y1="${T + ph}" y2="${T + ph}"/>`;
    /* x: clock times (a trip) or dates (the trend), at round steps */
    if (S.trend) {
        const DAY = 86400000, step = [1, 2, 7, 14, 30, 61, 122].map((d) => d * DAY).find((st) => (b - a) / st <= Math.max(2, pw / 90)) || 183 * DAY;
        const d0 = new Date(a); d0.setHours(0, 0, 0, 0);
        for (let v = d0.getTime(); v <= b; v += step) if (v >= a) s += `<text class="ax" x="${xOf(v)}" y="${T + ph + 16}" text-anchor="middle">${dateT(v)}</text>`;
        s += `<text class="ax ttl" x="${L + pw / 2}" y="${H - 3}" text-anchor="middle">Date of the trip</text>`;
        s += `<line class="ref" x1="${L}" x2="${W - R}" y1="${yOf(100)}" y2="${yOf(100)}"/>`;
        s += '<g clip-path="url(#eff-clip)">' + vis.map((p) => `<circle class="pt" cx="${xOf(p.x)}" cy="${yOf(p.y)}" r="6"/>`).join('') + '</g>';
    } else {
        const t0 = S.t.t0, step = [1, 2, 5, 10, 15, 30, 60, 120, 240].map((m) => m * 60).find((st) => (b - a) / st <= Math.max(2, pw / 90)) || 480 * 60;
        const first = Math.ceil((t0 / 1000 + a) / step) * step - t0 / 1000;
        for (let v = first; v <= b; v += step) s += `<text class="ax" x="${xOf(v)}" y="${T + ph + 16}" text-anchor="middle">${hhmmT(t0 + v * 1000)}</text>`;
        s += `<text class="ax ttl" x="${L + pw / 2}" y="${H - 3}" text-anchor="middle">Time</text>`;
        /* broken where points are missing (stopped, no fix or power); grey where not steady
         * (speeding up, slowing down: not in the figures per speed) */
        let d = '', dg = '', prev = null;
        for (const p of S.pts) {
            const xy = xOf(p.x).toFixed(1) + ',' + yOf(p.y).toFixed(1), joined = prev && p.x - prev.x <= Math.max(TRIP_PT_S, p.d) * 3;
            const pxy = prev ? xOf(prev.x).toFixed(1) + ',' + yOf(prev.y).toFixed(1) : '';
            if (joined && p.st && prev.st) d += 'M' + pxy + 'L' + xy;
            else if (joined) dg += 'M' + pxy + 'L' + xy;
            prev = p;
        }
        s += `<path class="ln grey" clip-path="url(#eff-clip)" d="${dg}"/><path class="ln" clip-path="url(#eff-clip)" d="${d}"/>`;
    }
    /* tapped: the nearest point and its values */
    let txt = S.trend ? 'Each trip against the other recent hours (100 %): higher, it used more energy for its speeds. Tap a dot.'
        : 'Grey: speeding up / slowing down (not counted per speed). Tap for values; zoom: + / \u2212 or two fingers.';
    if (effTap.time !== null && vis.length) {
        const xv = a + (effTap.time - L) / pw * (b - a);
        const p = vis.reduce((m, q) => (Math.abs(q.x - xv) < Math.abs(m.x - xv) ? q : m));
        const xx = xOf(p.x), yy = yOf(p.y);
        s += `<line class="xh" x1="${xx}" x2="${xx}" y1="${T}" y2="${T + ph}"/><circle class="dot" cx="${xx}" cy="${yy}" r="6"/>`;
        if (S.trend) {
            const t = p.t, whkm = t.m > 0 ? t.wh / t.m * 1000 : 0;
            txt = `${dayT(t.t0)}, ${hhmmT(t.t0)}: ${Math.round(p.y)} % vs recent` +
                (t.rAt !== undefined ? ` (at the time ${Math.round(t.rAt * 100)} %)` : '') + ` · ${(whkm * PER_D()).toFixed(0)} ${unitText('E')} · ` +
                `${(t.m / t.mov * 3.6 * KMH()).toFixed(1)} ${unitText('S')} · ${(t.m / 1000 / PER_D()).toFixed(1)} ${unitText('D')}`;
        } else {
            const q = p.p, e = METRIC.whkm.v(q);
            txt = `${hhmmT(S.t.t0 + q[0] * 1000)}: ${(q[1] * 3.6 * KMH()).toFixed(1)} ${unitText('S')} · ${fmtP(q[2])} ${unitText('P')}` +
                (e !== null ? ` · ${e.toFixed(0)} ${unitText('E')}` : '') + ` (mean of ${Math.round(ptDur(q))} s` +
                (p.st ? ', steady)' : ', not steady)');
        }
    }
    svg.innerHTML = s;
    note.textContent = txt;
    $('#eff-zfull').disabled = !effZoom;
}

/* zoom: a window inside the data, at least minSpan */
function setZoom(a, b) {
    const g = effGeom;
    if (!g) return;
    const fullSpan = g.full[1] - g.full[0], span = Math.max(g.minSpan, b - a);
    if (span >= fullSpan) { effZoom = null; redrawTime(); return; }
    a = Math.max(g.full[0], Math.min(a, g.full[1] - span));
    effZoom = [a, a + span];
    redrawTime();
}
function zoomBy(f) {
    const g = effGeom;
    if (!g) return;
    const c = (g.a + g.b) / 2, half = (g.b - g.a) * f / 2;
    setZoom(c - half, c + half);
}
/* one finger: drag moves (a short touch without moving: a tap); two: pinch zooms */
function timeGestures(svg) {
    const ptrs = new Map();
    let start = null;
    const relX = (e) => e.clientX - svg.getBoundingClientRect().left;
    const snap = () => ({ pts: new Map([...ptrs].map(([k, v]) => [k, v])), a: effGeom ? effGeom.a : null, b: effGeom ? effGeom.b : null, t: Date.now(), moved: false });
    svg.addEventListener('pointerdown', (e) => {
        try { svg.setPointerCapture(e.pointerId); } catch (x) { /* not a live pointer */ }
        ptrs.set(e.pointerId, relX(e));
        start = snap();
    });
    svg.addEventListener('pointermove', (e) => {
        if (!ptrs.has(e.pointerId) || !start || !effGeom || start.a === null) return;
        ptrs.set(e.pointerId, relX(e));
        const g = effGeom, k = [...ptrs.keys()];
        if (k.length === 1) {
            if (!start.pts.has(k[0])) return;
            const dx = ptrs.get(k[0]) - start.pts.get(k[0]);
            if (Math.abs(dx) < 8 && !start.moved) return;
            start.moved = true;
            const shift = -dx / g.pw * (start.b - start.a);
            if (effZoom) setZoom(start.a + shift, start.b + shift);
        } else if (start.pts.has(k[0]) && start.pts.has(k[1])) {
            start.moved = true;
            const p0 = start.pts.get(k[0]), p1 = start.pts.get(k[1]);
            const d0 = Math.abs(p0 - p1), d1 = Math.abs(ptrs.get(k[0]) - ptrs.get(k[1]));
            if (d0 < 20 || d1 < 20) return;
            const mid = (p0 + p1) / 2, f = (mid - g.L) / g.pw;
            const at = start.a + f * (start.b - start.a), span = (start.b - start.a) * d0 / d1;
            setZoom(at - f * span, at - f * span + span);
        }
    });
    const end = (e) => {
        if (!ptrs.has(e.pointerId)) return;
        const x = ptrs.get(e.pointerId);
        ptrs.delete(e.pointerId);
        if (start && !start.moved && ptrs.size === 0 && Date.now() - start.t < 600) { effTap.time = x; redrawTime(); }
        start = ptrs.size ? snap() : null;
    };
    svg.addEventListener('pointerup', end);
    svg.addEventListener('pointercancel', end);
}
