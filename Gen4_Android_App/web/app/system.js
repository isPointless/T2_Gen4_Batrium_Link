/* app/system.js -- the modal dialog, updates, kiosk, firmware check.
 * Part of the display's app.js: tools/build_web.py joins web/app/*.js in the order of
 * its APP_PARTS into one script (one scope). */

/* ---------------------------------------------------------------- modal */

let modalDone = null;
/** ask(title, text, { yes, no, input }) -> true / false, or the typed text / null with input */
function ask(title, text, o = {}) {
    if (modalDone) modalDone(null);
    $('#modal-title').textContent = title;
    $('#modal-text').textContent = text;
    const inp = $('#modal-input'), eye = $('#modal-eye');
    $('#modal-inrow').hidden = !o.input;
    $('#modal').classList.toggle('top', !!o.input);
    inp.classList.toggle('txt', !!(o.text || o.secret));
    eye.hidden = !o.secret;                      /* a password can be shown to check it; hidden at first */
    eye.textContent = 'Show';
    eye.onclick = () => { const show = inp.type === 'password'; inp.type = show ? 'text' : 'password'; eye.textContent = show ? 'Hide' : 'Show'; inp.focus(); };
    inp.value = o.value || '';
    /* default: a PIN (hidden digits); o.text: plain text, e.g. a name; o.secret: hidden text, e.g.
     * a WiFi password. Names and passwords: no capitals or corrections from the keyboard */
    inp.type = o.text ? 'text' : 'password';
    inp.inputMode = o.text || o.secret ? 'text' : 'numeric';
    inp.autocapitalize = o.text || o.secret ? 'off' : '';
    inp.spellcheck = false;
    inp.autocomplete = 'off';
    inp.maxLength = o.maxLength || 64;
    $('#modal-progress').hidden = true;
    $('#modal-yes').hidden = false;
    $('#modal-no').hidden = o.no === false;
    $('#modal-yes').textContent = o.yes || 'OK';
    $('#modal-no').textContent = o.no || 'Cancel';
    $('#modal').hidden = false;
    if (o.input) setTimeout(() => inp.focus(), 50);
    return new Promise((resolve) => {
        modalDone = (v) => { modalDone = null; $('#modal').hidden = true; resolve(v); };
        $('#modal-yes').onclick = () => modalDone(o.input ? inp.value : true);
        $('#modal-no').onclick = () => modalDone(o.input ? null : false);
    });
}
function progress(title, text, frac) {
    $('#modal-title').textContent = title;
    $('#modal-text').textContent = text;
    $('#modal-inrow').hidden = true;
    $('#modal').classList.remove('top');
    $('#modal-progress').hidden = false;
    $('#modal-bar').style.width = Math.round(frac * 100) + '%';
    $('#modal-yes').hidden = true;
    $('#modal-no').hidden = true;
    $('#modal').hidden = false;
}
function closeModal() { if (modalDone) modalDone(null); else $('#modal').hidden = true; }

/* ---------------------------------------------------------------- updates
 * Releases of the GitHub repository (Updater.kt): assets *.apk (this app) and *.bin
 * (T2 link firmware). Downloads stay on the tablet; nothing happens without a yes. */

const verOf = (s) => { const m = /(\d+)\.(\d+)\.(\d+)/.exec(s || ''); return m ? [+m[1], +m[2], +m[3]] : null; };
const verCmp = (a, b) => { for (let i = 0; i < 3; i++) if (a[i] !== b[i]) return a[i] - b[i]; return 0; };
const kind = (name) => (/\.apk$/i.test(name) ? 'app' : /\.bin$/i.test(name) ? 'fw' : /\.pmtiles$/i.test(name) ? 'map'
    : /waterways.*\.json\.gz$/i.test(name) ? 'route' : /-names-.*\.json\.gz$/i.test(name) ? 'names' : null);
const KIND_LABEL = { app: 'App', fw: 'T2 link firmware', map: 'Map (offline)', route: 'Waterways (routing)', names: 'Names (search)' };
/* Only the newest two releases (vX.Y.Z) are listed, plus those without a version (the map).
 * Nothing older than the older of the two is installed or flashed: one step back is
 * possible, further not (the T2 link refuses that itself too, see ota.c). */
