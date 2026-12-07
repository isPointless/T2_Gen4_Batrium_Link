/* victron.c -- see victron.h. AES-128 (encrypt only) is included so that this also
 * builds and is tested on a PC. */
#include "victron.h"

#include <math.h>
#include <string.h>

static const uint8_t SBOX[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

void victron_aes128_encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    uint8_t rk[176], s[16];
    memcpy(rk, key, 16);
    uint8_t rcon = 1;
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4] = { rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1] };
        if (i % 16 == 0) {
            uint8_t u = t[0];
            t[0] = (uint8_t)(SBOX[t[1]] ^ rcon); t[1] = SBOX[t[2]]; t[2] = SBOX[t[3]]; t[3] = SBOX[u];
            rcon = xtime(rcon);
        }
        for (int k = 0; k < 4; k++) rk[i + k] = (uint8_t)(rk[i - 16 + k] ^ t[k]);
    }
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ rk[i]);
    for (int r = 1; r <= 10; r++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) t[i] = SBOX[s[i]];
        /* shift rows (column-major state) */
        for (int c = 0; c < 4; c++)
            for (int row = 0; row < 4; row++) s[4 * c + row] = t[4 * ((c + row) % 4) + row];
        if (r < 10) {                                      /* mix columns */
            for (int c = 0; c < 4; c++) {
                uint8_t *p = &s[4 * c], a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3], all = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
                p[0] ^= (uint8_t)(all ^ xtime((uint8_t)(a0 ^ a1)));
                p[1] ^= (uint8_t)(all ^ xtime((uint8_t)(a1 ^ a2)));
                p[2] ^= (uint8_t)(all ^ xtime((uint8_t)(a2 ^ a3)));
                p[3] ^= (uint8_t)(all ^ xtime((uint8_t)(a3 ^ a0)));
            }
        }
        for (int i = 0; i < 16; i++) s[i] ^= rk[16 * r + i];
    }
    memcpy(out, s, 16);
}

/* bits from the lowest bit of byte 0 up (Victron's order) */
typedef struct { const uint8_t *d; size_t n, bit; } bits_t;
static uint32_t take(bits_t *b, int count)
{
    uint32_t v = 0;
    for (int i = 0; i < count; i++, b->bit++) {
        size_t byte = b->bit >> 3;
        uint32_t x = byte < b->n ? (b->d[byte] >> (b->bit & 7)) & 1u : 1u;   /* past the end: n/a */
        v |= x << i;
    }
    return v;
}

bool victron_parse_ac(const uint8_t *data, size_t len, const uint8_t key[16], victron_ac_t *out)
{
    if (len < 9 || data[4] != VICTRON_AC_CHARGER || data[7] != key[0]) return false;
    size_t n = len - 8;
    if (n > 16) n = 16;
    uint8_t ctr[16] = { data[5], data[6] }, ks[16], plain[16];
    victron_aes128_encrypt(key, ctr, ks);
    for (size_t i = 0; i < n; i++) plain[i] = (uint8_t)(data[8 + i] ^ ks[i]);
    bits_t b = { plain, n, 0 };
    memset(out, 0, sizeof(*out));
    out->model = (uint16_t)(data[2] | (data[3] << 8));
    out->state = (uint8_t)take(&b, 8);
    out->error = (uint8_t)take(&b, 8);
    for (int k = 0; k < 3; k++) {
        uint32_t v = take(&b, 13), a = take(&b, 11);
        out->v[k] = v == 0x1FFFu ? NAN : (float)v / 100.0f;
        out->a[k] = a == 0x7FFu ? NAN : (float)a / 10.0f;
    }
    uint32_t t = take(&b, 7), ac = take(&b, 9);
    out->temp_c = t == 0x7Fu ? NAN : (float)t - 40.0f;
    out->ac_a = ac == 0x1FFu ? NAN : (float)ac / 10.0f;
    return true;
}

const char *victron_state_name(uint8_t s)
{
    switch (s) {
    case 0: return "off";
    case 1: return "low power";
    case 2: return "fault";
    case 3: return "bulk";
    case 4: return "absorption";
    case 5: return "float";
    case 6: return "storage";
    case 7: return "equalize";
    case 11: return "power supply";
    case 245: return "starting up";
    case 246: return "repeated absorption";
    case 247: return "recondition";
    case 248: return "battery safe";
    default: return "?";
    }
}
