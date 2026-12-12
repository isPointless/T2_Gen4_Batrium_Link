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
    case BAT_PROTO_NATIVE2: return "Native 2.0";
    case BAT_PROTO_WIFI:    return "WiFi UDP";
    default:                return "unknown";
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
static bool base_ok(const batrium_t *b, uint32_t base)    /* base: a key (id | BAT_KEY_STD) */
{
    return (base & 0x1FFFFFFFu) + 8 <= 0x1FFFFFFFu && seen(b, base + 1) && seen(b, base + 4) && seen(b, base + 7) && !seen(b, base + 8);
}

static void found(batrium_t *b, uint32_t key)
{
    b->base = key & 0x1FFFFFFFu;
    b->base_fmt = (key & BAT_KEY_STD) ? BAT_FMT_STD : BAT_FMT_EXT;
    b->base_auto = true;
    b->proto = BAT_PROTO_NATIVE2;
}

/* id: the frame's key (id | BAT_KEY_STD for a standard frame) */
static void detect(batrium_t *b, uint32_t id, uint32_t now_ms)
{
    if ((id & ~0xFFu) == 0x001D1100u) return;                        /* the older protocol's cell monitors: consecutive IDs */
    if (!seen(b, id)) {
        b->seen_id[b->seen_next] = id;
        b->seen_next = (uint8_t)((b->seen_next + 1) % 32);
        if (b->seen_n < 32) b->seen_n++;
    }
    /* the preferred base first (standard IDs, as on the boat, then extended): its +1, +4,
     * +6, +7 and not +8, through a whole cycle */
    uint32_t pref = 0;
    if (base_ok(b, BAT_BASE_PREFERRED | BAT_KEY_STD) && seen(b, (BAT_BASE_PREFERRED | BAT_KEY_STD) + 6))
        pref = BAT_BASE_PREFERRED | BAT_KEY_STD;
    else if (base_ok(b, BAT_BASE_PREFERRED) && seen(b, BAT_BASE_PREFERRED + 6))
        pref = BAT_BASE_PREFERRED;
    if (pref) {
        if (!b->t_pref_ms) b->t_pref_ms = now_ms ? now_ms : 1;
        else if (now_ms - b->t_pref_ms >= BAT_PREF_SETTLE_MS) { found(b, pref); return; }
    } else b->t_pref_ms = 0;
    if (!b->cand) {
        static const uint8_t offs[3] = { 1, 4, 7 };
        for (int k = 0; k < 3 && !b->cand; k++) {
            if ((id & 0x1FFFFFFFu) < offs[k]) continue;
            uint32_t base = id - offs[k];
            if (seen(b, base + 1) && seen(b, base + 4) && seen(b, base + 7)) { b->cand = true; b->t_cand_ms = now_ms; }
        }
        return;
    }
    if (now_ms - b->t_cand_ms < BAT_DETECT_SETTLE_MS) return;
    b->cand = false;
    if (base_ok(b, BAT_BASE_PREFERRED | BAT_KEY_STD)) { found(b, BAT_BASE_PREFERRED | BAT_KEY_STD); return; }
    if (base_ok(b, BAT_BASE_PREFERRED)) { found(b, BAT_BASE_PREFERRED); return; }
    for (uint8_t i = 0; i < b->seen_n; i++) {
        uint32_t base = b->seen_id[i] - 1;                          /* as if it were base+1 */
        if ((b->seen_id[i] & 0x1FFFFFFFu) >= 1 && base_ok(b, base)) { found(b, base); return; }
    }
}