const KEEP_RELEASES = 2;
function trimReleases(list) {
    const ver = list.filter((r) => verOf(r.tag_name)).sort((a, b) => verCmp(verOf(b.tag_name), verOf(a.tag_name)));
    return [...ver.slice(0, KEEP_RELEASES), ...list.filter((r) => !verOf(r.tag_name))];
}
/* the oldest version still allowed: the older of the listed releases (null: none known) */
function versionFloor() {
    const v = releases.map((r) => verOf(r.tag_name)).filter(Boolean).sort(verCmp);
    return v.length ? v[0] : null;
}
/* the T2 link's settings are locked: it takes no firmware older than it runs (ota.c), so an
 * older version (maybe one without the lock) can't undo the lock; that needs USB */
function lockedOlder(name) {
    const v = verOf(name), cur = verOf(linkState === 'up' && link.info ? link.info.fw : '');
    return typeof t2Locked === 'function' && t2Locked() && !!(v && cur && verCmp(v, cur) < 0);
}
const tooOld = (name) => { const v = verOf(name), f = versionFloor(); return !!(v && f && verCmp(v, f) < 0); };
let releases = stored('releases', []);
releases = Array.isArray(releases) ? trimReleases(releases) : [];
let releasesT = +stored('releasesT', 0);                 /* when the list was fetched from GitHub */
const dl = new Map();          /* name -> { done, total } while downloading */

function mapInUse() { try { const f = window.BoatMap && BoatMap.file ? BoatMap.file() : ''; return f ? JSON.parse(f).name : ''; } catch (e) { return ''; } }
function downloaded() {
    try { return JSON.parse(window.Updater ? Updater.files() : '[]'); } catch (e) { return []; }
}

function renderUpdates() {
    if (!window.Updater) { $('#rel-list').innerHTML = '<p class="note">Only in the Android app.</p>'; return; }
    $('#upd-folder').textContent = Updater.folder();
    const have = new Map(downloaded().map((f) => [f.name, f]));
    const appV = verOf(Device.appVersion()), fwV = verOf(linkState === 'up' && link.info ? link.info.fw : '');
    const row = (name, label, size, url) => {
        const k = kind(name), f = have.get(name), d = dl.get(name);
        const v = verOf(name);
        const cur = k === 'app' ? appV : fwV;
        const note = v && cur ? (verCmp(v, cur) > 0 ? ' \u00B7 newer' : verCmp(v, cur) === 0 ? ' \u00B7 installed' : ' \u00B7 older') : '';
        let act;
        /* the same name, another size than the release's: changed on GitHub (e.g. a map rebuilt the
         * same day). Only when the list is newer than the file: one downloaded after the list was
         * fetched is at least as new as the list says */
        const changed = f && url && size && f.size !== size && releasesT > f.time;
        if (d) act = `<small>${d.total ? Math.round(100 * d.done / d.total) : 0} %</small>`;
        else if (f && (k === 'app' || k === 'fw') && tooOld(name)) act = '<small>too old to install</small>' +
                          `<button class="btn small" data-do="rm" data-n="${esc(name)}">Delete</button>`;
        else if (f && k === 'fw' && lockedOlder(name)) act = '<small>locked: older firmware only over USB</small>' +
                          `<button class="btn small" data-do="rm" data-n="${esc(name)}">Delete</button>`;
        else if (changed) act = '<small>changed on GitHub</small>' +
                          `<button class="btn small primary" data-do="dl" data-n="${esc(name)}" data-u="${esc(url)}">Update</button>`;
        else if (f && (k === 'map' || k === 'route' || k === 'names')) act = `<small>${mapInUse() === name || (k === 'route' && window.BoatMap && BoatMap.waterways && BoatMap.waterways() === name) ? 'in use' : 'on the tablet'}</small>` +
                          `<button class="btn small" data-do="rm" data-n="${esc(name)}">Delete</button>`;
        else if (f) act = `<button class="btn small primary" data-do="${k}" data-n="${esc(name)}">${k === 'app' ? 'Install' : 'Flash'}</button>` +
                          `<button class="btn small" data-do="rm" data-n="${esc(name)}">Delete</button>`;
        else act = url ? `<button class="btn small" data-do="dl" data-n="${esc(name)}" data-u="${esc(url)}">Download</button>` : '';
        return `<div class="asset"><span>${esc(label)}<small> ${esc(name)} \u00B7 ${Math.round(size / 1024)} kB${note}</small></span>${act}</div>`;
    };
    let html = '';
    for (const r of releases) {
        const assets = (r.assets || []).filter((a) => kind(a.name));
        if (!assets.length) continue;
        html += `<div class="rel"><div class="h"><b>${esc(r.name || r.tag_name)}</b><span>${esc((r.published_at || '').slice(0, 10))}${r.prerelease && r.tag_name !== 'map' ? ' \u00B7 pre-release' : ''}</span></div>` +
            assets.map((a) => row(a.name, KIND_LABEL[kind(a.name)], a.size, a.browser_download_url)).join('') + '</div>';
    }
    $('#rel-list').innerHTML = html || '<p class="note">No releases loaded. "Check now" needs internet.</p>';
    const inReleases = new Set(releases.flatMap((r) => (r.assets || []).map((a) => a.name)));
    const local = [...have.values()].filter((f) => kind(f.name) && !inReleases.has(f.name));
    $('#dl-list').innerHTML = local.length ? '<div class="rel"><div class="h"><b>Other files on the tablet</b></div>' +
        local.map((f) => row(f.name, KIND_LABEL[kind(f.name)], f.size, null)).join('') + '</div>' : '';
}

