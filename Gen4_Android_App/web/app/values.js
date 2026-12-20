/* app/values.js -- formatting values for the screens, efficiency.
 * Part of the display's app.js: tools/build_web.py joins web/app/*.js in the order of
 * its APP_PARTS into one script (one scope). */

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
/* The battery's figures: live while the T2 link hears the Batrium (it reports it present for
 * 3 s after a message); after that the last live ones in grey, for BAT_GRACE_MS (a connection
 * hiccup); then '--', except the charge: its last known value, grey. */
const BAT_GRACE_MS = 30000;
let lastSoc = null, batLast = null, batLastT = 0;
function batSnap() {
    const b = linkState === 'up' && link && link.bms;
    if (b && b.present && bmsState() !== 'off') { batLast = b; batLastT = Date.now(); return { b, live: true }; }
    return { b: batLast && Date.now() - batLastT < BAT_GRACE_MS ? batLast : null, live: false };
}
function batValue(k) {
    if (k === 'sog') { const r = gpsSpeed(); return { text: r ? r.v.toFixed(1) : '--', fresh: !!(r && r.fresh) }; }
    const s = batSnap(), b = s.b, fresh = s.live;
    const has = (bit) => b && (b.have & bit), has2 = (bit) => b && (b.have2 & bit);
    const T = (ok, f) => ({ text: ok ? f() : '--', fresh });
    switch (k) {
    case 'soc':
        if (fresh && has(0x20)) lastSoc = b.soc;
        return { text: lastSoc === null ? '--' : lastSoc.toFixed(0), fresh: !!(fresh && has(0x20)) };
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
    case 'to98': case 'at98': case 'full': return chgEst(k);
    case 'v12': return { text: vicOn(b) && Number.isFinite(b.vicV) ? b.vicV.toFixed(2) : '--', fresh: vicOn(b) };
    case 'a12': return { text: vicOn(b) && Number.isFinite(b.vicA) ? b.vicA.toFixed(1) : '--', fresh: vicOn(b) };
    case 's12': return { text: vicOn(b) ? (VIC_STATE[b.vicState] || String(b.vicState)) + (b.vicError ? ' \u26A0 ' + b.vicError : '') : '--', fresh: vicOn(b) };
    default:     return { text: '--', fresh: false };
    }
}

/* ---- charging estimates (the charger card): time to 98 % from the Batrium's state of
 * charge, the battery's capacity and the charging current (the battery's shunt, else the
 * charger's output), averaged over about a minute. To 98 %, not 100 %: at the top the
 * Batrium balances the cells (bypass), which takes minutes to hours depending on how far
 * apart they are; that can't be predicted. The Victron (12 V) has no estimate: its
 * battery's state of charge isn't known. */
const chgAvg = { a: null, t: 0 };
const fmtDur = (min) => (min < 60 ? `${min} min` : `${Math.floor(min / 60)}:${String(min % 60).padStart(2, '0')} h`);
function chgEst(k) {
    const b = link && link.bms, on = chargerOn(b) && linkState === 'up';
    const T = (ok, f) => ({ text: ok ? f() : '--', fresh: !!ok });
    if (!on || !b.present) return T(false);
    if (k === 'full') return T((b.have2 & 0x10) && b.minToFull > 0 && b.minToFull < 0xFFFF, () => fmtDur(b.minToFull));
    const now = Date.now();
    const a = b.have & 0x10 ? b.current : b.chgA;                /* + = into the battery */
    if (Number.isFinite(a)) {
        const dt = chgAvg.t ? (now - chgAvg.t) / 1000 : 0;
        chgAvg.a = chgAvg.a === null || dt > 10 ? a : chgAvg.a + Math.min(1, dt / 60) * (a - chgAvg.a);
        chgAvg.t = now;
    }
    if (!(b.have & 0x20)) return T(false);                       /* no state of charge */
    if (b.soc >= 98) return T(true, () => (k === 'to98' ? 'reached' : '\u2713'));
    const cap = b.have2 & 0x80 ? (b.nominalAh > 0 ? b.nominalAh : b.soc > 5 ? b.remainingAh / (b.soc / 100) : 0) : 0;
    if (!(cap > 0) || !(chgAvg.a > 0.5)) return T(false);        /* capacity unknown, or (nearly) not charging */
    const min = Math.round((98 - b.soc) / 100 * cap / chgAvg.a * 60);
    if (min > 48 * 60) return T(false);
    if (k === 'to98') return T(true, () => fmtDur(min));
    const d = new Date(now + min * 60000);
    return T(true, () => `${String(d.getHours()).padStart(2, '0')}:${String(d.getMinutes()).padStart(2, '0')}`);
}
const CHG_EST_INFO = 'Time to 98 %: from the battery\u2019s state of charge and capacity (Batrium) and the charging current now ' +
    '(the battery\u2019s shunt, averaged over a minute). Near the top the charger lowers its current, so the last part can take ' +
    'a little longer.\n\nWhy not 100 %: at the top the Batrium balances the cells (bypass): it charges the lower cells while ' +
    'the higher ones wait. How long that takes depends on how far apart the cells are, from minutes to hours, and can\u2019t ' +
    'be predicted.\n\nFull (Batrium estimate): the Batrium\u2019s own figure, when it sends one.\n\nThe 12 V charger (Victron) ' +
    'has no estimate: its battery\u2019s state of charge isn\u2019t known.';

