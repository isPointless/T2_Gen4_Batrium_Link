/*
 * router.js -- shortest route over the waterways (tools/make_waterways.py makes the
 * networks): A* on the junctions, one-way stretches only in their direction.
 *
 *   const net = new WaterNet([json, ...])          one or more networks (regions), joined
 *                                                  where they share a point
 *   net.route([lon, lat], [lon, lat]) -> { coords, meters, names, startOff, endOff } or null
 *   net.routeVia([[lon, lat], ...])   -> the same through all points in order, plus legs[]
 *   WaterNet.along(route, [lon, lat]) -> { left, off }: metres left from the nearest point
 *   net.issues(route, boat)           -> where the boat ({ draft, deep, beam, air } in m) doesn't
 *                                        fit, as far as the data says (depth, width, bridges)
 *   net.alternatives(points, boat)    -> the shortest route and, when the boat doesn't fit
 *                                        it, the shortest one that avoids those places
 *   net.stats(route)                  -> bridges passed, lowest known clearance, unknown ones,
 *                                        narrowest and shallowest known stretch, and how much
 *                                        of the way has a known depth
 *   net.overrides                     -> Map "lonE6,latE6" -> clearance (m) the user entered
 * Bridges: OSM bridges over the water, with Rijkswaterstaat FIS openings (clearance above
 * the reference level, width, movable; tools/make_waterways.py). A bridge lets the boat
 * through when one of its openings does: a movable one (it opens) or a fixed one that is
 * high and wide enough. Unknown clearances don't stop a route (they are counted in stats).
 * route() and routeVia() take { blocked: (edge) => bool } to avoid stretches; a route
 * lists the stretches it uses (edges).
 *
 * Start and end snap onto the nearest point *along* a waterway (not only its junctions),
 * within the largest connected part of the network that has one nearby: small loose
 * pieces (OSM waterways that stop short of the next one) don't capture a tap.
 */
'use strict';

function geoMeters(a, b) {
    const r = 6371000, la1 = a[1] * Math.PI / 180, la2 = b[1] * Math.PI / 180;
    const d = Math.sin((la2 - la1) / 2) ** 2 + Math.cos(la1) * Math.cos(la2) * Math.sin((b[0] - a[0]) * Math.PI / 360) ** 2;
    return 2 * r * Math.asin(Math.sqrt(d));
}

