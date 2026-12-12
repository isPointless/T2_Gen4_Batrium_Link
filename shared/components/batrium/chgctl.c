/*
 * chgctl.c -- charger control. See chgctl.h.
 */
#include "chgctl.h"

#include <string.h>

void chgctl_cfg_default(chgctl_cfg_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->spoof_a = 1.0f;
    cfg->on_values = 0x05;          /* values 0 and 2 */
    cfg->spoof_n = 3;
    cfg->spoof_pause_ms = 60000;
    cfg->spoof_tries = 5;
}

void chgctl_init(chgctl_t *s)
{
    memset(s, 0, sizeof(*s));
    s->why = CHGCTL_WHY_NO_BATRIUM;
}

void chgctl_test(chgctl_t *s, uint32_t now_ms, uint32_t seconds)
{
    if (seconds > CHGCTL_TEST_MAX_S) seconds = CHGCTL_TEST_MAX_S;
    s->test_until = now_ms + seconds * 1000u;
    s->testing = seconds > 0;
    s->t_spoof = 0;                             /* the first one at once */
}

/* Batrium data from CAN (Native 2.0). The WiFi data (BAT_PROTO_WIFI) only shows the
 * battery: nothing here acts on it, so a device that fakes WatchMon broadcasts can't change
 * what the charger or the Batrium is told. */
static bool can_data(const batrium_t *bat)
{
    return bat->proto == BAT_PROTO_NATIVE2;
}

/* the made-up status's voltage: set, else the shunt's (CAN), else the Batrium's TC command's, else v */
static float spoof_v(const chgctl_cfg_t *cfg, const batrium_t *bat, const tc_charger_t *chg, float v, uint32_t now_ms)
{
    if (cfg->spoof_v > 0.0f) return cfg->spoof_v;
    if (can_data(bat) && (bat->have & BAT_HAVE_SHUNT)) return bat->voltage;
    if (tc_command_alive(chg, now_ms, CHGCTL_CMD_STALE_MS) && chg->max_v > 0.0f) return chg->max_v;
    return v;
}

/* the made-up charger status, every second; true when one went out */
static bool spoof_frame(chgctl_t *s, const chgctl_cfg_t *cfg, const batrium_t *bat, const tc_charger_t *chg, float v,
                        uint32_t now_ms, chgctl_out_t *out)
{
    if (s->t_spoof && now_ms - s->t_spoof < CHGCTL_CMD_MS) return false;
    tc_encode_status(&out->a, spoof_v(cfg, bat, chg, v, now_ms), cfg->spoof_a, 0);
    out->send_a = true;
    s->t_spoof = now_ms ? now_ms : 1;
    s->sent_spoof++;
    return true;
}

/* the charger on CAN A with the Batrium in its Elcon profile: bursts (see chgctl.h) */
static void tick_on_a(chgctl_t *s, const chgctl_cfg_t *cfg, const batrium_t *bat, const tc_charger_t *chg,
                      uint32_t now_ms, chgctl_out_t *out)
{
    bool bat_cmd = tc_command_alive(chg, now_ms, CHGCTL_CMD_STALE_MS);
    bool cmd_charge = bat_cmd && chg->control == 0 && chg->max_a > 0.0f;
    bool charger = tc_status_alive(chg, now_ms, CHGCTL_STALE_MS);
    bool charging = tc_charging(chg, now_ms, CHGCTL_STALE_MS);
    s->from_batrium = bat_cmd;
    s->allowed = cmd_charge;
    s->on = false;                              /* the T2 link doesn't command the charger here */
    s->low = false;
    s->why = CHGCTL_WHY_NONE;
    s->charge_flags = 0;
    s->cmd_v = bat_cmd ? chg->max_v : 0.0f;
    s->cmd_a = cmd_charge ? chg->max_a : 0.0f;

    if (!tc_status_alive(chg, now_ms, CHGCTL_CHG_GONE_MS) || charging) {   /* a new session / it worked */
        s->bursts = 0;
        s->burst_left = 0;
        s->pausing = false;
    }
    bool want = cfg->spoof && charger && cmd_charge && !charging;
    if (!want) s->burst_left = 0;
    else if (!s->burst_left && s->bursts < cfg->spoof_tries &&
             (!s->pausing || (int32_t)(now_ms - s->t_pause_until) >= 0)) {
        s->pausing = false;
        s->burst_left = cfg->spoof_n ? cfg->spoof_n : 1;
        s->bursts++;
        s->t_spoof = 0;                         /* the first one at once */
    }
    if (s->burst_left && spoof_frame(s, cfg, bat, chg, s->cmd_v, now_ms, out) && --s->burst_left == 0) {
        s->pausing = true;
        s->t_pause_until = now_ms + cfg->spoof_pause_ms;
    }
    s->spoofing = s->burst_left > 0;
    if (s->testing && !out->send_a) spoof_frame(s, cfg, bat, chg, cfg->v, now_ms, out);
}

static bool flags_fresh(const batrium_t *bat, bool bat_alive)
{
    return bat_alive && bat->proto == BAT_PROTO_NATIVE2 && (bat->have & BAT_HAVE_FLAGS);
}

