/*
 * fwimage.js -- what an ESP32 firmware file (.bin) is, without trusting its name:
 *   sha256      the image's own SHA-256, as stored at its end (the T2 link reports the
 *               same value for the firmware it runs: INFO fwSha256)
 *   keyDigest   SHA-256 of the RSA public key in its signature block (Secure Boot V2
 *               scheme), or '' when unsigned (the T2 link reports the same for the
 *               firmware it runs: INFO keyDigest)
 * Image layout: 24-byte header (byte 1: segment count, byte 23: hash appended), then per
 * segment an 8-byte header (address, length) and its data; padding to 16 bytes with the
 * checksum as the last byte; the 32-byte SHA-256. The signature block starts at the next
 * 4 KB boundary: 0xE7, version 2, 2 bytes, the image digest (32), then the key: n (384),
 * e (4), rinv (384), mdash (4); the digest is over those 776 bytes.
 */
'use strict';

async function fwImageInfo(u8) {
    const hex = (b) => Array.from(new Uint8Array(b), (x) => x.toString(16).padStart(2, '0')).join('');
    if (!u8 || u8.length < 64 || u8[0] !== 0xE9) return null;
    const nseg = u8[1];
    let p = 24;
    for (let k = 0; k < nseg; k++) {
        if (p + 8 > u8.length) return null;
        const len = u8[p + 4] | (u8[p + 5] << 8) | (u8[p + 6] << 16) | (u8[p + 7] << 24);
        p += 8 + (len >>> 0);
    }
    p += 15 - (p % 16);                   /* the checksum byte */
    const end = p + 1;
    const info = { sha256: '', keyDigest: '', size: u8.length };
    if (u8[23] === 1 && end + 32 <= u8.length) info.sha256 = hex(u8.subarray(end, end + 32));
    const sig = Math.ceil((end + 32) / 4096) * 4096;
    if (sig + 812 <= u8.length && u8[sig] === 0xE7 && u8[sig + 1] === 0x02) {
        const key = u8.slice(sig + 36, sig + 36 + 776);
        info.keyDigest = hex(await crypto.subtle.digest('SHA-256', key));
    }
    return info;
}

if (typeof module !== 'undefined') module.exports = { fwImageInfo };
