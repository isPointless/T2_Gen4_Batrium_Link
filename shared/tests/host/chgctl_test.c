/*
 * chgctl_test.c -- host test of charger control (components/batrium/chgctl.c) and the
 * charger frames it sends (tc_charger.c: encoders, the per-bus send checks).
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "chgctl.h"

static int g_checks, g_fails;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define NEAR(a, b) (fabsf((float)(a) - (float)(b)) < 0.05f)

static float be_tenths(const uint8_t *p) { return (float)((p[0] << 8) | p[1]) * 0.1f; }

/* a Native 2.0 Batrium with fresh data: charge flags byte, highest cell, shunt voltage */
static void batrium(batrium_t *b, uint8_t charge_flags, uint16_t cell_max_mv, float shunt_v)
{
    memset(b, 0, sizeof(*b));
    b->proto = BAT_PROTO_NATIVE2;
    b->have = BAT_HAVE_FLAGS | BAT_HAVE_CELLS | BAT_HAVE_SHUNT;
    b->flags[BAT_FLAG_CHARGE] = charge_flags;
    b->cell_max_mv = cell_max_mv;
    b->voltage = shunt_v;
}

/* the charger's status as heard (CAN B) */
static void charger_status(tc_charger_t *c, float v, float a, uint8_t status, uint32_t t)
{
    can_frame_t f;
    tc_encode_status(&f, v, a, status);
    tc_on_frame(c, &f, t);
}

static void test_frames(void)
{
    printf("charger frames and send checks\n");
    can_frame_t f;
    tc_charger_t c;
    tc_init(&c);
    tc_encode_command(&f, 57.6f, 25.0f, 0);
    CHECK(f.ext && f.dlc == 8 && f.id == TC_ID_COMMAND && NEAR(be_tenths(f.data), 57.6f) && NEAR(be_tenths(f.data + 2), 25.0f) &&
          f.data[4] == 0, "command");
    CHECK(tc_tx_ok_charger_bus(&f) && !tc_tx_ok_battery_bus(&f), "command: charger bus only");
    tc_on_frame(&c, &f, 5);
    CHECK(NEAR(c.max_v, 57.6f) && NEAR(c.max_a, 25.0f) && c.control == 0, "command decodes");
    tc_encode_status(&f, 54.2f, -3.5f, TC_S_COMM);
    CHECK(tc_tx_ok_battery_bus(&f) && !tc_tx_ok_charger_bus(&f), "status: battery bus only");
    tc_on_frame(&c, &f, 6);
    CHECK(NEAR(c.out_v, 54.2f) && NEAR(c.out_a, -3.5f) && c.status == TC_S_COMM, "status decodes (negative current)");
    /* anything else is refused */
    can_frame_t g = f;
    g.ext = false;
    CHECK(!tc_tx_ok_battery_bus(&g), "standard frame");
    g = f; g.dlc = 7;
    CHECK(!tc_tx_ok_battery_bus(&g), "short frame");
    g = f; g.rtr = true;
    CHECK(!tc_tx_ok_battery_bus(&g), "RTR");
    g = f; g.id = 0x601;
    CHECK(!tc_tx_ok_battery_bus(&g) && !tc_tx_ok_charger_bus(&g), "an SDO id");
    CHECK(!tc_tx_ok_battery_bus(NULL) && !tc_tx_ok_charger_bus(NULL), "NULL");
}

static void test_listen_only(void)
{
    printf("charger on CAN A: listen only\n");
    chgctl_cfg_t cfg; chgctl_cfg_default(&cfg);
    cfg.v = 57.6f; cfg.a = 20; cfg.spoof = true;
    chgctl_t s; chgctl_init(&s);
    batrium_t b; batrium(&b, 2, 3400, 54.0f);
    tc_charger_t c; tc_init(&c);
    charger_status(&c, 54, 0, 0, 100);
    chgctl_out_t o;
    for (uint32_t t = 100; t < 5000; t += 100) {
        chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
        CHECK(!o.send_a && !o.send_b, "sent at %u", (unsigned)t);
    }
    CHECK(!s.on && !s.spoofing, "state");
}

