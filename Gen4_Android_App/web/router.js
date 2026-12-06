/*
 * router.js -- shortest route over the waterways (tools/make_waterways.py makes the
 * network): A* on the junctions, one-way stretches only in their direction.
 *
 *   const net = new WaterNet(json)
 *   net.route([lon, lat], [lon, lat]) -> { coords: [[lon, lat], ...], meters, names: [...] } or null
 *   net.along(route, [lon, lat])       -> metres left on the route from the nearest point
 * Start and end are the nearest junctions or shape points of the network.
 */
'use strict';

function geoMeters(a, b) {
    const r = 6371000, la1 = a[1] * Math.PI / 180, la2 = b[1] * Math.PI / 180;
    const d = Math.sin((la2 - la1) / 2) ** 2 + Math.cos(la1) * Math.cos(la2) * Math.sin((b[0] - a[0]) * Math.PI / 360) ** 2;
    return 2 * r * Math.asin(Math.sqrt(d));
}

class WaterNet {
    constructor(j) {
        this.ways = j.ways;
        this.date = j.date;
        const n = j.nodes.length / 2;
        this.lon = new Float64Array(n); this.lat = new Float64Array(n);
        for (let i = 0; i < n; i++) { this.lon[i] = j.nodes[2 * i] / 1e6; this.lat[i] = j.nodes[2 * i + 1] / 1e6; }
        this.edges = j.edges;
        /* adjacency: per node a list of [edge index, forward?] that may be travelled */
        const adj = Array.from({ length: n }, () => []);
        j.edges.forEach((e, k) => {
            const [a, b, , , dir] = e;
            if (dir !== 2) adj[a].push(k, 1);
            if (dir !== 1) adj[b].push(k, 0);
        });
        this.adj = adj;
        this.n = n;
    }

    shape(k, forward) {
        const [a, b, , , , steps] = this.edges[k];
        const pts = [[this.lon[a], this.lat[a]]];
        let x = Math.round(this.lon[a] * 1e6), y = Math.round(this.lat[a] * 1e6);
        for (let i = 0; i < steps.length; i += 2) { x += steps[i]; y += steps[i + 1]; pts.push([x / 1e6, y / 1e6]); }
        pts.push([this.lon[b], this.lat[b]]);
        return forward ? pts : pts.reverse();
    }

    nearest(p) {
        let best = -1, bd = Infinity;
        const c = Math.cos(p[1] * Math.PI / 180);
        for (let i = 0; i < this.n; i++) {
            const dx = (this.lon[i] - p[0]) * c, dy = this.lat[i] - p[1], d = dx * dx + dy * dy;
            if (d < bd) { bd = d; best = i; }
        }
        return best < 0 ? null : { node: best, meters: geoMeters(p, [this.lon[best], this.lat[best]]) };
    }

    route(from, to) {
        const s = this.nearest(from), t = this.nearest(to);
        if (!s || !t) return null;
        const goal = [this.lon[t.node], this.lat[t.node]];
        const h = (i) => geoMeters([this.lon[i], this.lat[i]], goal);
        const g = new Float64Array(this.n).fill(Infinity), via = new Int32Array(this.n).fill(-1), dirOf = new Int8Array(this.n);
        const done = new Uint8Array(this.n);
        const heap = [];                                   /* [f, node] binary heap */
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
        g[s.node] = 0;
        push(h(s.node), s.node);
        while (heap.length) {
            const [, i] = pop();
            if (done[i]) continue;
            done[i] = 1;
            if (i === t.node) break;
            const list = this.adj[i];
            for (let q = 0; q < list.length; q += 2) {
                const k = list[q], fwd = list[q + 1], e = this.edges[k];
                const j = fwd ? e[1] : e[0], ng = g[i] + e[2];
                if (ng < g[j]) { g[j] = ng; via[j] = k; dirOf[j] = fwd; push(ng + h(j), j); }
            }
        }
        if (!done[t.node]) return null;
        /* walk back */
        const parts = [], names = [];
        for (let i = t.node; i !== s.node;) {
            const k = via[i], fwd = dirOf[i] === 1;
            parts.push(this.shape(k, fwd));
            const name = this.ways[this.edges[k][3]][0];
            if (name && names[names.length - 1] !== name) names.push(name);
            i = fwd ? this.edges[k][0] : this.edges[k][1];
        }
        parts.reverse(); names.reverse();
        const coords = [];
        for (const p of parts) coords.push(...(coords.length ? p.slice(1) : p));
        if (!coords.length) coords.push([this.lon[s.node], this.lat[s.node]]);
        return { coords, meters: g[t.node], names, startOff: s.meters, endOff: t.meters };
    }

    /** metres left on a route from the point of it nearest to p */
    static along(route, p) {
        const c = route.coords;
        let best = 0, bd = Infinity;
        for (let i = 0; i < c.length; i++) { const d = geoMeters(p, c[i]); if (d < bd) { bd = d; best = i; } }
        let left = 0;
        for (let i = best + 1; i < c.length; i++) left += geoMeters(c[i - 1], c[i]);
        return { left, off: bd };
    }
}

if (typeof module !== 'undefined') module.exports = { WaterNet, geoMeters };
