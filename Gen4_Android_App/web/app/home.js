/* app/home.js -- the boat drawing and the cards of the home screen.
 * Part of the display's app.js: tools/build_web.py joins web/app/*.js in the order of
 * its APP_PARTS into one script (one scope). */

/* ---------------------------------------------------------------- the boat drawing
 * An SVG (the default, or one loaded in settings > Display). A card points at an element
 * of it by id ("mark"): that element is outlined in the card's state colour, tapping it
 * opens the card's details, and the leader line runs from it to the card. */

const BOAT_KEY = 'boatSvg';
let boatSvgEl = null, boatDirty = true;

/** parse and clean an SVG text (no scripts, no event handlers, no external links) */
function cleanSvg(text) {
    const doc = new DOMParser().parseFromString(text, 'image/svg+xml');
    const svg = doc.documentElement;
    if (!svg || svg.nodeName.toLowerCase() !== 'svg' || doc.querySelector('parsererror')) return null;
    svg.querySelectorAll('script, foreignObject, iframe, object, embed, a').forEach((e) => e.remove());
    for (const el of [svg, ...svg.querySelectorAll('*')]) {
        for (const a of Array.from(el.attributes)) {
            const n = a.name.toLowerCase(), v = a.value.trim().toLowerCase();
            if (n.startsWith('on')) el.removeAttribute(a.name);
            else if ((n === 'href' || n === 'xlink:href') && !v.startsWith('#') && !v.startsWith('data:image/')) el.removeAttribute(a.name);
        }
    }
    return svg;
}
function boatText() { return localStorage.getItem(BOAT_KEY) || DEFAULT_BOAT_SVG; }

/** ids in the drawing a card can point at */
function boatIds() {
    const svg = cleanSvg(boatText());
    if (!svg) return [];
    return Array.from(svg.querySelectorAll('[id]')).filter((e) => !e.closest('defs, clipPath, mask, title') &&
        e.nodeName !== 'svg').map((e) => e.id);
}

const NS = 'http://www.w3.org/2000/svg';
function buildBoat() {
    const wrap = $('#boat-wrap');
    wrap.innerHTML = '';
    let svg = cleanSvg(boatText()) || cleanSvg(DEFAULT_BOAT_SVG);
    svg = document.importNode(svg, true);
    svg.id = 'boat';
    svg.removeAttribute('width'); svg.removeAttribute('height');
    svg.setAttribute('preserveAspectRatio', 'xMidYMid meet');
    wrap.appendChild(svg);
    boatSvgEl = svg;
    cfg.cards.forEach((c, i) => {
        const rt = cardRt[i];
        if (!rt) return;
        rt.mark = null; rt.arrows = null;
        if (!c.mark) return;
        let el = null;
        try { el = svg.querySelector('#' + CSS.escape(c.mark)); } catch (e) { /* bad id */ }
        if (!el) return;
        el.classList.add('mark');
        rt.mark = el;
        if (c.type === 'battery') addSocBars(el, rt);
        let bb;
        try { bb = el.getBBox(); } catch (e) { return; }
        if (!bb.width && !bb.height) return;
        const parent = el.parentNode, tf = el.getAttribute('transform');
        const hit = document.createElementNS(NS, 'rect');
        const pad = Math.max(10, 0.15 * Math.max(bb.width, bb.height));
        hit.setAttribute('x', bb.x - pad); hit.setAttribute('y', bb.y - pad);
        hit.setAttribute('width', bb.width + 2 * pad); hit.setAttribute('height', bb.height + 2 * pad);
        hit.setAttribute('class', 'hitbox');
        if (tf) hit.setAttribute('transform', tf);
        hit.addEventListener('click', () => openCard(i));
        parent.appendChild(hit);
        if (c.type === 'node' && c.bars) {
            const fs = Math.max(24, bb.height * 1.3), cy = bb.y + bb.height / 2 + fs * 0.35;
            rt.arrows = {};
            for (const [side, x, ch] of [['port', bb.x - fs * 0.9, '◀'], ['stbd', bb.x + bb.width + fs * 0.9, '▶']]) {
                const t = document.createElementNS(NS, 'text');
                t.setAttribute('x', x); t.setAttribute('y', cy); t.setAttribute('text-anchor', 'middle');
                t.setAttribute('font-size', fs); t.setAttribute('class', 'arrow');
                if (tf) t.setAttribute('transform', tf);
                t.textContent = ch;
                parent.appendChild(t);
                rt.arrows[side] = t;
            }
        }
    });
    boatDirty = false;
}