/* the Batrium's charge flags say charging is on (cfg->on_values) */
static bool charge_on(const chgctl_cfg_t *cfg, const batrium_t *bat, bool bat_alive)
{
    uint8_t v = bat->flags[BAT_FLAG_CHARGE];
    return flags_fresh(bat, bat_alive) && v < 8 && ((cfg->on_values >> v) & 1u);
}

const char *chgctl_test_ok(const chgctl_cfg_t *cfg, const batrium_t *bat, bool bat_alive, const tc_charger_t *chg, uint32_t now_ms)
{
    (void)cfg; (void)bat; (void)bat_alive;
    if (tc_status_alive(chg, now_ms, CHGCTL_STALE_MS)) return "a charger is connected (heard): that is the real case, not a test";
    return NULL;
}

void chgctl_tick(chgctl_t *s, const chgctl_cfg_t *cfg, const batrium_t *bat, bool bat_alive,
                 const tc_charger_t *chg, uint32_t now_ms, chgctl_out_t *out)
{
    memset(out, 0, sizeof(*out));
    if (s->testing && (int32_t)(s->test_until - now_ms) <= 0) s->testing = false;
    if (s->testing && tc_status_alive(chg, now_ms, CHGCTL_STALE_MS)) s->testing = false;   /* a charger: test over */
    if (!cfg->on_b) { tick_on_a(s, cfg, bat, chg, now_ms, out); return; }

    /* what the Batrium says */
    bool flags = flags_fresh(bat, bat_alive);
    s->charge_flags = flags ? bat->flags[BAT_FLAG_CHARGE] : 0;
    bool flags_on = charge_on(cfg, bat, bat_alive);
    bool bat_cmd = tc_command_alive(chg, now_ms, CHGCTL_CMD_STALE_MS);
    s->from_batrium = bat_cmd;

    bool was_on = s->on;
    float was_a = s->cmd_a;
    if (!flags && !bat_cmd) {
        s->allowed = false;
        s->why = CHGCTL_WHY_NO_BATRIUM;
    } else if (flags && !flags_on) {
        s->allowed = false;
        s->why = CHGCTL_WHY_OFF;
    } else if (bat_cmd && chg->control != 0) {
        s->allowed = flags_on;                  /* allowed, but its command says stop */
        s->why = CHGCTL_WHY_STOP;
    } else if (!bat_cmd && !(cfg->v > 0.0f && cfg->a > 0.0f)) {
        s->allowed = flags_on;
        s->why = CHGCTL_WHY_NOT_SET;
    } else {
        s->allowed = true;
        s->why = CHGCTL_WHY_NONE;
    }
    s->on = s->why == CHGCTL_WHY_NONE;

    /* the command: voltage and current, low-current mode near the top */
    float v = bat_cmd ? chg->max_v : cfg->v, a = bat_cmd ? chg->max_a : cfg->a;
    if (!s->on) s->low = false;
    else if (cfg->low_a > 0.0f && cfg->low_mv && can_data(bat) && (bat->have & BAT_HAVE_CELLS) && bat->cell_max_mv >= cfg->low_mv) s->low = true;
    if (s->low && a > cfg->low_a) a = cfg->low_a;
    s->cmd_v = v;
    s->cmd_a = s->on ? a : 0.0f;

    /* to the charger: every second and at once on a change, only while it is heard (it
     * reports every second once powered, commanded or not). Without it nobody acknowledges
     * the frame on CAN B (the thrusters may be off too) and the controller would repeat it
     * endlessly; a charger that isn't there needs no command. */
    bool changed = s->on != was_on || s->cmd_a != was_a;
    bool charger_there = tc_status_alive(chg, now_ms, CHGCTL_CHG_GONE_MS);
    if (charger_there && (changed || !s->t_cmd || now_ms - s->t_cmd >= CHGCTL_CMD_MS)) {
        tc_encode_command(&out->b, v, s->cmd_a, s->on ? 0 : 1);
        out->send_b = true;
        s->t_cmd = now_ms ? now_ms : 1;
        s->sent_b++;
    }

    /* to the Batrium: a made-up status until the charger charges (only while its flags
     * say charging is on), else the charger's own */
    bool charging = tc_charging(chg, now_ms, CHGCTL_STALE_MS);
    bool want_spoof = cfg->spoof && flags_on && s->on && !charging;
    if (want_spoof && s->pausing && (int32_t)(now_ms - s->t_pause_until) >= 0) s->pausing = false;
    if (!want_spoof) {
        s->spoofing = false;
        if (!flags_on || !s->on || charging) s->pausing = false;     /* a new start gets a new try */
    } else if (!s->pausing) {
        if (!s->spoofing) { s->spoofing = true; s->t_spoof_start = now_ms; s->t_spoof = 0; }
        else if (now_ms - s->t_spoof_start >= CHGCTL_SPOOF_MAX_MS) {
            s->spoofing = false;
            s->pausing = true;
            s->t_pause_until = now_ms + CHGCTL_SPOOF_PAUSE_MS;
        }
    }
    if (s->spoofing || s->testing) {
        spoof_frame(s, cfg, bat, chg, v, now_ms, out);
        s->fwd_seen = chg->status_frames;                     /* not the real one meanwhile */
    } else if (chg->status_frames != s->fwd_seen) {
        s->fwd_seen = chg->status_frames;
        tc_encode_status(&out->a, chg->out_v, chg->out_a, chg->status);
        out->send_a = true;
        s->sent_fwd++;
    }
}
