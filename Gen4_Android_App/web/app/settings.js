/* app/settings.js -- settings: what the T2 link polls, its settings (Save + read back), display, Bluetooth PIN, screen, maps & navigation.
 * Part of the display's app.js: tools/build_web.py joins web/app/*.js in the order of
 * its APP_PARTS into one script (one scope). */

/* ---------------------------------------------------------------- views: what the T2 link polls
 * Per controller, for the screen shown: [signal key, period ms]. A Gen4 answers roughly
 * 100-200 reads per second; settings > Display shows the estimate for the home screen. */

const VIEW_DETAIL = [
    ['rpm', 200], ['trq_act', 200], ['trq_dem', 200], ['trq_dem_pct', 200],
    ['ibat', 200], ['i_ac', 200], ['vbat', 250], ['vcap', 250],
    ['v_ac', 250], ['mod', 250], ['trq_max', 500], ['trq_plim', 1000],
    ['t_hs', 1000], ['t_motor', 1000], ['t_motor_est', 1000],
    ['cb_temp', 1000], ['cb_volt', 1000], ['cb_ibat_mot', 1000], ['cb_ibat_reg', 1000],
    ['drive_state', 500], ['status', 500], ['fault', 1000], ['n_faults', 1000],
];
const VIEW_BACKGROUND = [['rpm', 1000], ['ibat', 1000]];

/** signal -> period for a card on the home screen */
function homeSignals(c) {
    const per = new Map();
    const put = (s, ms) => per.set(s, Math.min(per.get(s) || 1e9, ms));
    for (const f of c.fields) for (const s of (NF[f.k] ? NF[f.k].sigs : [])) put(s, f.ms || 1000);
    if (c.bars) put(barsSig(c), BARS_MS);
    return per;
}
function viewFor(scr, i) {
    const c = cfg.cards[i];
    if (scr === 'home' || scr === 'settings' || scr === 'map') return [...homeSignals(c)];
    if (scr === 'node') return i === detail ? VIEW_DETAIL.filter(([k]) => cfg.advanced || !ADVANCED_TILES.has(k)) : VIEW_BACKGROUND;
    return VIEW_BACKGROUND;
}

/* bus load: an SDO read is a request and an answer, 8 data bytes each: about 2 x 125 bits */
const BITS_PER_READ = 250, GEN4_READS_OK = 100;
function busEstimate(cards) {
    const kbit = (link && link.settings && link.settings.can) || 250;
    const nodes = cards.filter((c) => c.type === 'node').map((c) => {
        const per = homeSignals(c);
        return { c, reads: [...per.values()].reduce((a, ms) => a + 1000 / ms, 0) };
    });
    const reads = nodes.reduce((a, n) => a + n.reads, 0);
    return { kbit, nodes, reads, pct: 100 * reads * BITS_PER_READ / (kbit * 1000) };
}

/* ---------------------------------------------------------------- settings: T2 link (Save + read back)
 * Rows of settings that live on the T2 link. A change is only marked; "Save" sends the
 * changed ones, then reads the settings back: a row shows "received" only when the T2
 * link reports the new value. Settings that restart it are checked after it is back. */

const T2_BASIC = [
    { n: 'sleep', label: 'Sleep when the thrusters are off', opts: [[1, 'On'], [0, 'Off']] },
    { n: 'sleepconn', label: 'Sleep also while this app is connected', opts: [[0, 'No'], [1, 'Yes']] },
    { n: 'chgcheck', label: 'Asleep: wake to look for the shore charger every',
      sub: 'if the charger is on, the T2 link stays awake and reads the battery while it charges',
      opts: [[0, 'Never'], [3, '3 min'], [5, '5 min'], [10, '10 min'], [15, '15 min']], off: chargerOnB },
];
/* Advanced → Sleep */
const T2_SLEEP = [
    { n: 'sleepidle', label: 'Sleep after the thruster bus (CAN B) is quiet for', opts: [[30, '30 s'], [60, '1 min'], [300, '5 min'], [900, '15 min']] },
    { n: 'chglisten', label: 'Charger check: listen for', sub: 'each time it wakes to look for the charger; the charger reports every second',
      opts: [[3, '3 s'], [5, '5 s'], [10, '10 s'], [25, '25 s']], off: chargerOnB },
    { n: 'bmswake', label: 'Battery off at sleep: wake when it starts talking, then stay awake', sub: 's. Only for a battery bus that falls silent (Batrium switched off); one that always talks uses the charger check instead. 0 = never', num: [0, 3600] },
];
const KBIT = [[125, '125'], [250, '250'], [500, '500'], [1000, '1000']];
const T2_ADV = [
    { n: 'can', label: 'CAN B (thrusters) bit rate, kbit/s', sub: 'the Gen4 controllers; the TC charger too when it is on CAN B. Restarts the T2 link', opts: KBIT, restart: true },
    { n: 'pdo', label: 'Values from the controllers\u2019 PDOs', sub: 'reads which TPDOs are enabled when a controller comes online; values that arrive in PDOs are not polled',
      opts: [[1, 'On'], [0, 'Off']] },
    { n: 'quiet', label: 'Silent on the thruster bus while nobody watches', opts: [[1, 'On'], [0, 'Off']] },
    { n: 'bootdelay', label: 'Wait before talking to a controller that starts', sub: 's, 0–30: after the T2 link starts, and after a controller\u2019s key is switched on', num: [0, 30] },
    { n: 'timeout', label: 'SDO timeout', sub: 'ms', num: [10, 60000] },
    { n: 'alive', label: 'A controller is offline after', sub: 'ms without a frame', num: [200, 60000] },
    { n: 'probe', label: 'Look for an absent controller every', sub: 'ms; 0 = never', num: [0, 600000] },
    { n: 'ident', label: 'Identification attempts', num: [1, 255] },
    { n: 'fails', label: 'Failures in a row before a value is suspended', num: [1, 100] },
    { n: 'retry', label: 'Read a suspended value again every', sub: 'ms', num: [1000, 3600000] },
    { n: 'faultlist', label: 'Read the fault list when a controller comes online', opts: [[1, 'On'], [0, 'Off']] },
];

/* Advanced → Battery: the Batrium on CAN A */
const T2_BAT = [
    { n: 'bmskbit', label: 'CAN A (battery) bit rate, kbit/s', sub: 'as set in the WatchMon (Native 2.0: 500; Elcon profile: 250). Restarts the T2 link', opts: KBIT, restart: true },
    { n: 'bmsbase', label: 'Batrium base address', sub: 'Native 2.0, hex; 0 = find it; restarts the T2 link', hex: true, restart: true },
];
/* Basic → WiFi: the Batrium's broadcasts (the networks: wifiNets below) */
const T2_WIFI = [
    { n: 'wifi', label: 'Read the battery over WiFi', sub: 'while the thrusters, the charger or this app are on; off: the radio stays off',
      opts: [[1, 'On'], [0, 'Off']] },
];

/* the charger on CAN B (saved on the T2 link): no charger-check wake-ups, its messages wake it */
function chargerOnB() {
    return linkState === 'up' && link.settings && link.settings.chgbus === 1
        ? 'Not used: the charger is on CAN B (settings \u2192 Advanced \u2192 Charger control): its messages wake the T2 link, no periodic wake-ups' : '';
}

/* the charger (firmware chgctl.h). Values in the T2 link's units (0.1 V, 0.1 A, mV); scale shows
 * them in V and A. "Charge voltage and current" is no setting of its own: Auto is the values below at
 * these defaults (0 = not set: the Batrium's own command decides, live); Manual shows them. */
