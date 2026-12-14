#!/usr/bin/env python3
"""Fetch the bridge openings of Rijkswaterstaat's FIS (Fairway Information Services,
open data, no key): per opening its bridge, position, name, clearance, width and whether
it can open. tools/make_waterways.py puts them on the waterway network.

    python3 -I tools/fis_openings.py <out.json>

Source: https://www.vaarweginformatie.nl/wfswms/dataservice/1.4 (the current
"geogeneration", then /bridge and /opening in pages). Covers the national and provincial
fairways and some municipal ones (several thousand openings).

Also per bridge, for the app's bridge panel: its phone number, VHF channels (radio call-in
points), whether it is operated remotely, FIS's note, the managing authority (name, phone)
and its operating times (periods of the year, per weekday the hours and how: on request,
self-service, no service, ...).

Locks (since 1.5.5): every lock with its position (the middle of its outline), name, phone,
VHF channels, whether it is operated remotely, note, operating times, authority, and its
chambers: length, gate width and the depth over the sill (below the waterway's reference
level; the shallower of the two sills).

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


# operating times, compact: [note, [[start MMDD, end MMDD, [[days, from min, to min, how, note], ...]], ...]]
# days: bit 0 Monday .. bit 6 Sunday, bit 7 holidays; minutes of the day (local time); how:
# FIS's recommendation code ("" = operated; GEEN no service, VERZ on request, ZELF self-service, ...)
DAYS = ["IsMonday", "IsTuesday", "IsWednesday", "IsThursday", "IsFriday", "IsSaturday", "IsSunday", "IsHoliday"]
DAY0 = 946681200000                     # FIS's times are on 1 Jan 2000, 00:00 CET


def times(t):
    periods = []
    for p in t.get("OperatingPeriods") or []:
        rules = []
        for r in p.get("OperatingRules") or []:
            days = sum(1 << k for k, d in enumerate(DAYS) if r.get(d))
            a = round((r["From"] - DAY0) / 60000) if r.get("From") is not None else 0
            b = round((r["To"] - DAY0) / 60000) if r.get("To") is not None else 1440
            rules.append([days, a, b, r.get("Recommendation") or "", (r.get("Note") or "").strip()])
        periods.append([p.get("Start") or "0101", p.get("End") or "1231", rules])
    return [(t.get("Note") or "").strip(), periods]


def num(v):
    return round(float(v), 2) if v is not None else None


def channels(vals):
    """VHF channels as separate strings: FIS sometimes has "22, 69" in one field."""
    out = []
    for v in vals or []:
        for c in re.split(r"[,;/\s]+", str(v)):
            if c and c not in out:
                out.append(c)
    return out


def outline(geom):
    """A WKT polygon's ring as [[lon, lat], ...] (6 decimals), or []."""
    return [[round(float(a), 6), round(float(b), 6)] for a, b in re.findall(r"(-?\d+\.\d+) (-?\d+\.\d+)", geom or "")]


def middle(geom):
    """The middle (mean of the points) of a WKT point or polygon, or None."""
    pts = [(float(a), float(b)) for a, b in re.findall(r"(-?\d+\.\d+) (-?\d+\.\d+)", geom or "")]
    if not pts:
        return None
    if len(pts) > 1 and pts[0] == pts[-1]:
        pts = pts[:-1]                                    # a ring repeats its first point
    return (sum(p[0] for p in pts) / len(pts), sum(p[1] for p in pts) / len(pts))


def main(argv):
    if len(argv) != 1:
        sys.exit(__doc__)
    gen = get(f"{BASE}/geogeneration")["GeoGeneration"]
    bridges = {b["Id"]: b for b in pages(gen, "bridge")}
    admins = {a["Id"]: a for a in pages(gen, "administration")}
    vhf = {}                                              # (parent type, id) -> channels
    for r in pages(gen, "radiocallinpoint"):
        if r.get("ParentGeoType") in ("bridge", "lock") and r.get("VhfChannels"):
            k = (r["ParentGeoType"], r["ParentId"])
            vhf[k] = channels(vhf.get(k, []) + list(r["VhfChannels"]))
    optimes = {str(t["Id"]): times(t) for t in pages(gen, "operatingtimes")}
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
    info = {}
    for bid in set(o["bridge"] for o in out):
        br = bridges.get(bid) or {}
        ad = admins.get(br.get("AdministrationId")) or {}
        t = str(br["OperatingTimesId"]) if br.get("OperatingTimesId") is not None else None
        i = [br.get("PhoneNumber") or "", vhf.get(("bridge", bid), []), 1 if br.get("IsRemoteControlled") else 0, (br.get("Note") or "").strip(),
             t if t in optimes else None, ad.get("Name") or "", ad.get("PhoneNumber") or ""]
        if any(i):
            info[str(bid)] = i
    # locks: [lon, lat, name, info like a bridge's, chambers [[length, width, depth over sill], ...], level, outline]
    chambers = {}
    for c in pages(gen, "chamber"):
        sills = [-x for x in (c.get("SillDepthBeBu"), c.get("SillDepthBoBi")) if x is not None and x < 0]
        chambers.setdefault(c.get("ParentId"), []).append([num(c.get("Length")), num(c.get("GateWidth")), num(min(sills)) if sills else None])
    locks = []
    for lk in pages(gen, "lock"):
        p = middle(lk.get("Geometry"))
        if not p or (lk.get("Condition") or "CONSTRUCTED") != "CONSTRUCTED":
            continue
        ad = admins.get(lk.get("AdministrationId")) or {}
        t = str(lk["OperatingTimesId"]) if lk.get("OperatingTimesId") is not None else None
        i = [lk.get("PhoneNumber") or "", vhf.get(("lock", lk["Id"]), []), 1 if lk.get("IsRemoteControlled") else 0,
             (lk.get("Note") or "").strip(), t if t in optimes else None, ad.get("Name") or "", ad.get("PhoneNumber") or ""]
        ref = lk.get("ReferenceLevelBeBu") or ""
        locks.append([round(p[0], 6), round(p[1], 6), lk.get("Name") or "", i if any(i) else None,
                      chambers.get(lk["Id"], []), "" if ref == "UNSPECIFIED" else ref, outline(lk.get("Geometry"))])
    json.dump({"source": "Rijkswaterstaat FIS", "geogeneration": gen, "openings": out, "bridgeinfo": info,
               "locks": locks, "optimes": optimes}, open(argv[0], "w"))
    print(f"FIS: {len(out)} openings of {len(set(o['bridge'] for o in out))} bridges "
          f"({sum(1 for o in out if o['clearance'] is not None)} with a clearance), {len(locks)} locks "
          f"({sum(1 for x in locks if x[3] and x[3][4])} with operating times) -> {argv[0]}")


if __name__ == "__main__":
    main(sys.argv[1:])
