#!/usr/bin/env python3
"""Make the routing network of the waterways for the app's navigation.

Input: OpenStreetMap waterway lines as GeoJSON sequence, from a Geofabrik extract:
    osmium tags-filter netherlands-latest.osm.pbf w/waterway=canal,river,fairway,tidal_channel -o ww.osm.pbf
    osmium export ww.osm.pbf -f geojsonseq --geometry-types=linestring -o ww.geojsonseq
    python3 -I tools/make_waterways.py ww.geojsonseq release/map/nl-waterways-<date>.json.gz
(tools/make_map.sh does all of it.)

The network: waterways meet where OSM ways share a node; each piece between two such
junctions is an edge with its length and direction. Kept: canals, rivers, fairways and
tidal channels that boats may use (not boat=no / motorboat=no / private). Direction:
oneway=yes or oneway:boat=yes (one-way canals, e.g. in Amsterdam), -1 for the other way;
oneway:boat=no overrides oneway. Per waterway it keeps what is known: name, CEMT class,
speed limit, width, depth, height limit (often unknown).

Output (gzip JSON, compact): {
  "v": 1, "date": "...", "attribution": "...",
  "nodes": [lon*1e6, lat*1e6, ...]                      junctions and ends, flat
  "edges": [[a, b, length_m, way, dir, [dlon, dlat, ...]], ...]
            dir 0 both ways, 1 only a->b, 2 only b->a; the shape between a and b as
            1e-6 degree steps from a
  "ways":  [[name, cemt, maxspeed, width, depth, maxheight], ...]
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
                t.get("width", ""), t.get("depth", ""), t.get("maxheight", ""))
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


def main(argv):
    if len(argv) != 2:
        sys.exit(__doc__)
    net = build(argv[0])
    data = json.dumps(net, separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    with gzip.open(argv[1], "wb", compresslevel=9) as f:
        f.write(data)
    oneway = sum(1 for e in net["edges"] if e[4])
    print(f"{len(net['nodes']) // 2} junctions, {len(net['edges'])} edges ({oneway} one-way), "
          f"{len(net['ways'])} waterways; {len(data) / 1e6:.1f} MB json -> {argv[1]}")


if __name__ == "__main__":
    main(sys.argv[1:])