const CHG_AUTO = { chgv: 0, chga: 0, spoofv: 0, spoofa: 10, chglowmv: 0, chglowa: 0, chgon: 5 };
const onCanA = (f) => f.shown('chgbus') !== 1;
const spoofOff = (f) => (f.shown('spoof') === 1 ? '' : 'the spoof is off');
function batriumAsks() {
    const b = linkState === 'up' ? link.bms : null;
    if (!b || !(b.chgFlags & CHG_FLAG.COMMAND)) return 'the Batrium\u2019s own charger command, live (not heard now)';
    return `the Batrium\u2019s own charger command, live: now ${b.chgControl ? 'stop' : 'charge'} ${b.chgMaxV.toFixed(1)} V ${b.chgMaxA.toFixed(1)} A`;
}
const T2_CHG = [
    { n: 'chgbus', label: 'The charger is commanded by',
      sub: 'the Batrium: in its Elcon profile, with the charger on CAN A (usual). The T2 link: the charger on CAN B (with the thrusters); ' +
           'it charges while the Batrium\u2019s flags or command say so',
      opts: [[0, 'Batrium (CAN A)'], [1, 'T2 link (CAN B)']] },
    { n: 'spoof', label: 'Spoof the \u201Cremote charger running\u201D relay',
      sub: 'made-up charger messages so its "remote charger running" relay closes: only while the charger is on, gives no current yet, ' +
           'and the Batrium asks for charge', opts: [[1, 'On'], [0, 'Off']] },
    { n: 'spoofn', label: '\u2026 messages per try', sub: 'one a second', opts: [[1, '1'], [2, '2'], [3, '3'], [4, '4'], [5, '5']],
      hide: (f) => !onCanA(f), off: spoofOff },
    { n: 'spoofpause', label: '\u2026 then wait', sub: 'before the next try, while the charger still gives no current',
      opts: [[30, '30 s'], [60, '1 min'], [120, '2 min'], [300, '5 min']], hide: (f) => !onCanA(f), off: spoofOff },
    { n: 'spooftries', label: '\u2026 tries at most', sub: 'while the charger stays on; new tries once it charged, or when it comes back',
      opts: [[1, '1'], [3, '3'], [5, '5'], [10, '10']], hide: (f) => !onCanA(f), off: spoofOff },
    { n: 'mode', mode: true, label: 'Charge voltage and current', sub: batriumAsks, opts: [['auto', 'Auto'], ['manual', 'Manual']] },
    { n: 'chgv', manual: true, label: 'Charge voltage', sub: 'V; only when the Batrium sends no command of its own; empty = no charging without it',
      scale: 0.1, dec: 1, num: [1, 10000], zero: 'not set', hide: onCanA },
    { n: 'chga', manual: true, label: 'Charge current', sub: 'A', scale: 0.1, dec: 1, num: [1, 3000], zero: 'not set', hide: onCanA },
    { n: 'chglowmv', manual: true, label: 'Low current from this highest cell voltage', sub: 'mV; the current drops before the Batrium\u2019s cutoff opens the contactor',
      num: [2000, 5000], zero: 'off', hide: onCanA },
    { n: 'chglowa', manual: true, label: '\u2026 low current', sub: 'A', scale: 0.1, dec: 1, num: [1, 3000], zero: 'off', hide: onCanA },
    { n: 'chgon', manual: true, label: 'Charge flag values that mean "charging on"', sub: 'the Batrium\u2019s charge flags byte (Native 2.0; Battery \u2192 Status shows it); 0 and 2 by default',
      bits: 8, hide: onCanA },
    { n: 'spoofv', manual: true, label: 'Made-up messages: voltage', sub: 'V; empty = what the Batrium asks for', scale: 0.1, dec: 1, num: [1, 10000], zero: 'the Batrium\u2019s' },
    { n: 'spoofa', manual: true, label: 'Made-up messages: current', sub: 'A; 1.0 by default', scale: 0.1, dec: 1, num: [1, 3000] },
    { n: 'vickey', key: true, label: '12 V charger (Victron Blue Smart): Instant Readout key',
      sub: 'VictronConnect \u2192 charger \u2192 \u2699 \u2192 Product info \u2192 Instant readout via Bluetooth: on, Show encryption data. Empty = off. Read only while the TC charger is on' },
];

/* ---------------------------------------------------------------- the lock (since 1.3.6)
 * The T2 link's hardware settings can be locked: a client can lock them (setting blelock),
 * only USB unlocks (the web flasher's "Settings lock", or the console). Locked rows are
 * shown greyed out; a tap says why. */
const LOCKED = new Set(['can', 'bmskbit', 'bmsbase', 'chgbus', 'chgv', 'chga', 'chglowmv', 'chglowa', 'spoof', 'spoofv', 'spoofa', 'chgon',
    'spoofn', 'spoofpause', 'spooftries', 'mode', 'wifi', 'sleep', 'sleepidle', 'sleepconn', 'chgcheck', 'chglisten', 'bmswake']);
const LOCK_SHORT = 'Locked on the T2 link: unlock it over USB';
const LOCK_LONG = 'Locked on the T2 link. To change this, connect the T2 link to a computer over USB and use ' +
    '\u201CSettings lock\u201D on the flasher page (ispointless.github.io/T2_Gen4_Batrium_Link) to unlock it.';
function t2Locked() { return linkState === 'up' && !!link.settings && link.settings.blelock === 1; }
const LOCK_LIST = '\u2022 the thruster bus (CAN B) bit rate\n\u2022 the battery bus (CAN A) bit rate and the Batrium base address\n' +
    '\u2022 the charger: which bus, charge voltage and current, low-current mode, the charger status for the Batrium, ' +
    'the charge flag values, the charger test\n\u2022 WiFi: on or off, the networks\n\u2022 sleep: on or off, when, while connected, the charger check, the battery wake-up ' +
    '(a T2 link kept awake drains the battery)\n\u2022 the Bluetooth PIN and the boat name\n' +
    '\u2022 installing older firmware over Bluetooth (newer still works)';

function renderLock() {
    const up = linkState === 'up' && link.settings, has = up && link.settings.blelock !== undefined, on = t2Locked();
    $('#lock-sub').textContent = !up ? 'connect to the T2 link' : !has ? 'needs T2 link firmware 1.3.6 or newer'
        : on ? 'Locked: the buses, the charger, WiFi, sleep, the PIN and the boat name can only be changed with the T2 link on USB'
            : 'the buses, the charger, WiFi, sleep, the PIN and the boat name; after locking only USB can change or unlock them';
    $('#btn-lock').disabled = !has || on;
    $('#btn-lock').textContent = on ? '\uD83D\uDD12 Locked' : 'Lock\u2026';
    $('#lock-row').classList.toggle('locked', on);
    $('#btn-pinchange').disabled = on;
    $('#pin-row').classList.toggle('locked', on);
    $('#pin-row').dataset.locked = on ? '1' : '';
    $('#chgtest-row').classList.toggle('locked', on);
    $('#chgtest-row').dataset.locked = on ? '1' : '';
    if (on) $('#btn-chgtest').disabled = true;
}

async function lockSettings() {
    if (linkState !== 'up') return ask('Not connected', 'Connect to the T2 link first.', { no: false });
    if (link.settings.blepin === DEFAULT_PIN) {
        if (await ask('Change the PIN first', 'The T2 link still has the default Bluetooth PIN. Once locked, the PIN can only ' +
            'be changed over USB: choose your own PIN before locking.', { yes: 'Change PIN' })) changePin();
        return;
    }
    if (!await ask('Lock the hardware settings?', 'After locking, these can no longer be changed over Bluetooth, by this app ' +
        'or anyone else:\n\n' + LOCK_LIST + '\n\nOnly with the T2 link connected to a computer over USB can they be changed or ' +
        'unlocked again (the flasher page, \u201CSettings lock\u201D). Everything else, such as the display, the controllers, ' +
        'polling and the Victron key, stays as it is.', { yes: 'Lock' })) return;
    try {
        await link.set('blelock', 1);
        toast(t2Locked() ? 'Locked: hardware settings only over USB' : 'Not confirmed by the T2 link');
    } catch (e) { ask('Not locked', e.message, { no: false }); }
    renderLock();
    for (const f of T2_FORMS) f.render();
}

