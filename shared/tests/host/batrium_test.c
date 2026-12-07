/*
 * batrium_test.c -- host test of the Batrium WatchMon decoder (components/batrium).
 * Frames are built from the field tables in docs/watchmon-native2-canbus-messaging---v1.0.pdf.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "batrium.h"
#include "tc_charger.h"

static int g_checks, g_fails;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 0.001f)

static can_frame_t fr(uint32_t id, const uint8_t d[8])
{
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = id; f.ext = true; f.dlc = 8;
    memcpy(f.data, d, 8);
    return f;
}

#define BASE 0x00112230u    /* any base; not aligned on purpose */

static void feed_all(batrium_t *b, uint32_t base, uint32_t t)
{
    const uint8_t ver[8]   = { 0x90, 0x01, 0x81, 0x00, 0x78, 0x56, 0x34, 0x12 };   /* hw 400, fw 129, serial 0x12345678 */
    const uint8_t cells[8] = { 0x48, 0x0D, 0x52, 0x0D, 0x4D, 0x0D, 7, 12 };         /* 3400 / 3410 / 3405 mV, #7, #12 */
    const uint8_t temps[8] = { 58, 65, 61, 3, 9, 0, 0, 0 };                           /* 18 / 25 / 21 degC */
    const uint8_t byp[8]   = { 2, 1, 1, 0, 0, 0, 0, 0 };
    const uint8_t shunt[8] = { 0x1D, 0x02, 0x1C, 0xFF, 0x10, 0x27, 0, 0 };          /* 54.1 V, -22.8 A, raw 10000 */
    const uint8_t state[8] = { 0xA6, 0x1E, 0x10, 0x27, 0xA8, 0x61, 0x10, 0x27 };    /* 78.46 %, 100.00 %, 250.00 Ah, 100.00 Ah */
    const uint8_t tgt[8]   = { 0x18, 0x15, 0xB0, 0x04, 0xEC, 0x13, 0xD0, 0x07 };
    const uint8_t flags[8] = { 0x01, 0x05, 0x01, 0x00, 0x00, 0x01, 0, 0 };
    const uint8_t *msgs[8] = { ver, cells, temps, byp, shunt, state, tgt, flags };
    for (uint32_t k = 0; k < 8; k++) {
        can_frame_t f = fr(base + k, msgs[k]);
        batrium_on_frame(b, &f, t);
    }
}

static can_frame_t frn(uint32_t id, const uint8_t *d, uint8_t dlc)
{
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = id; f.ext = true; f.dlc = dlc;
    memcpy(f.data, d, dlc);
    return f;
}

static void put_f32(uint8_t *p, float v) { uint32_t u; memcpy(&u, &v, 4); p[0] = (uint8_t)u; p[1] = (uint8_t)(u >> 8); p[2] = (uint8_t)(u >> 16); p[3] = (uint8_t)(u >> 24); }