static void test_control(void)
{
    printf("charger on CAN B: flags, command, spoof, forward\n");
    chgctl_cfg_t cfg; chgctl_cfg_default(&cfg);
    cfg.on_b = true; cfg.spoof = true;
    chgctl_t s; chgctl_init(&s);
    batrium_t b; tc_charger_t c; tc_init(&c);
    chgctl_out_t o;
    uint32_t t = 1000;

    /* the Batrium allows charging but the charger is off (not heard): no command on CAN B */
    {
        chgctl_cfg_t c2 = cfg; c2.v = 57.6f; c2.a = 20;
        chgctl_t s2; chgctl_init(&s2);
        tc_charger_t none; tc_init(&none);
        batrium(&b, 2, 3400, 54.0f);
        chgctl_tick(&s2, &c2, &b, true, &none, t, &o);
        CHECK(s2.on && !o.send_b, "no command to a charger that isn't there");
    }
    /* no Batrium, no charger: nothing at all */
    memset(&b, 0, sizeof(b));
    chgctl_tick(&s, &cfg, &b, false, &c, t, &o);
    CHECK(!o.send_a && !o.send_b && s.why == CHGCTL_WHY_NO_BATRIUM, "nothing: why %u", s.why);

    /* the charger talks, the Batrium says off (value 1): stop commands every second, its
     * status forwarded, no spoof */
    batrium(&b, 1, 3400, 54.0f);
    charger_status(&c, 0, 0, TC_S_COMM, t);
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(o.send_b && o.b.data[4] == 1 && s.why == CHGCTL_WHY_OFF && !s.allowed, "off: stop command (why %u)", s.why);
    CHECK(o.send_a && o.a.id == TC_ID_STATUS && o.a.data[4] == TC_S_COMM, "off: status forwarded");
    t += 100;
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(!o.send_b && !o.send_a, "nothing new within the second");
    t += 1000;
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(o.send_b && o.b.data[4] == 1 && !o.send_a, "stop again after a second, no spoof");

    /* allowed (value 0) but no voltage / current set: no charging */
    batrium(&b, 0, 3400, 54.0f);
    t += 100;
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(!s.on && s.allowed && s.why == CHGCTL_WHY_NOT_SET && !s.spoofing, "not set: why %u", s.why);

    /* set: charge at once; spoof with the shunt's voltage, the real status held back */
    cfg.v = 57.6f; cfg.a = 25.0f; cfg.spoof_a = 2.0f;
    batrium(&b, 2, 3400, 53.7f);
    t += 100;
    charger_status(&c, 0, 0, 0, t);
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(s.on && s.why == CHGCTL_WHY_NONE && o.send_b && o.b.data[4] == 0 && NEAR(be_tenths(o.b.data), 57.6f) &&
          NEAR(be_tenths(o.b.data + 2), 25.0f), "charge command at once");
    CHECK(s.spoofing && o.send_a && NEAR(be_tenths(o.a.data), 53.7f) && NEAR(be_tenths(o.a.data + 2), 2.0f) && o.a.data[4] == 0,
          "spoof: shunt voltage, set current");
    cfg.spoof_v = 55.0f;
    t += 1000;
    charger_status(&c, 0, 0, 0, t);
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(o.send_a && NEAR(be_tenths(o.a.data), 55.0f) && NEAR(be_tenths(o.a.data + 2), 2.0f), "spoof: set voltage; the real 0 A not passed on");

    /* the charger charges: spoof ends, its own status goes to the Batrium */
    t += 300;
    charger_status(&c, 55.1f, 24.5f, 0, t);
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(!s.spoofing && o.send_a && NEAR(be_tenths(o.a.data + 2), 24.5f), "real status forwarded while charging");

    /* low current from 3500 mV, kept when the cell drops back */
    cfg.low_a = 3.0f; cfg.low_mv = 3500;
    batrium(&b, 2, 3505, 55.0f);
    t += 100;
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(s.low && o.send_b && NEAR(be_tenths(o.b.data + 2), 3.0f) && o.b.data[4] == 0, "low current at once");
    batrium(&b, 2, 3450, 55.0f);
    t += 1000;
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(s.low && NEAR(s.cmd_a, 3.0f), "low current kept");

    /* the Batrium turns charging off: stop at once, no spoof, low mode ends */
    batrium(&b, 1, 3450, 55.0f);
    t += 100;
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(!s.on && !s.low && o.send_b && o.b.data[4] == 1 && !s.spoofing, "off: stop at once");

    /* other values than 0 and 2 are off; on_values can change that */
    batrium(&b, 5, 3400, 55.0f);
    t += 100;
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(!s.allowed && s.why == CHGCTL_WHY_OFF && s.charge_flags == 5, "value 5 is off");
    cfg.on_values = 1u << 5;
    t += 100;
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(s.allowed && s.on, "value 5 on when listed");
    batrium(&b, 200, 3400, 55.0f);
    t += 100;
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(!s.allowed, "value 200 never on");

    /* stale Batrium data: stop */
    cfg.on_values = 0x05;
    batrium(&b, 2, 3400, 55.0f);
    t += 100;
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(s.on, "charging again");
    t += 100;
    chgctl_tick(&s, &cfg, &b, false, &c, t, &o);
    CHECK(!s.on && s.why == CHGCTL_WHY_NO_BATRIUM && o.send_b && o.b.data[4] == 1, "Batrium gone: stop");
}