class T2Form {
    constructor(box, rows, saveBtn, msg) {
        this.box = box; this.rows = rows; this.saveBtn = saveBtn; this.msg = msg;
        this.pending = new Map();              /* name -> value */
        this.status = new Map();               /* name -> [cls, text] */
        this.verifyAfterRestart = new Map();   /* name -> value */
        box.addEventListener('click', (e) => {
            if (e.target.closest('.set.locked')) { toast(LOCK_LONG); return; }
            this.click(e);
        });
        box.addEventListener('change', (e) => this.change(e));
        saveBtn.onclick = () => this.save();
    }
    cur(n) {
        if (linkState !== 'up' || !link.settings) return undefined;
        if (n === 'mode') return Object.entries(CHG_AUTO).every(([k, v]) => link.settings[k] === undefined || link.settings[k] === v) ? 'auto' : 'manual';
        if (n === 'vickey') {                          /* four 32-bit settings, as 32 hex digits */
            const parts = [0, 1, 2, 3].map((k) => link.settings['vickey' + k]);
            if (parts.some((x) => x === undefined)) return undefined;
            return parts.map((x) => (x >>> 0).toString(16).padStart(8, '0')).join('');
        }
        return link.settings[n];
    }
    shown(n) {
        if (n === 'mode') {                               /* Auto: the values at their defaults (as they will be saved) */
            if (this.modeView) return this.modeView;
            return Object.entries(CHG_AUTO).every(([k, v]) => [undefined, v].includes(this.shown(k))) ? 'auto' : 'manual';
        }
        return this.pending.has(n) ? this.pending.get(n) : this.cur(n);
    }
    mark(n, v) {
        if (v === this.cur(n)) this.pending.delete(n); else this.pending.set(n, v);
        this.status.delete(n);
        this.render();
    }
    click(e) {
        const b = e.target.closest('button[data-n]');
        if (!b || b.disabled) return;
        if (b.dataset.n === 'mode') {                     /* Auto sets the values back; Manual only shows them */
            if (b.dataset.v === 'auto') { this.modeView = null; for (const [k, v] of Object.entries(CHG_AUTO)) this.mark(k, v); }
            else { this.modeView = 'manual'; this.render(); }
            return;
        }
        if (b.dataset.bit !== undefined) {                /* a value in a bit set: toggle, never none */
            const x = (this.shown(b.dataset.n) || 0) ^ (1 << +b.dataset.bit);
            if (x) this.mark(b.dataset.n, x);
            return;
        }
        this.mark(b.dataset.n, +b.dataset.v);
    }
    change(e) {
        const inp = e.target.closest('input[data-n]');
        if (!inp) return;
        const row = this.rows.find((r) => r.n === inp.dataset.n);
        let v;
        if (row.key) {
            const t = inp.value.replace(/[\s:-]/g, '').toLowerCase();
            if (t && !/^[0-9a-f]{32}$/.test(t)) { this.status.set(row.n, ['err', '32 hex digits']); this.render(); return; }
            this.mark(row.n, t || '0'.repeat(32));
            return;
        }
        const sc = row.scale || 1, show = (x) => String(+(x * sc).toFixed(row.dec || 0));
        if (row.zero && inp.value.trim() === '') v = 0;                        /* empty: off / not set / auto */
        else if (row.hex) v = parseInt(inp.value.replace(/^0x/i, ''), 16);
        else if (row.scale) v = Math.round(parseFloat(inp.value.replace(',', '.')) / sc);
        else v = parseInt(inp.value, 10);
        if (Number.isNaN(v) || (row.num && !(row.zero && v === 0) && (v < row.num[0] || v > row.num[1]))) {
            this.status.set(row.n, ['err', row.num ? `${show(row.num[0])}\u2013${show(row.num[1])}${row.zero ? ', or empty' : ''}` : 'not a number']);
            this.render();
            return;
        }
        this.mark(row.n, v);
    }
    render() {
        const up = linkState === 'up' && link.settings;
        let html = '';
        for (const r of this.rows) {
            if (r.hide && r.hide(this)) continue;
            if (r.manual && this.shown('mode') !== 'manual') continue;
            const locked = up && t2Locked() && LOCKED.has(r.n);
            const v = this.shown(r.n), offWhy = locked ? LOCK_SHORT : up && r.off ? r.off(this) : '', dis = up && !offWhy ? '' : ' disabled';
            let ctl;
            if (r.bits) {
                ctl = `<div class="seg">${Array.from({ length: r.bits }, (_, k) => `<button data-n="${r.n}" data-bit="${k}" ` +
                    `class="${v !== undefined && (v >> k) & 1 ? 'on' : ''}"${dis}>${k}</button>`).join('')}</div>`;
            } else if (r.scale || r.zero) {
                const sc = r.scale || 1, txt = v === undefined || (r.zero && v === 0) ? '' : String(+(v * sc).toFixed(r.dec || 0));
                ctl = `<input class="num" data-n="${r.n}" inputmode="decimal" placeholder="${esc(r.zero || '')}" value="${txt}"${dis}>`;
            } else if (r.opts) {
                ctl = `<div class="seg">${r.opts.map(([x, t]) => `<button data-n="${r.n}" data-v="${x}" class="${v === x ? 'on' : ''}"${dis}>${esc(t)}</button>`).join('')}` +
                    (v !== undefined && !r.opts.some(([x]) => x === v) ? `<button class="on" disabled>${esc(String(v))}</button>` : '') + '</div>';
            } else if (r.key) {
                const off = v === undefined || /^0+$/.test(v);
                ctl = `<input class="text" data-n="${r.n}" maxlength="40" placeholder="not set" value="${off ? '' : esc(v)}"${dis}>`;
            } else if (r.hex) {
                ctl = `<input class="num" data-n="${r.n}" value="${v === undefined ? '' : '0x' + (v >>> 0).toString(16).toUpperCase()}"${dis}>`;
            } else {
                ctl = `<input class="num" data-n="${r.n}" inputmode="numeric" value="${v === undefined ? '' : v}"${dis}>`;
            }
            const st = this.status.get(r.n) || (this.pending.has(r.n) ? ['pend', 'not saved yet'] : null);
            html += `<div class="set${this.pending.has(r.n) ? ' changed' : ''}${offWhy ? ' off' : ''}${locked ? ' locked' : ''}"><label>${esc(r.label)}` +
                `${r.sub || offWhy ? `<small>${esc(offWhy || (typeof r.sub === 'function' ? r.sub() : r.sub))}</small>` : ''}` +
                /* the save state under the label: beside the control it squeezed the buttons */
                `${st ? `<small class="${st[0]}">${esc(st[1])}</small>` : ''}</label>` +
                `<div class="ctl">${ctl}</div></div>`;
        }
        this.box.innerHTML = html;
        this.saveBtn.disabled = !up || !this.pending.size;
        if (!up) this.msg.textContent = 'Connect to the T2 link to change these.';
        else if (this.pending.size) this.msg.textContent = `${this.pending.size} change(s) not saved yet`;
        else if (!this.msg.dataset.keep) this.msg.textContent = '';
    }
    async save() {
        if (linkState !== 'up' || !this.pending.size) return;
        const items = [...this.pending].sort((a, b) => !!this.row(a[0]).restart - !!this.row(b[0]).restart);
        const restarts = items.filter(([n]) => this.row(n).restart);
        if (restarts.length) {
            if (!await ask('Save and restart?', `${restarts.map(([n]) => this.row(n).label).join(', ')}: the T2 link restarts to use ` +
                'the new value and reconnects by itself.', { yes: 'Save' })) return;
        }
        this.saveBtn.disabled = true;
        this.msg.dataset.keep = '1';
        this.msg.textContent = 'Saving…';
        let ok = 0, bad = 0, restarting = false;
        for (const [n, v] of items) {
            try {
                if (n === 'vickey') {                  /* four settings, then read back as one */
                    for (let k = 0; k < 4; k++) await link.set('vickey' + k, parseInt(v.substr(8 * k, 8), 16));
                    if (this.cur(n) === v) { this.status.set(n, ['ok', '\u2713 received by the T2 link']); ok++; }
                    else { this.status.set(n, ['err', 'T2 link reports another key']); bad++; }
                    this.pending.delete(n);
                    continue;
                }
                const r = await link.set(n, v);
                if (r.status === STATUS.OK_RESTARTING) {
                    this.status.set(n, ['pend', 'received; checking after the restart']);
                    this.verifyAfterRestart.set(n, v);
                    restarting = true;
                } else if (link.settings[n] === v) { this.status.set(n, ['ok', '✓ received by the T2 link']); ok++; }
                else { this.status.set(n, ['err', `T2 link reports ${link.settings[n]}`]); bad++; }
                this.pending.delete(n);
                if (restarting) break;               /* it is going away */
            } catch (e) { this.status.set(n, ['err', '✗ ' + e.message]); bad++; }
        }
        this.msg.textContent = restarting ? 'The T2 link restarts…' : bad ? `${ok} saved, ${bad} not` : `✓ ${ok} setting(s) saved and confirmed by the T2 link`;
        toast(this.msg.textContent);
        this.render();
        setTimeout(() => { delete this.msg.dataset.keep; }, 8000);
    }
    row(n) { return this.rows.find((r) => r.n === n); }
    /** after a (re)connect: confirm what was sent before a restart */
    verify() {
        for (const [n, v] of this.verifyAfterRestart) {
            this.status.set(n, link.settings[n] === v ? ['ok', '✓ active after the restart'] : ['err', `T2 link reports ${link.settings[n]}`]);
        }
        if (this.verifyAfterRestart.size) toast('T2 link back: settings checked');
        this.verifyAfterRestart.clear();
        for (const [n, v] of this.pending) if (link.settings[n] === v) this.pending.delete(n);
        this.render();
    }
}
const formBasic = new T2Form($('#t2-basic'), T2_BASIC, $('#t2-basic-save'), $('#t2-basic-msg'));
const formAdv = new T2Form($('#t2-adv'), T2_ADV, $('#t2-adv-save'), $('#t2-adv-msg'));
const formChg = new T2Form($('#t2-chg'), T2_CHG, $('#t2-chg-save'), $('#t2-chg-msg'));
const formSleep = new T2Form($('#t2-sleep'), T2_SLEEP, $('#t2-sleep-save'), $('#t2-sleep-msg'));
const formBat = new T2Form($('#t2-bat'), T2_BAT, $('#t2-bat-save'), $('#t2-bat-msg'));
const formWifi = new T2Form($('#t2-wifi'), T2_WIFI, $('#t2-wifi-save'), $('#t2-wifi-msg'));
const T2_FORMS = [formBasic, formAdv, formChg, formSleep, formBat, formWifi];