static void test_v14(void)
{
    static batrium_t b;
    printf("WatchMon CAN v1.4 (fixed identifiers)\n");

    /* 7+ cell monitors send consecutive IDs: must not look like a Native 2.0 base */
    batrium_init(&b, 0);
    const uint8_t cm[8] = { 0x48, 0x0D, 0x52, 0x0D, 61, 60, 0, 1 };
    for (uint32_t n = 1; n <= 12; n++) { can_frame_t f = frn(0x001D1100u + n, cm, 8); batrium_on_frame(&b, &f, 1); }
    CHECK(b.base == 0 && b.proto == BAT_PROTO_UNKNOWN, "cell monitors taken for a Native 2.0 base 0x%08X", (unsigned)b.base);

    const uint8_t cells[6] = { 0x48, 0x0D, 0x5C, 0x0D, 4, 11 };                 /* 3400 / 3420 mV */
    const uint8_t temps[8] = { 55, 66, 2, 8, 60, 70, 1, 9 };                     /* 15 / 26 degC */
    const uint8_t byp[7]   = { 0, 40, 3, 5, 1, 2, 3 };                           /* initial 1, final 2, in bypass 3 */
    uint8_t shunt[8] = { 177, 63, 0x2A, 0x15, 0, 0, 0, 0 };                      /* 78.5 %, 23 degC, 54.18 V */
    put_f32(&shunt[4], -22750.0f);                                               /* -22.75 A */
    const uint8_t sup[6]   = { 0x38, 0x05, 65, 0x01, 0, 62 };                    /* 13.36 V, 25 degC */
    uint8_t tfull[6] = { 0 }, tempty[6] = { 0 }, cap[8];
    tfull[4] = 90;                                                               /* 90 min */
    tempty[4] = 0x2C; tempty[5] = 0x01;                                          /* 300 min */
    put_f32(&cap[0], 50000.0f); put_f32(&cap[4], 250000.0f);                     /* 50 Ah to full, 250 Ah left */
    const uint8_t crit[8]  = { 0, 0x03, 0x00, 0x00, 0, 0x01, 0x02, 0x04 };       /* OK; warning on: high cell V, low SoC */
    const uint8_t therm[4] = { 0, 0x00, 0, 0x13 };                               /* cool on */
    const uint8_t chg[8]   = { 0, 0x45, 0xB0, 0x04, 0x88, 0x13, 0x18, 0x15 };    /* on, low power, cells in bypass */
    const uint8_t dis[6]   = { 0, 0x01, 0xD0, 0x07, 0, 0 };

    struct { uint32_t id; const uint8_t *d; uint8_t n; } fs[] = {
        { 0x00111100, cells, 6 }, { 0x00111200, temps, 8 }, { 0x00111300, byp, 7 }, { 0x00111500, shunt, 8 },
        { 0x00111600, sup, 6 }, { 0x00111700, tfull, 6 }, { 0x00111800, tempty, 6 }, { 0x00111900, cap, 8 },
        { 0x00140100, crit, 8 }, { 0x00120200, therm, 4 },                       /* the summary's 0x0012xx00 too */
        { 0x00140300, chg, 8 }, { 0x00140400, dis, 6 },
    };
    for (size_t i = 0; i < sizeof(fs) / sizeof(fs[0]); i++) {
        can_frame_t f = frn(fs[i].id, fs[i].d, fs[i].n);
        CHECK(batrium_on_frame(&b, &f, 100), "0x%08X not decoded", (unsigned)fs[i].id);
    }
    CHECK(b.proto == BAT_PROTO_V14 && b.base == 0, "protocol %u", b.proto);
    CHECK(b.cell_min_mv == 3400 && b.cell_max_mv == 3420 && b.cell_min_no == 4 && b.cell_max_no == 11, "cells");
    CHECK(!(b.have2 & BAT_HAVE2_CELL_AVG) && !(b.have2 & BAT_HAVE2_TEMP_AVG) && !(b.have2 & BAT_HAVE2_SOH), "no averages / SoH in v1.4");
    CHECK(b.temp_min == 15 && b.temp_max == 26 && b.temp_min_no == 2 && b.temp_max_no == 8, "temps");
    CHECK(b.bypass == 3 && b.bypass_initial == 1 && b.bypass_final == 2, "bypass");
    CHECK(NEAR(b.soc, 78.5f) && b.shunt_temp == 23 && NEAR(b.voltage, 54.18f) && NEAR(b.current, -22.75f),
          "shunt %g %% %d C %g V %g A", (double)b.soc, b.shunt_temp, (double)b.voltage, (double)b.current);
    CHECK(NEAR(b.supply_v, 13.36f) && b.ambient_temp == 25, "supervisor");
    CHECK(b.min_to_full == 90 && b.min_to_empty == 300 && (b.have2 & BAT_HAVE2_TIME), "time estimates");
    CHECK(NEAR(b.remaining_ah, 250.0f) && NEAR(b.nominal_ah, 300.0f) && (b.have2 & BAT_HAVE2_CAPACITY), "capacity");
    CHECK(b.flags[BAT_FLAG_CRITICAL] == BAT_F_ON && b.warn[0] == 1 && b.warn[1] == BAT_MON1_HIGH_CELL_V && b.warn[2] == 0x04, "critical / warning");
    CHECK(b.flags[BAT_FLAG_COOL] == BAT_F_ON && b.flags[BAT_FLAG_HEAT] == 0, "thermal");
    CHECK(b.flags[BAT_FLAG_CHARGE] == (BAT_F_ON | BAT_F_LIMITED) && b.flags[BAT_FLAG_BALANCE] == BAT_F_ON, "charging");
    CHECK(b.flags[BAT_FLAG_DISCHARGE] == BAT_F_ON && b.target_raw[3] == 2000 && b.target_raw[0] == 5400 && b.target_raw[1] == 1200, "targets");

    /* once v1.4 is detected, Native 2.0 frames are ignored, and the other way round */
    feed_all(&b, BASE, 200);
    CHECK(b.base == 0 && b.cell_max_mv == 3420, "Native 2.0 frames taken while v1.4");
    batrium_init(&b, 0);
    feed_all(&b, BASE, 10);
    feed_all(&b, BASE, 10 + BAT_DETECT_SETTLE_MS);
    can_frame_t f = frn(0x00111500, shunt, 8);
    CHECK(b.proto == BAT_PROTO_NATIVE2 && !batrium_on_frame(&b, &f, 11 + BAT_DETECT_SETTLE_MS), "v1.4 frame taken while Native 2.0");
    CHECK(strcmp(batrium_proto_name(BAT_PROTO_V14), "WatchMon CAN v1.4") == 0, "name");
}

