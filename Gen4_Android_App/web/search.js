/*
 * search.js -- finding a place on the map by its name, also when it is typed a little wrong.
 *
 *   const ix = new NameIndex()
 *   ix.addNet(waterNet)            waterways, bridges and locks of the routing network (router.js)
 *   ix.addNames(json)              streets, places, lakes, marinas (tools/make_names.py)
 *   ix.find(text, [lon, lat], max) -> [{ name, kind, town, lon, lat, km, edge | bridge | lock }],
 *                                    best first; km: the distance from the point given (or null)
 * kind: 'canal' | 'bridge' | 'lock' | 'water' | 'marina' | 'place' | 'area' | 'street'
 *
 * Matching ignores case, accents, spaces and punctuation ("nieuwemeer" = "Nieuwe Meer"). A
 * name counts when it has the whole text in it, or when each word of the text is in the name or
 * in its town ("kalverstraat amsterdam"). Too few of those (by words: none): the same with some letters wrong,
 * missing or extra (1 from 4 letters, 2 from 8, 3 from 11; never in
 * a number). Better matches first, then nearer.
 */
'use strict';

const ORDINAL = { '1e': 'eerste', '2e': 'tweede', '3e': 'derde', '4e': 'vierde', '5e': 'vijfde' };

class NameIndex {
    constructor() {
        this.ids = new Map();       /* name as compared, spaces kept -> index in the arrays below */
        this.words = []; this.flat = []; this.hits = [];
        this.towns = ['']; this.townFlat = ['']; this.townIds = new Map([['', 0]]);
        this.cells = new Map();     /* streets by 0.01 degree: the town a bridge or canal is in */
    }