/* ---------------------------------------------------------------- WiFi networks (Basic; since 1.5.0)
 * The T2 link keeps up to three; it sends back their names, never the passwords. A change goes
 * over the paired, encrypted Bluetooth link, and is refused while the settings are locked. */

let wifiT = 0;
async function loadWifi() {
    if (linkState !== 'up') return;
    wifiT = Date.now();
    try { await link.getWifi(); } catch (e) { /* busy, gone: next time */ }
    renderWifi();
}
function renderWifi() {
    const up = linkState === 'up', w = up ? link.wifi : null, locked = up && t2Locked();
    const b = up ? link.bms : null;
    let st;
    if (!up) st = 'Connect to the T2 link to see and change its WiFi.';
    else if (!w) st = 'Needs T2 link firmware 1.5.0 or newer.';
    else if (w.connected) st = `Connected to ${w.nets[w.slot - 1] ? w.nets[w.slot - 1].ssid : 'network ' + w.slot} (${w.rssi} dBm): ` +
        `${w.status}` + (b && b.proto === 3 && b.present ? ', battery data arriving' : '');
    else st = `Not connected: ${w.status}`;
    if ($('#wifi-state').textContent !== st) $('#wifi-state').textContent = st;
    let html = '';
    for (let i = 1; i <= 3; i++) {
        const n = w && w.nets[i - 1], has = !!(n && n.ssid), dis = !w || locked ? ' disabled' : '';
        html += `<div class="set${locked ? ' locked' : ''}"><label>Network ${i}<small>${has ? esc(n.ssid) + (n.password ? ' \u00B7 password saved' : ' \u00B7 open') : 'empty'}` +
            `${w && w.connected && w.slot === i ? ' \u00B7 connected' : ''}</small></label><div class="ctl">` +
            `<button class="btn" data-wifi="edit" data-slot="${i}"${dis}>${has ? 'Change\u2026' : 'Add\u2026'}</button>` +
            (has ? `<button class="btn" data-wifi="del" data-slot="${i}"${dis}>Remove</button>` : '') + '</div></div>';
    }
    $('#wifi-nets').innerHTML = html;
}
async function editWifi(slot) {
    if (linkState !== 'up' || !link.wifi) return;
    if (t2Locked()) return ask('Locked', LOCK_LONG, { no: false });
    const cur = link.wifi.nets[slot - 1] ? link.wifi.nets[slot - 1].ssid : '';
    const ssid = await ask(`WiFi network ${slot}`, 'The network\u2019s name (SSID), exactly as a phone shows it, e.g. the boat\u2019s ' +
        'router or the WatchMon\u2019s own network (Batrium-SYS\u2026).', { input: true, text: true, maxLength: 32, value: cur, yes: 'Next' });
    if (ssid === null) return;
    if (!ssid || ssid.length > 32) return ask('Not saved', 'The name must be 1 to 32 characters.', { no: false });
    const pass = await ask(`WiFi network ${slot}`, `The password of \u201C${ssid}\u201D (8 to 64 characters; empty for an open network). ` +
        'It goes to the T2 link over the encrypted Bluetooth link and stays there: nothing can read it back.',
    { input: true, secret: true, maxLength: 64, yes: 'Save' });
    if (pass === null) return;
    if (pass && (pass.length < 8 || pass.length > 64)) return ask('Not saved', 'A password has 8 to 64 characters.', { no: false });
    try { await link.setWifi(slot, ssid, pass); }
    catch (e) { ask('Not saved', e.message, { no: false }); renderWifi(); return; }
    renderWifi();
    watchJoin(slot, ssid);
}
/* after saving: does the T2 link get onto it? (it only joins while WiFi is wanted, and only when it
 * isn't on another saved network already) */
async function watchJoin(slot, ssid) {
    const w0 = link.wifi;
    if (w0 && w0.connected && w0.slot !== slot) {
        toast(`Saved. The T2 link is on ${w0.nets[w0.slot - 1] ? w0.nets[w0.slot - 1].ssid : 'another network'}; it tries \u201C${ssid}\u201D when that one is gone`);
        return;
    }
    if (!w0 || !(w0.flags & WIFI_FLAG.WANTED)) { toast('Saved. WiFi is off now (setting, or nothing to show): it joins when it is on'); return; }
    toast(`Saved. The T2 link tries to join \u201C${ssid}\u201D\u2026`);
    for (let i = 0; i < 15 && linkState === 'up'; i++) {
        await sleep(3000);
        await loadWifi();
        const w = link.wifi;
        if (!w) return;
        if (w.connected && w.slot === slot) { toast(`\u2713 Joined \u201C${ssid}\u201D (${w.rssi} dBm)`); return; }
        if (/couldn|in range/.test(w.status) && i >= 4) {
            ask('Not joined', `The T2 link couldn\u2019t join \u201C${ssid}\u201D: ${w.status}.\n\nCheck the name and the password ` +
                '(Change\u2026), and that the network is in range of the T2 link. It keeps trying every 10 s.', { no: false });
            return;
        }
    }
}
async function removeWifi(slot) {
    if (linkState !== 'up' || !link.wifi) return;
    if (t2Locked()) return ask('Locked', LOCK_LONG, { no: false });
    const n = link.wifi.nets[slot - 1];
    if (!await ask('Remove the network?', `${n ? n.ssid : 'Network ' + slot}: the T2 link forgets it and its password.`, { yes: 'Remove' })) return;
    try { await link.setWifi(slot, ''); toast(`Network ${slot} removed`); } catch (e) { ask('Not removed', e.message, { no: false }); }
    renderWifi();
}

/* ---------------------------------------------------------------- settings: display (cards)
 * Edited as a draft; Save keeps it on the tablet and, in the app, adds the controllers
 * to the T2 link (and removes the ones taken off), confirming each. */

let draft = clone(cfg.cards);
const draftDirty = () => JSON.stringify(draft) !== JSON.stringify(cfg.cards);

function idOptions(i) {
    const used = new Set(draft.filter((c, k) => k !== i && c.type === 'node').map((c) => c.id));
    let html = '';
    for (let id = 1; id <= 127; id++) if (!used.has(id) || id === draft[i].id) html += `<option value="${id}"${id === draft[i].id ? ' selected' : ''}>${id}</option>`;
    return html;
}
function seg(act, i, cur, opts, extra = '') {
    return `<div class="seg">${opts.map(([v, t]) => `<button data-act="${act}" data-i="${i}" data-v="${v}"${extra} class="${String(cur) === String(v) ? 'on' : ''}">${esc(t)}</button>`).join('')}</div>`;
}