class WaterNet {
    constructor(jsons) {
        const list = Array.isArray(jsons) ? jsons : [jsons];
        /* join the networks: the same point (1e-6 degrees) is the same node */
        const keyOf = new Map(), lon = [], lat = [], edges = [], ways = [], bridges = [], locks = [];
        this.optimes = {};                       /* operating times of bridges, by FIS id */
        for (const j of list) {
            const map = new Int32Array(j.nodes.length / 2);
            for (let i = 0; i < map.length; i++) {
                const k = j.nodes[2 * i] + ',' + j.nodes[2 * i + 1];
                let id = keyOf.get(k);
                if (id === undefined) { id = lon.length; keyOf.set(k, id); lon.push(j.nodes[2 * i] / 1e6); lat.push(j.nodes[2 * i + 1] / 1e6); }
                map[i] = id;
            }
            const w0 = ways.length, e0 = edges.length;
            ways.push(...j.ways);
            for (const e of j.edges) edges.push([map[e[0]], map[e[1]], e[2], e[3] + w0, e[4], e[5]]);
            Object.assign(this.optimes, j.optimes || {});
            for (const b of j.bridges || []) {
                const clr = b[5] === undefined ? null : b[5], width = b[6] === undefined ? null : b[6];
                /* the openings (FIS); older files and OSM bridges: one, from the summary */
                const openings = Array.isArray(b[9]) && b[9].length
                    ? b[9].map((o) => ({ clr: o[0] === undefined ? null : o[0], width: o[1] === undefined ? null : o[1], movable: !!o[2], other: o[3] === undefined ? null : o[3] }))
                    : [{ clr, width, movable: !!b[7], other: null }];
                bridges.push({ key: b[0] + ',' + b[1], lon: b[0] / 1e6, lat: b[1] / 1e6, edge: b[2] + e0, name: b[3] || '', ref: b[4] || '',
                    clr, width, movable: openings.some((o) => o.movable), src: b[8] || 'osm', openings, level: b[10] || '',
                    info: Array.isArray(b[11]) ? { phone: b[11][0], vhf: b[11][1] || [], remote: !!b[11][2], note: b[11][3],
                        times: b[11][4], authority: b[11][5], authorityPhone: b[11][6] } : null });
            }
            /* locks (FIS, files since 1.5.5): the stretches through them (a stretch per chamber,
             * often), their service like a bridge's, and per chamber its length, gate width and
             * depth over the sill (m, null = unknown) */
            for (const l of j.locks || []) {
                const n = (v) => (v === undefined || v === null ? null : v);
                locks.push({ lon: l[0] / 1e6, lat: l[1] / 1e6, edges: (Array.isArray(l[2]) ? l[2] : [l[2]]).map((k) => k + e0), name: l[3] || '',
                    info: Array.isArray(l[4]) ? { phone: l[4][0], vhf: l[4][1] || [], remote: !!l[4][2], note: l[4][3],
                        times: l[4][4], authority: l[4][5], authorityPhone: l[4][6] } : null,
                    chambers: (l[5] || []).map((c) => ({ length: n(c[0]), width: n(c[1]), depth: n(c[2]) })), level: l[6] || '' });
            }
        }
        this.ways = ways;
        this.bridges = bridges;
        this.locks = locks;
        this.edgeLocks = new Map();
        locks.forEach((l, i) => l.edges.forEach((k) => { if (!this.edgeLocks.has(k)) this.edgeLocks.set(k, []); this.edgeLocks.get(k).push(i); }));
        this.overrides = new Map();
        this.edgeBridges = new Map();
        bridges.forEach((b, i) => { if (!this.edgeBridges.has(b.edge)) this.edgeBridges.set(b.edge, []); this.edgeBridges.get(b.edge).push(i); });
        /* limits per waterway in metres (NaN = unknown): [width, depth, maxheight, maxdraft, maxbeam,
         * maxlength, alt] (maxbeam, maxlength, alt: a local rule's, files since 1.5.5; alt = another
         * set of limits a boat may meet instead: [maxdraft, maxlength, maxbeam]) */
        this.limits = ways.map((w) => [WaterNet.len(w[3]), WaterNet.len(w[4]), WaterNet.len(w[5]), WaterNet.len(w[6]),
            WaterNet.len(w[8]), WaterNet.len(w[9]), Array.isArray(w[11]) ? w[11].map(WaterNet.len) : null]);
        this.date = list.map((j) => j.date).filter(Boolean).sort()[0] || '';
        this.n = lon.length;
        this.lon = Float64Array.from(lon); this.lat = Float64Array.from(lat);
        this.edges = edges;
        const adj = Array.from({ length: this.n }, () => []);
        edges.forEach((e, k) => {
            if (e[4] !== 2) adj[e[0]].push(k, 1);
            if (e[4] !== 1) adj[e[1]].push(k, 0);
        });
        this.adj = adj;
        /* connected parts (ignoring direction) and their sizes */
        const comp = new Int32Array(this.n).fill(-1), size = [];
        for (let i = 0; i < this.n; i++) {
            if (comp[i] >= 0) continue;
            const c = size.length, st = [i];
            let k = 0;
            comp[i] = c;
            while (st.length) {
                const x = st.pop(); k++;
                const l = adj[x];
                for (let q = 0; q < l.length; q += 2) { const e = edges[l[q]], y = e[0] === x ? e[1] : e[0]; if (comp[y] < 0) { comp[y] = c; st.push(y); } }
                for (const ek of this.inEdges(x)) { const e = edges[ek], y = e[0] === x ? e[1] : e[0]; if (comp[y] < 0) { comp[y] = c; st.push(y); } }
            }
            size.push(k);
        }
        this.comp = comp; this.compSize = size;
        /* the shape of every edge, once, for snapping and drawing */
        this.shapes = edges.map((e, k) => this.shapeOf(k));
    }

    /* edges arriving at x that can't be left from x (one-way towards x): for the parts */
    inEdges(x) {
        if (!this._in) {
            this._in = Array.from({ length: this.n }, () => []);
            this.edges.forEach((e, k) => { if (e[4] === 1) this._in[e[1]].push(k); if (e[4] === 2) this._in[e[0]].push(k); });
        }
        return this._in[x];
    }