/* ---- efficiency: power from the battery's shunt (Batrium) when there is one, else the
 * thrusters' battery power; speed from the GPS (a fix less than 5 s old). Moving: above
 * 0.6 m/s, stopped again below 0.4 m/s (so it doesn't flip near the edge). Each moving run
 * starts afresh: energy per distance is the mean of the run so far, then a moving average
 * over the card's time constant (avgS, 10-120 s; 60 s: the last minute weighs about 63 %);
 * it is shown once the run has that much data (at most 30 s). Otherwise (stopped, no fresh
 * GPS fix, the start of a run) the average of earlier runs (kept on the tablet) is shown,
 * marked (avg). Energy left: the Batrium's remaining Ah x voltage. */
const EFF_GO = 0.6, EFF_STOP = 0.4, EFF_WARM = 30;                 /* m/s, m/s, s */
const EFF_MAX_MPS = 15;                                             /* 54 km/h: faster is a GPS jump */
function effTau() {
    const c = cfg.cards.find((x) => x.type === 'efficiency');
    return c && EFF_TAUS.includes(c.avgS) ? c.avgS : EFF_TAU_DEF;
}
const eff = { whkm: null, t: 0, run: 0, moving: false, hist: stored('effHist', { wh: 0, m: 0 }), bins: stored('effBins1', null) };
/* the log per speed band was 2 km/h wide until 1.5.3 (effBins): split once into 1 km/h halves */
if (eff.bins === null) {
    eff.bins = {};
    const old = stored('effBins', {});
    if (old && typeof old === 'object' && !Array.isArray(old))
        for (const k of Object.keys(old)) {
            const x = old[k];
            if (!/^\d{1,2}$/.test(k) || !x || !Number.isFinite(x.wh) || !Number.isFinite(x.m)) continue;
            for (const b of [2 * k, 2 * k + 1]) {
                eff.bins[b] = { wh: x.wh / 2, m: x.m / 2 };
                if (Number.isFinite(x.s)) eff.bins[b].s = x.s / 2;
            }
        }
}
/* the stored log, checked: a NaN or negative entry (bad data once) would spoil every estimate */
const okLog = (x) => x && Number.isFinite(x.wh) && Number.isFinite(x.m) && x.wh >= 0 && x.m >= 0;
if (!okLog(eff.hist)) eff.hist = { wh: 0, m: 0 };
if (!eff.bins || typeof eff.bins !== 'object' || Array.isArray(eff.bins)) eff.bins = {};
for (const k of Object.keys(eff.bins)) if (!/^\d{1,2}$/.test(k) || !okLog(eff.bins[k])) delete eff.bins[k];
/* A first figure, added once to the log: the Panta Rhei's 42.6 km for 35 % of its 32S 280 Ah pack
 * (32 x 3.2 V x 280 Ah = 28.7 kWh): 236 Wh/km, weighted as only 5 km, so the boat's own runs
 * take over after a trip or two. (1.5.0 first added it as the whole 42.6 km: swapped once.) */
const EFF_SEED_WHKM = 0.35 * 32 * 3.2 * 280 / 42.6;
const EFF_SEED = { wh: EFF_SEED_WHKM * 5, m: 5000 }, EFF_SEED_OLD = { wh: EFF_SEED_WHKM * 42.6, m: 42600 };
if (!stored('effSeed5', false)) {
    if (stored('effSeeded', false) && eff.hist.m >= EFF_SEED_OLD.m)
        eff.hist = { wh: Math.max(0, eff.hist.wh - EFF_SEED_OLD.wh), m: eff.hist.m - EFF_SEED_OLD.m };
    eff.hist = { wh: eff.hist.wh + EFF_SEED.wh, m: eff.hist.m + EFF_SEED.m };
    localStorage.setItem('effHist', JSON.stringify(eff.hist));
    localStorage.setItem('effSeeded', 'true');
    localStorage.setItem('effSeed5', 'true');
}
/* the log per speed band (1 km/h wide: a big step on a boat): energy per distance rises steeply
 * with speed. All-time, each band halved at 200 km: the fallback of the "usual" figures below */
