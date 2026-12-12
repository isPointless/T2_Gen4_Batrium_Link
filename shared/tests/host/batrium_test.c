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

static void udp_head(uint8_t *p, uint16_t type, bool swapped)
{
    memset(p, 0, 96);
    p[0] = 0x3A;
    p[1] = swapped ? (uint8_t)(type >> 8) : (uint8_t)type; p[2] = swapped ? (uint8_t)type : (uint8_t)(type >> 8);   /* little-endian */
    p[3] = 0x2C;
    p[4] = 0x34; p[5] = 0x12;                                       /* system ID 0x1234 */
}

static void test_udp(void)
{
    printf("WiFi UDP\n");
    static batrium_t b;
    batrium_init(&b, 0);
    uint8_t p[96];
    /* combined status rapid: cells, temps, shunt */
    udp_head(p, BAT_UDP_RAPID, false);
    p[8] = 0xE9; p[9] = 0x0C; p[10] = 0xEE; p[11] = 0x0C; p[12] = 2; p[13] = 1;     /* 3305 / 3310 mV */
    p[14] = 42; p[15] = 43; p[16] = 25; p[17] = 1;                                    /* 2 / 3 degC */
    p[28] = 0xEC; p[29] = 0x0C; p[30] = 42; p[33] = 4;
    p[40] = 0x90; p[41] = 0x29;                                                       /* 10640: 106.40 V */
    put_f32(p + 42, -12500.0f);                                                       /* -12.5 A */
    CHECK(batrium_udp_type(p, 48) == BAT_UDP_RAPID, "type");
    CHECK(!batrium_on_udp(&b, p, 47, 10), "short packet taken");
    CHECK(batrium_on_udp(&b, p, 48, 10) && b.proto == BAT_PROTO_WIFI && b.udp_system == 0x1234, "rapid");
    CHECK(b.cell_min_mv == 3305 && b.cell_max_mv == 3310 && b.cell_avg_mv == 3308 && b.cell_min_no == 2, "cells");
    CHECK(b.temp_min == 2 && b.temp_max == 3 && b.temp_avg == 2 && b.bypass == 4, "temps");
    CHECK(NEAR(b.voltage, 0.0f) && !(b.have & BAT_HAVE_SHUNT), "rapid's shunt not taken (zero on the boat)");
    CHECK(batrium_alive(&b, 100, 3000), "alive");
    /* the type is little-endian: big-endian is another type */
    udp_head(p, BAT_UDP_RAPID, true);
    CHECK(batrium_udp_type(p, 48) == 0x333E && !batrium_on_udp(&b, p, 48, 15), "big-endian type taken");
    udp_head(p, 0x3E5A, false);
    CHECK(!batrium_on_udp(&b, p, 48, 15), "the document's older rapid type taken");
    /* discovery: versions, flags */
    udp_head(p, BAT_UDP_DISCO, false);
    p[16] = 0x18; p[18] = 0x90; p[19] = 0x01; p[26] = 1; p[27] = 2; p[28] = 4; p[30] = 1;
    p[31] = 0xE8; p[32] = 0x0C; p[33] = 0xF2; p[34] = 0x0C; p[35] = 0xED; p[36] = 0x0C;   /* 3304 / 3314 / 3309 mV */
    p[37] = 41; p[41] = 170;                                                           /* 1 degC, SoC 80 % */
    p[42] = 0x8A; p[43] = 0x29;                                                        /* 106.34 V */
    put_f32(p + 44, 3200.0f);                                                          /* +3.2 A */
    CHECK(!batrium_on_udp(&b, p, 47, 30), "short disco taken");
    CHECK(batrium_on_udp(&b, p, 50, 10 + BAT_UDP_FAST_FRESH_MS), "disco");     /* 0x3E33 gone stale: its cells from here */
    CHECK(b.fw_version == 0x18 && b.hw_version == 400, "versions");
    CHECK(b.cell_min_mv == 3304 && b.cell_max_mv == 3314 && b.cell_avg_mv == 3309 && b.temp_min == 1, "disco cells");
    CHECK(NEAR(b.soc, 80.0f) && NEAR(b.voltage, 106.34f) && NEAR(b.current, 3.2f), "disco SoC %g, %g V %g A", (double)b.soc,
          (double)b.voltage, (double)b.current);
    CHECK(b.flags[BAT_FLAG_CRITICAL] == BAT_F_ON && b.flags[BAT_FLAG_CHARGE] == (BAT_F_ON | BAT_F_LIMITED) &&
          b.flags[BAT_FLAG_DISCHARGE] == BAT_F_ON && b.flags[BAT_FLAG_COOL] == BAT_F_ON && !b.flags[BAT_FLAG_HEAT], "flags");
    /* floats from the network: NaN / infinite / impossible values are dropped, nothing changes */
    {
        float v0 = b.current, ah0 = b.remaining_ah;
        udp_head(p, BAT_UDP_DISCO, false); put_f32(p + 44, NAN);
        CHECK(!batrium_on_udp(&b, p, 50, 35) && b.current == v0, "NaN current taken");
        put_f32(p + 44, INFINITY);
        CHECK(!batrium_on_udp(&b, p, 50, 35), "infinite current taken");
        put_f32(p + 44, 5e6f);
        CHECK(!batrium_on_udp(&b, p, 50, 35), "5000 A taken");
        put_f32(p + 44, 1000.0f); p[41] = 255;
        CHECK(!batrium_on_udp(&b, p, 50, 35), "SoC 122.5 %% taken");
        p[41] = 214;                                                 /* 102 %: the Batrium's calibration top */
        CHECK(batrium_on_udp(&b, p, 50, 35) && NEAR(b.soc, 102.0f), "SoC 102 %% refused");
        udp_head(p, BAT_UDP_FAST_V4, false); put_f32(p + 26, NAN); put_f32(p + 30, 1000.0f);
        CHECK(!batrium_on_udp(&b, p, 50, 35) && b.remaining_ah == ah0, "NaN capacity taken");
    }
    /* not a WatchMon packet; an unknown type */
    p[0] = 'x';
    CHECK(batrium_udp_type(p, 50) == 0 && !batrium_on_udp(&b, p, 50, 40), "other packet");
    udp_head(p, 0x4232, false);
    CHECK(batrium_udp_type(p, 50) == 0x4232 && !batrium_on_udp(&b, p, 50, 40), "unknown type");
    /* the boat's WatchMon (firmware 3588), as recorded 2026-12 */
    {
        static const uint8_t disco[50] = {
            0x3A,0x32,0x57,0x2C,0x29,0x08,0xE1,0x87,0x53,0x59,0x53,0x32,0x30,0x38,0x39,0x00,
            0x04,0x0E,0x06,0x0E,0xEE,0x5F,0x1D,0x6B,0x01,0x00,0x01,0x00,0x04,0x01,0x00,0xE9,
            0x0C,0xF8,0x0C,0xF0,0x0C,0x2B,0x20,0x3E,0x01,0xA4,0x8F,0x29,0x81,0x98,0x25,0xC2,0x02,0x07 };
        static const uint8_t rapid[48] = {
            0x3A,0x33,0x3E,0x2C,0x29,0x08,0xE1,0x87,0xE9,0x0C,0xF8,0x0C,0x12,0x0D,0x2A,0x2C,
            0x19,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x31,0x32,0x11,0x01,0xF0,0x0C,0x2B,0x00,
            0x00,0x00,0x00,0x20,0x20,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00 };
        static const uint8_t fast4[50] = {
            0x3A,0x34,0x3F,0x2C,0x29,0x08,0xE1,0x87,0x6E,0x09,0x30,0x4C,0x8F,0x29,0x89,0xC0,
            0x25,0xC2,0x6B,0x15,0x8D,0xC0,0x2B,0x1E,0xA4,0x02,0x6C,0xFA,0x78,0x47,0x65,0x31,
            0x53,0x48,0xFF,0xFF,0x36,0x32,0x02,0x00,0x00,0x00,0x3B,0x52,0x49,0x3F,0x00,0xAD,0x36,0xBF };
        batrium_init(&b, 0);
        CHECK(batrium_on_udp(&b, disco, 50, 100) && batrium_on_udp(&b, rapid, 48, 110) && batrium_on_udp(&b, fast4, 50, 120),
              "boat: all three decoded");
        /* V, A and SoC from 0x3F34 (0.01 %), as Batrium's listener reads it */
        CHECK(NEAR(b.soc, 77.23f) && NEAR(b.voltage, 106.39f) && fabsf(b.current + 0.0414f) < 0.001f, "boat: %g %% %g V %g A",
              (double)b.soc, (double)b.voltage, (double)b.current);
        CHECK(b.cell_min_mv == 3305 && b.cell_max_mv == 3320 && b.cell_avg_mv == 3312 && b.cell_min_no == 18 &&
              b.cell_max_no == 13, "boat: cells");
        CHECK(b.temp_min == 2 && b.temp_max == 4 && b.temp_avg == 3, "boat: temps %d %d %d", b.temp_min, b.temp_max, b.temp_avg);
        CHECK(b.flags[BAT_FLAG_CRITICAL] == BAT_F_ON && b.flags[BAT_FLAG_CHARGE] == 0 && b.flags[BAT_FLAG_DISCHARGE] == BAT_F_ON &&
              b.flags[BAT_FLAG_HEAT] == BAT_F_ON, "boat: too cold to charge, heating");
        CHECK(fabsf(b.remaining_ah - 216.26f) < 0.05f && fabsf(b.nominal_ah - 280.0f) < 0.1f, "boat: %g / %g Ah",
              (double)b.remaining_ah, (double)b.nominal_ah);
        CHECK(b.fw_version == 3588 && b.hw_version == 3590 && b.udp_system == 0x0829, "boat: versions, system");
        CHECK(batrium_on_udp(&b, disco, 50, 1000) && NEAR(b.soc, 77.23f), "0x5732's 0.5 %% SoC over a fresh 0x3F34: %g", (double)b.soc);
        CHECK(batrium_on_udp(&b, disco, 50, 120 + BAT_UDP_FAST_FRESH_MS) && NEAR(b.soc, 77.0f), "0x5732 not the fallback: %g", (double)b.soc);
        {
            uint8_t q[50]; memcpy(q, fast4, 50);
            q[14] = 0; q[15] = 0; q[16] = 0xC0; q[17] = 0x7F;               /* NaN current */
            CHECK(!batrium_on_udp(&b, q, 50, 9000), "0x3F34 with NaN current taken");
            memcpy(q, fast4, 50); q[22] = 0x11; q[23] = 0x29;              /* 10513: 105.13 % */
            CHECK(!batrium_on_udp(&b, q, 50, 9000), "0x3F34 SoC 105.13 %% taken");
            memcpy(q, fast4, 50); q[22] = 0xD8; q[23] = 0x27;              /* 10200: 102 %, the Batrium's top */
            CHECK(batrium_on_udp(&b, q, 50, 9000) && NEAR(b.soc, 102.0f), "0x3F34 SoC 102 %% refused");
        }
    }
    /* the source switches: Native 2.0 on CAN wins while fresh, WiFi again once CAN is quiet */
    {
        static const uint8_t z8[8] = { 0 };
        batrium_init(&b, 0x0A);                                      /* base set: no detection wait */
        udp_head(p, BAT_UDP_DISCO, false); p[41] = 170;
        CHECK(batrium_on_udp(&b, p, 50, 1000) && b.proto == BAT_PROTO_WIFI && NEAR(b.soc, 80.0f), "WiFi first");
        can_frame_t f = fr(0x0E, z8); f.ext = false;                 /* base + 4: shunt */
        CHECK(batrium_on_frame(&b, &f, 1100) && b.proto == BAT_PROTO_NATIVE2 && !(b.have & BAT_HAVE_STATE),
              "CAN takes over, WiFi's SoC forgotten");
        CHECK(!batrium_on_udp(&b, p, 50, 1200) && b.proto == BAT_PROTO_NATIVE2, "WiFi while CAN is fresh");
        CHECK(batrium_on_udp(&b, p, 50, 1100 + BAT_CAN_FRESH_MS) && b.proto == BAT_PROTO_WIFI && (b.have & BAT_HAVE_SHUNT),
              "WiFi again once CAN is quiet");
        CHECK(!(b.have & BAT_HAVE_TARGETS), "CAN's values forgotten");
    }
    /* CAN Native 2.0 data wins */
    batrium_init(&b, 0x0A);
    {
        static const uint8_t z8[8] = { 0 };
        can_frame_t f = fr(0x0B, z8); f.ext = false;
        CHECK(batrium_on_frame(&b, &f, 40), "Native 2.0 frame");
    }
    udp_head(p, BAT_UDP_RAPID, false);
    CHECK(!batrium_on_udp(&b, p, 48, 50) && b.frames == 1, "UDP over fresh Native 2.0");
}

