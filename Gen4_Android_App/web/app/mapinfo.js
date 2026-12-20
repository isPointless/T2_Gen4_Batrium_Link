/* app/mapinfo.js -- what a tap on the map shows: a lock, a bridge or a waterway.
 * Part of the display's app.js: tools/build_web.py joins web/app/*.js in the order of
 * its APP_PARTS into one script (one scope). */

/* ---- info: a tap on the map (outside the planner) shows what is known of the bridge or
 * waterway there, in place of the cards; a waterway's panel zooms to the whole waterway */
let info = null;
async function showInfo(lon, lat) {
    const net = await loadWaterNet().catch(() => null);
    if (!net) return;
    const li = net.nearestLock ? net.nearestLock([lon, lat], 80) : -1;      /* a lock is big: 80 m */
    const bi = li >= 0 ? -1 : net.nearestBridge([lon, lat], 25);
    if (li >= 0) selectInfo({ lock: li });
    else if (bi >= 0) selectInfo({ bridge: bi });
    else {
        const w = net.waterwayAt([lon, lat], 40);
        selectInfo(w ? { water: w } : null);
    }
}
/* show the panel of { lock } or { bridge } (index), { water } (waterwayAt) or { place } (a found
 * street, town, ...: app/search.js), and mark it on the map; null = none */
function selectInfo(x) {
    info = x;
    const p = !x ? null : x.lock !== undefined ? waterNet.locks[x.lock] : x.bridge !== undefined ? waterNet.bridges[x.bridge] : x.place;
    if (x && x.water) {
        highlight({ lines: x.water.edges.map((k) => waterNet.shapes[k]) });
        BoatMap.fitBounds(...x.water.bounds);
    } else highlight(p ? { points: [[p.lon, p.lat]] } : null);
    renderInfo();
}
/* the selected waterway / bridge on the map (MapController.setHighlight); null = none */
function highlight(h) {
    if (HAS_MAP && BoatMap.setHighlight) BoatMap.setHighlight(h ? JSON.stringify(h) : '');
}

