/*
 * chgctl.h -- charger control: the T2 link commands the TC charger when the charger is
 * on CAN B (with the Gen4s, 250 kbit/s) and the Batrium on CAN A (Native 2.0).
 *
 * Why: the Batrium's expansion relay "remote charger running" (here the charge
 * contactor) only closes while a charger reports a current, and the charger can't
 * deliver a current while the contactor is open. With the charger on its own bus the
 * T2 link can break that circle: it tells the Batrium a charger is running (the
 * "spoof"), and once the charger really charges it passes the charger's own status on.
 *
 * chgctl_tick(), about every 100 ms, decides:
 *
 *   charging allowed  the Batrium's Native 2.0 charge control flags byte (+0x07, byte 1)
 *                     has a value listed in cfg.on_values (bit n = value n; default 0 and
 *                     2: what the boat's WatchMon shows while charging is on), and its
 *                     data is fresh. Without Native 2.0 flags but with the Batrium's own
 *                     TC command on CAN A (its charger profile): that command alone.
 *   the command       to the charger, on CAN B, every second and at once on a change,
 *                     while the charger is heard (CHGCTL_CHG_GONE_MS; it reports every
 *                     second once powered: nothing is sent to a charger that is off).
 *                     From the Batrium's own TC command when one is heard on CAN A (the
 *                     Batrium is in control; the T2 link only stops it early, below),
 *                     else from the settings (voltage, current; 0 = not set: no charge).
 *                     Charge only while allowed; otherwise stop (control 1).
 *   low current       once the highest cell reaches cfg.low_mv, at most cfg.low_a until
 *                     charging ends, so the contactor doesn't open on full current
 *                     (the Batrium switches its relay off at the cutoff, it doesn't ramp).
 *   to CAN A          the charger's status as it arrives (so the Batrium sees the real
 *                     current), or, while allowed, spoofing on and the charger not
 *                     charging yet: a made-up status (cfg.spoof_v, 0 = the shunt's
 *                     voltage; cfg.spoof_a) every second, at most SPOOF_MAX_MS in a row,
 *                     then SPOOF_PAUSE_MS without. Never while charging isn't allowed.
 *
 * With the charger on CAN A (cfg.on_b false), the Elcon set-up: the Batrium in its Elcon
 * (TC) profile on CAN A, the charger on CAN A too; the T2 link doesn't command it. With
 * spoofing on, it sends bursts of made-up statuses to close the Batrium's relay: while
 * the charger is heard (shore power), delivers no current (tc_charging false) and the
 * Batrium's own TC command says charge (control 0, current above 0), a burst of
 * cfg.spoof_n statuses one second apart; then cfg.spoof_pause_ms without; at most
 * cfg.spoof_tries bursts while the charger stays (gone for CHGCTL_CHG_GONE_MS, or charging:
 * new tries). Nothing else is sent.
 *
 * Test (chgctl_test): does the Batrium close its "remote charger running" relay on the
 * made-up status? While no charger is heard (on either bus: with one, that is the real case,
 * and on CAN A both would send the same message), it goes to CAN A every second for a set
 * time, whatever the charger bus setting and whatever the Batrium's flags say (it only closes
 * when charging is allowed). Also the fallback set-up: the Batrium in its Elcon (TC) profile
 * on CAN A, no Native 2.0 data. Ends early when a charger is heard. The caller checks with
 * chgctl_test_ok first.
 *
 * Voltage of the made-up status: cfg.spoof_v, else the shunt's (Native 2.0), else the
 * Batrium's own TC command (Elcon profile), else cfg.v.
 * Only CAN data is acted on: the Batrium's WiFi broadcasts (BAT_PROTO_WIFI) are shown, never
 * used here.
 * Plain C, no dependencies; host-tested (tests/host/chgctl_test.c).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "batrium.h"
#include "tc_charger.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CHGCTL_SPOOF_MAX_MS   60000u
#define CHGCTL_SPOOF_PAUSE_MS 60000u
#define CHGCTL_CMD_MS         1000u     /* command (and spoof) period */
#define CHGCTL_STALE_MS       3000u     /* Batrium data / the charger's status older than this: gone */
#define CHGCTL_CMD_STALE_MS   5000u     /* the Batrium's TC command: every 2.2 s in its Elcon profile,
                                           so one lost frame doesn't make it "gone" */
