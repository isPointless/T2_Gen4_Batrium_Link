#!/usr/bin/env python3
"""Make the routing network of the waterways for the app's navigation.

Input: OpenStreetMap waterway lines as GeoJSON sequence, from a Geofabrik extract:
    osmium tags-filter netherlands-latest.osm.pbf w/waterway=canal,river,fairway,tidal_channel -o ww.osm.pbf
    osmium export ww.osm.pbf -f geojsonseq --geometry-types=linestring -o ww.geojsonseq
    osmium tags-filter netherlands-latest.osm.pbf w/bridge w/man_made=bridge -o br.osm.pbf
    osmium export br.osm.pbf -f geojsonseq -o br.geojsonseq
    python3 -I tools/fis_openings.py fis.json
    python3 -I tools/make_waterways.py ww.geojsonseq release/map/nl-waterways-<date>.json.gz [br.geojsonseq] [--fis fis.json]
        [--speed-rules tools/speed_rules.json --areas boundaries.geojsonseq]
(tools/make_map.sh does all of it.)

Bridges: where a bridge (a road, railway or path with bridge=*, or man_made=bridge) crosses
a waterway, a bridge point: name (bridge:name, else "bridge <bridge:ref>", else the road's
name), its number, and the clearance under it when known (seamark:bridge:clearance_height;
not maxheight: that limits the traffic on the bridge). Crossings within 15 m on the same
stretch are one bridge (two carriageways, a footpath beside a road).

FIS (Rijkswaterstaat, tools/fis_openings.py): every bridge opening within 40 m of a
stretch gives every OSM bridge within 30 m of it its clearance and width, or
becomes a bridge of its own. FIS is the better source for clearances: OSM rarely has them.

The network: waterways meet where OSM ways share a node; each piece between two such
junctions is an edge with its length and direction. Kept: canals, rivers, fairways and
tidal channels that boats may use (not boat=no / motorboat=no / private). Direction:
oneway=yes or oneway:boat=yes (one-way canals, e.g. in Amsterdam), -1 for the other way;
oneway:boat=no overrides oneway. Per waterway it keeps what is known: name, CEMT class,
speed limit, width, depth, height limit, draft limit (often unknown).

Output (gzip JSON, compact): {
  "v": 1, "date": "...", "attribution": "...",
  "nodes": [lon*1e6, lat*1e6, ...]                      junctions and ends, flat
  "edges": [[a, b, length_m, way, dir, [dlon, dlat, ...]], ...]
            dir 0 both ways, 1 only a->b, 2 only b->a; the shape between a and b as
            1e-6 degree steps from a
  "ways":  [[name, cemt, maxspeed, width, depth, maxheight, maxdraft, (speed rule source),
            (maxbeam, maxlength, rule note, [alt maxdraft, maxlength, maxbeam] or null, depth level)], ...]
           the 8th field only where the speed comes from a local rule (speed_rules.json, or
           waterway_rules.json: then the rule's source), not OSM; fields 9-13 only where a limit
           rule applies (waterway_rules.json, since 1.5.5; older apps ignore them)
  "bridges": [[lon*1e6, lat*1e6, edge, name, ref, clearance_m or null, width_m or null, movable 0/1, "osm"|"fis",
               (FIS only:) [[clearance, width, movable, other clearance], ...] per opening, reference level,
               [phone, [VHF channels], remote 0/1, note, operating times id, authority, authority phone] or null], ...]
  "locks": [[lon*1e6, lat*1e6, [edges], name, [phone, [VHF channels], remote 0/1, note, operating times id, authority,
             authority phone] or null, [[length_m, width_m, depth over the sill_m], ...] per chamber, reference level], ...]
           (FIS, since 1.5.5; older apps ignore it)
  "optimes": {id: [note, [[start MMDD, end MMDD, [[days bits Mon..Sun+holiday, from min, to min, how, note], ...]], ...]]}
             clearance/width/movable: the lowest clearance, the widest opening, whether one opens
}
"""
import gzip
import json
import math
import sys
from datetime import date

KINDS = {"canal", "river", "fairway", "tidal_channel"}
NO = {"no", "private"}


