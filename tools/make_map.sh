#!/bin/sh
# Make the offline map for the app: a region cut out of Protomaps' daily OpenStreetMap
# build (https://docs.protomaps.com/basemaps/downloads), without processing the planet:
# `pmtiles extract` fetches only the tiles of the region over HTTP.
#
#   tools/make_map.sh                    -> per region on in tools/regions.txt (now: nl):
#                                           release/map/nl-<date>.pmtiles (zoom 0-14)
#                                           and release/map/nl-waterways-<date>.json.gz (routing)
#                                           and release/map/nl-names-<date>.json.gz (search)
#   REGION=ams BBOX=4.75,52.30,5.05,52.43 MAXZOOM=15 tools/make_map.sh   (a small test map)
#
# Zoom 14 is enough: the map shows that detail enlarged further in. The Netherlands at
# zoom 14 is about 830 MB (zoom 15: 2 GB). The app uses the newest .pmtiles file in its
# updates folder. Map data (c) OpenStreetMap contributors, ODbL; tiles: Protomaps.
# The waterway network for routing (tools/make_waterways.py) comes from Geofabrik's
# OpenStreetMap extract of the region (GEOFABRIK=europe/netherlands; about 1.3 GB, only
# downloaded for this, and for the names); WATERWAYS=0 skips both.
# Needs the pmtiles CLI (brew install pmtiles, or go install github.com/protomaps/go-pmtiles@latest)
# and osmium (brew install osmium-tool / apt install osmium-tool).
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
# One region from the environment (REGION, BBOX, GEOFABRIK), or else every region that is
# on in tools/regions.txt.
if [ -z "$REGION" ]; then
    mkdir -p "$root/release/map"
    : > "$root/release/map/latest.txt.all"
    grep -v '^[[:space:]]*#' "$root/tools/regions.txt" | grep -v '^[[:space:]]*$' | while read -r name bbox path; do
        REGION="$name" BBOX="$bbox" GEOFABRIK="$path" "$0"
        cat "$root/release/map/latest.txt" >> "$root/release/map/latest.txt.all"
    done
    mv "$root/release/map/latest.txt.all" "$root/release/map/latest.txt"
    exit 0
fi
BBOX=${BBOX:-3.2,50.7,7.3,53.6}
MAXZOOM=${MAXZOOM:-14}
PMTILES=${PMTILES:-pmtiles}
GEOFABRIK=${GEOFABRIK:-europe/netherlands}
WATERWAYS=${WATERWAYS:-1}
mkdir -p "$root/release/map"
build=""
for back in 0 1 2 3 4 5 6; do
    d=$(date -u -d "-$back day" +%Y%m%d 2>/dev/null || date -u -v-"$back"d +%Y%m%d)
    if curl -sfI "https://build.protomaps.com/$d.pmtiles" >/dev/null; then build=$d; break; fi
done
[ -n "$build" ] || { echo "no Protomaps daily build found for the last 7 days"; exit 1; }
out="$root/release/map/$REGION-$build.pmtiles"
echo "== $REGION from build $build, bbox $BBOX, zoom 0-$MAXZOOM"
"$PMTILES" extract "https://build.protomaps.com/$build.pmtiles" "$out" --bbox="$BBOX" --maxzoom="$MAXZOOM"
"$PMTILES" verify "$out"
ls -l "$out"
echo "$out" > "$root/release/map/latest.txt"

if [ "$WATERWAYS" = 1 ]; then
    tmp=$(mktemp -d)
    echo "== waterways: Geofabrik $GEOFABRIK"
    get="curl -sfL --retry 5 --retry-all-errors --retry-delay 20 --connect-timeout 30"
    $get "https://download.geofabrik.de/$GEOFABRIK-latest.osm.pbf" -o "$tmp/region.osm.pbf" || {
        echo "Geofabrik not reachable: the same extract from the openstreetmap.fr mirror"
        $get "https://download.openstreetmap.fr/extracts/$GEOFABRIK-latest.osm.pbf" -o "$tmp/region.osm.pbf"
    }
    osmium tags-filter "$tmp/region.osm.pbf" w/waterway=canal,river,fairway,tidal_channel -o "$tmp/ww.osm.pbf"
    osmium export "$tmp/ww.osm.pbf" -f geojsonseq --geometry-types=linestring -o "$tmp/ww.geojsonseq"
    osmium tags-filter "$tmp/region.osm.pbf" w/bridge w/man_made=bridge -o "$tmp/br.osm.pbf"
    osmium export "$tmp/br.osm.pbf" -f geojsonseq -o "$tmp/br.geojsonseq"
    # municipal boundaries, for the local speed rules (tools/speed_rules.json)
    osmium tags-filter "$tmp/region.osm.pbf" r/boundary=administrative -o "$tmp/adm.osm.pbf"
    osmium export "$tmp/adm.osm.pbf" -f geojsonseq --geometry-types=polygon -o "$tmp/adm.geojsonseq"
    ww="$root/release/map/$REGION-waterways-$build.json.gz"
    fis=""
    if [ "$REGION" = nl ]; then                    # Rijkswaterstaat's bridge clearances (the Netherlands)
        python3 -I "$root/tools/fis_openings.py" "$tmp/fis.json" && fis="--fis $tmp/fis.json"
    fi
    python3 -I "$root/tools/make_waterways.py" "$tmp/ww.geojsonseq" "$ww" "$tmp/br.geojsonseq" $fis \
        --speed-rules "$root/tools/speed_rules.json" --areas "$tmp/adm.geojsonseq" \
        --rules "$root/tools/waterway_rules.json"
    echo "$ww" >> "$root/release/map/latest.txt"
    # streets, places, lakes and marinas, for the search on the map
    osmium tags-filter "$tmp/region.osm.pbf" w/highway -o "$tmp/hw.osm.pbf"
    osmium tags-filter "$tmp/hw.osm.pbf" w/name -o "$tmp/st.osm.pbf"
    osmium export "$tmp/st.osm.pbf" -f geojsonseq --geometry-types=linestring -o "$tmp/st.geojsonseq"
    osmium tags-filter "$tmp/region.osm.pbf" n/place wr/natural=water wr/leisure=marina -o "$tmp/pl.osm.pbf"
    osmium export "$tmp/pl.osm.pbf" -f geojsonseq --geometry-types=point,polygon -o "$tmp/pl.geojsonseq"
    names="$root/release/map/$REGION-names-$build.json.gz"
    python3 -I "$root/tools/make_names.py" "$tmp/st.geojsonseq" "$tmp/pl.geojsonseq" "$tmp/adm.geojsonseq" "$names"
    echo "$names" >> "$root/release/map/latest.txt"
    rm -r "$tmp"
fi