static void test_charger(void)
{
    static tc_charger_t c;
    static batrium_t b;
    printf("TC charger\n");
    tc_init(&c);
    batrium_init(&b, 0);
    /* status: 55.2 V, 38.5 A, over temperature; command: 56.0 V, 40.0 A, charge */
    const uint8_t st[8] = { 0x02, 0x28, 0x01, 0x81, 0x02, 0, 0, 0 };
    const uint8_t cmd[8] = { 0x02, 0x30, 0x01, 0x90, 0x00, 0, 0, 0 };
    can_frame_t fs = frn(TC_ID_STATUS, st, 8), fc = frn(TC_ID_COMMAND, cmd, 8);
    CHECK(tc_on_frame(&c, &fs, 100) && tc_on_frame(&c, &fc, 110), "frames taken");
    CHECK(NEAR(c.out_v, 55.2f) && NEAR(c.out_a, 38.5f) && c.status == TC_S_OVERTEMP, "status %g V %g A", (double)c.out_v, (double)c.out_a);
    CHECK(NEAR(c.max_v, 56.0f) && NEAR(c.max_a, 40.0f) && c.control == 0, "command");
    CHECK(!tc_charging(&c, 200, 3000), "not charging with a fault bit");
    const uint8_t dis[8] = { 0x02, 0x28, 0x80, 0x0A, 0x00, 0, 0, 0 };     /* top bit: discharging 1.0 A */
    can_frame_t fd = frn(TC_ID_STATUS, dis, 8);
    tc_on_frame(&c, &fd, 300);
    CHECK(NEAR(c.out_a, -1.0f) && !tc_charging(&c, 300, 3000), "sign bit");
    const uint8_t ok[8] = { 0x02, 0x28, 0x00, 0x64, 0x00, 0, 0, 0 };      /* 10.0 A, no fault */
    can_frame_t fo = frn(TC_ID_STATUS, ok, 8);
    tc_on_frame(&c, &fo, 400);
    CHECK(tc_charging(&c, 500, 3000) && !tc_charging(&c, 4000, 3000), "charging / stale");
    can_frame_t std = fs; std.ext = false;
    CHECK(!tc_on_frame(&c, &std, 1), "standard frame taken");
    /* both on one bus: the Batrium decoder ignores the charger, and the other way round */
    for (int k = 0; k < 20; k++) { batrium_on_frame(&b, &fs, (uint32_t)k * 100); batrium_on_frame(&b, &fc, (uint32_t)k * 100); }
    CHECK(b.base == 0 && b.frames == 0 && b.proto == BAT_PROTO_UNKNOWN, "charger taken as Batrium");
}