static bool native2(batrium_t *b, uint32_t id, bool ext, const uint8_t *d)
{
    if (b->base_fmt != BAT_FMT_ANY && ext != (b->base_fmt == BAT_FMT_EXT)) return false;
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

/* ------------------------------------------------------------------ WiFi UDP */

uint16_t batrium_udp_type(const uint8_t *p, size_t n)
{
    if (!p || n < 8 || p[0] != 0x3A || p[3] != 0x2C) return 0;
    return u16(p + 1);
}

static uint8_t power_rate(uint8_t r)                                 /* 0 off, 2 limited, 4 normal */
{
    return r == 4 ? BAT_F_ON : r == 2 ? (BAT_F_ON | BAT_F_LIMITED) : 0;
}

bool batrium_on_udp(batrium_t *b, const uint8_t *p, size_t n, uint32_t now_ms)
{
    if (b->proto == BAT_PROTO_NATIVE2 && b->frames && now_ms - b->t_can_ms < BAT_CAN_FRESH_MS) return false;   /* CAN wins */
    uint16_t t = batrium_udp_type(p, n);
    if (t != BAT_UDP_RAPID && t != BAT_UDP_FAST_V4 && t != BAT_UDP_DISCO) return false;
    if (b->proto != BAT_PROTO_WIFI) { b->have = 0; b->have2 = 0; }  /* a new source: not the other one's values */
    switch (t) {
    case BAT_UDP_RAPID:
        if (n < 48) return false;
        b->cell_min_mv = u16(p + 8); b->cell_max_mv = u16(p + 10);
        b->cell_min_no = p[12]; b->cell_max_no = p[13];
        b->temp_min = (int16_t)(p[14] - 40); b->temp_max = (int16_t)(p[15] - 40);
        b->temp_min_no = p[16]; b->temp_max_no = p[17];
        b->cell_avg_mv = u16(p + 28);
        b->temp_avg = (int16_t)(p[30] - 40);
        b->bypass_initial = p[31]; b->bypass_final = p[32]; b->bypass = p[33];
        b->have |= BAT_HAVE_CELLS | BAT_HAVE_TEMPS | BAT_HAVE_BYPASS;      /* V, A: from 0x3F34 */
        b->t_udp_rapid_ms = now_ms ? now_ms : 1;
        b->have2 |= BAT_HAVE2_CELL_AVG | BAT_HAVE2_TEMP_AVG;
        break;
    case BAT_UDP_FAST_V4: {
        if (n < 34) return false;
        float ma = f32(p + 14), to_full = f32(p + 26), to_empty = f32(p + 30);
        int16_t soc = i16(p + 22);
        /* floats from the network: a packet with NaN, infinity or an impossible value is dropped */
        if (!(ma > -2e6f && ma < 2e6f)) return false;               /* +-2000 A */
        if (!(to_full >= 0.0f && to_empty >= 0.0f && to_full + to_empty < 1e7f)) return false;
        if (soc < -500 || soc > 10500) return false;               /* -5..105 % (the Batrium allows 102 %) */
        b->voltage = (float)u16(p + 12) * 0.01f;
        b->current = ma / 1000.0f;
        b->soc = (float)soc * 0.01f;
        b->remaining_ah = to_empty / 1000.0f;
        b->nominal_ah = (to_full + to_empty) / 1000.0f;
        b->have |= BAT_HAVE_SHUNT | BAT_HAVE_STATE;
        b->have2 |= BAT_HAVE2_CAPACITY;
        b->t_udp_fast_ms = now_ms ? now_ms : 1;
        break;
    }
    case BAT_UDP_DISCO: {
        if (n < 48) return false;
        float ma = f32(p + 44);
        if (!(ma > -2e6f && ma < 2e6f)) return false;               /* NaN, infinity, beyond +-2000 A: dropped */
        if (p[41] > 220) return false;      /* SoC above 105 % (the Batrium allows up to 102 % for calibration): not a WatchMon's */
        b->fw_version = u16(p + 16); b->hw_version = u16(p + 18);
        if (!b->t_udp_rapid_ms || now_ms - b->t_udp_rapid_ms >= BAT_UDP_FAST_FRESH_MS) {  /* 0x3E33 missing: from here */
            b->cell_min_mv = u16(p + 31); b->cell_max_mv = u16(p + 33); b->cell_avg_mv = u16(p + 35);
            b->temp_min = (int16_t)(p[37] - 40);
            b->have |= BAT_HAVE_CELLS;
            b->have2 |= BAT_HAVE2_CELL_AVG;
        }
        if (!b->t_udp_fast_ms || now_ms - b->t_udp_fast_ms >= BAT_UDP_FAST_FRESH_MS) {   /* 0x3F34 missing: from here */
            b->soc = (float)p[41] * 0.5f - 5.0f;
            b->voltage = (float)u16(p + 42) * 0.01f;
            b->current = ma / 1000.0f;
            b->have |= BAT_HAVE_SHUNT | BAT_HAVE_STATE;
        }
        b->flags[BAT_FLAG_CRITICAL] = p[26] ? BAT_F_ON : 0;
        b->flags[BAT_FLAG_CHARGE] = power_rate(p[27]);
        b->flags[BAT_FLAG_DISCHARGE] = power_rate(p[28]);
        b->flags[BAT_FLAG_HEAT] = p[29] ? BAT_F_ON : 0;
        b->flags[BAT_FLAG_COOL] = p[30] ? BAT_F_ON : 0;
        b->have |= BAT_HAVE_VERSION | BAT_HAVE_FLAGS;
        break;
    }
    default:
        return false;
    }
    b->udp_system = u16(p + 4);
    b->proto = BAT_PROTO_WIFI;
    b->t_last_ms = now_ms;
    b->frames++;
    return true;
}

/* ------------------------------------------------------------------ feed */

bool batrium_on_frame(batrium_t *b, const can_frame_t *f, uint32_t now_ms)
{
    if (f->rtr) return false;
    bool ok = false;

    if (f->dlc >= 8) {
        if (b->base == 0) detect(b, f->ext ? f->id : (f->id | BAT_KEY_STD), now_ms);
        if (b->base && b->proto == BAT_PROTO_WIFI && f->id >= b->base && f->id - b->base <= 7u) {
            b->have = 0; b->have2 = 0;                               /* back to CAN: not WiFi's values */
        }
        if (b->base) ok = native2(b, f->id, f->ext, f->data);
        if (ok) { b->proto = BAT_PROTO_NATIVE2; b->t_can_ms = now_ms; }
    }
    if (ok) {
        b->t_last_ms = now_ms;
        b->frames++;
    }
    return ok;
}