window.UPD = {
    onReleases(json, err) {
        if (err) { toast('GitHub: ' + err); return; }
        try {
            releases = trimReleases(JSON.parse(json).filter((r) => !r.draft).map((r) => ({
                name: r.name, tag_name: r.tag_name, published_at: r.published_at, prerelease: r.prerelease,
                assets: (r.assets || []).map((a) => ({ name: a.name, size: a.size, browser_download_url: a.browser_download_url })),
            })));
            localStorage.setItem('releases', JSON.stringify(releases));
            releasesT = Date.now();
            localStorage.setItem('releasesT', JSON.stringify(releasesT));
            toast(releases.length ? `${releases.length} release(s) found` : 'No releases on GitHub yet');
        } catch (e) { toast('GitHub: unexpected answer'); }
        renderUpdates();
    },
    onProgress(name, done, total) { dl.set(name, { done, total }); renderUpdates(); },
    onDownloaded(name, ok, err) {
        dl.delete(name);
        if (ok && kind(name) === 'route') { waterNet = null; waterNetKey = ''; names = null; }   /* a new network (maybe the same name): load it again */
        if (ok && kind(name) === 'names') names = null;
        if (ok && window.Updater) Updater.releases();          /* and the list afresh, so sizes compare with what is there now */
        toast(ok ? `Downloaded ${name}` : `Download failed: ${err}`);
        renderUpdates();
    },
    onInstall(state, text) {
        if (state === 'failed') { closeModal(); ask('Update not installed', text || 'install failed', { no: false }); }
        else if (state === 'done') toast('App updated');
        else if (text) toast(text);
    },
};

async function installApp(name) {
    if (!Updater.canInstall()) {
        if (await ask('Allow updates', 'Android must first allow this app to install updates. Switch on "Allow from this source" on the next page, then come back and press Install again.', { yes: 'Open' }))
            Updater.allowInstalls();
        return;
    }
    if (tooOld(name)) return ask('Too old', `${name} is older than the previous release (${versionFloor().join('.')}). Only the newest and the one before it can be installed.`, { no: false });
    if (!await ask('Install the app update?', `${name}\n\nThe app closes and starts again with the new version. Its settings are kept.`, { yes: 'Install' })) return;
    toast('Installing…');
    Updater.installApk(name);
}