int main(void)
{
    static batrium_t b;

    printf("base address detection\n");
    batrium_init(&b, 0);
    const uint8_t z[8] = { 0 };
    can_frame_t noise = fr(0x18FF50E5u, z);                    /* some other device */
    CHECK(!batrium_on_frame(&b, &noise, 1), "noise taken");
    can_frame_t std = fr(BASE + 1, z); std.ext = false;
    CHECK(!batrium_on_frame(&b, &std, 1) && b.base == 0, "standard frame taken");
    can_frame_t f1 = fr(BASE + 1, z), f4 = fr(BASE + 4, z), f7 = fr(BASE + 7, z);
    batrium_on_frame(&b, &f7, 2);
    batrium_on_frame(&b, &f1, 3);
    CHECK(b.base == 0, "found with two of three");
    batrium_on_frame(&b, &f4, 4);
    CHECK(b.base == 0, "decided before the settle time");
    batrium_on_frame(&b, &f7, 4 + BAT_DETECT_SETTLE_MS);
    CHECK(b.base == BASE && b.base_auto, "base 0x%08X", (unsigned)b.base);

    /* all eight in a row (as a simulator sends them): base-1 matches +1/+4/+7 as well */
    static batrium_t r;
    batrium_init(&r, 0);
    for (uint32_t t = 0; t <= 1000; t += 100) {
        for (uint32_t k = 0; k < 8; k++) { can_frame_t f = fr(BASE + k, z); batrium_on_frame(&r, &f, t); }
    }
    CHECK(r.base == BASE, "run of eight: base 0x%08X", (unsigned)r.base);
    /* a real WatchMon: +1, +4, +6, +7 every 100 ms, +2, +3, +5 every second, +0 every 10 s */
    batrium_init(&r, 0);
    for (uint32_t t = 0; t <= 3000; t += 100) {
        static const uint8_t fast[4] = { 1, 4, 6, 7 }, slow[3] = { 2, 3, 5 };
        if (t % 1000 == 500) for (int k = 0; k < 3; k++) { can_frame_t f = fr(BASE + slow[k], z); batrium_on_frame(&r, &f, t); }
        if (t == 2000) { can_frame_t f = fr(BASE, z); batrium_on_frame(&r, &f, t); }
        for (int k = 0; k < 4; k++) { can_frame_t f = fr(BASE + fast[k], z); batrium_on_frame(&r, &f, t); }
    }
    CHECK(r.base == BASE, "WatchMon rates: base 0x%08X", (unsigned)r.base);
    /* the preferred base (10): found after one cycle and a bit, not the settle time */
    batrium_init(&r, 0);
    uint32_t found = 0;
    for (uint32_t t = 0; t <= 1000 && !found; t += 100) {
        static const uint8_t fast[4] = { 1, 4, 6, 7 };
        for (int k = 0; k < 4; k++) { can_frame_t f = fr(BAT_BASE_PREFERRED + fast[k], z); batrium_on_frame(&r, &f, t); }
        if (r.base) found = t;
    }
    CHECK(r.base == BAT_BASE_PREFERRED && r.base_auto && found <= 200, "preferred base 0x%08X at %u ms", (unsigned)r.base, (unsigned)found);
    /* a WatchMon at base 11 (IDs 11..18) is not taken for 10 once its +7 (18) is seen */
    batrium_init(&r, 0);
    for (uint32_t t = 0; t <= 1000; t += 100) {
        static const uint8_t fast[4] = { 1, 4, 6, 7 };
        for (int k = 0; k < 4; k++) { can_frame_t f = fr(11 + fast[k], z); batrium_on_frame(&r, &f, t); }
    }
    CHECK(r.base == 11, "base 11 next to the preferred one: 0x%08X", (unsigned)r.base);

    printf("decoding\n");
    feed_all(&b, BASE, 100);
    CHECK(b.have == 0xFF, "have 0x%02X", b.have);
    CHECK(b.hw_version == 400 && b.fw_version == 129 && b.serial == 0x12345678u, "version");
    CHECK(b.cell_min_mv == 3400 && b.cell_max_mv == 3410 && b.cell_avg_mv == 3405 && b.cell_min_no == 7 && b.cell_max_no == 12, "cells");
    CHECK(b.temp_min == 18 && b.temp_max == 25 && b.temp_avg == 21 && b.temp_min_no == 3 && b.temp_max_no == 9, "temps %d %d %d",
          b.temp_min, b.temp_max, b.temp_avg);
    CHECK(b.bypass == 2 && b.bypass_initial == 1 && b.bypass_final == 1, "bypass");
    CHECK(NEAR(b.voltage, 54.1f) && NEAR(b.current, -22.8f) && b.power_raw == 10000, "shunt %g V %g A", (double)b.voltage, (double)b.current);
    CHECK(NEAR(b.soc, 78.46f) && NEAR(b.soh, 100.0f) && NEAR(b.remaining_ah, 250.0f) && NEAR(b.nominal_ah, 100.0f), "state");
    CHECK(b.target_raw[0] == 5400 && b.target_raw[1] == 1200 && b.target_raw[3] == 2000, "targets");
    CHECK(b.flags[BAT_FLAG_CRITICAL] & BAT_F_ON && b.flags[BAT_FLAG_CHARGE] == 0x05 && b.flags[BAT_FLAG_BALANCE] == 1, "flags");
    CHECK(batrium_alive(&b, 1000, 3000) && !batrium_alive(&b, 5000, 3000), "alive");

    printf("fixed base\n");
    batrium_init(&b, 0x00AB0000u);
    feed_all(&b, BASE, 10);
    CHECK(b.have == 0 && b.frames == 0, "frames of another base taken");
    feed_all(&b, 0x00AB0000u, 10);
    CHECK(b.have == 0xFF && !b.base_auto, "fixed base decoded");
    can_frame_t past = fr(0x00AB0008u, z);
    CHECK(!batrium_on_frame(&b, &past, 11), "base+8 taken");

    test_v14();
    test_charger();

    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
