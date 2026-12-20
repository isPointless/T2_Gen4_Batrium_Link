#!/usr/bin/env python3
"""Make the list of names for the app's search on the map: streets, places, lakes, marinas.
(Waterways, bridges and locks it takes from the routing network, make_waterways.py.)

    python3 -I tools/make_names.py streets.geojsonseq places.geojsonseq boundaries.geojsonseq <out>/nl-names-<date>.json.gz

streets: named highway ways; places: place nodes, named natural=water and leisure=marina;
boundaries: administrative ones (tools/make_map.sh makes all three with osmium). A street is
in the residential place (admin_level 10, the Dutch "woonplaats") around it, else in the
municipality (8): one entry per street name and place, at the street's point nearest its middle.

Output (gzip JSON, compact): {
  "v": 1, "date": "...", "attribution": "...",
  "towns": [name, ...],
  "items": [[name, kind, [town, lon*1e5, lat*1e5, ...]], ...]}
       kind: s street, p city / town / village, q suburb / neighbourhood / hamlet, w water, m marina;
       per item every place it occurs
"""
import gzip
import json
import sys
from datetime import date

NOT_STREETS = {"platform", "proposed", "construction", "elevator", "corridor", "raceway", "razed", "abandoned", "rest_area", "services"}
ALSO = ("alt_name", "short_name")                       # "P.C. Hooftstraat" beside the full name: an entry of its own
PLACES = {"city": "p", "town": "p", "village": "p", "suburb": "q", "quarter": "q", "neighbourhood": "q", "hamlet": "q", "island": "q"}
BAND = 0.001                                             # degrees: the edges of an outline per strip of latitude
CELL = 0.05


def features(path):
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip().lstrip("\x1e")
            if line:
                ft = json.loads(line)
                yield ft.get("properties") or {}, ft.get("geometry") or {}


def points(g):
    """all points of a geometry, flat"""
    out, todo = [], [g.get("coordinates") or []]
    while todo:
        c = todo.pop()
        if c and isinstance(c[0], (int, float)):
            out.append(c)
        else:
            todo.extend(c)
    return out


class Areas:
    """which area a point is in, for many points: the outlines' edges per strip of latitude"""

    def __init__(self):
        self.areas, self.grid = [], {}

    def add(self, name, g):
        strips = {}
        for poly in g["coordinates"] if g["type"] == "MultiPolygon" else [g["coordinates"]]:
            for ring in poly:                            # holes too: the parity takes them out
                for (xa, ya), (xb, yb) in zip(ring, ring[1:]):
                    for s in range(int(min(ya, yb) // BAND), int(max(ya, yb) // BAND) + 1):
                        strips.setdefault(s, []).append((xa, ya, xb, yb))
        ps = points(g)
        xs, ys = [p[0] for p in ps], [p[1] for p in ps]
        for cx in range(int(min(xs) // CELL), int(max(xs) // CELL) + 1):
            for cy in range(int(min(ys) // CELL), int(max(ys) // CELL) + 1):
                self.grid.setdefault((cx, cy), []).append(len(self.areas))
        self.areas.append((name, strips))

    def at(self, x, y):
        for i in self.grid.get((int(x // CELL), int(y // CELL)), ()):
            name, strips = self.areas[i]
            odd = False
            for xa, ya, xb, yb in strips.get(int(y // BAND), ()):
                if (ya > y) != (yb > y) and x < (xb - xa) * (y - ya) / (yb - ya) + xa:
                    odd = not odd
            if odd:
                return name
        return ""


def main(argv):
    if len(argv) != 4:
        sys.exit(__doc__)
    level = {"10": Areas(), "8": Areas()}
    for t, g in features(argv[2]):
        if t.get("name") and t.get("admin_level") in level and g.get("type") in ("Polygon", "MultiPolygon"):
            level[t["admin_level"]].add(t["name"], g)

    def town(p):
        return level["10"].at(*p) or level["8"].at(*p)

    streets = {}
    for t, g in features(argv[0]):
        if t.get("name") and t.get("highway") and t["highway"] not in NOT_STREETS and g.get("type") in ("LineString", "Polygon"):
            ps = points(g)
            tn = town(ps[len(ps) // 2][:2])
            for name in {t["name"], *(n.strip() for k in ALSO for n in t.get(k, "").split(";"))} - {""}:
                streets.setdefault((name, tn), []).extend(p[:2] for p in ps)
    found = []
    for (name, tn), ps in streets.items():
        mx, my = sum(p[0] for p in ps) / len(ps), sum(p[1] for p in ps) / len(ps)
        found.append((name, "s", tn, min(ps, key=lambda p: (p[0] - mx) ** 2 * 0.37 + (p[1] - my) ** 2)))
    for t, g in features(argv[1]):
        kind = "m" if t.get("leisure") == "marina" else "w" if t.get("natural") == "water" else PLACES.get(t.get("place"))
        ps = points(g)
        if not t.get("name") or not kind or not ps or (kind in "pq" and g["type"] != "Point"):
            continue
        xs, ys = [p[0] for p in ps], [p[1] for p in ps]
        p = ((min(xs) + max(xs)) / 2, (min(ys) + max(ys)) / 2)
        found.append((t["name"], kind, "" if kind == "p" else town(p), p))

    towns, items = {"": 0}, {}
    for name, kind, tn, p in sorted(found):
        at = items.setdefault((name, kind), [])
        at += [towns.setdefault(tn, len(towns)), round(p[0] * 1e5), round(p[1] * 1e5)]
    data = json.dumps({"v": 1, "date": date.today().isoformat(), "attribution": "© OpenStreetMap contributors (ODbL)",
                       "towns": list(towns), "items": [[n, k, at] for (n, k), at in items.items()]},
                      separators=(",", ":"), ensure_ascii=False).encode("utf-8")
    with gzip.open(argv[3], "wb", compresslevel=9) as f:
        f.write(data)
    count = {k: sum(1 for x in found if x[1] == k) for k in "spqwm"}
    print(f"names: {count['s']} streets ({sum(1 for x in found if x[1] == 's' and not x[2])} without a place), {count['p']} towns and villages, "
          f"{count['q']} areas, {count['w']} lakes, {count['m']} marinas; {len(data) / 1e6:.1f} MB json -> {argv[3]}")


if __name__ == "__main__":
    main(sys.argv[1:])