const EFF_BAND_KMH = 1;
const effBand = (mps) => Math.floor(mps * 3.6 / EFF_BAND_KMH);
function usedPower() {
    const b = linkState === 'up' && link && link.bms;
    if (b && b.present && (b.have & 0x10)) return { w: -b.current * b.voltage, src: 'battery' };
    let w = null;
    for (const c of nodeCards()) { const p = power(c.id); if (p && p.fresh) w = (w || 0) + p.v; }
    return w === null ? null : { w, src: 'thrusters' };
}
function energyLeftWh() {
    const b = linkState === 'up' && link && link.bms;
    if (!b || !b.present) return null;
    if ((b.have2 & 0x80) && (b.have & 0x10)) return b.remainingAh * b.voltage;
    if ((b.have & 0x20) && (b.have2 & 0x80) && (b.have & 0x10)) return b.soc / 100 * b.nominalAh * b.voltage;
    return null;
}
function effTick() {
    const now = Date.now(), dt = eff.t ? (now - eff.t) / 1000 : 0;
    eff.t = now;
    tripCheck(now);
    const g = gpsSpeed(), mps = g && g.fresh ? g.mps : null;
    if (g && !g.fresh) {                                 /* the GPS lost it (a bridge): nothing logged, the run goes on */
        /* the point it falls in: its energy by our own count (the Batrium's also has the time
         * without a speed), and not steady (its speed range from 0: the GPS fell) */
        if (trip) { trip.acc.ah = null; trip.acc.v0 = 0; }
        return;
    }
    eff.moving = mps !== null && (mps > EFF_GO || (eff.moving && mps >= EFF_STOP));
    if (!eff.moving) { eff.whkm = null; eff.run = 0; return; }        /* the next run starts afresh */
    const p = usedPower();
    if (!p || p.w <= 0 || dt <= 0 || dt > 5) return;
    if (!Number.isFinite(p.w) || !Number.isFinite(mps) || mps > EFF_MAX_MPS || p.w > 200000) return;   /* a GPS jump or a bad reading: not logged */
    eff.run += dt;
    const whkm = p.w / mps / 3.6, a = Math.min(1, dt / Math.min(effTau(), eff.run));
    eff.whkm = eff.whkm === null ? whkm : eff.whkm + a * (whkm - eff.whkm);
    eff.hist.wh += p.w * dt / 3600; eff.hist.m += mps * dt;
    if (eff.hist.m > 500000) { eff.hist.wh /= 2; eff.hist.m /= 2; }     /* the last few hundred km count */
    tripAdd(now, dt, p.w, mps);                         /* (the per-band log: from its steady points) */
    if ((effTick.n = (effTick.n || 0) + 1) % 30 === 0 && !EFF_DEMO) {
        localStorage.setItem('effHist', JSON.stringify(eff.hist));
        localStorage.setItem('effBins1', JSON.stringify(eff.bins));
        tripSave();
    }
}

/* ---- trips (the efficiency details): from moving off until stopped for TRIP_GAP_S (a lock
 * or a bridge stays in the trip); kept from TRIP_MIN_M and TRIP_MIN_S of moving, the last
 * TRIP_KEEP. Each: start, last moving moment, moving time (s), distance (m), energy (Wh), the
 * Batrium's own state of charge and remaining Ah at the start and the end (s0 s1 a0 a1, when it
 * sends them), and a point per TRIP_PT_S of moving: [s since the start, mean speed m/s, mean
 * power W, its seconds]. Older than the last TRIP_FULL trips, a trip keeps its figures per
 * speed band instead of its points (bands: { band: [Wh, m, s] }): enough for its bars and its
 * use against the usual, not for its graph over time; so TRIP_KEEP trips fit in the storage.
 * A point's energy: the drop of the Batrium's remaining Ah x the voltage (its own count of the
 * shunt: every bit of current, also between our samples and while the app missed some), when it
 * fits the point (the time sampled is the time that passed, the drop is not negative: no
 * recount at full); else our own count (power x time, about once a second). Logged with
 * the same samples as the efficiency (fresh GPS speed and power). The trip that is on is kept
 * too (effTrip), so a restart of the app carries on with it. */
const EFF_DEMO = location.hash.startsWith('#demo');     /* the demo's made-up values: shown, never stored */
const TRIP_GAP_S = 600, TRIP_MIN_M = 1000, TRIP_MIN_S = 120, TRIP_KEEP = 500, TRIP_FULL = 40, TRIP_PT_S = 15, TRIP_PTS_MAX = 1200;
const okPts = (p) => Array.isArray(p) && p.every((x) => Array.isArray(x) && x.length >= 3 && x.length <= 6 && x.every(Number.isFinite));
/* Steady: a point at an even speed and power (not speeding up, slowing down or stop-and-go):
 * within its 15 s, and against the point before it (when that one joins on: no stop between;
 * a change at the boundary of two points is not seen within either).
 * Every point counts for the energy and the distance (the trip's total, Wh/km, % of the
 * battery, the range); only steady ones for the figures per speed (the bars, recent, energy vs
 * recent): a busy canal would otherwise look like a worse boat. A point keeps its speed range
 * (m/s) and its power range (W) over its 15 s, so these limits can change later. Points
 * from before 1.5.4 have none: steady. */
