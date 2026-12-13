/* app/map.js -- the map screen (the native map under the page).
 * Part of the display's app.js: tools/build_web.py joins web/app/*.js in the order of
 * its APP_PARTS into one script (one scope). */

/* ---------------------------------------------------------------- map screen
 * Native map (MapController.kt) under the transparent map area of this page; the cards
 * in a narrow column with their big figures only. Swipe on the boat screen to get here. */

const HAS_MAP = !!(window.BoatMap && BoatMap.show);
let mapCards = [];
window.MAP = {
    onTap(lon, lat) { mapTapped(lon, lat); },
    onWake() { lastTouch = Date.now(); if (asleep) wake(); else if (dimmed) undim(); },     /* a touch on the dimmed map */
    onTouch() { lastTouch = Date.now(); },                   /* any touch on the map: still in use */
    onFollow(on) { mapFollowing = on; renderMapBtn(); },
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
            `<span><b data-f="${f.k}">--</b><i>${esc(unitText(defs[f.k].unit))}` +
            `${c.type === 'efficiency' && ['whkm', 'range'].includes(f.k) ? `<em class="avg" data-avg="${f.k}" hidden>(avg)</em>` : ''}</i></span>`).join('') + '</div>';
        el.onclick = () => openCard(i);
        box.appendChild(el);
        const vals = {};
        el.querySelectorAll('b[data-f]').forEach((b) => { vals[b.dataset.f] = b; });
        const avgs = {};
        el.querySelectorAll('em[data-avg]').forEach((e) => { avgs[e.dataset.avg] = e; });
        return { el, vals, avgs, key: vis.join() };
    });
}

function renderMap() {
    const key = visibleCards().join();
    if (!mapCards.some(Boolean) || (mapCards.find(Boolean) || {}).key !== key) buildMapCards();
    cfg.cards.forEach((c, i) => {
        const mc = mapCards[i];
        if (!mc) return;
        const st = c.type === 'node' ? nodeState(c.id) : c.type === 'battery' ? bmsState() : c.type === 'efficiency' ? (linkState !== 'up' ? 'nolink' : effLive() ? 'on' : 'off') : chgCardState();
        stateClass(mc.el, st);
        for (const [k, b] of Object.entries(mc.vals)) {
            const r = c.type === 'node' ? nodeValue(c, k) : c.type === 'battery' ? batValue(k) : c.type === 'efficiency' ? effValue(k) : chgValue(k);
            setB(b, r.text, r.fresh);
            const a = mc.avgs[k];
            if (a && a.hidden === r.avg) a.hidden = !r.avg;
        }
    });
    const g = gpsSpeed();
    setB($('#sog-badge b'), g ? g.v.toFixed(1) : '--', !!(g && g.fresh));
    if ((renderMap.t = (renderMap.t || 0) + 1) % 7 === 0) navTick();          /* about once a second */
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