/* Charge bars in the battery mark: each of its rectangles (or the mark itself) gets 5
 * segments, filled bottom-up with the state of charge. Muted colours, red at the bottom
 * to green at the top. They sit outside the mark (its state colour would cover them). */
const SEG_COLORS = ['#a9544f', '#b3824a', '#a69a4c', '#6f9a5c', '#4e9369'];
function addSocBars(mark, rt) {
    el_rects: {
        const rects = mark.tagName.toLowerCase() === 'rect' ? [mark] : Array.from(mark.querySelectorAll('rect'));
        if (!rects.length) break el_rects;
        mark.classList.add('batmark');
        const g = document.createElementNS(NS, 'g');
        const tf = mark.tagName.toLowerCase() === 'rect' ? null : mark.getAttribute('transform');
        if (tf) g.setAttribute('transform', tf);
        if (mark.tagName.toLowerCase() === 'rect' && mark.getAttribute('transform')) g.setAttribute('transform', mark.getAttribute('transform'));
        g.style.pointerEvents = 'none';
        rt.segs = SEG_COLORS.map(() => []);
        for (const r of rects) {
            let bb;
            try { bb = r.getBBox(); } catch (e) { continue; }
            if (!bb.width || !bb.height) continue;
            const padX = bb.width * 0.16, padY = bb.height * 0.06, gap = bb.height * 0.035;
            const h = (bb.height - 2 * padY - 4 * gap) / 5;
            for (let k = 0; k < 5; k++) {
                const s = document.createElementNS(NS, 'rect');
                s.setAttribute('x', bb.x + padX); s.setAttribute('width', bb.width - 2 * padX);
                s.setAttribute('y', bb.y + bb.height - padY - (k + 1) * h - k * gap); s.setAttribute('height', h);
                s.setAttribute('rx', Math.min(4, h / 4));
                s.setAttribute('class', 'socseg off');
                s.setAttribute('fill', SEG_COLORS[k]);
                g.appendChild(s);
                rt.segs[k].push(s);
            }
        }
        mark.parentNode.insertBefore(g, mark.nextSibling);
    }
}
/* the drawing's battery bars: grey without live data (the last known charge, as on the card) */
function renderSocBars(rt, b, charging) {
    if (!rt.segs) return;
    const sn = batSnap(), live = sn.live && !!(sn.b.have & 0x20);
    const soc = live ? Math.max(0, Math.min(100, sn.b.soc)) : lastSoc;
    const n = soc === null ? 0 : Math.max(soc > 0 ? 1 : 0, Math.round(soc / 20));
    rt.segs.forEach((list, k) => list.forEach((s) => {
        const cls = 'socseg' + (k < n ? (live ? '' : ' stale') : ' off') + (live && charging && k === n && n < 5 ? ' next' : '');
        if (s.getAttribute('class') !== cls) s.setAttribute('class', cls);
    }));
}

/* leader lines from each mark to its card, staggered so that they don't overlap */
function drawLeaders() {
    const svg = $('#leaders'), base = $('#scr-home').getBoundingClientRect();
    if (!base.width) return;
    const boatRight = $('#boat-wrap').getBoundingClientRect().right - base.left;
    const cardsLeft = $('#cards').getBoundingClientRect().left - base.left;
    let html = '', k = 0;
    const n = cardRt.filter((r) => r && r.mark).length;
    cardRt.forEach((rt, i) => {
        if (!rt || !rt.mark) return;
        const pr = rt.mark.getBoundingClientRect(), cr = rt.el.getBoundingClientRect();
        const x0 = pr.right - base.left + 4, y0 = pr.top + pr.height / 2 - base.top;
        const xm = boatRight + (cardsLeft - boatRight) * (0.25 + 0.5 * (n > 1 ? k / (n - 1) : 0.5));
        /* a card scrolled out of view: the line ends at the top or bottom edge of the list */
        const lr = $('#cards').getBoundingClientRect();
        const y1 = Math.max(lr.top + 8, Math.min(lr.bottom - 8, cr.top + Math.min(36, cr.height / 2))) - base.top;
        html += `<path id="ld-${i}" d="M${x0},${y0} H${xm} V${y1} H${cardsLeft}"/>`;
        k++;
    });
    svg.innerHTML = html;
    cardRt.forEach((rt, i) => { if (rt) rt.leader = $('#ld-' + i); });
}