const STEADY_DV = 0.35, STEADY_DP_W = 300, STEADY_DP_F = 0.20;     /* m/s (1.25 km/h); W; of the mean */
function isSteady(p, prev) {
    if (p.length < 6) return true;
    const dp = Math.max(STEADY_DP_W, STEADY_DP_F * p[2]);
    if (p[4] > STEADY_DV || p[5] > dp) return false;
    return !prev || prev.length < 6 || p[0] - prev[0] > ptDur(p) * 1.5 + 2 ||
        (Math.abs(p[1] - prev[1]) <= STEADY_DV && Math.abs(p[2] - prev[2]) <= dp);
}
const okBands = (b) => b && typeof b === 'object' && !Array.isArray(b) && Object.entries(b).every(([k, v]) =>
    /^\d{1,2}$/.test(k) && Array.isArray(v) && v.length === 3 && v.every((n) => Number.isFinite(n) && n >= 0));
const okTrip = (t) => !!t && typeof t === 'object' && [t.t0, t.t1, t.mov, t.m, t.wh].every(Number.isFinite) && t.m >= 0 && t.wh >= 0 &&
    t.t1 >= t.t0 && (t.pts ? okPts(t.pts) : okBands(t.bands)) && (t.rAt === undefined || Number.isFinite(t.rAt));
const ptDur = (p) => (p.length > 3 ? p[3] : TRIP_PT_S);   /* points without it: 15 s */
let trips = stored('effTrips', []);
if (!Array.isArray(trips)) trips = [];
trips = tripsTidy(trips);
let trip = stored('effTrip', null);
if (!okTrip(trip)) trip = null;
let tripsRev = 0;                                       /* changes with every new point: the screen redraws */

/* the Batrium's remaining Ah and voltage now, or null */
function batAh() {
    const b = linkState === 'up' && link && link.bms;
    return b && b.present && (b.have2 & 0x80) && (b.have & 0x10) && Number.isFinite(b.remainingAh) && Number.isFinite(b.voltage)
        ? { ah: b.remainingAh, v: b.voltage, soc: (b.have & 0x20) && Number.isFinite(b.soc) ? b.soc : null } : null;
}
function newAcc(now) { const x = batAh(); return { s: 0, m: 0, wh: 0, t: now, ah: x ? x.ah : null, vs: 0, v0: Infinity, v1: -Infinity, w0: Infinity, w1: -Infinity }; }
if (trip) trip.acc = newAcc(Date.now());