#define CHGCTL_CHG_GONE_MS    10000u    /* no charger status for this long: no more commands while stopped */

typedef struct {
    bool     on_b;          /* the charger is on CAN B: the T2 link commands it */
    float    v, a;          /* charge command when the Batrium sends none; 0 = not set */
    float    low_a;         /* low-current mode current; 0 = off */
    uint16_t low_mv;        /* ... from this highest cell voltage on; 0 = off */
    bool     spoof;         /* tell the Batrium a charger runs until one does */
    float    spoof_v;       /* 0 = the shunt's voltage */
    float    spoof_a;
    uint8_t  on_values;     /* charge flag values that mean "charging on" (bit n = value n) */
    uint8_t  spoof_n;       /* charger on CAN A: statuses per burst (1..5) */
    uint32_t spoof_pause_ms;/* ... pause after a burst */
    uint8_t  spoof_tries;   /* ... bursts per charger session */
} chgctl_cfg_t;

/* why it doesn't charge */
enum {
    CHGCTL_WHY_NONE = 0,        /* charging (or charger on CAN A: not controlled) */
    CHGCTL_WHY_NO_BATRIUM,      /* no fresh Native 2.0 flags and no Batrium TC command */
    CHGCTL_WHY_OFF,             /* the Batrium's charge flags say charging is off */
    CHGCTL_WHY_NOT_SET,         /* no voltage / current set (and no Batrium TC command) */
    CHGCTL_WHY_STOP,            /* the Batrium's TC command says stop */
};

typedef struct {
    bool     allowed;           /* the Batrium allows charging */
    bool     on;                /* commanding the charger to charge */
    bool     low;               /* low-current mode (until charging stops) */
    bool     spoofing;          /* sending a made-up status to CAN A now */
    bool     from_batrium;      /* the command comes from the Batrium's own TC command */
    uint8_t  why;               /* CHGCTL_WHY_* */
    uint8_t  charge_flags;      /* the Batrium's charge flags byte as last seen (raw) */
    float    cmd_v, cmd_a;      /* the command sent */
    uint32_t t_cmd, t_spoof, t_spoof_start, t_pause_until;
    bool     pausing;
    uint32_t fwd_seen;          /* the charger's status count when last forwarded */
    uint32_t sent_b, sent_spoof, sent_fwd;
    uint8_t  burst_left;        /* charger on CAN A: statuses left in this burst */
    uint8_t  bursts;            /* ... bursts in this charger session */
    uint32_t test_until;        /* a spoof test runs until then ... */
    bool     testing;           /* ... while this is set */
} chgctl_t;

typedef struct {
    bool send_b; can_frame_t b;     /* to the charger (CAN B): the command */
    bool send_a; can_frame_t a;     /* to the Batrium (CAN A): a status */
} chgctl_out_t;

#define CHGCTL_TEST_MAX_S 60u

void chgctl_cfg_default(chgctl_cfg_t *cfg);
/* start (s > 0, at most CHGCTL_TEST_MAX_S) or stop (0) a spoof test */
void chgctl_test(chgctl_t *s, uint32_t now_ms, uint32_t seconds);
/* may a test start now? NULL: yes; else why not (short text) */
const char *chgctl_test_ok(const chgctl_cfg_t *cfg, const batrium_t *bat, bool bat_alive, const tc_charger_t *chg, uint32_t now_ms);
void chgctl_init(chgctl_t *s);
/* bat_alive: the Batrium heard recently. chg: the charger state (its status from CAN B,
 * the Batrium's TC command from CAN A). */
void chgctl_tick(chgctl_t *s, const chgctl_cfg_t *cfg, const batrium_t *bat, bool bat_alive,
                 const tc_charger_t *chg, uint32_t now_ms, chgctl_out_t *out);

#ifdef __cplusplus
}
#endif