/* ---------------------------------------------------------------- home screen: cards */

let cardRt = [];                 /* per card: { el, vals: {k: <b>}, bars, mark, arrows, leader, socfill } */
let shownKey = '';

function buildHome() {
    const box = $('#cards');
    box.innerHTML = '';
    const vis = visibleCards();
    shownKey = vis.join();
    cardRt = cfg.cards.map((c, i) => {
        if (!vis[i]) return null;
        const el = document.createElement('article');
        el.className = `card size-${c.size || 2}`;
        const big = c.fields.filter((f) => f.big), small = c.fields.filter((f) => !f.big);
        const defs = DEFS[c.type];
        /* efficiency: energy per distance and range may be the average of earlier runs */
        const avg = (f) => (c.type === 'efficiency' && ['whkm', 'range'].includes(f.k) ? `<em class="avg" data-avg="${f.k}" hidden>(avg)</em>` : '');
        const bar = (f, cls) => cls === 'big' && c.type !== 'node' && f.k === 'soc';
        const v = (f, cls) => `<div class="v ${cls}${bar(f, cls) ? ' withbar' : ''}"><b data-f="${f.k}">--</b><i>${esc(unitText(defs[f.k].unit))}${avg(f)}${f.k === 'sog' ? '<em class="vsign" data-sign hidden></em>' : ''}</i>` +
            `<s>${esc(defs[f.k].label)}</s>${bar(f, cls) ? '<div class="socbar"><div class="socfill"></div></div>' : ''}</div>`;
        const info = c.type === 'charger' && c.fields.some((f) => ['to98', 'at98', 'full'].includes(f.k));
        el.innerHTML = `<div class="banner"></div><header><h2>${esc(c.name)}</h2>` +
            (info ? '<button class="info" aria-label="About the estimates">i</button>' : '') +
            `<span class="chip"></span><span class="src" hidden></span><span class="more">&#x203A;</span></header>` +
            `<div class="row">${big.map((f) => v(f, 'big')).join('')}` +
            (small.length ? `<div class="v small stack">${small.map((f) => `<div><b data-f="${f.k}">--</b><i>${esc(unitText(defs[f.k].unit))}${avg(f)}</i><s>${esc(defs[f.k].label)}</s></div>`).join('')}</div>` : '') +
            `</div>` +
            (c.type === 'node' && c.bars ? `<div class="stripe"><span class="lbl">PORT</span><div class="bars port">${'<span></span>'.repeat(5)}</div>` +
                `<div class="mid"></div><div class="bars stbd">${'<span></span>'.repeat(5)}</div><span class="lbl">STBD</span></div>` : '') +
            (c.type === 'battery' ? '<div class="chg" hidden></div>' : '');
        el.addEventListener('click', (e) => {
            if (e.target.closest('button.info')) { e.stopPropagation(); ask('Charging estimates', CHG_EST_INFO, { no: false }); return; }
            openCard(i);
        });
        box.appendChild(el);
        const vals = {};
        el.querySelectorAll('b[data-f]').forEach((b) => { vals[b.dataset.f] = b; });
        const avgs = {};
        el.querySelectorAll('em[data-avg]').forEach((e) => { avgs[e.dataset.avg] = e; });
        return { el, vals, avgs, socfill: el.querySelector('.socfill'), chg: el.querySelector('.chg'), src: el.querySelector('.src'),
                 bars: c.bars ? { port: el.querySelectorAll('.bars.port span'), stbd: el.querySelectorAll('.bars.stbd span') } : null };
    });
    boatDirty = true;
    /* the drawing's marks, charge bars and arrows belong to these cards: rebuilt with them (a
     * layout loaded from the T2 link rebuilt the cards only, and the drawing stayed with the old) */
    requestAnimationFrame(layoutHome);
}

/* big figures as large as the card allows: first an estimate from the room, then measured: a row
 * whose figures still don't fit (longer than the estimate, a wider small column) is shrunk to fit.
 * Run when the cards are built or resized, and whenever a card's figures change length
 * (fitCheck), so the first real values are sized right as they are drawn. */