int main(void)
{
    test_udp();
    static batrium_t b;

    printf("base address detection\n");
    batrium_init(&b, 0);
    const uint8_t z[8] = { 0 };
    can_frame_t noise = fr(0x18FF50E5u, z);                    /* some other device */
    CHECK(!batrium_on_frame(&b, &noise, 1), "noise taken");
    can_frame_t std4 = fr(BASE + 4, z); std4.ext = false;            /* a standard frame: not part of an extended run */
    batrium_on_frame(&b, &std4, 1);
    can_frame_t f1 = fr(BASE + 1, z), f4 = fr(BASE + 4, z), f7 = fr(BASE + 7, z);
    batrium_on_frame(&b, &f7, 2);
    batrium_on_frame(&b, &f1, 3);
    batrium_on_frame(&b, &f7, 3 + BAT_DETECT_SETTLE_MS);
    CHECK(b.base == 0, "standard +4 counted for an extended base");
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

    /* the boat's WatchMon (2026-12): standard IDs 0x00A..0x011, as recorded on CAN A */
    {
        static const struct { uint16_t id; uint8_t d[8]; } boat[] = {
            { 0x00E, { 0x28, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },
            { 0x011, { 0x01, 0x01, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00 } },
            { 0x010, { 0x70, 0x04, 0x96, 0x00, 0xF0, 0x03, 0xA0, 0x0F } },
            { 0x00B, { 0xE9, 0x0C, 0xEE, 0x0C, 0xEC, 0x0C, 0x02, 0x01 } },
            { 0x00F, { 0x2D, 0x1E, 0x10, 0x27, 0x73, 0x08, 0xF0, 0x0A } },
            { 0x00C, { 0x2A, 0x2B, 0x2A, 0x19, 0x01, 0x00, 0x00, 0x00 } },
            { 0x00D, { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 } },
            { 0x00A, { 0x06, 0x0E, 0x04, 0x0E, 0x81, 0xC0, 0xA2, 0x1D } },
        };
        batrium_init(&r, 0);
        for (uint32_t t = 0; t <= 1000; t += 100)
            for (size_t k = 0; k < sizeof(boat) / sizeof(boat[0]); k++) {
                if (k >= 4 && t % 1000 != 0) break;                 /* the slow ones once a second */
                can_frame_t f = fr(boat[k].id, boat[k].d); f.ext = false;
                batrium_on_frame(&r, &f, t);
            }
        CHECK(r.proto == BAT_PROTO_NATIVE2 && r.base == 10 && r.base_fmt == BAT_FMT_STD, "boat: base 0x%08X fmt %u",
              (unsigned)r.base, r.base_fmt);
        CHECK(r.cell_min_mv == 3305 && r.cell_max_mv == 3310 && r.cell_avg_mv == 3308, "boat: cells");
        CHECK(r.temp_min == 2 && r.temp_max == 3, "boat: temps %d %d", r.temp_min, r.temp_max);
        CHECK(NEAR(r.voltage, 106.4f) && NEAR(r.current, 0.0f), "boat: shunt %g V", (double)r.voltage);
        CHECK(NEAR(r.soc, 77.25f) && NEAR(r.soh, 100.0f) && NEAR(r.remaining_ah, 21.63f) && NEAR(r.nominal_ah, 28.0f), "boat: state");
        CHECK(r.flags[BAT_FLAG_CRITICAL] == 1 && r.flags[BAT_FLAG_CHARGE] == 1, "boat: flags");
        uint32_t n = r.frames;
        can_frame_t x = fr(0x00B, boat[3].d);                       /* extended 0x0000000B: not the WatchMon */
        CHECK(!batrium_on_frame(&r, &x, 2000) && r.frames == n, "boat: extended frame at the standard base taken");
    }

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

    test_charger();

    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