function tripStore(key, v) {
    if (EFF_DEMO) return true;
    try { localStorage.setItem(key, JSON.stringify(v)); return true; } catch (e) { return false; }   /* full */
}
const tripPlain = (t) => { const { acc, ...keep } = t; return keep; };
const bandsMemo = new WeakMap();
/** a trip's figures per speed band: { band: { wh, m, s } } (from its points, or as kept) */
function tripBands(t) {
    if (t.pts) {
        const had = bandsMemo.get(t);
        if (had && had.n === t.pts.length) return had.b;
        const b = addBands({}, t.pts);
        bandsMemo.set(t, { n: t.pts.length, b });
        return b;
    }
    const out = {};
    for (const [k, v] of Object.entries(t.bands || {})) out[k] = { wh: v[0], m: v[1], s: v[2] };
    return out;
}
/* newest first, no two with the same start; the older ones only per band; at most TRIP_KEEP */
function tripsTidy(list) {
    const seen = new Set();
    list = list.filter((t) => okTrip(t) && !seen.has(t.t0) && seen.add(t.t0)).sort((a, b) => b.t0 - a.t0).slice(0, TRIP_KEEP);
    return list.map((t, i) => {
        if (i < TRIP_FULL || !t.pts) return t;
        const { pts, ...rest } = t, bands = {};
        for (const [k, v] of Object.entries(addBands({}, pts))) bands[k] = [Math.round(v.wh * 10) / 10, Math.round(v.m), Math.round(v.s)];
        return { ...rest, bands };
    });
}
function tripsStore() {
    while (!tripStore('effTrips', trips) && trips.length > 1) trips.length = Math.ceil(trips.length / 2);   /* storage full: the older half goes */
}
function tripSave() { if (trip) tripStore('effTrip', tripPlain(trip)); }
function tripCheck(now) {
    if (!trip || now - trip.t1 < TRIP_GAP_S * 1000) return;
    if (trip.m >= TRIP_MIN_M && trip.mov >= TRIP_MIN_S) {
        const t = tripPlain(trip);
        /* its energy against "recent" as it is now (without the trip itself): kept, so that
         * later it still shows how the trip was at its time (the figure against recent moves) */
        const at = tripVsUsual(t);
        if (at !== null) t.rAt = Math.round(at * 1000) / 1000;
        trips = tripsTidy([{ ...t, mov: Math.round(t.mov), m: Math.round(t.m), wh: Math.round(t.wh * 10) / 10 }, ...trips]);
        tripsStore();
    }
    trip = null;
    if (!EFF_DEMO) localStorage.removeItem('effTrip');
    tripsRev++;
}
function tripAdd(now, dt, w, mps) {
    if (!trip) {
        trip = { t0: now - dt * 1000, t1: now, mov: 0, m: 0, wh: 0, pts: [], acc: newAcc(now - dt * 1000) };
        trip.acc.ah = null;                               /* the Ah is read now, a sample late: our own count for the first point */
    }
    trip.t1 = now;
    trip.mov += dt; trip.m += mps * dt;
    const x = batAh();
    if (x) {
        if (x.soc !== null) { if (trip.s0 === undefined) trip.s0 = x.soc; trip.s1 = x.soc; }
        if (trip.a0 === undefined) trip.a0 = x.ah;
        trip.a1 = x.ah;
    }
    const a = trip.acc;
    a.s += dt; a.m += mps * dt; a.wh += w * dt / 3600; if (x) a.vs += x.v * dt;
    a.v0 = Math.min(a.v0, mps); a.v1 = Math.max(a.v1, mps); a.w0 = Math.min(a.w0, w); a.w1 = Math.max(a.w1, w);
    if (a.s < TRIP_PT_S) return;
    /* the Batrium's count when it fits: as much time sampled as passed, a voltage all along,
     * a drop (not a recount), and not wildly off our own (a reset, a jump) */
    let wh = a.wh;
    const wall = (now - a.t) / 1000;
    if (x && a.ah !== null && wall <= a.s * 1.2 + 2 && a.vs > 0) {
        const bw = (a.ah - x.ah) * (a.vs / a.s);
        if (bw >= 0 && bw <= a.wh * 3 + 5) wh = bw;
    }
    trip.wh += wh;
    const pt = [Math.round((now - trip.t0) / 1000), Math.round(a.m / a.s * 100) / 100, Math.round(wh * 3600 / a.s), Math.round(a.s),
        Math.round((a.v1 - a.v0) * 100) / 100, Math.round(a.w1 - a.w0)];
    trip.pts.push(pt);
    if (isSteady(pt, trip.pts[trip.pts.length - 2]) && pt[1] >= EFF_GO) {   /* the all-time per-band log: steady points */
        const k = effBand(pt[1]), bin = eff.bins[k] || (eff.bins[k] = { wh: 0, m: 0, s: 0 });
        bin.wh += wh; bin.m += a.m;
        if (Number.isFinite(bin.s)) bin.s += a.s;       /* time in the band (since 1.5.4): its mean power */
        if (bin.m > 200000) { bin.wh /= 2; bin.m /= 2; if (Number.isFinite(bin.s)) bin.s /= 2; }
    }
    trip.acc = newAcc(now);
    if (trip.pts.length > TRIP_PTS_MAX) {                 /* a very long trip: half the points, each the mean of two */
        const p = trip.pts, q = [];
        for (let i = 0; i + 1 < p.length; i += 2) {
            const d0 = ptDur(p[i]), d1 = ptDur(p[i + 1]), d = d0 + d1;
            const x = [p[i + 1][0], Math.round((p[i][1] * d0 + p[i + 1][1] * d1) / d * 100) / 100, Math.round((p[i][2] * d0 + p[i + 1][2] * d1) / d), d];
            /* the pair's ranges: the wider one, and the step between them */
            if (p[i].length >= 6 && p[i + 1].length >= 6)
                x.push(Math.round(Math.max(p[i][4], p[i + 1][4], Math.abs(p[i + 1][1] - p[i][1])) * 100) / 100,
                    Math.round(Math.max(p[i][5], p[i + 1][5], Math.abs(p[i + 1][2] - p[i][2]))));
            q.push(x);
        }
        if (p.length % 2) q.push(p[p.length - 1]);
        trip.pts = q;
    }
    tripsRev++;
}
/* ---- export / import of the logs (a JSON file): the trips, the all-time log and its per-band
 * log. Importing adds the trips this tablet hasn't got (by their start), and keeps whichever
 * all-time log covers more distance (adding them would count a trip twice when the file came
 * from this tablet, or from one this one was filled from). */
