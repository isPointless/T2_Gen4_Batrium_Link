/*
 * busload_test.c -- host test of the bus load measurement (components/gen4core/busload.c).
 */
#include <stdio.h>
#include <string.h>
#include "busload.h"

static int g_checks, g_fails;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static can_frame_t fr(uint32_t id, uint8_t dlc, bool ext)
{
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = id; f.dlc = dlc; f.ext = ext;
    return f;
}

int main(void)
{
    printf("frame length and category\n");
    can_frame_t sdo = fr(0x603, 8, false), hb = fr(0x703, 1, false), pdo = fr(0x183, 8, false), ext = fr(0x00111500, 8, true);
    CHECK(busload_frame_bits(&sdo) == 130, "8-byte standard frame: %u bits", (unsigned)busload_frame_bits(&sdo));
    CHECK(busload_frame_bits(&hb) == 63, "1-byte standard frame: %u bits", (unsigned)busload_frame_bits(&hb));
    CHECK(busload_frame_bits(&ext) == 154, "8-byte extended frame: %u bits", (unsigned)busload_frame_bits(&ext));
    CHECK(busload_category(&sdo) == BL_SDO && busload_category(&hb) == BL_HEARTBEAT && busload_category(&pdo) == BL_PDO &&
          busload_category(&ext) == BL_OTHER, "categories");
    can_frame_t emcy = fr(0x083, 8, false), sync = fr(0x080, 0, false), resp = fr(0x583, 8, false), odd = fr(0x6A0, 8, false), lss = fr(0x7E5, 8, false);
    CHECK(busload_category(&emcy) == BL_NMT && busload_category(&sync) == BL_NMT && busload_category(&resp) == BL_SDO &&
          busload_category(&odd) == BL_SDO && busload_category(&lss) == BL_OTHER, "more categories (0x6A0: an extra SDO server)");

    printf("load\n");
    busload_t b;
    busload_init(&b, 250000, 0);
    /* 10 s: each second 400 PDOs (130 bits) and 100 own SDO requests (130 bits) = 65000 bits = 26 % */
    uint32_t t = 0;
    for (int s = 0; s < 10; s++) {
        for (int i = 0; i < 500; i++) {
            t = (uint32_t)s * 1000u + (uint32_t)i * 2u;
            if (i % 5 == 0) busload_frame(&b, &sdo, true, t); else busload_frame(&b, &pdo, false, t);
        }
    }
    busload_tick(&b, 10000);
    CHECK(busload_last_permille(&b) == 260, "last second %u", busload_last_permille(&b));
    CHECK(busload_avg_permille(&b) == 260, "10 s average %u", busload_avg_permille(&b));
    CHECK(busload_cat_permille(&b, BL_PDO) == 208 && busload_cat_permille(&b, BL_SDO) == 52, "PDO %u SDO %u",
          busload_cat_permille(&b, BL_PDO), busload_cat_permille(&b, BL_SDO));
    CHECK(busload_own_permille(&b) == 52, "own %u", busload_own_permille(&b));
    CHECK(b.last.cat[BL_PDO].frames == 400 && b.peak_permille == 260, "frames per second, peak");

    /* a busy second raises the peak; quiet seconds lower the average */
    for (int i = 0; i < 1500; i++) busload_frame(&b, &pdo, false, 10000u + (uint32_t)i / 2u);
    busload_tick(&b, 11000);
    CHECK(busload_last_permille(&b) == 780 && b.peak_permille == 780, "busy second %u", busload_last_permille(&b));
    busload_tick(&b, 25000);                                   /* silence (and a long gap) */
    CHECK(busload_last_permille(&b) == 0 && busload_avg_permille(&b) == 0 && b.peak_permille == 780, "silence");
    busload_reset_peak(&b);
    CHECK(b.peak_permille == 0, "peak reset");
    for (int i = 0; i < 20000; i++) busload_frame(&b, &pdo, false, 26000u + (uint32_t)i / 20u);
    busload_tick(&b, 27000);
    CHECK(busload_last_permille(&b) == 1000, "capped at 100 %%");

    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
