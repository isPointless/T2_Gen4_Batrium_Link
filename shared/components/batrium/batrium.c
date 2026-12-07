/*
 * batrium.c -- Batrium WatchMon CAN messages, Native 2.0 and v1.4. See batrium.h.
 */
#include "batrium.h"
#include <string.h>

static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static int16_t  i16(const uint8_t *p) { return (int16_t)u16(p); }
static uint32_t u32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static float    f32(const uint8_t *p) { uint32_t v = u32(p); float f; memcpy(&f, &v, 4); return f; }

void batrium_init(batrium_t *b, uint32_t base)
{
    memset(b, 0, sizeof(*b));
    b->base = base;
    if (base) b->proto = BAT_PROTO_NATIVE2;
}

bool batrium_alive(const batrium_t *b, uint32_t now_ms, uint32_t max_age_ms)
{
    return b->frames && now_ms - b->t_last_ms < max_age_ms;
}

const char *batrium_proto_name(uint8_t proto)
{
    switch (proto) {
    case BAT_PROTO_V14:     return "WatchMon CAN v1.4";
    case BAT_PROTO_NATIVE2: return "Native 2.0";
    default:                return "unknown";
    }
}

/* ------------------------------------------------------------------ v1.4 */

/* a v1.4 identifier this decoder handles */
static bool is_v14(uint32_t id)
{
    if ((id & 0xFFu) != 0) return false;
    uint32_t hi = id >> 8;
    if (hi >= 0x1111 && hi <= 0x1119) return true;                 /* 0x00111100..0x00111900 */
    if ((hi >= 0x1401 && hi <= 0x1404) || (hi >= 0x1201 && hi <= 0x1204)) return true;   /* control */
    return false;
}

static bool v14(batrium_t *b, uint32_t id, const uint8_t *d, uint8_t dlc)
{
    uint32_t hi = id >> 8;
    if (hi >= 0x1201 && hi <= 0x1204) hi += 0x0200;                /* the summary's 0x0012xx00 = 0x0014xx00 */
    switch (hi) {
    case 0x1111:                                                    /* cell voltage limits (6 bytes) */
        if (dlc < 6) return false;
        b->cell_min_mv = u16(d); b->cell_max_mv = u16(d + 2);
        b->cell_min_no = d[4]; b->cell_max_no = d[5];
        b->have |= BAT_HAVE_CELLS;
        return true;
    case 0x1112:                                                    /* cell temperature limits */
        if (dlc < 4) return false;
        b->temp_min = (int16_t)(d[0] - 40); b->temp_max = (int16_t)(d[1] - 40);
        b->temp_min_no = d[2]; b->temp_max_no = d[3];
        b->have |= BAT_HAVE_TEMPS;
        return true;
    case 0x1113:                                                    /* bypass limits (7 bytes) */
        if (dlc < 7) return false;
        b->bypass_initial = d[4]; b->bypass_final = d[5]; b->bypass = d[6];
        b->have |= BAT_HAVE_BYPASS;
        return true;
    case 0x1114:                                                    /* bypass current: not used */
        return dlc >= 6;
    case 0x1115:                                                    /* shunt */
        if (dlc < 8) return false;
        b->soc = (float)d[0] * 0.5f - 10.0f;
        b->shunt_temp = (int16_t)(d[1] - 40);
        b->voltage = (float)u16(d + 2) * 0.01f;
        b->current = f32(d + 4) / 1000.0f;
        b->have |= BAT_HAVE_SHUNT | BAT_HAVE_STATE;
        b->have2 |= BAT_HAVE2_SHUNT_TEMP;
        return true;
    case 0x1116:                                                    /* supervisor */
        if (dlc < 3) return false;
        b->supply_v = (float)u16(d) * 0.01f;
        b->ambient_temp = (int16_t)(d[2] - 40);
        b->have2 |= BAT_HAVE2_SUPERVISOR;
        return true;
    case 0x1117:                                                    /* time to full */
        if (dlc < 6) return false;
        b->min_to_full = u16(d + 4);
        b->have2 |= BAT_HAVE2_TIME;
        return true;
    case 0x1118:                                                    /* time to empty */
        if (dlc < 6) return false;
        b->min_to_empty = u16(d + 4);
        b->have2 |= BAT_HAVE2_TIME;
        return true;
    case 0x1119: {                                                  /* capacity to full / empty */
        if (dlc < 8) return false;
        float to_full = f32(d), to_empty = f32(d + 4);
        b->remaining_ah = to_empty / 1000.0f;
        b->nominal_ah = (to_full + to_empty) / 1000.0f;
        b->have2 |= BAT_HAVE2_CAPACITY;
        return true;
    }
    case 0x1401:                                                    /* critical / warning */
        if (dlc < 8) return false;
        b->flags[BAT_FLAG_CRITICAL] = d[1] & BAT_F_ON;              /* other bits differ from Native 2.0 */
        b->crit_mon[0] = d[2]; b->crit_mon[1] = d[3];
        b->warn[0] = d[5]; b->warn[1] = d[6]; b->warn[2] = d[7];
        b->have |= BAT_HAVE_FLAGS;
        b->have2 |= BAT_HAVE2_WARNINGS;
        return true;
    case 0x1402:                                                    /* thermal */
        if (dlc < 4) return false;
        b->flags[BAT_FLAG_HEAT] = d[1] & BAT_F_ON;
        b->flags[BAT_FLAG_COOL] = d[3] & BAT_F_ON;
        b->have |= BAT_HAVE_FLAGS;
        return true;
    case 0x1403:                                                    /* charging */
        if (dlc < 8) return false;
        b->flags[BAT_FLAG_CHARGE] = d[1] & (BAT_F_ON | BAT_F_LIMITED);   /* bit 2: low power evoked */
        b->flags[BAT_FLAG_BALANCE] = (d[1] & 0x40) ? BAT_F_ON : 0;       /* bit 6: cells in bypass */
        b->target_raw[1] = u16(d + 2);                              /* current */
        b->target_raw[0] = u16(d + 6);                              /* voltage */
        b->have |= BAT_HAVE_FLAGS | BAT_HAVE_TARGETS;
        return true;
    case 0x1404:                                                    /* discharging */
        if (dlc < 4) return false;
        b->flags[BAT_FLAG_DISCHARGE] = d[1] & (BAT_F_ON | BAT_F_LIMITED);
        b->target_raw[3] = u16(d + 2);
        b->have |= BAT_HAVE_FLAGS;
        return true;
    default:
        return false;
    }
}