function renderCardList() {
    const ids = boatIds();
    const est = busEstimate(draft);
    let html = '';
    draft.forEach((c, i) => {
        const isNode = c.type === 'node', defs = DEFS[c.type];
        const reads = isNode ? est.nodes.find((n) => n.c === c).reads : 0;
        html += `<div class="ced"><div class="head">` +
            `<input class="text" data-act="name" data-i="${i}" value="${esc(c.name)}" maxlength="24">` +
            `<span class="grow note">${isNode ? 'Gen4 controller' : c.type === 'battery' ? 'Batrium battery' : c.type === 'efficiency' ? 'Efficiency (calculated: battery shunt + GPS)' : 'TC charger: shown while it is on; in place of the thrusters when they are off'}</span>` +
            `<button class="btn small" data-act="up" data-i="${i}"${i ? '' : ' disabled'}>↑</button>` +
            `<button class="btn small" data-act="down" data-i="${i}"${i < draft.length - 1 ? '' : ' disabled'}>↓</button>` +
            (isNode || c.type === 'efficiency' ? `<button class="btn small" data-act="del" data-i="${i}">Remove</button>`
                    : seg('show', i, c.show === false ? 0 : 1, [[1, 'Shown'], [0, 'Hidden']])) + `</div>` +
            `<div class="props">` +
            (isNode ? `<label>Node ID <select data-act="id" data-i="${i}">${idOptions(i)}</select></label>` : '') +
            `<label>Size ${seg('size', i, c.size || 2, [[1, 'Slim'], [2, 'Normal'], [3, 'Large']])}</label>` +
            `<label>Marks <select data-act="mark" data-i="${i}"><option value="">(nothing)</option>` +
            ids.map((x) => `<option${x === c.mark ? ' selected' : ''}>${esc(x)}</option>`).join('') +
            (c.mark && !ids.includes(c.mark) ? `<option selected>${esc(c.mark)}</option>` : '') + `</select></label>` +
            (isNode ? `<label>Direction bars ${seg('bars', i, c.bars ? 1 : 0, [[1, 'On'], [0, 'Off']])}</label>` : '') +
            (isNode && c.bars ? `<label>Bars from ${seg('barsrc', i, c.barsSrc === 'trq' ? 'trq' : 'dem', [['dem', 'Demand %'], ['trq', 'Torque']])}</label>` +
                (c.barsSrc === 'trq' ? `<label>Full bars at ${(cfg.barsPeak[c.id] || BARS_PEAK_MIN).toFixed(1)} Nm <span class="note">(the highest seen)</span> ` +
                    `<button class="btn small" data-act="barsreset" data-i="${i}">Reset</button></label>` : '') : '') +
            (c.type === 'efficiency' ? `<label>While charging ${seg('charging', i, c.charging ? 1 : 0, [[1, 'Shown'], [0, 'Hidden']])}</label>` +
                `<label>Energy per distance averaged over <select data-act="avgs" data-i="${i}">` +
                EFF_TAUS.map((s) => `<option value="${s}"${s === (EFF_TAUS.includes(c.avgS) ? c.avgS : EFF_TAU_DEF) ? ' selected' : ''}>${s} s</option>`).join('') +
                `</select></label>` : '') +
            `</div><table>` +
            c.fields.map((f, j) => `<tr><td>${esc(defs[f.k].label)} <span class="note">${esc(unitText(defs[f.k].unit))}</span></td>` +
                `<td>${seg('big', i, f.big ? 1 : 0, [[1, 'Big'], [0, 'Small']], ` data-j="${j}"`)}</td>` +
                `<td>${isNode && NF[f.k].sigs.length ? `<select data-act="ms" data-i="${i}" data-j="${j}">` +
                    RATES.map((r) => `<option value="${r}"${r === (f.ms || 1000) ? ' selected' : ''}>every ${r < 1000 ? r + ' ms' : r / 1000 + ' s'}</option>`).join('') + `</select>`
                    : `<span class="note">${f.k === 'sog' ? 'GPS' : ['to98', 'at98'].includes(f.k) ? 'calculated' : f.k === 'full' ? 'sent by the battery' : c.type === 'charger' ? 'sent by the charger' : c.type === 'efficiency' ? 'calculated' : 'sent by the battery'}</span>`}</td>` +
                `<td><button class="x" data-act="rmf" data-i="${i}" data-j="${j}">×</button></td></tr>`).join('') +
            `</table><div class="props"><select data-act="addf" data-i="${i}"><option value="">+ add a value…</option>` +
            Object.entries(defs).filter(([k]) => !c.fields.some((f) => f.k === k)).map(([k, d]) => `<option value="${k}">${esc(d.label)}</option>`).join('') +
            `</select>` + (isNode ? `<span class="${reads > GEN4_READS_OK ? 'warn' : 'note'}">about ${reads.toFixed(0)} reads/s from this controller` +
                (reads > GEN4_READS_OK ? ' — more than a Gen4 comfortably answers (about 100/s)' : '') + '</span>' : '') +
            `</div></div>`;
    });
    $('#cardlist').innerHTML = html;
    $('#btn-addnode').disabled = draft.filter((c) => c.type === 'node').length >= MAX_NODES;
    $('#btn-addeff').disabled = draft.some((c) => c.type === 'efficiency');
    renderBusload(est);
    const dirty = draftDirty();
    $('#disp-save').disabled = !dirty;
    $('#disp-undo').disabled = !dirty;
    if (dirty) $('#disp-msg').textContent = 'Changes not saved yet';
    else if (!$('#disp-msg').dataset.keep) $('#disp-msg').textContent = '';
}

function renderBusload(est) {
    const bar = (pct, warn) => `<div class="bar"><div style="width:${Math.min(100, pct).toFixed(0)}%;background:var(--${warn ? 'warn' : 'ok'})"></div></div>`;
    let html = '';
    for (const n of est.nodes) {
        const pct = 100 * n.reads / GEN4_READS_OK;
        html += `${esc(n.c.name)} (node ${n.c.id}): about <b>${n.reads.toFixed(0)}</b> reads/s` + bar(pct, n.reads > GEN4_READS_OK);
    }
    html += `Thruster CAN bus: about <b>${est.pct.toFixed(1)} %</b> of ${est.kbit} kbit/s from polling` + bar(est.pct * 2, est.pct > 30) +
        '<span class="note">For the home screen; a details screen polls more of one controller while it is open. ' +
        'Values the controllers send by themselves (PDOs) are not polled, so the real load can be lower; their own ' +
        'heartbeats and PDOs come on top. A Gen4 answers about 100–200 reads per second.</span>';
    $('#busload').innerHTML = html;
}

function cardEdit(e, kind) {
    const t = e.target.closest('[data-act]');
    if (!t || (kind === 'click' && t.tagName !== 'BUTTON') || (kind === 'change' && t.tagName === 'BUTTON')) return;
    const i = +t.dataset.i, j = +t.dataset.j, c = draft[i], v = t.dataset.v !== undefined ? t.dataset.v : t.value;
    switch (t.dataset.act) {
    case 'name': c.name = v.trim() || c.name; break;
    case 'up': [draft[i - 1], draft[i]] = [draft[i], draft[i - 1]]; break;
    case 'down': [draft[i + 1], draft[i]] = [draft[i], draft[i + 1]]; break;
    case 'del': draft.splice(i, 1); break;
    case 'show': c.show = v === '1'; break;
    case 'charging': c.charging = v === '1'; break;
    case 'avgs': c.avgS = +v; break;
    case 'id': c.id = +v; break;
    case 'size': c.size = +v; break;
    case 'mark': c.mark = v; break;
    case 'bars': c.bars = v === '1'; break;
    case 'barsrc': c.barsSrc = v; break;
    case 'barsreset': delete cfg.barsPeak[c.id]; saveCfg(); break;
    case 'big': c.fields[j].big = +v; break;
    case 'ms': c.fields[j].ms = +v; break;
    case 'rmf': c.fields.splice(j, 1); break;
    case 'addf': if (v) c.fields.push(c.type === 'node' && NF[v].sigs.length ? { k: v, big: 0, ms: 1000 } : { k: v, big: 0 }); break;
    default: return;
    }
    renderCardList();
}