static void test_spoof_limit(void)
{
    printf("spoof: at most a minute, then a minute's pause\n");
    chgctl_cfg_t cfg; chgctl_cfg_default(&cfg);
    cfg.on_b = true; cfg.spoof = true; cfg.v = 57.6f; cfg.a = 20;
    chgctl_t s; chgctl_init(&s);
    batrium_t b; batrium(&b, 0, 3400, 54.0f);
    tc_charger_t c; tc_init(&c);
    chgctl_out_t o;
    uint32_t spoofs = 0, t;
    for (t = 1000; t < 1000 + CHGCTL_SPOOF_MAX_MS + 5000; t += 100) {
        charger_status(&c, 0, 0, 0, t);
        chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
        if (o.send_a && s.spoofing) spoofs++;
    }
    CHECK(!s.spoofing && s.pausing && spoofs >= 59 && spoofs <= 61, "stopped after a minute (%u spoofs)", (unsigned)spoofs);
    CHECK(s.on, "still commanding the charge");
    for (; t < 1000 + CHGCTL_SPOOF_MAX_MS + CHGCTL_SPOOF_PAUSE_MS + 1000; t += 100) {
        charger_status(&c, 0, 0, 0, t);
        chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    }
    CHECK(s.spoofing, "again after the pause");
    /* spoof off: never */
    cfg.spoof = false;
    chgctl_init(&s);
    chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
    CHECK(!s.spoofing && s.on, "spoof off");
}

static void test_batrium_command(void)
{
    printf("the Batrium's own TC command (CAN A) leads\n");
    chgctl_cfg_t cfg; chgctl_cfg_default(&cfg);
    cfg.on_b = true; cfg.v = 50; cfg.a = 5;
    chgctl_t s; chgctl_init(&s);
    batrium_t b; batrium(&b, 2, 3400, 54.0f);
    tc_charger_t c; tc_init(&c);
    chgctl_out_t o;
    can_frame_t f;
    charger_status(&c, 54, 0, 0, 1000);                     /* the charger is there (CAN B) */
    tc_encode_command(&f, 58.4f, 30.0f, 0);
    tc_on_frame(&c, &f, 1000);
    chgctl_tick(&s, &cfg, &b, true, &c, 1000, &o);
    CHECK(s.from_batrium && s.on && NEAR(be_tenths(o.b.data), 58.4f) && NEAR(be_tenths(o.b.data + 2), 30.0f), "its voltage and current");
    /* it says charge, its flags say off: stop (the contactor is about to open) */
    batrium(&b, 1, 3400, 54.0f);
    chgctl_tick(&s, &cfg, &b, true, &c, 1100, &o);
    CHECK(!s.on && o.send_b && o.b.data[4] == 1, "flags off beat its command");
    /* it says stop */
    batrium(&b, 2, 3400, 54.0f);
    tc_encode_command(&f, 58.4f, 30.0f, 1);
    tc_on_frame(&c, &f, 1200);
    chgctl_tick(&s, &cfg, &b, true, &c, 1200, &o);
    CHECK(!s.on && s.why == CHGCTL_WHY_STOP, "its stop");
    /* a Batrium in its charger profile (no Native 2.0 flags): its command alone */
    memset(&b, 0, sizeof(b));
    tc_encode_command(&f, 58.4f, 30.0f, 0);
    tc_on_frame(&c, &f, 1300);
    chgctl_tick(&s, &cfg, &b, false, &c, 1300, &o);
    CHECK(s.on && s.from_batrium && !s.spoofing, "charger profile: follows its command");
}