function sizeCards() {
    fitQueued = false;
    cardRt.forEach((rt, i) => {
        if (!rt) return;
        const c = cfg.cards[i], el = rt.el;
        const nBig = c.fields.filter((f) => f.big).length || 1;
        const stack = el.querySelector('.v.stack'), row = el.querySelector('.row');
        el.classList.toggle('short', el.clientHeight < 130);      /* squeezed: side labels and the charging line go */
        /* the small figures go only when their column really doesn't fit the card's height */
        el.classList.remove('tight');
        if (stack && row && stack.offsetHeight > row.clientHeight + 1) el.classList.add('tight');
        const w = el.clientWidth - 40 - (stack && !el.classList.contains('tight') ? stack.offsetWidth + 20 : 0);
        /* the room the figures really have: the row (below the title or the fault banner) */
        const h = row ? row.clientHeight : el.clientHeight - 40;
        let big = Math.max(20, Math.min(h * 0.62, w / (nBig * 3.6), 120));
        el.style.setProperty('--big', big.toFixed(0) + 'px');
        if (!row) return;
        for (let k = 0; k < 3; k++) {                             /* measured: shrink until it fits */
            const fw = row.clientWidth / Math.max(row.scrollWidth, 1), fh = row.clientHeight / Math.max(row.scrollHeight, 1);
            const f = Math.min(fw, fh);
            if (f >= 0.999 || big <= 20) break;
            big = Math.max(20, Math.floor(big * f * 0.97));
            el.style.setProperty('--big', big + 'px');
        }
    });
}
/* a card's figures changed length (the first values, "--" to "1520", a sign): size again, once per frame */
let fitQueued = false;
function fitCheck(rt) {
    let sig = '';
    for (const k in rt.vals) sig += rt.vals[k].textContent.length + ',';
    if (sig === rt.fitSig) return;
    rt.fitSig = sig;
    if (!fitQueued) { fitQueued = true; requestAnimationFrame(sizeCards); }
}

function layoutHome() {
    $('#cards').classList.toggle('scroll', cfg.cardFit === 'scroll');
    if (boatDirty) buildBoat();
    sizeCards();
    drawLeaders();
}

function faultBanner(id) {
    const f = (link && link.faults.get(id)) || [];
    if (!f.length) return '';
    const worst = f.slice().sort((a, b) => faultInfo(b).level - faultInfo(a).level)[0];
    return '⚠  ' + faultInfo(worst).message + (f.length > 1 ? `  (+${f.length - 1})` : '');
}

/* where a card's data comes from: CAN (the T2 link's buses) or UDP (the WatchMon's WiFi) */
function showSrc(rt, txt) {
    if (rt.src.hidden !== !txt) rt.src.hidden = !txt;
    if (txt && rt.src.textContent !== txt) rt.src.textContent = txt;
}
function showState(rt, st, banner) {
    stateClass(rt.el, st); stateClass(rt.mark, st); stateClass(rt.leader, st);
    const chip = rt.el.querySelector('.chip');
    if (chip.textContent !== CHIP[st]) chip.textContent = CHIP[st];
    const b = rt.el.querySelector('.banner');
    if (b.classList.contains('on') !== !!banner) requestAnimationFrame(sizeCards);
    b.classList.toggle('on', !!banner);
    if (banner && b.textContent !== banner) b.textContent = banner;
}