function addNodeCard() {
    if (draft.filter((c) => c.type === 'node').length >= MAX_NODES) return;
    const used = new Set(draft.filter((c) => c.type === 'node').map((c) => c.id));
    let id = 1;
    while (used.has(id)) id++;
    const k = draft.findIndex((c) => c.type !== 'node');        /* after the other thrusters */
    draft.splice(k < 0 ? draft.length : k, 0, { type: 'node', id, name: 'THRUSTER ' + id, size: 2, mark: '', bars: false, invert: false,
        fields: [{ k: 'rpm', big: 1, ms: 200 }, { k: 'power', big: 1, ms: 200 }] });
    renderCardList();
}

async function saveDisplay() {
    const ids = draft.filter((c) => c.type === 'node').map((c) => c.id);
    if (new Set(ids).size !== ids.length) return ask('Not saved', 'Two cards use the same node ID.', { no: false });
    const before = nodeCards().map((c) => c.id);
    cfg.cards = clone(draft);
    saveCfg();
    buildHome();
    const msg = $('#disp-msg');
    msg.dataset.keep = '1';
    setTimeout(() => { delete msg.dataset.keep; }, 10000);
    $('#disp-save').disabled = true; $('#disp-undo').disabled = true;
    if (!IN_APP || linkState !== 'up') {
        if (IN_APP) { cfg.layoutPending = true; saveCfg(); cacheLayout(); }   /* sent on connecting, not replaced by the T2 link's */
        msg.textContent = IN_APP ? 'Saved on this tablet; the T2 link gets it when it connects.' : 'Saved in this browser.';
        return;
    }
    msg.textContent = 'Saved on this tablet; telling the T2 link…';
    const res = [];
    try { await pushLayout(link); res.push('display stored on the T2 link ✓'); }
    catch (e) {                                                  /* BAD_REQUEST: before 1.3.6 */
        if (e.status !== STATUS.BAD_REQUEST) res.push('display: ✗ ' + e.message + (cfg.layoutPending ? ' (sent again shortly)' : ''));
    }
    cacheLayout();
    res.push(...await syncNodes(before));
    msg.textContent = res.length ? res.join(' \u00B7 ') : 'Saved. The T2 link already has these controllers ✓';
    applyViews();
}

/** the T2 link's controllers as the cards want them; texts of what was done */
async function syncNodes(before) {
    const want = nodeCards().map((c) => c.id), out = [];
    for (const id of want) {
        const n = link.nodes.get(id);
        if (n && n.configured) continue;
        try { await link.addNode(id); } catch (e) { out.push(`node ${id}: ✗ ${e.message}`); continue; }
        out.push(link.nodes.get(id) && link.nodes.get(id).configured ? `node ${id} added on the T2 link ✓` : `node ${id}: ✗ not confirmed`);
        try { await link.getFaults(id); } catch (e) { /* not online yet */ }
    }
    for (const id of before) {
        if (want.includes(id)) continue;
        const n = link.nodes.get(id);
        if (!n || !n.configured) continue;
        try { await link.removeNode(id); } catch (e) { out.push(`node ${id}: ✗ ${e.message}`); continue; }
        const m = link.nodes.get(id);
        out.push(!m || !m.configured ? `node ${id} removed from the T2 link ✓` : `node ${id}: ✗ still there`);
    }
    return out;
}

/* ---------------------------------------------------------------- Bluetooth PIN
 * The T2 link pairs only with the PIN (default 654321, README.md). The app answers
 * pairing requests with the PIN it stores (Native.pin()); changing it here changes both.
 * The website can change it too (same request); the browser's computer then pairs again. */

const DEFAULT_PIN = 654321;
/* on connecting: the T2 link still has the default PIN, which anyone can look up. Asked
 * once per start of the app (or visit of the website); OK opens the change dialog. */
let pinNagged = false;
async function checkDefaultPin() {
    if (pinNagged || !link || !link.settings || link.settings.blepin !== DEFAULT_PIN || t2Locked()) return;
    pinNagged = true;
    const ok = await ask('Change the Bluetooth PIN', `${cfg.t2name || 'The T2 link'} still has the default Bluetooth PIN ` +
        `(${DEFAULT_PIN}). It is published, so anyone within Bluetooth range could pair with it, read the boat\u2019s data ` +
        'and change its settings. Choose your own PIN now.', { yes: 'OK', no: 'Later' });
    if (ok) changePin();
}

async function changePin() {
    if (linkState !== 'up') return ask('Not connected', 'Connect to the T2 link first.', { no: false });
    if (t2Locked()) return ask('Locked', LOCK_LONG, { no: false });
    const a = await ask('Change the Bluetooth PIN', 'New PIN for the T2 link, 6 digits:', { input: true, yes: 'Next' });
    if (a === null) return;
    if (!/^\d{6}$/.test(a)) return ask('Not changed', 'The PIN must be 6 digits.', { no: false });
    const b = await ask('Change the Bluetooth PIN', 'Enter the new PIN again:', { input: true, yes: 'Next' });
    if (b === null) return;
    if (a !== b) return ask('Not changed', 'The two PINs are not the same.', { no: false });
    /* the boat name: the T2 link's Bluetooth name becomes Gen4Link_<name> */
    const cur = /^Gen4Link_(.+)$/.exec(cfg.t2name || '');
    const suggest = cur ? cur[1] : (cfg.boatName || '').replace(/[^A-Za-z0-9 _-]/g, '').trim().slice(0, NAME_MAX);
    let name = null;
    for (;;) {
        name = await ask('Boat name', 'The T2 link shows up in Bluetooth as \u201CGen4Link_<boat name>\u201D. Up to ' + NAME_MAX +
            ' letters, digits, spaces, - and _. Leave it empty for its own name (Gen4Link-\u2026, from its hardware).',
        { input: true, text: true, maxLength: NAME_MAX, value: suggest, yes: 'Change' });
        if (name === null) return;
        name = name.trim();
        if (name.length <= NAME_MAX && /^[A-Za-z0-9 _-]*$/.test(name)) break;
        await ask('Boat name', 'Use up to ' + NAME_MAX + ' letters, digits, spaces, - and _.', { no: false });
    }
    const v = parseInt(a, 10);
    $('#pin-msg').textContent = 'Sending…';
    try {
        try {
            await link.setName(name);
            cfg.t2name = name ? 'Gen4Link_' + name : (cur ? 'T2 link' : cfg.t2name);
            saveCfg();
        } catch (e) { if (e.status !== STATUS.BAD_REQUEST) throw e; }      /* before 1.3.6: no names */
        const r = await link.set('blepin', v);
        if (window.Native && Native.setPin) Native.setPin(a);
        pinCheck = v;
        $('#pin-msg').textContent = r.status === STATUS.OK_RESTARTING ? 'Received; the T2 link restarts, checking when it is back…'
            : link.settings.blepin === v ? '\u2713 received by the T2 link' : '\u2717 not confirmed';
        ask('Bluetooth PIN changed', 'The T2 link restarts with the new PIN and forgets every device paired before. ' +
            (IN_APP ? 'This tablet pairs again by itself; other phones and computers: remove the T2 link from their Bluetooth ' +
                'devices, then connect with the new PIN.'
                : 'On this computer (and other phones and computers): remove \u201C' + (cfg.t2name || 'Gen4Link-\u2026') +
                '\u201D from the Bluetooth devices, then connect again with the new PIN. The tablet app pairs again by itself ' +
                'once its PIN is changed too: it asks for it.'), { no: false });
    } catch (e) { $('#pin-msg').textContent = '\u2717 ' + e.message; }
}
let pinCheck = null;
function verifyPin() {
    if (pinCheck === null || !link.settings) return;
    $('#pin-msg').textContent = link.settings.blepin === pinCheck ? '\u2713 new PIN active on the T2 link' : '\u2717 the T2 link has another PIN';
    pinCheck = null;
}

/* ---------------------------------------------------------------- settings: screen */

function segSet(sel, v) { $$(sel + ' button').forEach((b) => b.classList.toggle('on', b.dataset.v === String(v))); }
let tab = 'basic';

/* Advanced: one sub menu at a time */
let sub = 'can';
function showSub(name) {
    sub = name;
    $$('#subtabs button').forEach((b) => b.classList.toggle('on', b.dataset.sub === name));
    $$('#tab-advanced .sub').forEach((d) => { d.hidden = d.id !== 'sub-' + name; });
}
/* the About page (from Basic) */
function renderAbout() {
    $('#about-app').textContent = window.Device ? Device.appVersion() : (typeof WEB_VERSION !== 'undefined' ? WEB_VERSION : 'website');
    $('#about-t2').textContent = linkState === 'up' && link.info ? `${cfg.t2name || 'T2 link'} \u00B7 ${link.info.fw}` : 'not connected';
}