    /** a name as it is compared: lower case, no accents or punctuation, words one space apart */
    static norm(s) {
        return String(s || '').normalize('NFKD').toLowerCase().replace(/[\u0300-\u036f'\u2019`]/g, '').replace(/[^a-z0-9]+/g, ' ').trim()
            .split(' ').map((w) => ORDINAL[w] || w).join(' ');
    }
    static slack(len) { return len < 4 ? 0 : len < 8 ? 1 : len < 11 ? 2 : 3; }

    add(name, hit) {
        const w = NameIndex.norm(name);
        if (!w) return;
        let i = this.ids.get(w);
        if (i === undefined) { i = this.words.length; this.ids.set(w, i); this.words.push(w); this.flat.push(w.replace(/ /g, '')); this.hits.push([]); }
        hit.name = name;
        this.hits[i].push(hit);
    }
    townId(t) {
        let i = this.townIds.get(t);
        if (i === undefined) { i = this.towns.length; this.townIds.set(t, i); this.towns.push(t); this.townFlat.push(NameIndex.norm(t).replace(/ /g, '')); }
        return i;
    }

    addNet(net) {
        /* a waterway: its connected stretches of one name, at the middle of the longest */
        const seen = new Uint8Array(net.edges.length);
        for (let k = 0; k < net.edges.length; k++) {
            const name = net.ways[net.edges[k][3]][0];
            if (!name || seen[k]) continue;
            let best = k, m = 0;
            for (const j of net.sameNameRun(k)) { seen[j] = 1; m += net.edges[j][2]; if (net.edges[j][2] > net.edges[best][2]) best = j; }
            const sh = net.shapes[best], p = sh[Math.floor(sh.length / 2)];
            this.add(name, { kind: 'canal', lon: p[0], lat: p[1], town: 0, edge: best, m });
        }
        net.bridges.forEach((b, i) => {
            if (b.name) this.add(b.name, { kind: 'bridge', lon: b.lon, lat: b.lat, town: 0, bridge: i });
            if (b.ref && !NameIndex.norm(b.name).split(' ').includes(NameIndex.norm(b.ref))) this.add('Brug ' + b.ref, { kind: 'bridge', lon: b.lon, lat: b.lat, town: 0, bridge: i, title: b.name });
        });
        net.locks.forEach((l, i) => { if (l.name) this.add(l.name, { kind: 'lock', lon: l.lon, lat: l.lat, town: 0, lock: i }); });
    }

    addNames(j) {
        const KIND = { s: 'street', p: 'place', q: 'area', w: 'water', m: 'marina' }, map = j.towns.map((t) => this.townId(t));
        for (const [name, k, at] of j.items) {
            const kind = KIND[k];
            if (!kind) continue;
            for (let i = 0; i < at.length; i += 3) {
                const lon = at[i + 1] / 1e5, lat = at[i + 2] / 1e5;
                const h = { kind, lon, lat, town: map[at[i]] };
                this.add(name, h);
                if (kind !== 'street' || !h.town) continue;
                const c = Math.floor(lon * 100) * 10000 + Math.floor(lat * 100), l = this.cells.get(c);
                if (l) l.push(h); else this.cells.set(c, [h]);
            }
        }
    }

    /** a matcher for pattern p (a-z0-9): the fewest wrong letters with which p is somewhere in a
     *  text (Myers' bit-parallel search; p: its first 31 letters) */
    static fuzzy(p) {
        p = p.slice(0, 31);
        const m = p.length, peq = new Int32Array(128), top = 1 << (m - 1);
        for (let i = 0; i < m; i++) peq[p.charCodeAt(i)] |= 1 << i;
        return (t) => {
            let pv = -1, mv = 0, score = m, best = m;
            for (let i = 0; i < t.length; i++) {
                const eq = peq[t.charCodeAt(i)], xv = eq | mv, xh = (((eq & pv) + pv) ^ pv) | eq;
                let ph = mv | ~(xh | pv), mh = pv & xh;
                if (ph & top) score++; else if (mh & top) score--;
                ph <<= 1; mh <<= 1;                       /* the match may start anywhere: no carry in */
                pv = mh | ~(xv | ph);
                mv = ph & xv;
                if (score < best) best = score;
            }
            return best;
        };
    }

    find(text, from, max = 30) {
        const q = NameIndex.norm(text), flat = q.replace(/ /g, ''), words = q.split(' ');
        if (flat.length < 2) return [];
        const out = [], taken = new Set();
        const km = (h) => (from ? geoMeters(from, [h.lon, h.lat]) / 1000 : null);
        const KIND_RANK = { canal: 0, lock: 0, water: 0.2, place: 0.2, bridge: 0.5, marina: 0.5, area: 0.8, street: 1 };
        const put = (i, base, okTown) => {
            for (const h of this.hits[i]) {
                if (okTown && !okTown[h.town]) continue;
                const d = km(h);
                out.push({ h, d, score: base + KIND_RANK[h.kind] + (d === null ? 0 : 2.5 * Math.log10(1 + d)) });
            }
            taken.add(i);
        };
        /* how well the text sits in a name: all of it, its start, the start of a word, inside */
        const fit = (i) => {
            const f = this.flat[i], at = f.indexOf(flat);
            return at < 0 ? -1 : f.length === flat.length ? 0 : at === 0 ? 1.5 : (' ' + this.words[i]).includes(' ' + words[0]) ? 2.5 : 4;
        };
        for (let i = 0; i < this.flat.length; i++) { const s = fit(i); if (s >= 0) put(i, s); }
        /* three wrong letters: only in a name with a word that begins the same */
        const near = (i, e, w) => e < 3 || (' ' + this.words[i]).includes(' ' + w[0]);
        const byWords = (slack) => {
            if (words.length < 2) return;
            const pat = words.map((w) => (slack ? NameIndex.fuzzy(w) : (t) => (t.includes(w) ? 0 : 99)));
            const lim = words.map((w) => (slack && !/\d/.test(w) ? NameIndex.slack(w.length) : 0));
            const town = this.townFlat.map((f) => pat.map((p, k) => (f && p(f) <= lim[k])));
            for (let i = 0; i < this.flat.length; i++) {
                if (taken.has(i)) continue;
                let err = 0, hit = false;
                const rest = [];
                pat.forEach((p, k) => { const e = p(this.flat[i]); if (e <= lim[k] && near(i, e, words[k])) { err += e; if (words[k].length > 2) hit = true; } else rest.push(k); });
                if (!hit) continue;                                  /* not only the town, or an "of" */
                if (!rest.length) put(i, 3 + 3 * err);
                else {
                    const okTown = town.map((t) => rest.every((k) => t[k])), before = out.length;
                    put(i, 2 + 3 * err, okTown);
                    if (out.length === before) taken.delete(i);
                }
            }
        };
        byWords(false);
        if (out.length < 8) {
            const lim = /\d/.test(flat) ? 0 : NameIndex.slack(flat.length);
            if (lim) {
                const p = NameIndex.fuzzy(flat);
                for (let i = 0; i < this.flat.length; i++) {
                    if (taken.has(i)) continue;
                    const e = p(this.flat[i]);
                    /* a name of about this length is meant sooner than a long one with it inside */
                    if (e <= lim && near(i, e, flat)) put(i, 3 + 3 * e + Math.min(4, Math.abs(this.flat[i].length - flat.length) / 2));
                }
            }
            if (!out.length) byWords(true);
        }
        out.sort((a, b) => a.score - b.score);
        /* the same thing once: a bridge's points, a canal in pieces, a street's parts */
        const res = [];
        for (const { h, d } of out) {
            const same = h.kind === 'bridge' ? 60 : h.kind === 'canal' || h.kind === 'water' ? 3000 : 300;
            if (res.some((r) => r.kind === h.kind && r.name === (h.title || h.name) && geoMeters([r.lon, r.lat], [h.lon, h.lat]) < same)) continue;
            const r = { ...h, name: h.title || h.name, km: d, town: this.towns[h.town] };
            if (!r.town && r.kind !== 'place') r.town = this.townNear(h.lon, h.lat);
            res.push(r);
            if (res.length >= max) break;
        }
        return res;
    }

    /** the town of the nearest street (about 1 km around): '' without one, or without the names file */
    townNear(lon, lat) {
        const c = Math.cos(lat * Math.PI / 180), cx = Math.floor(lon * 100), cy = Math.floor(lat * 100);
        let best = 0, bd = Infinity;
        for (let x = cx - 1; x <= cx + 1; x++) for (let y = cy - 1; y <= cy + 1; y++) {
            for (const h of this.cells.get(x * 10000 + y) || []) { const dx = (h.lon - lon) * c, dy = h.lat - lat, d = dx * dx + dy * dy; if (d < bd) { bd = d; best = h.town; } }
        }
        return this.towns[best];
    }
}

if (typeof module !== 'undefined') module.exports = { NameIndex };