/* ------------------------------------------------------------ Native 2.0 */

static bool seen(const batrium_t *b, uint32_t id)
{
    for (uint8_t i = 0; i < b->seen_n; i++) if (b->seen_id[i] == id) return true;
    return false;
}

/* A base whose +1, +4 and +7 have been seen, and whose +8 hasn't. The WatchMon sends
 * +1, +4, +6 and +7 every 100 ms (+0 only every 10 s), so a run of IDs also matches one
 * below the real base (its +1, +4, +7 are the real +0, +3, +6): base+8 rules that out,
 * being the real +7. Needs the run to be complete: hence the settle time. */
static bool base_ok(const batrium_t *b, uint32_t base)
{
    return base + 8 <= 0x1FFFFFFFu && seen(b, base + 1) && seen(b, base + 4) && seen(b, base + 7) && !seen(b, base + 8);
}

static void detect(batrium_t *b, uint32_t id, uint32_t now_ms)
{
    if ((id & ~0xFFu) == 0x001D1100u) return;                        /* v1.4 cell monitors: consecutive IDs */
    if (!seen(b, id)) {
        b->seen_id[b->seen_next] = id;
        b->seen_next = (uint8_t)((b->seen_next + 1) % 32);
        if (b->seen_n < 32) b->seen_n++;
    }
    /* the preferred base first: its +1, +4, +6, +7 and not +8, through a whole cycle */
    if (base_ok(b, BAT_BASE_PREFERRED) && seen(b, BAT_BASE_PREFERRED + 6)) {
        if (!b->t_pref_ms) b->t_pref_ms = now_ms ? now_ms : 1;
        else if (now_ms - b->t_pref_ms >= BAT_PREF_SETTLE_MS) {
            b->base = BAT_BASE_PREFERRED;
            b->base_auto = true;
            b->proto = BAT_PROTO_NATIVE2;
            return;
        }
    } else b->t_pref_ms = 0;
    if (!b->cand) {
        static const uint8_t offs[3] = { 1, 4, 7 };
        for (int k = 0; k < 3 && !b->cand; k++) {
            if (id < offs[k]) continue;
            uint32_t base = id - offs[k];
            if (seen(b, base + 1) && seen(b, base + 4) && seen(b, base + 7)) { b->cand = true; b->t_cand_ms = now_ms; }
        }
        return;
    }
    if (now_ms - b->t_cand_ms < BAT_DETECT_SETTLE_MS) return;
    b->cand = false;
    if (base_ok(b, BAT_BASE_PREFERRED)) {
        b->base = BAT_BASE_PREFERRED;
        b->base_auto = true;
        b->proto = BAT_PROTO_NATIVE2;
        return;
    }
    for (uint8_t i = 0; i < b->seen_n; i++) {
        uint32_t base = b->seen_id[i] - 1;                          /* as if it were base+1 */
        if (b->seen_id[i] >= 1 && base_ok(b, base)) {
            b->base = base;
            b->base_auto = true;
            b->proto = BAT_PROTO_NATIVE2;
            return;
        }
    }
}