function showTab(name) {
    if (name !== tab) { const sc = $('#scr-settings .scroll'); if (sc) sc.scrollTop = 0; }   /* a new page starts at its top */
    tab = name;
    $$('#tabs button').forEach((b) => b.classList.toggle('on', b.dataset.tab === (name === 'about' ? 'basic' : name)));
    $$('.tab').forEach((t) => { t.hidden = t.id !== 'tab-' + name; });
    if (name === 'basic') { formBasic.render(); formWifi.render(); renderLock(); renderWifi(); loadWifi(); }
    if (name === 'advanced') { formAdv.render(); formChg.render(); formSleep.render(); formBat.render(); renderDirs(); renderLock(); showSub(sub); }
    if (name === 'about') renderAbout();
    if (name === 'display') { $('#set-name').value = cfg.boatName; renderCardList(); }
    if (name === 'system') renderUpdates();
    if (name === 'maps') renderNavSettings();
    renderSettings();
}

/* ---------------------------------------------------------------- settings: maps & navigation */

const LAYER_NAMES = [['names', 'Names (water, places, streets)'], ['bridges', 'Bridges'], ['roads', 'Roads and railways'],
    ['buildings', 'Buildings'], ['landuse', 'Parks and built-up areas']];

function applyMapPrefs() {
    if (!HAS_MAP) return;
    BoatMap.setLayers(JSON.stringify(cfg.layers));
    BoatMap.setCourseUp(courseUp);
    if (BoatMap.setCompass) BoatMap.setCompass(cfg.nav.heading === 'compass');
}

function renderNavSettings() {
    const n = cfg.nav, kn = cfg.spd === 'kn', f = kn ? 1 / 1.852 : 1;
    $('#nav-speed').min = (2 * f).toFixed(1); $('#nav-speed').max = (20 * f).toFixed(1); $('#nav-speed').step = kn ? '0.1' : '0.5';
    $('#nav-speed').value = (n.kmh * f).toFixed(1);
    $('#nav-speed-v').textContent = `${(n.kmh * f).toFixed(1)} ${unitText('S')}`;
    segSet('#nav-eta', n.eta);
    segSet('#nav-margin', n.margin);
    segSet('#nav-keel', n.keel);
    segSet('#nav-reroute', n.reroute ? 1 : 0);
    segSet('#nav-heading', n.heading === 'compass' ? 'compass' : 'gps');
    for (const k of ['draft', 'beam', 'air', 'length']) if (document.activeElement !== $('#nav-' + k)) $('#nav-' + k).value = n[k] || '';
    $('#layers').innerHTML = LAYER_NAMES.map(([k, t]) => `<div class="set"><label>${esc(t)}</label>` +
        `<div class="seg" data-layer="${k}"><button data-v="1" class="${cfg.layers[k] ? 'on' : ''}">On</button>` +
        `<button data-v="0" class="${cfg.layers[k] ? '' : 'on'}">Off</button></div></div>`).join('');
    let files = '';
    try { const f2 = JSON.parse(BoatMap.file() || '{}'); files = (f2.names || []).join(', '); } catch (e) { files = ''; }
    let nets = [];
    try { nets = JSON.parse(BoatMap.waterways()); } catch (e) { nets = []; }
    $('#map-files').textContent = (files || 'no map') + ' \u00B7 routing: ' + (nets.join(', ') || 'no waterway network');
}

function bindNavSettings() {
    const save = () => { saveCfg(); renderNavSettings(); };
    $('#nav-speed').oninput = () => { cfg.nav.kmh = +$('#nav-speed').value * (cfg.spd === 'kn' ? 1.852 : 1); save(); };
    $$('#nav-eta button').forEach((b) => b.onclick = () => { cfg.nav.eta = b.dataset.v; save(); });
    $$('#nav-margin button').forEach((b) => b.onclick = () => { cfg.nav.margin = +b.dataset.v; save(); if (planner) computePlan(); });
    $$('#nav-keel button').forEach((b) => b.onclick = () => { cfg.nav.keel = +b.dataset.v; save(); if (planner) computePlan(); });
    $$('#nav-reroute button').forEach((b) => b.onclick = () => { cfg.nav.reroute = b.dataset.v === '1'; save(); });
    $$('#nav-heading button').forEach((b) => b.onclick = () => { cfg.nav.heading = b.dataset.v; save(); applyMapPrefs(); });
    for (const k of ['draft', 'beam', 'air', 'length']) $('#nav-' + k).onchange = () => {
        const v = parseFloat(String($('#nav-' + k).value).replace(',', '.'));
        cfg.nav[k] = v > 0 && v < (k === 'length' ? 200 : 30) ? Math.round(v * 100) / 100 : 0;
        save();
        if (planner) computePlan();
    };
    $('#layers').addEventListener('click', (e) => {
        const b = e.target.closest('[data-layer] button');
        if (!b) return;
        cfg.layers[b.parentNode.dataset.layer] = b.dataset.v === '1';
        save();
        applyMapPrefs();
    });
}

function renderDirs() {
    const bars = cfg.cards.map((c, i) => [c, i]).filter(([c]) => c.type === 'node' && c.bars);
    $('#dirs').innerHTML = bars.length ? bars.map(([c, i]) => `<div class="set"><label>${esc(c.name)} (node ${c.id}): positive demand pushes to</label>` +
        seg('dir', i, c.invert ? 'port' : 'stbd', [['stbd', 'Starboard'], ['port', 'Port']]) + '</div>').join('')
        : '<p class="note">No card with direction bars (settings > Display).</p>';
}

/* the parts that change while the settings are open (the forms are drawn on demand) */
/* the spoof test (Advanced -> Charger control): start / stop, and what the Batrium shows meanwhile */
async function chargerTest() {
    if (linkState !== 'up') return ask('Not connected', 'Connect to the T2 link first.', { no: false });
    const running = link.bms && (link.bms.ctlFlags & CTL.TEST);
    if (!running && !await ask('Run the spoof test?', 'For 30 s the T2 link tells the Batrium that a charger is running ' +
        '(the made-up charger status on CAN A). If charging is allowed, the Batrium may close its "remote charger running" relay ' +
        'and with it the charge contactor.\n\nOnly with no charger connected. You can stop it any time with the same button.',
    { yes: 'Run the test' })) return;
    try {
        await link.chargerTest(running ? 0 : 30);
        toast(running ? 'Test stopped' : 'Test running: 30 s');
    } catch (e) {
        ask('Test not started', `The T2 link says: ${e.message}.\n\nThe test is for when no charger is connected. With a charger ` +
            'connected, the spoof setting does this by itself (charger on CAN B).', { no: false });
    }
}
function renderChargerTest() {
    const b = linkState === 'up' ? link.bms : null, running = !!(b && (b.ctlFlags & CTL.TEST));
    const btn = $('#btn-chgtest');
    btn.disabled = linkState !== 'up' || t2Locked();
    btn.textContent = running ? 'Stop the test' : 'Test 30 s';
    btn.classList.toggle('primary', running);
    /* what the Batrium shows: its Native 2.0 bytes, or its own charger command (Elcon profile) */
    const parts = [];
    if (b && b.present) parts.push(`charge byte ${b.ctrl[1]} (relay bit ${b.ctrl[1] & 1 ? 'on' : 'off'}), critical byte ${b.ctrl[0]}`);
    if (b && (b.chgFlags & CHG_FLAG.COMMAND)) parts.push(`its charger command: ${b.chgControl ? 'stop' : 'charge'} ` +
        `${b.chgMaxV.toFixed(1)} V ${b.chgMaxA.toFixed(1)} A`);
    const t = (parts.length ? 'Batrium now: ' + parts.join(' \u00B7 ') : running ? 'Sending; nothing heard from the Batrium.' : '') +
        (running ? ' \u00B7 test running' : '');
    if ($('#chgtest-msg').textContent !== t) $('#chgtest-msg').textContent = t;
}