    /** a bridge name to compare: without a bracketed part ("Pesthuysbrug (Brug 181)", FIS adds
     *  the number) and case */
    static bridgeName(n) { return (n || '').replace(/\s*\([^)]*\)/g, '').trim().toLowerCase(); }

    /** two points of one bridge (the same name within 50 m): counted once */
    static sameBridge(a, b) {
        if (a === b) return true;
        const n = WaterNet.bridgeName(a.name);
        return !!n && n === WaterNet.bridgeName(b.name) && geoMeters([a.lon, a.lat], [b.lon, b.lat]) < 50;
    }

    /** a length tag ("1.5", "1,5 m", "2.40") in metres; NaN when unknown or not in metres */
    static len(v) {
        if (v === undefined || v === null || v === '') return NaN;
        const m = /^\s*(\d+(?:[.,]\d+)?)\s*(m)?\s*$/i.exec(String(v));
        return m ? parseFloat(m[1].replace(',', '.')) : NaN;
    }

    /** a bridge's openings as the planner uses them: the user's own clearance replaces the
     *  fixed openings' (or is a fixed opening of its own when all of them open) */
    openingsOf(b) {
        if (!this.overrides.has(b.key)) return b.openings;
        const u = +this.overrides.get(b.key);
        if (!b.openings.some((o) => !o.movable)) return [...b.openings, { clr: u, width: null, movable: false, other: null, user: true }];
        return b.openings.map((o) => (o.movable ? o : { ...o, clr: u, user: true }));
    }

    /** a bridge's clearance in m: the highest fixed opening (the user's own value first); null unknown */
    clearance(b) {
        let c = null;
        for (const o of this.openingsOf(b)) if (!o.movable && o.clr !== null && (c === null || o.clr > c)) c = o.clr;
        return c;
    }

    /** whether the boat gets through bridge b: null, or { kind: 'bridge' | 'bridgewidth', limit } */
    bridgeIssue(b, boat) {
        const os = this.openingsOf(b);
        const high = (o) => o.movable || o.clr === null || !(boat.air > 0) || o.clr >= boat.air;
        const wide = (o) => o.width === null || !(boat.beam > 0) || o.width >= boat.beam;
        if (os.some((o) => high(o) && wide(o))) return null;
        if (!os.some(high)) return { kind: 'bridge', limit: Math.max(...os.map((o) => o.clr)) };
        return { kind: 'bridgewidth', limit: Math.max(...os.filter(high).map((o) => o.width)) };
    }

    /** the points of the same bridge (OSM often has one per carriageway or crossing):
     *  sameBridge (unnamed: within 15 m) */
    twins(i) {
        const b = this.bridges[i], out = [];
        this.bridges.forEach((x, k) => {
            if (b.name ? WaterNet.sameBridge(x, b) : !x.name && geoMeters([x.lon, x.lat], [b.lon, b.lat]) < 15) out.push(k);
        });
        return out;
    }

    /** why the boat doesn't fit a lock (no chamber wide and deep enough), or null (fits or
     *  unknown): { kind: 'lockwidth' | 'lockdepth', limit } */
    lockIssue(l, boat) {
        const ch = l.chambers;
        if (!ch.length) return null;
        const wideOk = (c) => !(boat.beam > 0 && c.width !== null && c.width < boat.beam);
        const deep = boat.deep || boat.draft;   /* a depth needs the draft and room under the keel */
        const deepOk = (c) => !(deep > 0 && c.depth !== null && c.depth < deep);
        const longOk = (c) => !(boat.length > 0 && c.length !== null && c.length < boat.length);
        if (ch.some((c) => wideOk(c) && deepOk(c) && longOk(c))) return null;
        const max = (f) => Math.max(...ch.map((c) => (c[f] === null ? -1 : c[f])));
        return !ch.some(wideOk) ? { kind: 'lockwidth', limit: max('width') } : !ch.some(longOk) ? { kind: 'locklength', limit: max('length') }
            : { kind: 'lockdepth', limit: max('depth') };
    }

    /** the nearest lock within max metres of p: index or -1 */
    nearestLock(p, max) {
        let best = -1, bd = max;
        this.locks.forEach((l, i) => { const d = geoMeters(p, [l.lon, l.lat]); if (d < bd) { bd = d; best = i; } });
        return best;
    }

    /** the depth of a waterway entry as the user sees it, one figure from what the data has: the
     *  water depth, or the deepest boat an authority allows there (or the smaller when both are
     *  known): { m, rule } (rule: it is the allowed one, the room under the keel already in it),
     *  or null when neither is known */
    depthOf(way) {
        const depth = this.limits[way][1], maxdraft = this.limits[way][3];
        if (!(depth > 0) && !(maxdraft > 0)) return null;
        const rule = !(depth > 0) || (maxdraft > 0 && maxdraft < depth);
        return { m: rule ? maxdraft : depth, rule };
    }

    /** reasons the boat may not fit through edge k ([] = fine or unknown) */
    edgeIssues(k, boat) {
        const [width, depth, height, maxdraft] = this.limits[this.edges[k][3]], out = [];
        for (const i of this.edgeBridges.get(k) || []) {
            const x = this.bridgeIssue(this.bridges[i], boat);
            if (x) out.push({ ...x, bridge: i });
        }
        for (const i of this.edgeLocks.get(k) || []) {
            const x = this.lockIssue(this.locks[i], boat);
            if (x) out.push({ ...x, lock: i });
        }
        /* a water depth: the draft and room under the keel (boat.deep); a draft limit (a rule: the
         * most a boat may draw, the room already in it): the draft alone */
        const deep = boat.deep || boat.draft;
        if (deep > 0 && depth > 0 && depth < deep) out.push({ kind: 'depth', limit: depth });
        /* a rule's boat limits: draft, beam, length; met by its other set (alt) instead is fine too */
        const [, , , , maxbeam, maxlength, alt] = this.limits[this.edges[k][3]], rule = [];
        if (boat.draft > 0 && maxdraft > 0 && maxdraft < boat.draft) rule.push({ kind: 'draft', limit: maxdraft });
        if (boat.beam > 0 && maxbeam > 0 && maxbeam < boat.beam) rule.push({ kind: 'beam', limit: maxbeam });
        if (boat.length > 0 && maxlength > 0 && maxlength < boat.length) rule.push({ kind: 'length', limit: maxlength });
        const fits = (v, lim) => !(v > 0 && lim > 0 && lim < v);
        if (rule.length && !(alt && fits(boat.draft, alt[0]) && fits(boat.length, alt[1]) && fits(boat.beam, alt[2]))) out.push(...rule);
        if (boat.beam > 0 && width > 0 && width < boat.beam) out.push({ kind: 'width', limit: width });
        if (boat.air > 0 && height > 0 && height < boat.air) out.push({ kind: 'height', limit: height });
        return out;
    }

    /** stretches of a route where the boat may not fit: [{ name, kind, limit, point }] */
    issues(route, boat) {
        const out = [], seen = new Set(), seenB = [];
        for (const k of route.edges || []) {
            for (const x of this.edgeIssues(k, boat)) {
                const b = x.bridge !== undefined ? this.bridges[x.bridge] : x.lock !== undefined ? this.locks[x.lock] : null;
                const name = b ? (b.name || (x.lock !== undefined ? 'lock' : 'bridge')) : this.ways[this.edges[k][3]][0] || 'unnamed waterway';
                if (x.lock !== undefined) {                               /* a lock once */
                    if (seen.has('lock' + x.lock)) continue;
                    seen.add('lock' + x.lock);
                } else if (b) {                                           /* one bridge's points once */
                    if (seenB.some((y) => WaterNet.sameBridge(y, b))) continue;
                    seenB.push(b);
                } else {
                    const what = name + (x.kind === 'draft' ? 'depth' : x.kind);     /* one depth to the user */
                    if (seen.has(what)) continue;
                    seen.add(what);
                }
                const sh = this.shapes[k];
                out.push({ name, kind: x.kind, limit: x.limit, point: b ? [b.lon, b.lat] : sh[Math.floor(sh.length / 2)], bridge: x.bridge, lock: x.lock });
            }
        }
        return out;
    }

    /** what a route passes: bridges (fixed/movable, lowest known clearance, unknown), the
     *  narrowest and shallowest known stretch (depthOf), and the part of the way (0..1) whose
     *  depth is known */
    stats(route) {
        const seen = [], st = { bridges: 0, movable: 0, unknown: 0, low: null, narrow: null, shallow: null, depthKnown: 0, locks: [] };
        let all = 0, known = 0;
        for (const k of route.edges || []) {
            for (const i of this.edgeLocks.get(k) || []) if (!st.locks.includes(i)) st.locks.push(i);   /* in route order */
            for (const i of this.edgeBridges.get(k) || []) {
                const b = this.bridges[i];
                if (seen.some((y) => WaterNet.sameBridge(y, b))) continue;
                seen.push(b);
                st.bridges++;
                if (b.movable) { st.movable++; continue; }              /* it opens: no limit */
                const c = this.clearance(b);
                if (c === null) st.unknown++;
                else if (!st.low || c < st.low.m) st.low = { m: c, name: b.name || 'bridge', lon: b.lon, lat: b.lat };
                const w = Math.max(...this.openingsOf(b).map((o) => (o.width === null ? -1 : o.width)));
                if (w >= 0 && (!st.narrow || w < st.narrow.m)) st.narrow = { m: w, name: b.name || 'bridge', lon: b.lon, lat: b.lat };
            }
            const way = this.edges[k][3], width = this.limits[way][0], d = this.depthOf(way), wname = this.ways[this.edges[k][3]][0] || 'unnamed waterway';
            if (width > 0 && (!st.narrow || width < st.narrow.m)) { const sh = this.shapes[k]; st.narrow = { m: width, name: wname, lon: sh[0][0], lat: sh[0][1] }; }
            all += this.edges[k][2];
            if (!d) continue;
            known += this.edges[k][2];
            if (!st.shallow || d.m < st.shallow.m) { const sh = this.shapes[k]; st.shallow = { m: d.m, name: wname, lon: sh[0][0], lat: sh[0][1] }; }
        }
        st.depthKnown = all > 0 ? known / all : 0;
        return st;
    }

    /** the nearest bridge within max metres of p: index or -1 */
    nearestBridge(p, max) {
        let best = -1, bd = max;
        this.bridges.forEach((b, i) => { const d = geoMeters(p, [b.lon, b.lat]); if (d < bd) { bd = d; best = i; } });
        return best;
    }

    /** what is known of a waterway (by the stretch nearest p within max metres) */
    waterwayAt(p, max) {
        const s = this.snap(p);
        return !s || s.meters > max ? null : this.waterwayOf(s.edge);
    }

    /** what is known of the waterway that stretch edge is on */
    waterwayOf(edge) {
        const w = this.edges[edge][3], name = this.ways[w][0];
        const ks = name ? this.sameNameRun(edge) : [edge];
        let minLon = 180, minLat = 90, maxLon = -180, maxLat = -90, length = 0, oneway = false;
        const seen = [];                                     /* bridges, each once (not its points) */
        for (const k of ks) {
            for (const q of this.shapes[k]) { minLon = Math.min(minLon, q[0]); maxLon = Math.max(maxLon, q[0]); minLat = Math.min(minLat, q[1]); maxLat = Math.max(maxLat, q[1]); }
            length += this.edges[k][2];
            if (this.edges[k][4]) oneway = true;
            for (const i of this.edgeBridges.get(k) || []) {
                const b = this.bridges[i];
                if (!seen.some((y) => WaterNet.sameBridge(y, b))) seen.push(b);
            }
        }
        const [, cemt, maxspeed, width, depth, height, maxdraft, speedRule, maxbeam, maxlength, note, alt, level] = this.ways[w];
        return { name: name || '', cemt, maxspeed, speedRule: speedRule || '', width, depth, height, maxdraft, length, oneway, bridges: seen.length,
                 deep: this.depthOf(w), maxbeam: maxbeam || '', maxlength: maxlength || '', note: note || '', alt: Array.isArray(alt) ? alt : null, level: level || '',
                 bounds: [minLon, minLat, maxLon, maxLat], edges: ks };
    }

    /** the stretches of the waterway edge k is on: those with its name that connect to it
     *  (stretch to stretch at junctions), not every waterway of that name in the country */
    sameNameRun(k) {
        if (!this._atNode) {
            this._atNode = Array.from({ length: this.n }, () => []);
            this.edges.forEach((e, i) => { this._atNode[e[0]].push(i); this._atNode[e[1]].push(i); });
        }
        const name = this.ways[this.edges[k][3]][0], seen = new Set([k]), todo = [k];
        while (todo.length) {
            const e = this.edges[todo.pop()];
            for (const x of [e[0], e[1]]) for (const j of this._atNode[x]) {
                if (!seen.has(j) && this.ways[this.edges[j][3]][0] === name) { seen.add(j); todo.push(j); }
            }
        }
        return [...seen];
    }

    /** a bridge's operating hours on a date: { rules: [{ from, to, how, note }], note, period } or
     *  null when unknown. from / to: minutes of the day. */
    hoursOn(b, date) {
        const t = b.info && b.info.times ? this.optimes[b.info.times] : null;
        if (!t) return null;
        const md = String(date.getMonth() + 1).padStart(2, '0') + String(date.getDate()).padStart(2, '0');
        const day = 1 << ((date.getDay() + 6) % 7);                 /* Monday bit 0 */
        const p = t[1].find((x) => (x[0] <= x[1] ? md >= x[0] && md <= x[1] : md >= x[0] || md <= x[1]));
        if (!p) return { rules: [], note: t[0], period: null };
        return { rules: p[2].filter((r) => r[0] & day).map((r) => ({ from: r[1], to: r[2], how: r[3], note: r[4] }))
            .sort((a, c) => a.from - c.from), note: t[0], period: [p[0], p[1]] };
    }

    /** a filter for route(): avoid what the boat doesn't fit through */
    blockerFor(boat) { return (k) => this.edgeIssues(k, boat).length > 0; }

    /** the shortest route through the points and, when the boat doesn't fit somewhere on it,
     *  the shortest that avoids every such stretch: [{ route, issues, fits }], the shortest
     *  first; null when there is no way at all ({ failedLeg } as from routeVia) */
    alternatives(points, boat) {
        const r = this.routeVia(points);
        if (!r || r.failedLeg) return r;
        const out = [{ route: r, issues: this.issues(r, boat), kind: 'shortest' }];
        if (out[0].issues.length) {
            const s = this.routeVia(points, { blocked: this.blockerFor(boat) });
            if (s && !s.failedLeg) out.push({ route: s, issues: this.issues(s, boat), kind: 'fits' });
        }
        return out;
    }

    shapeOf(k) {
        const [a, b, , , , steps] = this.edges[k];
        const pts = [[this.lon[a], this.lat[a]]];
        let x = Math.round(this.lon[a] * 1e6), y = Math.round(this.lat[a] * 1e6);
        for (let i = 0; i < steps.length; i += 2) { x += steps[i]; y += steps[i + 1]; pts.push([x / 1e6, y / 1e6]); }
        pts.push([this.lon[b], this.lat[b]]);
        return pts;
    }

    /* a grid of all segments (cells of GRID degrees), built once: snapping only looks nearby */
    grid() {
        if (this._grid) return this._grid;
        const G = WaterNet.GRID, g = new Map();
        this.shapes.forEach((sh, k) => {
            for (let i = 1; i < sh.length; i++) {
                const x0 = Math.floor(Math.min(sh[i - 1][0], sh[i][0]) / G), x1 = Math.floor(Math.max(sh[i - 1][0], sh[i][0]) / G);
                const y0 = Math.floor(Math.min(sh[i - 1][1], sh[i][1]) / G), y1 = Math.floor(Math.max(sh[i - 1][1], sh[i][1]) / G);
                for (let x = x0; x <= x1; x++) for (let y = y0; y <= y1; y++) {
                    const key = x + ',' + y;
                    let l = g.get(key);
                    if (!l) g.set(key, (l = []));
                    l.push(k, i);
                }
            }
        });
        return (this._grid = g);
    }

    /** the nearest point on any edge: { edge, seg, t, point, meters, along } (along = metres from the edge's start) */
    snap(p) {
        const c = Math.cos(p[1] * Math.PI / 180), M = 111320, G = WaterNet.GRID, g = this.grid();
        const cx = Math.floor(p[0] / G), cy = Math.floor(p[1] / G), cellM = G * M * c;   /* the narrower side */
        const cand = [], seen = new Set();
        const dist = (k, i) => {
            const sh = this.shapes[k];
            const ax = (sh[i - 1][0] - p[0]) * c, ay = sh[i - 1][1] - p[1], bx = (sh[i][0] - p[0]) * c, by = sh[i][1] - p[1];
            const dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
            const t = l2 ? Math.max(0, Math.min(1, -(ax * dx + ay * dy) / l2)) : 0;
            const qx = ax + t * dx, qy = ay + t * dy;
            return [Math.sqrt(qx * qx + qy * qy) * M, k, i, t];
        };
        /* rings of cells outward until nothing closer than what is needed can be further out:
         * the nearest point, and everything within 3x its distance + 50 m (for the part rule) */
        let need = Infinity;
        for (let r = 0; r < 400; r++) {
            for (let x = cx - r; x <= cx + r; x++) for (let y = cy - r; y <= cy + r; y++) {
                if (Math.max(Math.abs(x - cx), Math.abs(y - cy)) !== r) continue;
                const l = g.get(x + ',' + y);
                if (!l) continue;
                for (let q = 0; q < l.length; q += 2) {
                    const key = l[q] * 65536 + l[q + 1];
                    if (seen.has(key)) continue;
                    seen.add(key);
                    const d = dist(l[q], l[q + 1]);
                    cand.push(d);
                    if (d[0] * 3 + 50 < need) need = d[0] * 3 + 50;
                }
            }
            if (cand.length && r * cellM > need) break;
        }
        if (!cand.length) return null;
        cand.sort((x, y) => x[0] - y[0]);
        /* prefer a large connected part: the nearest point of the largest part within
         * 3x the distance of the very nearest (+50 m) */
        const near = cand[0][0], lim = near * 3 + 50;
        let best = cand[0];
        for (const x of cand) {
            if (x[0] > lim) break;
            if (this.compSize[this.comp[this.edges[x[1]][0]]] > this.compSize[this.comp[this.edges[best[1]][0]]]) best = x;
        }
        const [d, k, i, t] = best, sh = this.shapes[k];
        const point = [sh[i - 1][0] + t * (sh[i][0] - sh[i - 1][0]), sh[i - 1][1] + t * (sh[i][1] - sh[i - 1][1])];
        let along = 0;
        for (let q = 1; q < i; q++) along += geoMeters(sh[q - 1], sh[q]);
        along += geoMeters(sh[i - 1], point);
        return { edge: k, seg: i, point, meters: d, along: Math.min(along, this.edges[k][2]) };
    }

    route(from, to, opts = {}) {
        const blocked = opts.blocked || (() => false);
        const s = this.snap(from), t = this.snap(to);
        if (!s || !t) return null;
        const es = this.edges[s.edge], et = this.edges[t.edge];
        /* the same edge, in an allowed direction: straight along it */
        if (s.edge === t.edge && ((t.along >= s.along && es[4] !== 2) || (t.along < s.along && es[4] !== 1))) {
            const coords = this.partial(s.edge, s, t);
            return { coords, meters: Math.abs(t.along - s.along), names: [this.ways[es[3]][0]].filter(Boolean),
                     startOff: s.meters, endOff: t.meters, edges: [s.edge] };
        }
        /* sources: the ends of the start edge it may go to; targets: ends of the end edge it may come from */
        const src = [];
        if (es[4] !== 2) src.push([es[1], es[2] - s.along]);      /* towards b */
        if (es[4] !== 1) src.push([es[0], s.along]);              /* towards a */
        const tgt = new Map();
        if (et[4] !== 2) tgt.set(et[0], t.along);                 /* from a along the edge */
        if (et[4] !== 1) tgt.set(et[1], et[2] - t.along);         /* from b against it */
        const goal = t.point;
        const h = (i) => geoMeters([this.lon[i], this.lat[i]], goal);
        const g = new Float64Array(this.n).fill(Infinity), via = new Int32Array(this.n).fill(-1), dirOf = new Int8Array(this.n);
        const done = new Uint8Array(this.n), heap = [];
        const push = (f, i) => {
            heap.push([f, i]);
            let k = heap.length - 1;
            while (k > 0) { const p = (k - 1) >> 1; if (heap[p][0] <= heap[k][0]) break; [heap[p], heap[k]] = [heap[k], heap[p]]; k = p; }
        };
        const pop = () => {
            const top = heap[0], last = heap.pop();
            if (heap.length) {
                heap[0] = last;
                let k = 0;
                for (;;) {
                    const l = 2 * k + 1, r = l + 1;
                    let m = k;
                    if (l < heap.length && heap[l][0] < heap[m][0]) m = l;
                    if (r < heap.length && heap[r][0] < heap[m][0]) m = r;
                    if (m === k) break;
                    [heap[m], heap[k]] = [heap[k], heap[m]]; k = m;
                }
            }
            return top;
        };
        for (const [i, c] of src) if (c < g[i]) { g[i] = c; via[i] = -2; push(c + h(i), i); }
        let best = Infinity, bestNode = -1;
        while (heap.length) {
            const [f, i] = pop();
            if (f >= best) break;
            if (done[i]) continue;
            done[i] = 1;
            if (tgt.has(i) && g[i] + tgt.get(i) < best) { best = g[i] + tgt.get(i); bestNode = i; }
            const list = this.adj[i];
            for (let q = 0; q < list.length; q += 2) {
                const k = list[q], fwd = list[q + 1], e = this.edges[k];
                if (blocked(k)) continue;
                const j = fwd ? e[1] : e[0], ng = g[i] + e[2];
                if (ng < g[j]) { g[j] = ng; via[j] = k; dirOf[j] = fwd; push(ng + h(j), j); }
            }
        }
        if (bestNode < 0) return null;
        /* walk back to the start edge */
        const parts = [], names = [], used = [t.edge];
        let i = bestNode;
        while (via[i] >= 0) {
            const k = via[i], fwd = dirOf[i] === 1;
            used.push(k);
            const sh = this.shapes[k];
            parts.push(fwd ? sh : sh.slice().reverse());
            const name = this.ways[this.edges[k][3]][0];
            if (name && names[names.length - 1] !== name) names.push(name);
            i = fwd ? this.edges[k][0] : this.edges[k][1];
        }
        parts.reverse(); names.reverse();
        /* the first piece: from the start point to node i along the start edge; the last:
         * from bestNode to the end point along the end edge */
        const first = this.partial(s.edge, s, i === es[0] ? { along: 0, point: [this.lon[i], this.lat[i]], seg: 1, t: 0 } : null);
        const last = this.partial(t.edge, bestNode === et[0] ? { along: 0, point: [this.lon[bestNode], this.lat[bestNode]], seg: 1, t: 0 } : null, t);
        const sName = this.ways[es[3]][0], tName = this.ways[et[3]][0];
        if (sName && names[0] !== sName) names.unshift(sName);
        if (tName && names[names.length - 1] !== tName) names.push(tName);
        const coords = [];
        for (const p of [first, ...parts, last]) coords.push(...(coords.length ? p.slice(1) : p));
        used.push(s.edge);
        return { coords, meters: best, names, startOff: s.meters, endOff: t.meters, edges: used.reverse() };
    }

    /* points of edge k from snap a to snap b (null = the end that isn't the other) */
    partial(k, a, b) {
        const sh = this.shapes[k], L = this.edges[k][2];
        const A = a || { along: L, point: sh[sh.length - 1], seg: sh.length - 1, t: 1 };
        const B = b || { along: L, point: sh[sh.length - 1], seg: sh.length - 1, t: 1 };
        const out = [A.point];
        if (B.along >= A.along) { for (let q = A.seg; q < B.seg; q++) out.push(sh[q]); }
        else { for (let q = A.seg - 1; q >= B.seg; q--) out.push(sh[q]); }
        out.push(B.point);
        return out;
    }

    /** through all points in order: legs joined */
    routeVia(points, opts = {}) {
        if (points.length < 2) return null;
        const coords = [], names = [], legs = [], edges = [];
        let meters = 0;
        for (let i = 1; i < points.length; i++) {
            const r = this.route(points[i - 1], points[i], opts);
            if (!r) return { failedLeg: i };
            edges.push(...r.edges);
            coords.push(...(coords.length ? r.coords.slice(1) : r.coords));
            for (const n of r.names) if (names[names.length - 1] !== n) names.push(n);
            legs.push(r.meters);
            meters += r.meters;
        }
        return { coords, meters, names, legs, edges };
    }

    /** metres left on a route from the point of it nearest to p */
    static along(route, p) {
        const c = route.coords;
        let best = 0, bd = Infinity;
        for (let i = 0; i < c.length; i++) { const d = geoMeters(p, c[i]); if (d < bd) { bd = d; best = i; } }
        let left = 0;
        for (let i = best + 1; i < c.length; i++) left += geoMeters(c[i - 1], c[i]);
        return { left, off: bd, index: best };
    }
}

WaterNet.GRID = 0.005;                  /* degrees: about 350 x 550 m in the Netherlands */

if (typeof module !== 'undefined') module.exports = { WaterNet, geoMeters };
