#!/usr/bin/env python3
"""Fetch the bridge openings of Rijkswaterstaat's FIS (Fairway Information Services,
open data, no key): per opening its bridge, position, name, clearance, width and whether
it can open. tools/make_waterways.py puts them on the waterway network.

    python3 -I tools/fis_openings.py <out.json>

Source: https://www.vaarweginformatie.nl/wfswms/dataservice/1.4 (the current
"geogeneration", then /bridge and /opening in pages). Covers the national and provincial
fairways and some municipal ones (several thousand openings).

Clearance: FIS has two heights per opening. ClearanceHeightClosed is the clearance above
the waterway's reference level (KP = the normal canal level; Amsterdam NAP -0.40 m):
on the Amsterdam-Rijnkanaal it gives the canal's 9.10 m, for the Berta de Vriesbrug
1.06 m (measured by boaters: 0.98 m). HeightClosed differs from it by the 0.40 m between
NAP and the canal level, in either direction, so it is kept only as "other" (shown, not
used) and used only when ClearanceHeightClosed is missing. Neither follows the live water
level.
"""
import json
import re
import sys
import time
import urllib.request

BASE = "https://www.vaarweginformatie.nl/wfswms/dataservice/1.4"


def get(url, tries=4):
    for k in range(tries):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "gen4boat-map-build"}), timeout=120) as r:
                return json.load(r)
        except Exception as e:                               # noqa: BLE001 (retry on anything)
            if k == tries - 1:
                raise
            print(f"retry after {e}", file=sys.stderr)
            time.sleep(5 * (k + 1))


def pages(gen, kind):
    out, off, total = [], 0, None
    while total is None or off < total:
        page = get(f"{BASE}/{gen}/{kind}?offset={off}&count=1000")
        total = page["TotalCount"]
        if not page["Result"]:
            break
        out += page["Result"]
        off += len(page["Result"])                 # the service may return fewer per page than asked
    return out


def num(v):
    return round(float(v), 2) if v is not None else None


def main(argv):
    if len(argv) != 1:
        sys.exit(__doc__)
    gen = get(f"{BASE}/geogeneration")["GeoGeneration"]
    bridges = {b["Id"]: b for b in pages(gen, "bridge")}
    out = []
    for o in pages(gen, "opening"):
        m = re.search(r"POINT\s*\(([-\d.]+) ([-\d.]+)\)", o.get("Geometry") or "")
        if not m:
            continue
        br = bridges.get(o.get("ParentId")) or {}
        clr, other = o.get("ClearanceHeightClosed"), o.get("HeightClosed")
        if clr is None:
            clr, other = other, None
        ref = br.get("Referencelevel") or ""
        out.append({
            "lon": float(m.group(1)), "lat": float(m.group(2)),
            "bridge": o.get("ParentId"), "number": o.get("Number"),
            "name": br.get("Name") or re.sub(r"^Doorvaartopening\s*\d*\s*(\((vast|beweegbaar)\))?\s*", "", o.get("Name") or "").strip(),
            "type": o.get("ParentGeoType") or "",
            "movable": "beweegbaar" in (o.get("Name") or "").lower() or o.get("Type") not in (None, "VST"),
            "clearance": num(clr), "clearance_other": num(other),
            "width": num(o.get("Width")),
            "reference": "" if ref == "UNSPECIFIED" else ref,
        })
    json.dump({"source": "Rijkswaterstaat FIS", "geogeneration": gen, "openings": out}, open(argv[0], "w"))
    print(f"FIS: {len(out)} openings of {len(set(o['bridge'] for o in out))} bridges "
          f"({sum(1 for o in out if o['clearance'] is not None)} with a clearance) -> {argv[0]}")


if __name__ == "__main__":
    main(sys.argv[1:])