function renderSettings() {
    renderChargerTest();
    if (tab === 'basic') { renderWifi(); if (linkState === 'up' && Date.now() - wifiT > 5000) loadWifi(); }
    segSet('#set-pwr', cfg.pwr);
    segSet('#set-spd', cfg.spd);
    segSet('#set-bright', cfg.brightness);
    segSet('#set-gps', cfg.gps ? 1 : 0);
    segSet('#set-adv', cfg.advanced ? 1 : 0);
    segSet('#set-sleep', cfg.sleepMin);
    segSet('#set-fit', cfg.cardFit);
    const g = gpsSpeed();
    $('#gps-note').textContent = !cfg.gps ? '' : window.Gps && !Gps.allowed() ? 'Location permission not given yet.'
        : gps.enabled === false ? 'The tablet\u2019s location (GPS) is switched off in Android.'
        : gps.error ? 'GPS: ' + gps.error : g && g.fresh ? `GPS fix, ${g.v.toFixed(1)} ${unitText('S')}` : 'Waiting for a GPS fix (needs a view of the sky).';
    const up = linkState === 'up';
    $('#set-conn').textContent = up ? `${cfg.t2name || 'T2 link'} \u00B7 ${link.info ? link.info.fw : ''}`
        : (cfg.t2addr || webTransport ? `${cfg.t2name || cfg.t2addr}: ${linkText()}` : 'none chosen');
    $('#ver-app').textContent = window.Device ? Device.appVersion() : (typeof WEB_VERSION !== 'undefined' ? WEB_VERSION + ' (website)' : '--');
    $('#ver-fw').textContent = up && link.info ? link.info.fw : 'not connected';
    const fc = $('#fw-check');
    const fct = up ? fwCheck.text || 'checking\u2026' : '--';
    if (fc.textContent !== fct) fc.textContent = fct;
    fc.style.color = up && fwCheck.state === 'bad' ? 'var(--fault)' : up && fwCheck.state === 'ok' ? 'var(--ok)' : '';
    if (tab === 'system') renderKiosk();
    {
        const b = up ? link.bms : null;
        /* chosen by the T2 link: Native 2.0 on CAN A when it hears it (WiFi then off), else WiFi */
        const t = !up ? '--' : b && b.present ? (b.proto === 3 ? 'over WiFi (no Native 2.0 on CAN A)'
            : `Native 2.0 on CAN A, ${link.settings.bmskbit} kbit/s (WiFi not needed: off)`)
            : `none heard (CAN A ${link.settings.bmskbit} kbit/s${b && (b.chgFlags & CHG_FLAG.COMMAND) ? ', Elcon profile: its charger command' : ''})`;
        if ($('#set-bms').textContent !== t) $('#set-bms').textContent = t;
    }
}

function bindSettings() {
    $$('#tabs button').forEach((b) => b.onclick = () => showTab(b.dataset.tab));
    $$('#subtabs button').forEach((b) => b.onclick = () => showSub(b.dataset.sub));
    $('#btn-about').onclick = () => showTab('about');
    for (const d of $$('[data-license]')) d.ontoggle = () => { d.querySelector('pre').textContent = d.open ? LICENSES[d.dataset.license] : ''; };
    $('#btn-about-back').onclick = () => showTab('basic');
    const local = (sel, f) => $$(sel + ' button').forEach((b) => b.onclick = () => { f(b.dataset.v); saveCfg(); renderSettings(); });
    local('#set-pwr', (v) => { cfg.pwr = v; buildHome(); buildTiles(); });
    local('#set-spd', (v) => { cfg.spd = v; buildHome(); });
    local('#set-bright', (v) => { cfg.brightness = parseFloat(v); applyBrightness(); });
    local('#set-gps', (v) => { cfg.gps = v === '1'; if (cfg.gps) gpsStart(); else gpsStop(); });
    local('#set-adv', (v) => { cfg.advanced = v === '1'; buildTiles(); });
    local('#set-sleep', (v) => { cfg.sleepMin = +v; });
    /* website: full screen where the browser allows a page to ask (not every phone does) */
    const root = document.documentElement, fsAsk = root.requestFullscreen || root.webkitRequestFullscreen;
    $('#fs-row').hidden = IN_APP || !fsAsk || !(document.fullscreenEnabled || document.webkitFullscreenEnabled);
    $('#set-fs').onclick = () => {
        if (document.fullscreenElement || document.webkitFullscreenElement) (document.exitFullscreen || document.webkitExitFullscreen).call(document);
        else Promise.resolve(fsAsk.call(root)).catch((e) => toast(`Full screen: ${e.message || e}`));
    };
    local('#set-fit', (v) => { cfg.cardFit = v; requestAnimationFrame(layoutHome); });
    $('#set-name').onchange = () => {
        cfg.boatName = $('#set-name').value.trim().slice(0, 40) || DEFAULTS.boatName;
        saveCfg();
        if (IN_APP && linkState === 'up') pushLayout(link).then(() => toast('Boat name saved, also on the T2 link'))
            .catch(() => toast(cfg.layoutPending ? 'Boat name saved; the T2 link gets it shortly' : 'Boat name saved on this tablet'));
        else { if (IN_APP) { cfg.layoutPending = true; saveCfg(); } toast('Boat name saved'); }
    };
    $('#btn-svg').onclick = () => $('#svg-file').click();
    $('#svg-file').onchange = async () => {
        const f = $('#svg-file').files[0];
        $('#svg-file').value = '';
        if (!f) return;
        const text = await f.text();
        if (!cleanSvg(text)) return ask('Not loaded', 'This file is not an SVG drawing.', { no: false });
        try { localStorage.setItem(BOAT_KEY, text); } catch (e) { return ask('Not loaded', 'The drawing is too large to keep.', { no: false }); }
        boatDirty = true;
        renderCardList();
        sendBoatIcon();
        toast('Drawing loaded. Choose under "Marks" what each card points at.');
    };
    $('#btn-svg-reset').onclick = () => { localStorage.removeItem(BOAT_KEY); boatDirty = true; renderCardList(); sendBoatIcon(); toast('Default drawing'); };
    $('#cardlist').addEventListener('click', (e) => cardEdit(e, 'click'));
    $('#cardlist').addEventListener('change', (e) => cardEdit(e, 'change'));
    $('#btn-addnode').onclick = addNodeCard;
    $('#btn-addeff').onclick = () => {
        if (draft.some((c) => c.type === 'efficiency')) return;
        draft.push({ type: 'efficiency', name: 'EFFICIENCY', size: 2, mark: '', show: true, charging: false, avgS: EFF_TAU_DEF,
            fields: [{ k: 'whkm', big: 1 }, { k: 'range', big: 1 }, { k: 'tte', big: 1 }, { k: 'pow', big: 0 }, { k: 'left', big: 0 }] });
        renderCardList();
    };
    $('#btn-defaults').onclick = () => { draft = DEFAULT_CARDS(); renderCardList(); };
    $('#disp-undo').onclick = () => { draft = clone(cfg.cards); renderCardList(); };
    $('#disp-save').onclick = saveDisplay;
    $('#dirs').addEventListener('click', (e) => {
        const b = e.target.closest('button[data-act=dir]');
        if (!b) return;
        cfg.cards[+b.dataset.i].invert = b.dataset.v === 'port';
        draft = clone(cfg.cards);
        saveCfg(); renderDirs(); toast('Saved on this tablet');
    });
    $('#btn-chgtest').onclick = chargerTest;
    $('#wifi-nets').addEventListener('click', (e) => {
        const b = e.target.closest('button[data-wifi]');
        if (!b || b.disabled) { if (e.target.closest('.set.locked')) toast(LOCK_LONG); return; }
        if (b.dataset.wifi === 'edit') editWifi(+b.dataset.slot); else removeWifi(+b.dataset.slot);
    });
    $('#btn-lock').onclick = lockSettings;
    for (const id of ['#pin-row', '#chgtest-row']) $(id).addEventListener('click', () => { if ($(id).dataset.locked) toast(LOCK_LONG); });
    $('#btn-monreset').onclick = () => {
        if (linkState !== 'up') return toast('Not connected to the T2 link');
        link.resetPolling().then(() => toast('Polling all signals afresh')).catch((e) => toast(e.message));
    };
    $('#btn-choose').onclick = () => chooseLink(true);
    $('#btn-pinchange').onclick = changePin;
}

function applyBrightness() { if (window.Device) Device.setBrightness(cfg.brightness); }
