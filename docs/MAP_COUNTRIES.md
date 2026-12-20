# Map data for other countries

What it takes to offer the map outside the Netherlands, and where the data is. Looked up on
2026-12-20; nothing of this is built yet. "Checked" = queried ourselves that day; "read" = from the
source's own pages or a search result, to be checked before use.

## What works anywhere

`tools/make_map.sh` makes the map, the routing network and the search names from OpenStreetMap for any
region: switch it on in `tools/regions.txt`. The app joins regions where they meet. What differs per
country is the detail: bridge heights, lock sizes, depths, hours, phone and VHF. In the Netherlands
those come from Rijkswaterstaat's FIS (`tools/fis_openings.py`) and hand-made rules
(`tools/waterway_rules.json`); elsewhere they need a source of their own.

OpenStreetMap alone, checked: bridge clearances (nodes with `seamark:bridge:clearance_height`) 2,392 in
the Netherlands and 443 in Belgium; waterways with a `maxdraft` 136 and 17. Other countries: not counted
(the public Overpass server timed out).

## Per country

| Area | Source | What it has | Terms |
|---|---|---|---|
| BE, DE, FR, LU, AT, CZ, SK, HU, HR, RS, RO, BG (and NL) | EuRIS (below) | bridges, locks, hours, phone, VHF on the main waterways | free, credit required |
| USA | National Bridge Inventory (below) | 4,576 bridges with a navigation clearance above 0 (checked) | not checked |
| USA | Army Corps inland charts, ienccloud.us (S-57, geodatabase) | rivers, locks, bridges; 276 lock chambers (read) | not checked |
| USA | NOAA ENC, charts.noaa.gov/ENCs (S-57) | coast and large rivers, with bridge clearances (read) | free download (read) |
| Canada | CHS NONNA, open.canada.ca | depths, 10 and 100 m grid; "non-navigational" (checked) | Open Government Licence - Canada |
| Canada | CHS electronic charts (S-57) | the full charts | a map service under the open licence, "not for navigation"; the files under CHS's own licence |
| Canada | Parks Canada, "Navigation data" pages of the Rideau Canal and the Trent-Severn | clearance per bridge, lock lift (read) | web pages only: ask |
| Great Britain | Canal & River Trust, data-canalrivertrust.opendata.arcgis.com | locks, bridges, winding holes: name and position, no sizes or heights (checked) | Open Government Licence on the locks layer; look per layer |
| Finland | Väylävirasto WFS, avoinapi.vaylapilvi.fi/vaylatiedot/wfs | 3,811 fairway areas with depth, 46 locks with sizes, opening bridges, speed limits (checked) | not checked |
| Norway | Kystverket (geonorge.no): fairways; Kartverket: depths | main and secondary fairways, depths (read) | listed as open data |
| Ireland | Waterways Ireland, data.gov.ie | canal outlines only (checked) | CC BY 4.0 |
| SE, DK, PL, CH, IT, ES, the rest | nothing usable found in a quick search | | |

## EuRIS

The shared portal of the 13 waterway authorities: FIS's counterpart, with nearly the same fields.

- API descriptions: eurisportal.eu/doc/api; guide: developer.eurisportal.eu/docs. Base:
  `https://www.eurisportal.eu/visuris/api/`.
- Bridges: `BridgeAreas/GetCompactBridgeAreas` (heights, reference level, VHF, opens or not), details with
  `BridgeAreas/GetBridgeArea?isrs=` and `BridgeAreas/GetBridgeOpenings` (per opening: height, width).
- Locks: `Locks_v2/GetCompactLocks` (phone, VHF), chambers: `Sublocks/GetSublocks` (length, width, depth; cm).
- Hours: `/api/v3/operation-times/{isrs}`.
- Pages of 100 (`$top`, `$skip`; `nextPageLink` stays empty). Worked without an account; reading pages
  quickly gives 429 (it did at about 5 a second): go slowly. For permanent use they ask for an
  account with an API token (free).
- Credit to show: "API/Service [name] incorporated from EuRIS (eurisportal.eu)".
- A copy as one file, for trying out: zenodo.org/records/17298014 (mid-2025, CC BY 4.0, "research only").

How complete (bridges: that copy; locks: the API, 2026-12-20):

| | Bridge openings | with a height | Locks |
|---|---|---|---|
| FR | 4,075 | 1,451 | 2,105 |
| DE | 2,297 | 1,758 | 233 |
| BE | 752 | 561 | 104 |
| CZ | 216 | 129 | 56 |
| AT | 176 | 116 | 10 |
| HU | 90 | 46 | - |
| RS | 90 | 29 | 3 |
| RO | 65 | 36 | 6 |
| SK | 32 | 19 | 1 |
| HR | 19 | 19 | - |
| BG | 7 | 3 | - |
| LU | 5 | 5 | 4 |
| NL | 3,900 | 0 | 486 |

- **Keep FIS for the Netherlands:** the copy has no Dutch bridge heights.
- **The level a height is measured from differs per country**, and is the main risk: codes such as TAW
  (Belgium) and DHHN (Germany) are land survey levels, so such a height may not be the room above the
  water. Settle this per country, with some bridges of known height, before the planner uses it.
- Only the main waterways: small canals will often be missing.

## National Bridge Inventory (USA)

`https://services.arcgis.com/xOi1kZaI0eWDREZv/arcgis/rest/services/NTAD_National_Bridge_Inventory/FeatureServer/0`:
`NAVIGATION_038` ('1': 4,213 bridges), `NAV_VERT_CLR_MT_039` and `NAV_HORR_CLR_MT_040` (by their names: metres).

## What the app needs for it

- A fetch tool per source that writes what `fis_openings.py` writes; `make_map.sh` runs that one only for `nl`.
- Feet and mph: `WaterNet.len` (router.js) reads metres only, `parseSpeed` (route.js) km/h and knots. Anything
  else counts as unknown.
- The panels name "Rijkswaterstaat (FIS)" as the source (mapinfo.js), and know FIS's level codes only.
- `make_names.py` takes the town from administrative levels 10 and 8, chosen for the Netherlands.
- Depths stay the weak spot: the Dutch ones are largely entered by hand from local rules.

Order when the need arises: Belgium (borders the present map, well covered), then Germany and France
(the same source), then the USA and Canada (separate imports, feet).
