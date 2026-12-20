/* app/search.js -- search on the map: waterways, bridges, locks, streets, places.
 * Part of the display's app.js: tools/build_web.py joins web/app/*.js in the order of
 * its APP_PARTS into one script (one scope). */

/* ---- The panel lies over the right column. Waterways, bridges and locks come from the routing
 * network; streets, places, lakes and marinas from <region>-names-<date>.json.gz (release "Map",
 * tools/make_names.py): without that file the search has only the first three and says so.
 * Tapping a result shows it on the map with its details; in the planner it adds a pin there. */
let names = null, namesKey = '', namesLoading = null, searchHits = [], searchT = 0, namesMissing = false;

/* the newest names file per region (its name up to the first '-') */
function namesFiles() {
    const best = {};
    for (const f of downloaded()) if (kind(f.name) === 'names') { const r = f.name.split('-')[0]; if (!best[r] || f.name > best[r]) best[r] = f.name; }
    return Object.values(best).sort();
}
async function loadNamesNow() {
    const net = await loadWaterNet(), files = namesFiles(), key = waterNetKey + '|' + files.join('|');
    if (names && namesKey === key) return names;
    const ix = new NameIndex();
    if (net) ix.addNet(net);
    for (const f of files) ix.addNames(await fetchGz(f));
    namesMissing = !files.length;
    names = ix; namesKey = key;
    return names;
}
function loadNames() {
    if (!namesLoading) namesLoading = loadNamesNow().finally(() => { namesLoading = null; });
    return namesLoading;
}

/* where "near" is measured from: the boat, else the middle of the map */
function searchFrom() {
    const here = gpsHere();
    if (here) return here;
    try { const c = JSON.parse(BoatMap.center()); return c.length === 2 ? c : null; } catch (e) { return null; }
}

const searchOpen = () => !$('#searchpanel').hidden;
function openSearch() {
    $('#searchpanel').hidden = false;
    $('#map-search').classList.add('on');
    $('#search-in').focus();
    $('#search-in').select();
    runSearch();
}
function closeSearch() {
    $('#searchpanel').hidden = true;
    $('#map-search').classList.remove('on');
    $('#search-in').blur();
}

const FOUND_KIND = { canal: 'Waterway', bridge: 'Bridge', lock: 'Lock', water: 'Water', marina: 'Marina', place: 'Place', area: 'Area', street: 'Street' };
async function runSearch() {
    const note = (t) => { $('#search-note').textContent = t; };
    if (!names) note('Loading the names\u2026');
    let ix;
    try { ix = await loadNames(); } catch (e) { note('The names could not be read: ' + e.message); return; }
    const text = $('#search-in').value;                          /* as it is now: typing went on meanwhile */
    searchHits = ix.find(text, searchFrom());
    $('#search-list').innerHTML = searchHits.map((r, i) => `<button data-found="${i}"><b>${esc(r.name)}</b><small>${FOUND_KIND[r.kind]}` +
        `${r.town ? ' \u00B7 ' + esc(r.town) : ''}${r.km === null ? '' : ' \u00B7 ' + fmtKm(r.km * 1000)}</small></button>`).join('');
    $('#search-list').scrollTop = 0;
    note((NameIndex.norm(text).length < 2 ? 'Type a name.' : searchHits.length ? '' : 'Nothing found.') +
        (namesMissing ? ' Streets and places need the file \u201CNames (search)\u201D: Settings \u2192 Updates & kiosk, release \u201CMap\u201D.' : ''));
}

function pickFound(e) {
    const b = e.target.closest('button[data-found]'), r = b && searchHits[+b.dataset.found];
    if (!r) return;
    closeSearch();
    BoatMap.showSpot(r.lon, r.lat);
    if (planner) { addPin(r.lon, r.lat, r.name); return; }
    if (r.lock !== undefined) selectInfo({ lock: r.lock });
    else if (r.bridge !== undefined) selectInfo({ bridge: r.bridge });
    else if (r.edge !== undefined) selectInfo({ water: waterNet.waterwayOf(r.edge) });
    else selectInfo({ place: r });
    info.found = r;                                              /* "Route here" (renderInfo) */
    renderInfo();
}

/* from a found place's panel: the planner, with a pin there */
function routeToFound(r) {
    info = null;
    highlight(null);
    renderInfo();
    planner = true;
    addPin(r.lon, r.lat, r.name);
}

function bindSearch() {
    $('#map-search').onclick = () => (searchOpen() ? closeSearch() : openSearch());
    $('#search-close').onclick = closeSearch;
    $('#search-in').oninput = () => { clearTimeout(searchT); searchT = setTimeout(runSearch, 200); };
    $('#search-in').onkeydown = (e) => { if (e.key === 'Enter') e.target.blur(); };      /* the keyboard away: the whole list */
    $('#search-list').onclick = pickFound;
}