async function flashFirmware(name) {
    if (linkState !== 'up') return ask('Not connected', 'Connect to the T2 link first.', { no: false });
    const f = downloaded().find((x) => x.name === name);
    if (!f) return;
    if (tooOld(name)) return ask('Too old', `${name} is older than the previous release (${versionFloor().join('.')}). ` +
        'Only the newest firmware and the one before it can be flashed; the T2 link refuses older ones too.', { no: false });
    if (lockedOlder(name)) return ask('Locked', `${name} is older than the firmware the T2 link runs. While its settings are ` +
        'locked it only takes newer firmware over Bluetooth: an older version might not have the lock. Unlock it over USB ' +
        '(the flasher page, \u201CSettings lock\u201D) first, or install the older firmware from the flasher page.', { no: false });
    const cur = link.info ? link.info.fw : '?';
    if (!await ask('Update the T2 link?', `${name} (${Math.round(f.size / 1024)} kB)\nnow: ${cur}\n\n` +
        'It takes one to two minutes. Meanwhile the screens show no new values; the thrusters are not affected. ' +
        'At the end the T2 link checks the firmware and restarts. If the new firmware fails to start, it goes back to the old one.', { yes: 'Flash' })) return;
    const img = new Uint8Array(f.size);
    for (let off = 0; off < f.size; off += 49152) img.set(b64decode(Updater.readChunk(name, off, 49152)), off);
    if (img[0] !== 0xE9) return ask('Not firmware', 'This file is not an ESP32 firmware image.', { no: false });
    let fi = null;
    try { fi = await fwImageInfo(img); } catch (e) { /* no crypto.subtle: the T2 link still checks */ }
    /* not the project's signature: normally not sent. "Send anyway" lets the T2 link refuse
     * it itself (a test of its signature check; it keeps its firmware either way). */
    if (fi && fi.keyDigest !== FW_KEY_DIGEST &&
        !await ask('Not the project\u2019s firmware', (fi.keyDigest ? 'This file is signed with another key than the project\u2019s.'
            : 'This file is not signed.') + ' The T2 link will refuse it and keep its current firmware.', { yes: 'Send anyway (test)', no: 'Cancel' })) return;
    if (fi && link.info && fi.sha256 && fi.sha256 === link.info.fwSha256 && fi.keyDigest === link.info.keyDigest)
        if (!await ask('Already installed', 'The T2 link runs exactly this firmware already. Send it anyway?', { yes: 'Send' })) return;
    const t0 = Date.now();
    progress('Updating the T2 link', 'Sending…', 0);
    if (window.Native && Native.setFast) Native.setFast(true);         /* a fast connection while sending */
    try { await link.subscribe(SUB.STATE); } catch (e) { /* fewer notifications while sending; not essential */ }
    try {
        const r = await link.updateFirmware(img, (done, total) => {
            const sec = (Date.now() - t0) / 1000, rate = done / Math.max(sec, 0.1);
            progress('Updating the T2 link', `${Math.round(done / 1024)} of ${Math.round(total / 1024)} kB \u00B7 about ${Math.max(0, Math.round((total - done) / rate))} s left`, done / total);
        });
        closeModal();
        ask('T2 link updated', ((r && r.text) || 'Restarting') + `\nSent in ${Math.round((Date.now() - t0) / 1000)} s. It reconnects by itself.`, { no: false });
    } catch (e) {
        closeModal();
        try { await link.subscribe(SUB.ALL); } catch (x) { /* gone */ }
        ask('Update failed', e.message + '\n\nThe T2 link keeps its current firmware.', { no: false });
    } finally {
        if (window.Native && Native.setFast) Native.setFast(false);
    }
}

function bindUpdates() {
    $('#btn-releases').onclick = () => { if (window.Updater) { toast('Asking GitHub…'); Updater.releases(); } };
    const click = async (e) => {
        const b = e.target.closest('button[data-do]');
        if (!b) return;
        const n = b.dataset.n;
        if (b.dataset.do === 'dl') {
            if (kind(n) === 'map') {
                if (Updater.metered && Updater.metered()) return ask('Not over mobile data', 'Maps are large (several hundred MB). Download them over Wi-Fi (at home or in the marina), not over the boat\u2019s 4G.', { no: false });
                if (!await ask('Download the map?', `${n}\n\nThis is a large file; it is used without internet afterwards. The newest map on the tablet is used.`, { yes: 'Download' })) return;
            }
            dl.set(n, { done: 0, total: 0 }); renderUpdates(); Updater.download(b.dataset.u, n);
        }
        else if (b.dataset.do === 'rm') { if (await ask('Delete?', n, { yes: 'Delete' })) { Updater.remove(n); renderUpdates(); } }
        else if (b.dataset.do === 'app') installApp(n);
        else if (b.dataset.do === 'fw') flashFirmware(n);
    };
    $('#rel-list').onclick = click;
    $('#dl-list').onclick = click;
}

/* ---------------------------------------------------------------- kiosk */

function kioskState() { try { return JSON.parse(Device.kioskState()); } catch (e) { return { owner: false, enabled: false, locked: false }; } }

function renderKiosk() {
    if (!window.Device) return;
    const k = kioskState();
    segSet('#set-kiosk', k.enabled ? 1 : 0);
    $('#row-android').hidden = k.locked;
    $('#row-owner').hidden = !k.owner;
    const t = k.owner
        ? 'Full kiosk: this app is the tablet\u2019s home screen; no status bar, no lock screen; the screen stays on while charging. The power button menu still works.'
        : 'Basic kiosk (screen pinning). For a full kiosk, make this app the device owner once over USB: adb shell dpm set-device-owner app.gen4boat.monitor/.AdminReceiver (see FUNCTION_GUIDE.md).';
    if ($('#kiosk-note').textContent !== t) $('#kiosk-note').textContent = t;
}