static bool native2(batrium_t *b, uint32_t id, const uint8_t *d)
{
    if (id < b->base || id - b->base > 0x07u) return false;
    switch (id - b->base) {
    case 0x00:
        b->hw_version = u16(d); b->fw_version = u16(d + 2); b->serial = u32(d + 4);
        b->have |= BAT_HAVE_VERSION;
        break;
    case 0x01:
        b->cell_min_mv = u16(d); b->cell_max_mv = u16(d + 2); b->cell_avg_mv = u16(d + 4);
        b->cell_min_no = d[6]; b->cell_max_no = d[7];
        b->have |= BAT_HAVE_CELLS;
        b->have2 |= BAT_HAVE2_CELL_AVG;
        break;
    case 0x02:
        b->temp_min = (int16_t)(d[0] - 40); b->temp_max = (int16_t)(d[1] - 40); b->temp_avg = (int16_t)(d[2] - 40);
        b->temp_min_no = d[3]; b->temp_max_no = d[4];
        b->have |= BAT_HAVE_TEMPS;
        b->have2 |= BAT_HAVE2_TEMP_AVG;
        break;
    case 0x03:
        b->bypass = d[0]; b->bypass_initial = d[1]; b->bypass_final = d[2];
        b->have |= BAT_HAVE_BYPASS;
        break;
    case 0x04:
        b->voltage = (float)i16(d) * 0.1f;
        b->current = (float)i16(d + 2) * 0.1f;
        b->power_raw = i16(d + 4);
        b->have |= BAT_HAVE_SHUNT;
        break;
    case 0x05:
        b->soc = (float)i16(d) * 0.01f;
        b->soh = (float)i16(d + 2) * 0.01f;
        b->remaining_ah = (float)u16(d + 4) * 0.01f;
        b->nominal_ah = (float)u16(d + 6) * 0.01f;
        b->have |= BAT_HAVE_STATE;
        b->have2 |= BAT_HAVE2_SOH | BAT_HAVE2_CAPACITY;
        break;
    case 0x06:
        for (int i = 0; i < 4; i++) b->target_raw[i] = u16(d + 2 * i);
        b->have |= BAT_HAVE_TARGETS;
        break;
    case 0x07:
        memcpy(b->flags, d, 6);
        b->have |= BAT_HAVE_FLAGS;
        break;
    }
    return true;
}

/* ------------------------------------------------------------------ feed */

bool batrium_on_frame(batrium_t *b, const can_frame_t *f, uint32_t now_ms)
{
    if (!f->ext || f->rtr) return false;
    bool ok = false;

    if (b->proto != BAT_PROTO_NATIVE2 && is_v14(f->id)) {
        ok = v14(b, f->id, f->data, f->dlc);
        if (ok && b->proto == BAT_PROTO_UNKNOWN) b->proto = BAT_PROTO_V14;
    } else if (b->proto != BAT_PROTO_V14 && f->dlc >= 8) {
        if (b->base == 0) detect(b, f->id, now_ms);
        if (b->base) ok = native2(b, f->id, f->data);
    }
    if (ok) {
        b->t_last_ms = now_ms;
        b->frames++;
    }
    return ok;
}
