/*
 * speedhold.js -- the speed to show when the GPS loses it (under a bridge it falls to 0 - 1 km/h,
 * or there is no fix at all, while the boat just goes on).
 *
 *   const h = new SpeedHold()
 *   h.update(now, v, tFix, w)   about once a second and with every fix: ms, the GPS speed (m/s;
 *                               null = no fresh one), the fix's time, the power used (W or null)
 *   h.cur                       { v, live } or null: live = the GPS speed; not live = the last
 *                               speed, held (for showing only: never log or calculate with it);
 *                               null = not known
 *
 * Held: no fresh speed; or one that fell HOLD_DROP below the last 10 s while the power stayed
 * the same and the motor pushes (a boat of tonnes can't do that by itself). It ends when the
 * speed is back, or after HOLD_MS: then the GPS is believed again. When the power changes
 * meanwhile, the speed isn't what it was either: not known, until the hold ends.
 */
'use strict';

const HOLD_MS = 45000, HOLD_DROP = 0.5, HOLD_REF_MS = 10000, HOLD_PUSH_W = 350;     /* m/s; ms; W */

class SpeedHold {
    constructor() { this.reset(); }
    reset() { this.good = []; this.pow = []; this.hold = null; this.cur = null; this.tFix = 0; this.t = 0; }

    static mean(list, since) {
        const x = list.filter((p) => p[0] >= since);
        return x.length ? x.reduce((s, p) => s + p[1], 0) / x.length : null;
    }
    static changed(a, b) { return Math.abs(a - b) > Math.max(300, 0.2 * Math.abs(b)); }

    update(now, v, tFix, w) {
        if (now < this.t) this.reset();                      /* the clock was set back: start afresh */
        this.t = now;
        const pow = this.pow, good = this.good;
        if (w !== null && (!pow.length || now - pow[pow.length - 1][0] >= 800)) pow.push([now, w]);
        while (pow.length && now - pow[0][0] > HOLD_REF_MS) pow.shift();
        while (good.length && now - good[0][0] > HOLD_REF_MS) good.shift();
        const isNew = v !== null && tFix !== this.tFix;
        if (isNew) this.tFix = tFix;

        if (this.hold) {
            const h = this.hold;
            if (v !== null && v >= h.v - HOLD_DROP) this.hold = null;
            else if (now - h.t > HOLD_MS) { this.hold = null; good.length = 0; }
            else {
                const p = SpeedHold.mean(pow, now - 3000);
                if (h.w === null) h.w = p;
                else if (p !== null && SpeedHold.changed(p, h.w)) h.lost = true;
                this.cur = h.lost ? null : { v: h.v, live: false };
                return;
            }
        }
        if (v === null) {
            if (good.length) this.start(now, good[good.length - 1][1], SpeedHold.mean(pow, now - 3000));
            else this.cur = null;
            return;
        }
        if (!isNew) return;
        const ref = good.length >= 3 ? SpeedHold.mean(good, 0) : null, p = SpeedHold.mean(pow, 0);
        if (ref !== null && v < ref - HOLD_DROP && p !== null && p >= HOLD_PUSH_W && now - pow[0][0] > 6000 &&
            !pow.some((x) => SpeedHold.changed(x[1], p))) { this.start(now, ref, p); return; }
        good.push([now, v]);
        this.cur = { v, live: true };
    }
    start(now, v, w) { this.hold = { t: now, v, w, lost: false }; this.cur = { v, live: false }; }
}

if (typeof module !== 'undefined') module.exports = { SpeedHold };