const EFF_FILE = 'gen4-efficiency';
function effExportText() {
    return JSON.stringify({ format: EFF_FILE, version: 2, exported: new Date().toISOString(), boat: cfg.boatName,
        hist: eff.hist, bins: eff.bins, trips });
}
/** check and merge a file's text: { ok, text } (what happened, for the user) */
function effImportText(text) {
    let d;
    try { d = JSON.parse(text); } catch (e) { return { ok: false, text: 'Not a log file (not JSON).' }; }
    if (!d || d.format !== EFF_FILE || !Array.isArray(d.trips)) return { ok: false, text: 'Not a Gen4 efficiency log.' };
    const good = d.trips.filter(okTrip), have = new Set(trips.map((t) => t.t0));
    const fresh = good.filter((t) => !have.has(t.t0));
    trips = tripsTidy([...trips, ...fresh]);
    tripsStore();
    let all = 'kept this tablet\u2019s all-time log';
    const binsOk = d.bins && typeof d.bins === 'object' && !Array.isArray(d.bins) &&
        Object.entries(d.bins).every(([k, v]) => /^\d{1,2}$/.test(k) && okLog(v));
    const sumM = (b) => Object.values(b).reduce((s, x) => s + x.m, 0);
    if (binsOk && okLog(d.hist) && sumM(d.bins) > sumM(eff.bins)) {
        eff.bins = d.bins; eff.hist = d.hist;
        if (!EFF_DEMO) { localStorage.setItem('effBins1', JSON.stringify(eff.bins)); localStorage.setItem('effHist', JSON.stringify(eff.hist)); }
        all = 'took the file\u2019s all-time log (it covers more)';
    }
    tripsRev++;
    return { ok: true, text: `${fresh.length} new trip${fresh.length === 1 ? '' : 's'} added (${good.length - fresh.length} already here` +
        `${d.trips.length > good.length ? `, ${d.trips.length - good.length} unreadable` : ''}); ${all}.` };
}

/* the battery's capacity, Wh: the Batrium's nominal Ah x its voltage; without it the Panta
 * Rhei's 32S 280 Ah pack (32 x 3.2 V) */
const CAP_WH_DEFAULT = 32 * 3.2 * 280;
function batteryCapWh() {
    const b = linkState === 'up' && link && link.bms;
    return b && b.present && (b.have2 & 0x80) && (b.have & 0x10) && b.nominalAh > 1 ? b.nominalAh * b.voltage : CAP_WH_DEFAULT;
}
/* ---- "usual": what the boat uses lately, so that a change (growth on the hull) shows instead of
 * being averaged away. Per speed band: the last EFF_RECENT_H hours under way (of finished trips); a
 * band with less than EFF_BAND_OK_M in them: the last EFF_OLDER_H hours, then the all-time log.
 * Overall: those EFF_RECENT_H hours' total (from 2 km), else the all-time log (with its first
 * figure). A trip is compared with "usual" without itself: one long day can be all of it. */
const EFF_RECENT_H = 10, EFF_OLDER_H = 30, EFF_BAND_OK_M = 1000;
/** per band (1 km/h) of points: { wh, m, s } */
function addBands(out, pts) {
    for (let i = 0; i < pts.length; i++) {
        const p = pts[i], d = ptDur(p);
        if (p[1] < EFF_GO || !(d > 0) || !isSteady(p, pts[i - 1])) continue;
        const k = effBand(p[1]), x = out[k] || (out[k] = { wh: 0, m: 0, s: 0 });
        x.wh += p[2] * d / 3600; x.m += p[1] * d; x.s += d;
    }
    return out;
}
/** a band's figures: { b, whkm, w (mean power), est (power estimated: no time), km } */
function bandFig(k, x) {
    const whkm = x.wh / x.m * 1000, est = !(Number.isFinite(x.s) && x.s > 30);
    return { b: +k, whkm, w: est ? whkm * (+k + 0.5) * EFF_BAND_KMH : x.wh * 3600 / x.s, est, km: x.m / 1000 };
}
/** the last h hours under way of trips (newest first): { s, m, wh, trips, parts }; parts: per trip its
 *  bands and points, of the trip the limit falls in only the last part (kept per band: all of it) */