def meters(a, b):
    """Haversine distance of two (lon, lat) points, m."""
    r = 6371000.0
    la1, la2 = math.radians(a[1]), math.radians(b[1])
    d = math.sin((la2 - la1) / 2) ** 2 + math.cos(la1) * math.cos(la2) * math.sin(math.radians(b[0] - a[0]) / 2) ** 2
    return 2 * r * math.asin(math.sqrt(d))


def direction(t):
    ob = t.get("oneway:boat")
    if ob in ("no", "false", "0"):
        return 0
    v = ob if ob else t.get("oneway")
    if v in ("yes", "true", "1"):
        return 1
    if v == "-1":
        return 2
    return 0


def read(path):
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip().strip("\x1e")
            if not line:
                continue
            ft = json.loads(line)
            g = ft.get("geometry") or {}
            if g.get("type") != "LineString":
                continue
            t = ft.get("properties") or {}
            if t.get("waterway") not in KINDS:
                continue
            if t.get("boat") in NO or t.get("motorboat") in NO or t.get("access") in NO:
                continue
            yield t, g["coordinates"]


def seg_cross(p1, p2, q1, q2):
    """Intersection point of two segments (lon, lat), or None."""
    d = (p2[0] - p1[0]) * (q2[1] - q1[1]) - (p2[1] - p1[1]) * (q2[0] - q1[0])
    if d == 0:
        return None
    t = ((q1[0] - p1[0]) * (q2[1] - q1[1]) - (q1[1] - p1[1]) * (q2[0] - q1[0])) / d
    u = ((q1[0] - p1[0]) * (p2[1] - p1[1]) - (q1[1] - p1[1]) * (p2[0] - p1[0])) / d
    if 0 <= t <= 1 and 0 <= u <= 1:
        return (p1[0] + t * (p2[0] - p1[0]), p1[1] + t * (p2[1] - p1[1]))
    return None


def clearance(t):
    for k in ("seamark:bridge:clearance_height", "seamark:bridge:clearance_height_closed"):
        v = t.get(k)
        if v:
            try:
                return round(float(v.replace(",", ".").split()[0]), 2)
            except ValueError:
                pass
    return None