static void test_spoof_test(void)
{
    printf("spoof test: whenever no charger is heard\n");
    chgctl_cfg_t cfg; chgctl_cfg_default(&cfg);
    cfg.spoof_a = 1.5f;
    chgctl_t s; chgctl_init(&s);
    batrium_t b; batrium(&b, 1, 3400, 52.8f);                 /* charging off */
    tc_charger_t c; tc_init(&c);
    chgctl_out_t o;
    CHECK(chgctl_test_ok(&cfg, &b, true, &c, 1000) == NULL, "allowed with the flags off (the Batrium decides)");
    CHECK(chgctl_test_ok(&cfg, &b, false, &c, 1000) == NULL, "allowed without Native 2.0 data (Elcon profile)");
    charger_status(&c, 0, 0, TC_S_COMM, 1000);
    CHECK(chgctl_test_ok(&cfg, &b, true, &c, 1500) != NULL, "refused while a charger is heard");
    tc_init(&c);
    chgctl_tick(&s, &cfg, &b, true, &c, 1000, &o);
    CHECK(!o.send_a, "nothing before the test");
    chgctl_test(&s, 1000, 5);
    unsigned n = 0;
    for (uint32_t t = 1000; t < 8000; t += 100) {
        chgctl_tick(&s, &cfg, &b, true, &c, t, &o);
        if (o.send_a) {
            n++;
            CHECK(o.a.id == TC_ID_STATUS && NEAR(be_tenths(o.a.data), 52.8f) && NEAR(be_tenths(o.a.data + 2), 1.5f), "test frame");
            CHECK(t < 6000, "sent after the test at %u", (unsigned)t);
        }
    }
    CHECK(n == 5 && !s.testing, "5 frames in 5 s (%u)", n);
    /* charger on CAN B too, and stopped early */
    cfg.on_b = true;
    chgctl_init(&s);
    chgctl_test(&s, 1000, 60);
    chgctl_tick(&s, &cfg, &b, true, &c, 1000, &o);
    CHECK(s.testing && o.send_a, "on CAN B too");
    chgctl_test(&s, 1100, 0);
    chgctl_tick(&s, &cfg, &b, true, &c, 2100, &o);
    CHECK(!s.testing && !o.send_a, "stopped");
    chgctl_test(&s, 1000, 600);
    CHECK(s.test_until - 1000 <= CHGCTL_TEST_MAX_S * 1000u + 1, "at most a minute");
    /* a charger appears during the test: it ends */
    charger_status(&c, 0, 0, TC_S_COMM, 1200);
    chgctl_tick(&s, &cfg, &b, true, &c, 1200, &o);
    CHECK(!s.testing, "ended when a charger is heard");
    /* the fallback: Batrium in its Elcon profile on CAN A, no Native 2.0 data: the voltage of
     * its own charger command */
    cfg.on_b = false;
    chgctl_init(&s);
    batrium_t none; memset(&none, 0, sizeof(none));
    tc_init(&c);
    can_frame_t f;
    tc_encode_command(&f, 57.2f, 20.0f, 0);
    tc_on_frame(&c, &f, 3000);
    CHECK(chgctl_test_ok(&cfg, &none, false, &c, 3000) == NULL, "Elcon profile: allowed");
    chgctl_test(&s, 3000, 10);
    chgctl_tick(&s, &cfg, &none, false, &c, 3000, &o);
    CHECK(s.testing && o.send_a && NEAR(be_tenths(o.a.data), 57.2f) && NEAR(be_tenths(o.a.data + 2), 1.5f),
          "Elcon profile: the Batrium's own voltage");
}

