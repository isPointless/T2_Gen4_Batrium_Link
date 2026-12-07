/* Victron Instant Readout decoder: AES-128 (FIPS-197 vector) and a real Blue Smart
 * IP22 12/30 advertisement (from the victron-ble project's tests). */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "victron.h"

static int g_checks, g_fails;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void hex(const char *h, uint8_t *o, int n)
{
    for (int i = 0; i < n; i++) { unsigned x; sscanf(h + 2 * i, "%2x", &x); o[i] = (uint8_t)x; }
}

int main(void)
{
    uint8_t k[16], p[16], c[16], e[16];
    hex("000102030405060708090a0b0c0d0e0f", k, 16);
    hex("00112233445566778899aabbccddeeff", p, 16);
    hex("69c4e0d86a7b0430d8cdb78070b4c55a", e, 16);
    victron_aes128_encrypt(k, p, c);
    CHECK(memcmp(c, e, 16) == 0, "AES-128 FIPS-197");

    uint8_t key[16], d[21];
    victron_ac_t a;
    hex("c129cf8f75c3fe5a1655b481e205fb7d", key, 16);
    hex("100030a308f926c1b5170a0d2280335bf12d5ed083", d, 21);
    CHECK(victron_parse_ac(d, sizeof(d), key, &a), "parsed");
    CHECK(a.state == 6 && a.error == 0 && strcmp(victron_state_name(a.state), "storage") == 0, "state %u error %u", a.state, a.error);
    CHECK(fabsf(a.v[0] - 13.49f) < 0.001f && fabsf(a.a[0] - 0.4f) < 0.001f, "output 1: %.2f V %.1f A", a.v[0], a.a[0]);
    CHECK(isnan(a.a[1]) && isnan(a.ac_a) && a.temp_c == 21.0f && a.model == 0xA330, "n/a fields, 21 degC, model");
    key[0] ^= 1;
    CHECK(!victron_parse_ac(d, sizeof(d), key, &a), "another key: not ours");
    key[0] ^= 1;
    d[4] = 0x01;
    CHECK(!victron_parse_ac(d, sizeof(d), key, &a), "another record type: ignored");
    CHECK(!victron_parse_ac(d, 8, key, &a), "too short");
    printf("%d checks, %d failed\n", g_checks, g_fails);
    return g_fails != 0;
}