def add_bridges(net, src):
    """Bridge points where bridge ways cross the network's edges."""
    nodes, edges = net["nodes"], net["edges"]
    cell = 0.002
    grid = {}
    shapes = []
    for k, (a, b, _, _, _, steps) in enumerate(edges):
        x, y = nodes[2 * a], nodes[2 * a + 1]
        pts = [(x / 1e6, y / 1e6)]
        for i in range(0, len(steps), 2):
            x += steps[i]
            y += steps[i + 1]
            pts.append((x / 1e6, y / 1e6))
        pts.append((nodes[2 * b] / 1e6, nodes[2 * b + 1] / 1e6))
        shapes.append(pts)
        for i in range(1, len(pts)):
            x0, x1 = sorted((pts[i - 1][0], pts[i][0]))
            y0, y1 = sorted((pts[i - 1][1], pts[i][1]))
            for gx in range(int(x0 // cell), int(x1 // cell) + 1):
                for gy in range(int(y0 // cell), int(y1 // cell) + 1):
                    grid.setdefault((gx, gy), []).append((k, i))
    found = []                                         # (edge, lon, lat, name, ref, clearance)
    with open(src, encoding="utf-8") as f:
        for line in f:
            line = line.strip().strip("\x1e")
            if not line:
                continue
            ft = json.loads(line)
            t = ft.get("properties") or {}
            g = ft.get("geometry") or {}
            if t.get("bridge") in (None, "no", "aqueduct") and t.get("man_made") != "bridge":
                continue
            if "waterway" in t:
                continue
            cs = g.get("coordinates")
            if g.get("type") == "Polygon":
                cs = cs[0]
            elif g.get("type") != "LineString":
                continue
            name = t.get("bridge:name") or (f"bridge {t['bridge:ref']}" if t.get("bridge:ref") else "") or t.get("name", "")
            for i in range(1, len(cs)):
                p1, p2 = cs[i - 1], cs[i]
                x0, x1 = sorted((p1[0], p2[0]))
                y0, y1 = sorted((p1[1], p2[1]))
                seen = set()
                for gx in range(int(x0 // cell), int(x1 // cell) + 1):
                    for gy in range(int(y0 // cell), int(y1 // cell) + 1):
                        for k, j in grid.get((gx, gy), ()):
                            if (k, j) in seen:
                                continue
                            seen.add((k, j))
                            q = seg_cross(p1, p2, shapes[k][j - 1], shapes[k][j])
                            if q:
                                found.append((k, q[0], q[1], name, t.get("bridge:ref", ""), clearance(t),
                                              bool(t.get("bridge:name"))))
    # one bridge per stretch within 15 m: keep a real bridge name, the lowest clearance
    found.sort(key=lambda b: (b[0], b[1], b[2]))
    out = []
    for b in found:
        m = next((o for o in out[-8:] if o[0] == b[0] and meters((o[1], o[2]), (b[1], b[2])) < 15), None)
        if m is None:
            out.append(list(b))
            continue
        if b[6] and not m[6]:
            m[3], m[6] = b[3], True
        if not m[4] and b[4]:
            m[4] = b[4]
        if b[5] is not None and (m[5] is None or b[5] < m[5]):
            m[5] = b[5]
    net["bridges"] = [[round(b[1] * 1e6), round(b[2] * 1e6), b[0], b[3], b[4], b[5], None, 0, "osm"] for b in out]
    net["_shapes"] = shapes


def nearest_on_edges(shapes, p, max_m):
    """(edge, lon, lat, metres) of the nearest point of any stretch within max_m, or None."""
    best = None
    c = math.cos(math.radians(p[1]))
    for k, pts in enumerate(shapes):
        for i in range(1, len(pts)):
            ax, ay = (pts[i - 1][0] - p[0]) * c, pts[i - 1][1] - p[1]
            bx, by = (pts[i][0] - p[0]) * c, pts[i][1] - p[1]
            dx, dy = bx - ax, by - ay
            l2 = dx * dx + dy * dy
            t = max(0.0, min(1.0, -(ax * dx + ay * dy) / l2)) if l2 else 0.0
            d = math.hypot(ax + t * dx, ay + t * dy) * 111320
            if d <= max_m and (best is None or d < best[3]):
                best = (k, pts[i - 1][0] + t * (pts[i][0] - pts[i - 1][0]), pts[i - 1][1] + t * (pts[i][1] - pts[i - 1][1]), d)
    return best


def add_fis(net, path):
    """FIS bridges (their openings: clearance, width, movable) onto the bridges of the network.

    A bridge with several openings (a movable one and a fixed one beside it, say) keeps
    them all: the app lets a boat through when one of them fits. Every OSM bridge within
    30 m of the FIS bridge gets its openings (a bridge over a junction is on several
    stretches); a FIS bridge without one is added at the nearest stretch."""
    data = json.load(open(path))
    fis, binfo, optimes = data["openings"], data.get("bridgeinfo") or {}, data.get("optimes") or {}
    used_times = {}
    shapes = net.get("_shapes")
    if shapes is None:                                 # no OSM bridges given: shapes from the edges
        add_bridges_shapes(net)
        shapes = net["_shapes"]
    # a coarse grid of the stretches so that each bridge only looks nearby
    cell = 0.01
    grid = {}
    for k, pts in enumerate(shapes):
        for x, y in pts:
            grid.setdefault((int(x // cell), int(y // cell)), set()).add(k)
    # and a fine grid of the bridges (0.001 deg = 70 m or more: 30 m is within the 3x3 cells)
    bcell = 0.001
    bgrid = {}

    def bkey(b):
        return (int(b[0] / 1e6 // bcell), int(b[1] / 1e6 // bcell))

    for b in net["bridges"]:
        bgrid.setdefault(bkey(b), []).append(b)
    # the openings per FIS bridge (older files have no bridge id: each opening on its own)
    groups = {}
    for i, o in enumerate(fis):
        if o.get("clearance") is None and o.get("width") is None and not o.get("movable"):
            continue
        groups.setdefault(o.get("bridge") or ("o", i), []).append(o)
    matched = added = 0
    for ops in groups.values():
        ops.sort(key=lambda o: o.get("number") or 0)
        best = None                                    # the stretch nearest to any of its openings
        for o in ops:
            p = (o["lon"], o["lat"])
            ks = set()
            gx, gy = int(p[0] // cell), int(p[1] // cell)
            for ix in (gx - 1, gx, gx + 1):
                for iy in (gy - 1, gy, gy + 1):
                    ks |= grid.get((ix, iy), set())
            for k in ks:
                r = nearest_on_edges([shapes[k]], p, 40)
                if r and (best is None or r[3] < best[3]):
                    best = (k, r[1], r[2], r[3])
        if not best:
            continue
        openings = [[o.get("clearance"), o.get("width"), 1 if o.get("movable") else 0, o.get("clearance_other")] for o in ops]
        clrs = [x[0] for x in openings if x[0] is not None]
        wids = [x[1] for x in openings if x[1] is not None]
        # summary for older apps: the lowest clearance, the widest opening, movable if one is
        clr, wid = (min(clrs) if clrs else None), (max(wids) if wids else None)
        movable = 1 if any(x[2] for x in openings) else 0
        name, ref = ops[0].get("name") or "", ops[0].get("reference") or ""
        info = binfo.get(str(ops[0].get("bridge")))
        if info and info[4]:
            used_times[info[4]] = optimes.get(info[4])
        near = []                                      # OSM bridges within 30 m of any of its openings
        for o in ops:
            q = (o["lon"], o["lat"])
            bx, by = int(q[0] // bcell), int(q[1] // bcell)
            near += [b for ix in (bx - 1, bx, bx + 1) for iy in (by - 1, by, by + 1)
                     for b in bgrid.get((ix, iy), ()) if meters((b[0] / 1e6, b[1] / 1e6), q) < 30 and b not in near]
        if near:
            for b in near:
                if b[8] == "fis" and len(b) > 9:       # already has FIS openings: keep the nearer bridge's
                    continue
                b[5], b[6], b[7], b[8] = clr, wid, movable, "fis"
                if not b[3]:
                    b[3] = name
                b[9:] = [openings, ref, info]
            matched += 1
        else:
            b = [round(best[1] * 1e6), round(best[2] * 1e6), best[0], name, "", clr, wid, movable, "fis", openings, ref, info]
            net["bridges"].append(b)
            bgrid.setdefault(bkey(b), []).append(b)
            added += 1
    net["optimes"] = {k: v for k, v in used_times.items() if v}
    print(f"FIS: {matched} bridges onto OSM bridges, {added} added; {len(net['optimes'])} operating schedules")


def add_locks(net, path):
    """FIS locks onto the stretches through them: every stretch that enters the lock's outline
    (FIS draws it around all its chambers; OSM often has a stretch per chamber, side by side),
    else the nearest stretch within 80 m of its middle."""
    data = json.load(open(path))
    locks, optimes = data.get("locks") or [], data.get("optimes") or {}
    shapes = net.get("_shapes")
    if shapes is None:
        add_bridges_shapes(net)
        shapes = net["_shapes"]
    cell = 0.01
    grid = {}
    for k, pts in enumerate(shapes):
        for x, y in pts:
            grid.setdefault((int(x // cell), int(y // cell)), set()).add(k)
    out = []
    times = net.setdefault("optimes", {})
    for lk in locks:
        lon, lat, name, info, chambers, level = lk[:6]
        ring = [tuple(p) for p in (lk[6] if len(lk) > 6 else [])]
        ks = set()
        gx, gy = int(lon // cell), int(lat // cell)
        for ix in (gx - 1, gx, gx + 1):
            for iy in (gy - 1, gy, gy + 1):
                ks |= grid.get((ix, iy), set())
        through = []
        if len(ring) >= 4:
            sides = list(zip(ring, ring[1:] + ring[:1]))
            poly = {"type": "Polygon", "coordinates": [ring]}
            for k in sorted(ks):
                pts = shapes[k]
                if any(inside(p, poly) for p in pts) or any(
                        seg_cross(pts[i - 1], pts[i], a, b) for i in range(1, len(pts)) for a, b in sides):
                    through.append(k)
        if not through:
            best = None
            for k in ks:
                r = nearest_on_edges([shapes[k]], (lon, lat), 80)
                if r and (best is None or r[3] < best[1]):
                    best = (k, r[3])
            if not best:
                continue
            through = [best[0]]
        if info and info[4] and optimes.get(info[4]):
            times[info[4]] = optimes[info[4]]
        out.append([round(lon * 1e6), round(lat * 1e6), through, name, info, chambers, level])
    net["locks"] = out
    print(f"FIS: {len(out)} of {len(locks)} locks on the network; {len(times)} operating schedules in all")


def add_bridges_shapes(net):
    nodes, edges = net["nodes"], net["edges"]
    shapes = []
    for a, b, _, _, _, steps in edges:
        x, y = nodes[2 * a], nodes[2 * a + 1]
        pts = [(x / 1e6, y / 1e6)]
        for i in range(0, len(steps), 2):
            x += steps[i]
            y += steps[i + 1]
            pts.append((x / 1e6, y / 1e6))
        pts.append((nodes[2 * b] / 1e6, nodes[2 * b + 1] / 1e6))
        shapes.append(pts)
    net["_shapes"] = shapes


def build(src):
    key = lambda c: (round(c[0] * 1e6), round(c[1] * 1e6))
    lines = list(read(src))
    use = {}
    for _, cs in lines:
        for i, c in enumerate(cs):
            k = key(c)
            use[k] = use.get(k, 0) + (2 if i in (0, len(cs) - 1) else 1)
    node_of, nodes = {}, []

    def node(k):
        if k not in node_of:
            node_of[k] = len(nodes) // 2
            nodes.extend(k)
        return node_of[k]

    ways, way_of, edges = [], {}, []
    for t, cs in lines:
        info = (t.get("name", ""), t.get("CEMT", ""), t.get("maxspeed:boat") or t.get("maxspeed", ""),
                t.get("width", ""), t.get("depth", ""), t.get("maxheight", ""), t.get("maxdraft", ""))
        if info not in way_of:
            way_of[info] = len(ways)
            ways.append(list(info))
        w, d = way_of[info], direction(t)
        start, length, shape = 0, 0.0, []
        for i in range(1, len(cs)):
            length += meters(cs[i - 1], cs[i])
            k = key(cs[i])
            if i == len(cs) - 1 or use[k] > 1:                 # a junction or the end: an edge
                a, b = node(key(cs[start])), node(k)
                ka = key(cs[start])
                steps, prev = [], ka
                for c in cs[start + 1:i]:
                    kc = key(c)
                    steps += [kc[0] - prev[0], kc[1] - prev[1]]
                    prev = kc
                if a != b or length > 1:
                    edges.append([a, b, round(length, 1), w, d, steps])
                start, length = i, 0.0
    return {"v": 1, "date": date.today().isoformat(),
            "attribution": "© OpenStreetMap contributors (ODbL)",
            "nodes": nodes, "edges": edges, "ways": ways}


def inside(p, geom):
    """point in a (Multi)Polygon, GeoJSON coordinates; holes count as outside"""
    polys = geom["coordinates"] if geom["type"] == "MultiPolygon" else [geom["coordinates"]]
    def in_ring(ring):
        x, y, n, j, c = p[0], p[1], len(ring), len(ring) - 1, False
        for i in range(n):
            xi, yi = ring[i]; xj, yj = ring[j]
            if (yi > y) != (yj > y) and x < (xj - xi) * (y - yi) / (yj - yi) + xi:
                c = not c
            j = i
        return c
    return any(in_ring(rings[0]) and not any(in_ring(h) for h in rings[1:]) for rings in polys)


def add_speed_rules(net, rules_path, areas_path):
    """Local speed rules where OSM has no maxspeed: per stretch inside the rule's area (the
    stretch's middle point), into a copy of its waterway entry with the speed and the source."""
    rules = json.load(open(rules_path))["rules"]
    areas = []
    for line in open(areas_path, encoding="utf-8"):
        line = line.strip().lstrip("\x1e")
        if not line:
            continue
        f = json.loads(line)
        p = f.get("properties") or {}
        for r in rules:
            if p.get("name") == r["area"]["name"] and str(p.get("admin_level")) == r["area"]["admin_level"]:
                g = f["geometry"]
                xs = [c[0] for poly in (g["coordinates"] if g["type"] == "MultiPolygon" else [g["coordinates"]]) for c in poly[0]]
                ys = [c[1] for poly in (g["coordinates"] if g["type"] == "MultiPolygon" else [g["coordinates"]]) for c in poly[0]]
                areas.append((r, g, (min(xs), min(ys), max(xs), max(ys))))
    nodes, ways, copy_of, n = net["nodes"], net["ways"], {}, 0
    for e in net["edges"]:
        w = ways[e[3]]
        if w[2]:                                         # OSM has a speed: kept
            continue
        x, y = nodes[2 * e[0]], nodes[2 * e[0] + 1]
        st = e[5]
        for i in range(0, min(len(st), 2 * (len(st) // 4 + 1)), 2):   # about the middle of the stretch
            x += st[i]; y += st[i + 1]
        p = (x / 1e6, y / 1e6)
        for r, g, bb in areas:
            if not (bb[0] <= p[0] <= bb[2] and bb[1] <= p[1] <= bb[3]) or not inside(p, g):
                continue
            kmh = r.get("by_name_kmh", {}).get(w[0])
            if kmh is None and w[1] in r["classes"]:
                kmh = r["default_kmh"]
            if kmh is None:
                break
            key = (e[3], kmh, r["source"])
            if key not in copy_of:
                copy_of[key] = len(ways)
                ways.append(w[:2] + [("%g" % kmh)] + w[3:7] + [r["source"]])
            e[3] = copy_of[key]
            n += 1
            break
    print(f"speed rules: {n} stretches given a rule speed")


def add_limit_rules(net, path):
    """Limits by local rule (tools/waterway_rules.json): per waterway in a box or between two
    points along it, into a copy of the waterway entry; lock notes onto FIS locks."""
    rules = json.load(open(path))["rules"]
    nodes, edges, ways = net["nodes"], net["edges"], net["ways"]
    shapes = net.get("_shapes")
    if shapes is None:
        add_bridges_shapes(net)
        shapes = net["_shapes"]

    def mid(k):
        pts = shapes[k]
        return pts[len(pts) // 2]

    def between(cand, a, b):
        """the edges of cand on the shortest way from point a to point b over them"""
        ea = eb = None
        for p, which in ((a, "a"), (b, "b")):
            best = None
            for k in cand:
                r = nearest_on_edges([shapes[k]], p, 500)
                if r and (best is None or r[3] < best[1]):
                    best = (k, r[3])
            if not best:
                return []
            if which == "a":
                ea = best[0]
            else:
                eb = best[0]
        if ea == eb:
            return [ea]
        adj = {}
        for k in cand:
            x, y, length = edges[k][0], edges[k][1], edges[k][2]
            adj.setdefault(x, []).append((y, length, k))
            adj.setdefault(y, []).append((x, length, k))
        import heapq
        best_path = None
        for s0 in (edges[ea][0], edges[ea][1]):
            dist, prev, todo = {s0: 0.0}, {}, [(0.0, s0)]
            while todo:
                d, u = heapq.heappop(todo)
                if d > dist.get(u, 1e18):
                    continue
                for v, length, k in adj.get(u, []):
                    if d + length < dist.get(v, 1e18):
                        dist[v] = d + length
                        prev[v] = (u, k)
                        heapq.heappush(todo, (dist[v], v))
            for t in (edges[eb][0], edges[eb][1]):
                if t in dist and (best_path is None or dist[t] < best_path[0]):
                    path, u = [], t
                    while u != s0:
                        u, k = prev[u]
                        path.append(k)
                    best_path = (dist[t], path)
        return sorted(set((best_path[1] if best_path else []) + [ea, eb])) if best_path else []

    by_name = {}
    for k, e in enumerate(edges):
        by_name.setdefault(ways[e[3]][0], []).append(k)
    copy_of, n, missing = {}, 0, []
    for ri, r in enumerate(rules):
        if "lock" in r:
            hit = [lk for lk in net.get("locks", []) if lk[3] == r["lock"]]
            for lk in hit:
                info = lk[4] or ["", [], 0, "", None, "", ""]
                info[3] = (info[3] + "\n" if info[3] else "") + r["note"]
                lk[4] = info
            if not hit:
                missing.append(r["lock"])
            continue
        cand = by_name.get(r["name"], [])
        if "box" in r:
            w0, s0, e0, n0 = r["box"]
            cand = [k for k in cand if w0 <= mid(k)[0] <= e0 and s0 <= mid(k)[1] <= n0]
        if "from" in r:
            cand = between(cand, r["from"], r["to"])
        if not cand:
            missing.append(r["name"])
            continue
        for k in cand:
            e = edges[k]
            key = (e[3], ri)
            if key not in copy_of:
                w = (ways[e[3]] + [""] * 13)[:13]
                if r.get("maxdraft") is not None:
                    have = WaterNetLen(w[6])
                    w[6] = "%g" % (r["maxdraft"] if have is None else min(have, r["maxdraft"]))
                if r.get("depth") is not None:
                    w[4] = "%g" % r["depth"]
                if r.get("speed") is not None and (not w[2] or w[7]):   # none in OSM, or a general rule's
                    w[2], w[7] = "%g" % r["speed"], r["src"]
                w[7] = w[7] or None
                w[8] = r.get("maxbeam")
                w[9] = r.get("maxlength")
                note = r.get("note") or (r["src"] + ".")
                if r.get("fairway") is not None:
                    note += " Fairway kept free: %g m." % r["fairway"]
                w[10] = note
                w[11] = r.get("alt")
                w[12] = r.get("level") or None
                copy_of[key] = len(ways)
                ways.append(w)
            e[3] = copy_of[key]
            n += 1
    print(f"limit rules: {n} stretches given limits by {len(rules)} rules" + (f"; not found: {', '.join(missing)}" if missing else ""))


def WaterNetLen(v):
    """a length in metres from an OSM-style value ("2.5", "2,5 m"), or None"""
    try:
        return float(str(v).replace(",", ".").replace("m", "").strip())
    except ValueError:
        return None


def main(argv):
    fis = rules = areas = limits = None
    if "--rules" in argv:
        i = argv.index("--rules")
        limits = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    if "--fis" in argv:
        i = argv.index("--fis")
        fis = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    if "--speed-rules" in argv:
        i = argv.index("--speed-rules")
        rules = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    if "--areas" in argv:
        i = argv.index("--areas")
        areas = argv[i + 1]
        argv = argv[:i] + argv[i + 2:]
    if len(argv) not in (2, 3):
        sys.exit(__doc__)
    net = build(argv[0])
    net["bridges"] = []
    if len(argv) == 3:
        add_bridges(net, argv[2])
    if fis:
        add_fis(net, fis)
        add_locks(net, fis)
    if rules and areas:
        add_speed_rules(net, rules, areas)
    if limits:
        add_limit_rules(net, limits)
    net.pop("_shapes", None)
    data = json.dumps(net, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    with gzip.open(argv[1], "wb", compresslevel=9) as f:
        f.write(data)
    oneway = sum(1 for e in net["edges"] if e[4])
    print(f"{len(net['nodes']) // 2} junctions, {len(net['edges'])} edges ({oneway} one-way), "
          f"{len(net['ways'])} waterways, {len(net['bridges'])} bridges, {len(net.get('locks', []))} locks "
          f"({sum(1 for b in net['bridges'] if b[5] is not None)} with a clearance); {len(data) / 1e6:.1f} MB json -> {argv[1]}")


if __name__ == "__main__":
    main(sys.argv[1:])