/* the Batrium's TC command (CAN A, every 2.2 s as on the boat) and the charger's status
 * (every second) from t0 to t1; returns the spoof frames sent and when the last went out */
static unsigned run_a(chgctl_t *s, const chgctl_cfg_t *cfg, tc_charger_t *c, uint32_t t0, uint32_t t1,
                      float charger_a, bool charge_cmd, bool charger_on, uint32_t *t_last)
{
    batrium_t none; memset(&none, 0, sizeof(none));
    chgctl_out_t o;
    unsigned n = 0;
    for (uint32_t t = t0; t < t1; t += 100) {
        if (t % 2200 == 0) {
            can_frame_t f;
            tc_encode_command(&f, 113.6f, charge_cmd ? 15.0f : 0.0f, charge_cmd ? 0 : 1);
            tc_on_frame(c, &f, t);
        }
        if (charger_on && t % 1000 == 0) charger_status(c, 0, charger_a, 0, t);
        chgctl_tick(s, cfg, &none, false, c, t, &o);
        CHECK(!o.send_b, "a command sent on CAN B at %u", (unsigned)t);
        if (o.send_a) {
            n++;
            if (t_last) *t_last = t;
            CHECK(o.a.id == TC_ID_STATUS && NEAR(be_tenths(o.a.data), 113.6f) && tc_tx_ok_battery_bus(&o.a), "spoof frame");
        }
    }
    return n;
}

static void test_bursts_on_a(void)
{
    printf("charger on CAN A (Elcon profile): spoof bursts\n");
    chgctl_cfg_t cfg; chgctl_cfg_default(&cfg);
    cfg.spoof = true; cfg.spoof_n = 3; cfg.spoof_pause_ms = 20000; cfg.spoof_tries = 2;
    chgctl_t s; chgctl_init(&s);
    tc_charger_t c; tc_init(&c);
    uint32_t last = 0;
    /* the Batrium says stop: nothing */
    CHECK(run_a(&s, &cfg, &c, 2200, 12000, 0, false, true, NULL) == 0 && !s.allowed, "its stop: nothing");
    /* it says charge, the charger delivers nothing: a burst of 3, one a second, then a pause */
    unsigned n = run_a(&s, &cfg, &c, 12000, 20000, 0, true, true, &last);
    CHECK(n == 3 && s.bursts == 1 && s.pausing && s.allowed, "first burst: %u", n);
    CHECK(run_a(&s, &cfg, &c, 20000, 30000, 0, true, true, NULL) == 0, "pause");
    n = run_a(&s, &cfg, &c, 30000, 60000, 0, true, true, NULL);
    CHECK(n == 3 && s.bursts == 2, "second burst after the pause: %u", n);
    CHECK(run_a(&s, &cfg, &c, 60000, 120000, 0, true, true, NULL) == 0, "at most spoof_tries bursts");
    /* it charges: tries again later, should it stop */
    CHECK(run_a(&s, &cfg, &c, 120000, 125000, 10.0f, true, true, NULL) == 0 && s.bursts == 0, "charging: reset");
    n = run_a(&s, &cfg, &c, 125000, 135000, 0, true, true, NULL);
    CHECK(n == 3, "stopped charging: a new burst (%u)", n);
    /* the charger goes (shore power off) and comes back: a new session */
    chgctl_init(&s); tc_init(&c);
    cfg.spoof_tries = 1;
    CHECK(run_a(&s, &cfg, &c, 2200, 10000, 0, true, true, NULL) == 3, "session 1");
    CHECK(run_a(&s, &cfg, &c, 10000, 40000, 0, true, false, NULL) == 0, "no charger: nothing");
    CHECK(run_a(&s, &cfg, &c, 40000, 50000, 0, true, true, NULL) == 3, "charger back: session 2");
    /* spoof off: nothing; and no charger heard: nothing */
    chgctl_init(&s); tc_init(&c);
    cfg.spoof = false;
    CHECK(run_a(&s, &cfg, &c, 2200, 20000, 0, true, true, NULL) == 0, "spoof off");
    cfg.spoof = true;
    chgctl_init(&s); tc_init(&c);
    CHECK(run_a(&s, &cfg, &c, 2200, 20000, 0, true, false, NULL) == 0, "no charger");
    /* one lost command frame (4.4 s between two) doesn't end a burst */
    chgctl_init(&s); tc_init(&c);
    cfg.spoof_n = 5; cfg.spoof_tries = 5;
    {
        batrium_t none; memset(&none, 0, sizeof(none));
        chgctl_out_t o;
        can_frame_t f;
        unsigned n5 = 0;
        for (uint32_t t = 2200; t < 9000; t += 100) {
            if (t == 2200 || t == 6600) { tc_encode_command(&f, 113.6f, 15.0f, 0); tc_on_frame(&c, &f, t); }   /* 4400 lost */
            if (t % 1000 == 0) charger_status(&c, 0, 0, 0, t);
            chgctl_tick(&s, &cfg, &none, false, &c, t, &o);
            if (o.send_a) n5++;
        }
        CHECK(n5 == 5 && s.bursts == 1, "lost command frame: %u sent in %u bursts", n5, s.bursts);
    }
    /* a burst stops at once when the Batrium says stop */
    chgctl_init(&s); tc_init(&c);
    cfg.spoof_n = 5; cfg.spoof_tries = 5;
    n = run_a(&s, &cfg, &c, 2200, 4400, 0, true, true, NULL);
    n += run_a(&s, &cfg, &c, 4400, 12000, 0, false, true, NULL);
    CHECK(n == 2 && !s.spoofing, "stopped mid-burst: %u", n);     /* charger heard from 3.0 s: 3.0, 4.0, then stop */
}