function renderHome() {
    if (visibleCards().join() !== shownKey) buildHome();
    cfg.cards.forEach((c, i) => {
        const rt = cardRt[i];
        if (!rt) return;
        if (c.type === 'node') {
            const st = nodeState(c.id);
            showState(rt, st, st === 'nolink' ? '' : faultBanner(c.id));
            showSrc(rt, ['on', 'warn', 'fault', 'other'].includes(st) ? 'CAN' : '');
            for (const f of c.fields) { const r = nodeValue(c, f.k); setB(rt.vals[f.k], r.text, r.fresh); }
            fitCheck(rt);
            if (rt.bars) {
                const pct = barsPct(c);
                const n = Math.abs(pct) < 1 ? 0 : Math.min(5, Math.ceil(Math.abs(pct) / 20));
                const toStbd = (pct > 0) !== !!c.invert;
                for (const side of ['port', 'stbd']) {
                    const on = n && (side === 'stbd') === toStbd;
                    rt.bars[side].forEach((s, k) => { s.className = on && k < n ? 'b' + k : ''; });
                    if (rt.arrows) rt.arrows[side].classList.toggle('on', !!on);
                }
            }
            return;
        }
        if (c.type === 'efficiency') {
            /* green only while the figures come from the current run; grey for the logged average */
            showState(rt, linkState !== 'up' ? 'nolink' : effLive() ? 'on' : 'off', '');
            rt.el.querySelector('.chip').hidden = true;          /* calculated: no device state to show */
            for (const f of c.fields) {
                const r = effValue(f.k), a = rt.avgs[f.k];
                setB(rt.vals[f.k], r.text, r.fresh);
                if (a && a.hidden === r.avg) a.hidden = !r.avg;
            }
            fitCheck(rt);
            return;
        }
        if (c.type === 'charger') {
            const st = chgCardState(), b = link && link.bms, up = linkState === 'up';
            const tcWarn = chargerState() === 'warn', vicErr = up && vicOn(b) && b.vicError;
            showState(rt, st, tcWarn ? '\u26A0  Charger: ' + chargerFaultText(b.chgStatus)
                : vicErr ? `\u26A0  12 V charger: error ${b.vicError} (VictronConnect shows what it means)` : '');
            showSrc(rt, up ? [chargerOn(b) ? 'CAN' : '', vicOn(b) ? 'BLE' : ''].filter(Boolean).join(' \u00B7 ') : '');
            for (const f of c.fields) { const r = chgValue(f.k); setB(rt.vals[f.k], r.text, r.fresh); }
            fitCheck(rt);
            if (rt.socfill) {
                const soc = b && (b.have & 0x20) ? Math.max(0, Math.min(100, b.soc)) : 0;
                rt.socfill.style.height = soc + '%';
            }
            return;
        }
        /* battery */
        const st = bmsState(), b = link && link.bms;
        let alert = '';
        if (st === 'fault') alert = '⚠  Battery not OK (BMS critical)';
        else if (st === 'warn' && chargerOn(b) && (b.chgStatus & CHG_FAULTS)) alert = '⚠  Charger: ' + chargerFaultText(b.chgStatus);
        else if (st === 'warn') alert = '⚠  ' + ((b.ctrl[2] & 0x04) ? 'Discharge limited by the BMS' : 'Charging limited by the BMS');
        showState(rt, st, alert);
        showSrc(rt, linkState === 'up' && b && b.present ? (b.proto === 3 ? 'UDP' : 'CAN') : '');
        for (const f of c.fields) { const r = batValue(f.k); setB(rt.vals[f.k], r.text, r.fresh); }
        fitCheck(rt);
        if (rt.socfill) {                    /* without live data: the last known charge, grey */
            const r = batValue('soc'), soc = lastSoc === null ? 0 : Math.max(0, Math.min(100, lastSoc));
            rt.socfill.style.height = soc + '%';
            rt.socfill.style.background = !r.fresh ? 'var(--dim)' : soc < 20 ? 'var(--fault)' : soc < 40 ? 'var(--warn)' : 'var(--ok)';
        }
        renderSocBars(rt, b, chargerOn(b) && b.chgA > 0.2);
        const cl = rt.chg;
        if (chargerOn(b) && linkState === 'up') {
            const bad = b.chgStatus & CHG_FAULTS;
            const txt = bad ? `Charger: ${chargerFaultText(b.chgStatus)}`
                : b.chgA > 0.2 ? `⚡ Charging ${b.chgA.toFixed(1)} A at ${b.chgV.toFixed(1)} V` +
                  (b.chgFlags & CHG_FLAG.COMMAND ? `  \u00B7  BMS allows ${b.chgMaxV.toFixed(1)} V, ${b.chgMaxA.toFixed(1)} A` : '')
                : `Charger connected, not charging (${b.chgV.toFixed(1)} V)`;
            if (cl.textContent !== txt) cl.textContent = txt;
            cl.classList.toggle('warn', !!bad);
            cl.hidden = false;
        } else cl.hidden = true;
    });
}

function openCard(i) {
    const c = cfg.cards[i];
    if (!c) return;
    if (c.type === 'efficiency') show('eff');
    else if (c.type !== 'node') show('battery'); else show('node', i);
}