function renderInfo() {
    const box = $('#infopanel');
    box.hidden = !info || planner;
    $('#mapcards').hidden = !!info || planner;
    if (!info || planner) return;
    const kv2 = (rows) => '<div class="kv">' + rows.filter((r) => r[1] !== '' && r[1] !== undefined && r[1] !== null)
        .map(([k, v]) => `<span>${esc(k)}</span><span>${esc(v)}</span>`).join('') + '</div>';
    let html;
    if (info.place) {
        const p = info.place;
        html = `<h3>${FOUND_KIND[p.kind].toUpperCase()}</h3><h2>${esc(p.name)}</h2>` + kv2([['In', p.kind === 'place' ? '' : p.town]]);
    } else if (info.lock !== undefined) {
        const l = waterNet.locks[info.lock], ch = l.chambers;
        const m = (v) => (v === null ? '?' : `${v}`);
        const chamber = (c, k) => [ch.length > 1 ? `Chamber ${k + 1}` : 'Chamber',
            `${m(c.length)} \u00D7 ${m(c.width)} m${c.depth === null ? '' : `, ${c.depth} m over the sill`}`];
        const fits = hasDims() && ch.length ? waterNet.lockIssue(l, boatDims()) : undefined;
        html = `<h3>LOCK</h3><h2>${esc(l.name || 'Lock')}</h2>` + kv2([...ch.map(chamber),
            ['Sill depth below', ch.some((c) => c.depth !== null) ? (LEVEL_TEXT[l.level] || l.level || 'the reference level') : ''],
            ['Your boat', fits === undefined ? '' : fits ? `does not fit (${ISSUE_TEXT[fits.kind]} ${fits.limit} m)` : 'fits, as far as known'],
            ['Source', 'Rijkswaterstaat (FIS)']]) +
            (l.info ? bridgeService(l) : '<p class="note">No operating times or contact in FIS.</p>') +
            '<p class="note">Length \u00D7 width of each chamber (the gate width); the depth over the sill at the reference level, not the live water level.</p>';
    } else if (info.bridge !== undefined) {
        const b = waterNet.bridges[info.bridge], mine = waterNet.overrides.has(b.key);
        const os = waterNet.openingsOf(b), src = b.src === 'fis' ? 'Rijkswaterstaat (FIS)' : 'OpenStreetMap';
        const level = { KP: 'the normal canal level (kanaalpeil)', NAP: 'NAP', MP: 'the mean level', SP: 'the summer level', PP: 'the polder level', BP: 'the boezem level' }[b.level];
        const opening = (o, k) => [os.length > 1 ? `Opening ${k + 1}` : 'Opening', (o.movable ? 'opens; ' : 'fixed; ') +
            `clearance ${o.clr === null ? 'unknown' : o.clr + ' m'}${o.movable && o.clr !== null ? ' closed' : ''}${o.user ? ' (yours)' : ''}` +
            `${o.width === null ? '' : `, width ${o.width} m`}${o.other !== null && o.other !== undefined && !o.user ? `; FIS's other height: ${o.other} m (its figure usually measured from NAP; not used)` : ''}`];
        const fits = hasDims() ? waterNet.bridgeIssue(b, boatDims()) : undefined;
        html = `<h3>BRIDGE</h3><h2>${esc(b.name || 'Bridge')}</h2>` + kv2([['Number', b.ref], ...os.map(opening), ['Source', src],
            ['Clearance measured from', level ? level : b.src === 'fis' ? 'the reference level of the waterway' : 'not given (OpenStreetMap)'],
            ['Your boat', fits === undefined ? '' : fits ? `does not fit (${ISSUE_TEXT[fits.kind]} ${fits.limit} m)` : 'fits, as far as known']]) +
            (b.movable && b.info ? bridgeService(b) : '') +
            `<p class="note">Not the live water level: higher water means less room. Your own clearance for the fixed passage ` +
            `(kept on this tablet, used by the route planner; replaces the data's, or adds a fixed passage beside an opening bridge):</p>` +
            `<div class="btns"><input class="num" id="clr-in" inputmode="decimal" placeholder="m" value="${mine ? waterNet.overrides.get(b.key) : ''}">` +
            `<button class="btn small" data-info="setclr">Save</button>${mine ? '<button class="btn small" data-info="clrclr">Remove mine</button>' : ''}</div>`;
    } else {
        const w = info.water;
        html = `<h3>WATERWAY</h3><h2>${esc(w.name || 'unnamed waterway')}</h2>` + kv2([
            ['Length', fmtKm(w.length)], ['Class (CEMT)', w.cemt], ['Speed limit', w.maxspeed ? `${w.maxspeed}${/^\d+([.,]\d+)?$/.test(w.maxspeed) ? ' km/h' : ''}` +
                (w.speedRule ? ` (${w.speedRule} rule; not in the map data)` : '') : ''],
            ['Width', w.width ? `${w.width} m` : ''],
            ['Depth', w.deep ? `${w.deep.m} m (${depthSrc(w)})` : ''],
            ['Height limit', w.height ? `${w.height} m` : ''],
            ['Max. beam', w.maxbeam ? `${w.maxbeam} m` : ''], ['Max. length', w.maxlength ? `${w.maxlength} m` : ''],
            ['Or', w.alt ? `with a draft of at most ${w.alt[0]} m: up to ${w.alt[1]} m long and ${w.alt[2]} m wide` : ''],
            ['One-way', w.oneway ? 'yes, partly or all' : ''], ['Bridges', String(w.bridges)]]) +
            (w.deep ? `<p class="note">${w.deep.rule ? 'The deepest boat allowed here. Room under the keel is already in it, so the route planner adds none.'
                : 'The route planner keeps room under the keel (settings).'}</p>` : '') +
            (w.note ? `<p class="note">${esc(w.note)}</p>` : '') +
            '<p class="note">From OpenStreetMap; limits by an authority\u2019s rule where a note says so (AGV, Gemeente Amsterdam); bridges and locks from Rijkswaterstaat (FIS). Empty rows: not known.</p>';
    }
    html += '<div class="btns">' + (info.found ? '<button class="btn primary" data-info="route">Route here</button>' : '') +
        '<button class="btn" data-info="close">Close</button></div>';
    box.innerHTML = html;
}
function infoClick(e) {
    const b = e.target.closest('button[data-info]');
    if (!b) return;
    if (b.dataset.info === 'close') { info = null; highlight(null); renderInfo(); BoatMap.follow(); return; }
    if (b.dataset.info === 'route') { routeToFound(info.found); return; }
    const br = waterNet && info && info.bridge !== undefined ? waterNet.bridges[info.bridge] : null;
    if (!br) return;
    if (b.dataset.info === 'setclr') {
        const v = parseFloat(String($('#clr-in').value).replace(',', '.'));
        if (!(v > 0 && v < 50)) return toast('Clearance in metres, e.g. 1.6');
        setOverride(info.bridge, Math.round(v * 100) / 100);
        toast('Saved on this tablet');
    } else if (b.dataset.info === 'clrclr') { setOverride(info.bridge, null); toast('Removed'); }
    renderInfo();
    if (planner) computePlan();
}

/* planner: a tap is a pin on the nearest waterway (the same snapping as the route); only
 * without a waterway network where the tap was */
async function mapTapped(lon, lat) {
    if (searchOpen()) closeSearch();
    if (!planner) showInfo(lon, lat); else addPin(lon, lat);
}
async function addPin(lon, lat, label) {
    const net = await loadWaterNet().catch(() => null);
    const sn = net ? net.snap([lon, lat]) : null;
    if (sn) [lon, lat] = sn.point;
    const p = [lon, lat];
    if (label) p.label = label;                     /* not in the pin's JSON: an array's own items only */
    pins.push(p);
    drawPlan();
    renderPlanner();
    computePlan();
}

/* swipe left or right on the boat screen: the map; on the map's cards: back */
function bindSwipe(el, go) {
    let x0 = null, y0 = 0, t0 = 0;
    el.addEventListener('touchstart', (e) => { x0 = e.touches[0].clientX; y0 = e.touches[0].clientY; t0 = Date.now(); }, { passive: true });
    el.addEventListener('touchend', (e) => {
        if (x0 === null) return;
        const dx = e.changedTouches[0].clientX - x0, dy = e.changedTouches[0].clientY - y0;
        x0 = null;
        if (Math.abs(dx) > 120 && Math.abs(dx) > 2 * Math.abs(dy) && Date.now() - t0 < 800) go();
    }, { passive: true });
}

let backTo = 'home';             /* where Back goes from a details screen: the boat or the map */
let settingsFrom = null;         /* the screen the settings were opened from: [name, i] */
function show(name, i) {
    if (name === 'settings' && screen !== 'settings') settingsFrom = [screen, screen === 'node' ? detail : undefined];
    if ((name === 'node' || name === 'battery' || name === 'eff') && (screen === 'home' || screen === 'map')) backTo = screen;
    else if (name === 'home' || name === 'map') backTo = 'home';
    if (name === 'node') {
        detail = i;
        const id = cfg.cards[i].id;                     /* fresh fault list (EMCY keeps it current meanwhile) */
        if (link && linkState === 'up' && link.getFaults) link.getFaults(id).catch(() => {});
    }
    const leaving = screen;
    screen = name;
    if (leaving === 'map' && searchOpen()) closeSearch();
    document.documentElement.classList.toggle('mapmode', name === 'map');
    if (HAS_MAP && (name === 'map') !== (leaving === 'map')) BoatMap.show(name === 'map');
    $('#btn-map').textContent = name === 'map' ? 'BOAT' : 'MAP';
    $('#btn-map').hidden = !HAS_MAP || !(name === 'home' || name === 'map');
    for (const s of $$('.screen')) s.hidden = s.id !== 'scr-' + name;
    $('#btn-back').hidden = name === 'home' || name === 'map' || (name === 'connect' && !cfg.t2addr && !webTransport);
    $('#btn-settings').hidden = name === 'settings';
    $('#chip').hidden = true;
    const c = cfg.cards[detail];
    $('#title').textContent = name === 'home' || name === 'map' ? cfg.boatName : name === 'node' ? `${c.name} \u00B7 NODE ${c.id}`
        : { battery: 'BATTERY', eff: 'EFFICIENCY', settings: 'SETTINGS', connect: 'T2 LINK' }[name];
    if (name !== 'connect' && window.Native) Native.stopScan();
    if (name === 'settings' && leaving !== 'settings') { draft = clone(cfg.cards); showTab(tab); }
    render();
    if (name === 'home') requestAnimationFrame(layoutHome);
    if (name === 'map') { buildMapCards(); if (planner) renderPlanner(); requestAnimationFrame(mapArea); }   /* the speed or units may have changed in settings */
    applyViews();
}

window.App = {
    back() {
        if (!$('#modal').hidden) return;
        if (screen === 'map' && searchOpen()) { closeSearch(); return; }
        if (screen === 'connect' && !cfg.t2addr) return;
        if (!cfg.t2addr && IN_APP) chooseLink(false);       /* nothing chosen yet: keep looking */
        else if (screen === 'settings' && settingsFrom && settingsFrom[0] !== 'connect') show(settingsFrom[0], settingsFrom[1]);
        else if ((screen === 'node' || screen === 'battery' || screen === 'eff') && backTo === 'map') show('map');
        else if (screen !== 'home') show('home');                  /* also from the map */
    },
    /* the app back in front (opened again, screen switched on) or a hardware key pressed: in
     * use, like a touch. The idle time went on while it was in the background, so it could
     * otherwise come back black (screen sleep) or dimmed (battery saver). */
    /* the logs' file (Android's file screen, MainActivity) */
    fileOpened(text) { effImported(text); },
    fileSaved(ok, msg) { effFileDone(ok, msg); },
    resumed() {
        lastTouch = Date.now();
        if (asleep) wake();
        else if (dimmed) undim();
    },
};

/* the reference levels FIS names for locks */
/* where a waterway's depth comes from: the note names the authority (Amsterdam's passage
 * profiles give a water depth, the AGV's rules the deepest boat allowed) */
const depthSrc = (w) => (!w.deep.rule && /^Amsterdam/.test(w.note || '') ? 'Gemeente Amsterdam'
    : w.deep.rule && /^AGV/.test(w.note || '') ? 'AGV' : 'OpenStreetMap');

const LEVEL_TEXT = { Kanaalpeil: 'the canal level (kanaalpeil)', Meerpeil: 'the lake level (meerpeil)', NAP: 'NAP',
    Boezempeil: 'the boezem level', Polderpeil: 'the polder level', Zomerpeil: 'the summer level', Winterpeil: 'the winter level' };
/* ---- how an opening bridge or a lock is operated (Rijkswaterstaat FIS): phone, VHF, the
 * authority, today's hours, whether it is operated now, notes */
const HOW = { '': '', GEEN: 'no service', VERZ: 'on request', ZELF: 'self-service', BVAF: 'request in advance',
    KONV: 'in convoys', OPEN: 'left open' };
const hhmm = (m) => `${String(Math.floor(m / 60) % 24).padStart(2, '0')}:${String(m % 60).padStart(2, '0')}`;
function bridgeService(b) {
    const i = b.info, now = new Date(), h = waterNet.hoursOn(b, now);
    const howText = (r) => (r.how in HOW ? HOW[r.how] : `FIS code ${r.how}`);
    let today = '', state = '';
    if (h && !h.period) today = 'no service in this period of the year';
    else if (h) {
        /* each window with how and its own note (e.g. "Spitsstremmingen": rush-hour closures) */
        today = h.rules.length ? h.rules.map((r) => `${hhmm(r.from)}\u2013${hhmm(r.to)}${r.how ? ' (' + howText(r) + ')' : ''}` +
            `${r.note ? ' \u2014 ' + r.note : ''}`).join('\n') : 'no service today';
        const m = now.getHours() * 60 + now.getMinutes();
        const cur = h.rules.find((r) => m >= r.from && m < r.to);
        const next = h.rules.find((r) => r.from > m && r.how !== 'GEEN');
        state = cur && cur.how !== 'GEEN' ? `operated now${cur.how ? ' (' + howText(cur) + ')' : ''}, until ${hhmm(cur.to)}` +
            (cur.note ? ` \u2014 note: ${cur.note}` : '')
            : `not operated now${next ? ', next from ' + hhmm(next.from) : ' (no more today)'}`;
    }
    const notes = [i.note, h && h.note].filter((x, k, all) => x && all.indexOf(x) === k);
    return '<div class="kv">' + [['Operated', i.remote ? 'remotely' : ''], ['Phone', i.phone], ['VHF', i.vhf.length ? 'channel ' + i.vhf.join(', ') : ''],
        ['Authority', [i.authority, i.authorityPhone].filter(Boolean).join(', ')], ['Today', today], ['Now', state]]
        .filter((r) => r[1]).map(([k, v]) => `<span>${esc(k)}</span><span>${esc(v)}</span>`).join('') + '</div>' +
        (notes.length ? `<p class="note">${notes.map(esc).join('<br>')}</p>` : '') +
        '<p class="note">Operating times from Rijkswaterstaat (FIS): check them before you go; holidays and works change them.</p>';
}