function bindKiosk() {
    if (!window.Device) return;
    $$('#set-kiosk button').forEach((b) => b.onclick = async () => {
        const on = b.dataset.v === '1';
        if (on) { Device.setKiosk(true, ''); setTimeout(renderSettings, 500); return; }
        const pin = await ask('Leave kiosk mode', 'Enter the kiosk PIN (0000 until you change it).', { input: true, yes: 'Leave' });
        if (pin === null) return;
        if (!Device.setKiosk(false, pin)) toast('Wrong PIN');
        setTimeout(renderSettings, 500);
    });
    $('#btn-pin').onclick = async () => {
        const old = await ask('Change the kiosk PIN', 'Current PIN (0000 until changed):', { input: true, yes: 'Next' });
        if (old === null) return;
        const neu = await ask('Change the kiosk PIN', 'New PIN, 4 to 8 digits:', { input: true, yes: 'Save' });
        if (neu === null) return;
        toast(Device.setKioskPin(old, neu) ? 'PIN changed' : 'Not changed: wrong PIN, or not 4 to 8 digits');
    };
    $('#btn-android').onclick = () => Device.openAndroidSettings();
    $('#btn-owner').onclick = async () => {
        const pin = await ask('Release device owner', 'The app stops being the tablet\u2019s device owner (needed before it can be uninstalled). The kiosk is switched off. Enter the kiosk PIN:', { input: true, yes: 'Release' });
        if (pin === null) return;
        toast(Device.releaseOwner(pin) ? 'Device owner released' : 'Wrong PIN');
        setTimeout(renderSettings, 500);
    };
}

/* ---------------------------------------------------------------- firmware check
 * On connect the T2 link reports the SHA-256 of the key its firmware is signed with and
 * the firmware's own SHA-256 (INFO). The key must be the project's (FW_KEY_DIGEST, built
 * in); the checksum is matched against the firmware files on the tablet. A device
 * running foreign firmware could report anything, so this is a check for mistakes and
 * tampering in the open, not a proof; the proof is that the T2 link only installs updates
 * signed with the project key. */

const fwInfoCache = new Map();          /* file name -> { sha256, keyDigest } */
async function fileFwInfo(name, size) {
    if (fwInfoCache.has(name)) return fwInfoCache.get(name);
    const img = new Uint8Array(size);
    for (let off = 0; off < size; off += 49152) img.set(b64decode(Updater.readChunk(name, off, 49152)), off);
    let info = null;
    try { info = await fwImageInfo(img); } catch (e) { /* no crypto.subtle */ }
    fwInfoCache.set(name, info);
    return info;
}

let fwCheck = { state: 'unknown', text: '' };
let fwWarned = '';
async function checkFirmware() {
    const i = link && link.info;
    if (!i) return;
    const short = (h) => (h || '').slice(0, 8);
    if (i.keyDigest === undefined) fwCheck = { state: 'old', text: 'not reported (firmware before 1.3.1)' };
    else if (/^0+$/.test(i.keyDigest)) fwCheck = { state: 'bad', text: '\u26A0 unsigned firmware' };
    else if (i.keyDigest !== FW_KEY_DIGEST) fwCheck = { state: 'bad', text: `\u26A0 signed with an unknown key (${short(i.keyDigest)})` };
    else fwCheck = { state: 'ok', text: `\u2713 signed with the project key (${short(i.keyDigest)})` };
    if (i.fwSha256) {
        fwCheck.text += ` \u00B7 checksum ${short(i.fwSha256)}`;
        if (window.Updater) {
            for (const f of downloaded().filter((x) => kind(x.name) === 'fw')) {
                const fi = await fileFwInfo(f.name, f.size);
                /* the checksum doesn't cover the signature: the same firmware may be signed by another key */
                if (fi && fi.sha256 === i.fwSha256 && fi.keyDigest === i.keyDigest) { fwCheck.text += ` = ${f.name}`; break; }
            }
        }
    }
    if (fwCheck.state === 'bad' && fwWarned !== i.keyDigest) {
        fwWarned = i.keyDigest;
        ask('Unknown T2 link firmware', `The T2 link reports that its firmware is ${fwCheck.text.replace('\u26A0 ', '')}. ` +
            'It is not the firmware of this project, or it was built with another key. Updates from this app will be refused ' +
            'by it. If you didn\u2019t install it yourself, have the T2 link flashed again over USB (README.md).', { no: false });
    }
}