/* WiFi data (BAT_PROTO_WIFI) is never acted on: neither the spoof voltage nor low current */
static void test_wifi_ignored(void)
{
    printf("WiFi data never drives the charger control\n");
    chgctl_cfg_t cfg; chgctl_cfg_default(&cfg);
    cfg.on_b = true; cfg.spoof = true; cfg.v = 57.6f; cfg.a = 20; cfg.low_a = 3; cfg.low_mv = 3450;
    chgctl_t s; chgctl_init(&s);
    batrium_t b; batrium(&b, 2, 3600, 99.9f);                  /* a high cell, a wild voltage ... */
    b.proto = BAT_PROTO_WIFI;                                    /* ... from WiFi */
    tc_charger_t c; tc_init(&c);
    charger_status(&c, 54, 0, 0, 1000);
    chgctl_out_t o;
    chgctl_tick(&s, &cfg, &b, true, &c, 1000, &o);
    CHECK(!s.allowed && !s.on && !s.low, "WiFi flags taken as Native 2.0");
    /* the Elcon set-up with WiFi data: the spoof uses the Batrium's TC command's voltage */
    cfg.on_b = false; cfg.spoof_n = 1;
    chgctl_init(&s); tc_init(&c);
    can_frame_t f;
    tc_encode_command(&f, 113.6f, 15.0f, 0);
    tc_on_frame(&c, &f, 2000);
    charger_status(&c, 0, 0, 0, 2000);
    chgctl_tick(&s, &cfg, &b, true, &c, 2000, &o);
    CHECK(o.send_a && NEAR(be_tenths(o.a.data), 113.6f), "spoof voltage %g from WiFi", (double)be_tenths(o.a.data));
}

int main(void)
{
    test_wifi_ignored();
    test_frames();
    test_listen_only();
    test_control();
    test_spoof_limit();
    test_batrium_command();
    test_spoof_test();
    test_bursts_on_a();
    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