function lastHours(list, h) {
    const out = { s: 0, m: 0, wh: 0, trips: [], parts: [] };
    for (const t of list) {
        const left = h * 3600 - out.s;
        if (left <= 0) break;
        let part = { s: t.mov, m: t.m, wh: t.wh, pts: t.pts || [], bands: null };
        if (t.mov > left && t.pts) {
            let i = t.pts.length;
            part = { s: 0, m: 0, wh: 0, pts: null, bands: null };
            while (i > 0 && part.s < left) { const p = t.pts[--i], d = ptDur(p); part.s += d; part.m += p[1] * d; part.wh += p[2] * d / 3600; }
            part.pts = t.pts.slice(i);
            part.bands = addBands({}, part.pts);
        }
        out.s += part.s; out.m += part.m; out.wh += part.wh;
        out.trips.push(t);
        out.parts.push({ bands: part.bands || tripBands(t), pts: part.pts });
    }
    return out;
}
function sumBands(parts) {
    const out = {};
    for (const p of parts) for (const [k, v] of Object.entries(p.bands)) { const x = out[k] || (out[k] = { wh: 0, m: 0, s: 0 }); x.wh += v.wh; x.m += v.m; x.s += v.s; }
    return out;
}
let usualCache = { key: '' };
/** skip: a trip to leave out (the one that is compared): also taken out of the all-time log */
function usual(skip = null) {
    const key = `${trips.length}:${trips.length ? trips[0].t0 : 0}:${Math.round(eff.hist.m / 500)}`;
    if (usualCache.key !== key) usualCache = { key, older: lastHours(trips, EFF_OLDER_H).trips, by: new Map() };
    if (skip && trips.includes(skip) && !usualCache.older.includes(skip)) skip = null;      /* older: not in the hours anyway */
    const id = skip ? `${skip.t0}:${skip.pts ? skip.pts.length : 'b'}` : '';
    let u = usualCache.by.get(id);
    if (!u) usualCache.by.set(id, (u = usualCalc(key, skip)));
    return u;
}
function usualCalc(key, skip) {
    const list = skip ? trips.filter((t) => t.t0 !== skip.t0) : trips;
    const now = lastHours(list, EFF_RECENT_H), rb = sumBands(now.parts), ob = sumBands(lastHours(list, EFF_OLDER_H).parts);
    const own = skip ? tripBands(skip) : {}, bands = {}, ok = (x) => x && x.m >= EFF_BAND_OK_M;
    for (const k of new Set([...Object.keys(ob), ...Object.keys(eff.bins)])) {
        const r = rb[k], o = ob[k];
        let a = eff.bins[k];
        if (a && own[k]) a = { wh: Math.max(0, a.wh - own[k].wh), m: Math.max(0, a.m - own[k].m), s: Math.max(0, a.s - own[k].s) };
        const x = ok(r) ? r : ok(o) ? o : ok(a) ? a : r || o || a;
        if (x && x.m > 50) bands[k] = { ...bandFig(k, x), src: x === r ? 'recent' : x === o ? 'older' : 'all' };
    }
    const fromTrips = now.m >= 2000;
    const avg = fromTrips ? now.wh / now.m * 1000 : eff.hist.m > 2000 ? eff.hist.wh / eff.hist.m * 1000 : null;
    const u = { key, bands, avg, fromTrips, s: now.s, km: fromTrips ? now.m / 1000 : eff.hist.m / 1000, over: 1 };
    /* stop-and-go: what those hours used in all (speeding up and slowing down too) against
     * what their distance would take at steady speeds; for a route's estimate (1 .. 2) */
    let act = 0, exp = 0;
    if (!skip) for (const { pts } of now.parts) {
        for (const p of pts) {
            if (p[1] < EFF_GO) continue;
            const w = usualWhkm(p[1], u), d = ptDur(p);
            if (w === null) continue;
            act += p[2] * d / 3600; exp += w * p[1] * d / 1000;
        }
    }
    if (exp > 300) u.over = Math.min(2, Math.max(1, act / exp));
    return u;
}
/** the usual energy per km at speed mps: its band (from EFF_BAND_OK_M), else between the
 *  nearest such bands below and above (at most 3 km/h away); null without */
function usualWhkm(mps, ref = usual()) {
    const u = ref.bands, k = effBand(mps), ok = (x) => x && x.km * 1000 >= EFF_BAND_OK_M;
    if (ok(u[k])) return u[k].whkm;
    let lo = null, hi = null;
    for (let d = 1; d <= 3 && (!lo || !hi); d++) { if (!lo && ok(u[k - d])) lo = u[k - d]; if (!hi && ok(u[k + d])) hi = u[k + d]; }
    if (!lo || !hi) return null;
    return lo.whkm + (hi.whkm - lo.whkm) * (k - lo.b) / (hi.b - lo.b);
}
/** energy used against the usual at the same speeds, for points (from trip second `from`):
 *  1 = as usual. null below 300 m, or with less than 70 % of the distance at speeds with a usual */
function vsUsual(pts, from = 0, ref = usual()) {
    let act = 0, exp = 0, mCov = 0, mAll = 0;
    for (let i = 0; i < pts.length; i++) {
        const p = pts[i];
        if (p[0] < from || p[1] < EFF_GO || !isSteady(p, pts[i - 1])) continue;
        const d = ptDur(p), m = p[1] * d;
        mAll += m;
        const u = usualWhkm(p[1], ref);
        if (u === null) continue;
        act += p[2] * d / 3600; exp += u * m / 1000; mCov += m;
    }
    return mCov >= 300 && mCov >= 0.7 * mAll && exp > 0 ? act / exp : null;
}
/** a whole trip against recent (also one kept per band only); remembered until recent or the
 *  trip changes (the list shows it for every trip) */
const vsMemo = new WeakMap();
function tripVsUsual(t) {
    const key = usual().key + ':' + (t.pts ? t.pts.length : 'b'), m = vsMemo.get(t);
    if (m && m.key === key) return m.v;
    const v = tripVsUsualCalc(t);
    vsMemo.set(t, { key, v });
    return v;
}
function tripVsUsualCalc(t) {
    const ref = usual(t);
    if (t.pts) return vsUsual(t.pts, 0, ref);
    let act = 0, exp = 0, mCov = 0, mAll = 0;
    for (const [k, v] of Object.entries(tripBands(t))) {
        const mid = (+k + 0.5) * EFF_BAND_KMH / 3.6;
        if (mid < EFF_GO) continue;
        mAll += v.m;
        const u = usualWhkm(mid, ref);
        if (u === null) continue;
        act += v.wh; exp += u * v.m / 1000; mCov += v.m;
    }
    return mCov >= 300 && mCov >= 0.7 * mAll && exp > 0 ? act / exp : null;
}
/** the trip on: its last 10 minutes against the usual (null: not moving, or too little) */
const EFF_RATIO_S = 600;
let ratioMemo = { key: '' };
function effRatioNow() {
    if (!trip || !eff.moving || trip.pts.length < 4) return null;
    const key = `${trip.t0}:${trip.pts.length}:${usual().key}`;      /* a new point every 15 s */
    if (ratioMemo.key !== key) ratioMemo = { key, v: vsUsual(trip.pts, trip.pts[trip.pts.length - 1][0] - EFF_RATIO_S, usual(trip)) };
    return ratioMemo.v;
}

/** a route's expected energy at speed mps: { wh, whkm, pct, km (logged), band (true: that speed's
 *  usual) }, or null without a log */
function routeEnergy(meters, mps) {
    const u = usual(), at = usualWhkm(mps);
    const whkm = at !== null ? at : u.avg;
    if (whkm === null) return null;
    /* at a speed: its steady figure plus the recent trips' stop-and-go; else the overall (all in) */
    const over = at !== null ? u.over : 1, wh = whkm * over * meters / 1000, k = effBand(mps);
    return { wh, whkm: whkm * over, pct: 100 * wh / batteryCapWh(), km: at !== null && u.bands[k] ? u.bands[k].km : u.km, band: at !== null, over };
}

/** the energy per distance comes from the current run (not the logged average) */
const effLive = () => eff.moving && eff.whkm !== null && eff.run >= Math.min(EFF_WARM, effTau());
/** { text, fresh, avg }: avg when energy per distance (and so the range) is the average of earlier runs */
function effValue(k) {
    const p = usedPower(), left = energyLeftWh();
    const typical = usual().avg;
    const live = effLive();
    const whkm = live ? eff.whkm : typical;
    const perUnit = cfg.spd === 'kn' ? 1.852 : 1;                    /* Wh per NM, NM */
    const T = (ok, f, avg) => ({ text: ok ? f() : '--', fresh: !!ok, avg: !!(ok && avg) });
    switch (k) {
    case 'whkm': return T(whkm, () => (whkm * perUnit).toFixed(0), !live);
    case 'range': return T(whkm && left, () => (left / whkm / perUnit).toFixed(left / whkm / perUnit < 10 ? 1 : 0), !live);
    case 'tte': {
        if (!left || !p || p.w < 30) return T(false);
        const min = Math.round(left / p.w * 60);
        return T(true, () => (min < 60 ? `${min} min` : `${Math.floor(min / 60)}:${String(min % 60).padStart(2, '0')} h`));
    }
    case 'pow': return T(p, () => fmtP(p.w));
    case 'used': return T(trip && trip.wh > 0, () => (trip.wh / 1000).toFixed(trip.wh < 10000 ? 2 : 1));
    case 'ratio': { const r = effRatioNow(); return T(r !== null, () => (r * 100).toFixed(0)); }
    case 'left': return T(left, () => (left / 1000).toFixed(1));
    case 'sog': return batValue('sog');
    default: return T(false);
    }
}

/* Which cards are on the home screen now: the charger only while it is on, and then in
 * place of the thrusters when they are all off (otherwise in addition). */
function visibleCards() {
    const cs = chgCardState();
    const chg = cfg.cards.some((c) => c.type === 'charger' && c.show !== false) && cs !== 'off' && cs !== 'nolink';
    const nodesOff = nodeCards().every((c) => !['on', 'warn', 'fault', 'starting'].includes(nodeState(c.id)));
    return cfg.cards.map((c) => (c.type === 'charger' ? chg && c.show !== false
        : c.type === 'battery' ? c.show !== false
        : c.type === 'efficiency' ? c.show !== false && !(chg && !c.charging)      /* hidden while charging, unless set */
        : !(chg && nodesOff)));
}
