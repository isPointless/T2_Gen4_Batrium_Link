/*
 * busload.c -- CAN bus load per kind of traffic. See busload.h.
 */
#include "busload.h"
#include <string.h>

void busload_init(busload_t *b, uint32_t bitrate_bps, uint32_t now_ms)
{
    memset(b, 0, sizeof(*b));
    b->bitrate = bitrate_bps ? bitrate_bps : 1;
    b->t_window = now_ms;
}

uint32_t busload_frame_bits(const can_frame_t *f)
{
    uint32_t data = f->rtr ? 0u : 8u * (f->dlc > 8 ? 8u : f->dlc);
    /* stuffable part: SOF .. CRC (34 / 54 bits + data); fixed part after the CRC: 13 + 3 IFS */
    uint32_t stuffable = (f->ext ? 54u : 34u) + data;
    return stuffable + stuffable / 5u + 13u;
}

uint8_t busload_category(const can_frame_t *f)
{
    if (f->ext) return BL_OTHER;
    uint32_t id = f->id;
    if (id <= 0x0FF) return BL_NMT;
    if (id >= 0x180 && id <= 0x57F) return BL_PDO;
    if (id >= 0x580 && id <= 0x6FF) return BL_SDO;      /* 0x680-0x6FF: extra SDO servers (Gen4 server 2..4) */
    if (id >= 0x700 && id <= 0x77F) return BL_HEARTBEAT;
    return BL_OTHER;
}

const char *busload_category_name(uint8_t cat)
{
    static const char *n[BL_CATS] = { "NMT/SYNC/EMCY", "PDO", "SDO", "heartbeat", "other" };
    return cat < BL_CATS ? n[cat] : "?";
}

static uint32_t window_bits(const busload_window_t *w)
{
    uint32_t s = 0;
    for (int i = 0; i < BL_CATS; i++) s += w->cat[i].bits;
    return s;
}

static uint16_t permille(const busload_t *b, uint64_t bits, uint32_t seconds)
{
    if (!seconds) return 0;
    uint64_t p = bits * 1000u / ((uint64_t)b->bitrate * seconds);
    return (uint16_t)(p > 1000u ? 1000u : p);
}

void busload_tick(busload_t *b, uint32_t now_ms)
{
    while (now_ms - b->t_window >= 1000u) {
        b->last = b->cur;
        b->hist[b->hist_next] = b->cur;
        b->hist_next = (uint8_t)((b->hist_next + 1) % BL_WINDOWS);
        if (b->hist_n < BL_WINDOWS) b->hist_n++;
        uint16_t p = permille(b, window_bits(&b->cur), 1);
        if (p > b->peak_permille) b->peak_permille = p;
        memset(&b->cur, 0, sizeof(b->cur));
        b->t_window += 1000u;
        b->seconds++;
        uint32_t gap = now_ms - b->t_window;
        if (gap >= 1000u * BL_WINDOWS) {                              /* silent for longer than the history */
            memset(b->hist, 0, sizeof(b->hist));
            memset(&b->last, 0, sizeof(b->last));
            b->hist_n = BL_WINDOWS;
            b->seconds += gap / 1000u;
            b->t_window += (gap / 1000u) * 1000u;
        }
    }
}

void busload_frame(busload_t *b, const can_frame_t *f, bool own, uint32_t now_ms)
{
    busload_tick(b, now_ms);
    uint32_t bits = busload_frame_bits(f);
    busload_count_t *c = &b->cur.cat[busload_category(f)];
    c->frames++;
    c->bits += bits;
    if (own) { b->cur.own.frames++; b->cur.own.bits += bits; }
}

uint16_t busload_last_permille(const busload_t *b)
{
    return b->seconds ? permille(b, window_bits(&b->last), 1) : 0;
}

uint16_t busload_avg_permille(const busload_t *b)
{
    uint64_t bits = 0;
    for (uint8_t i = 0; i < b->hist_n; i++) bits += window_bits(&b->hist[i]);
    return permille(b, bits, b->hist_n);
}

uint16_t busload_cat_permille(const busload_t *b, uint8_t cat)
{
    uint64_t bits = 0;
    for (uint8_t i = 0; i < b->hist_n && cat < BL_CATS; i++) bits += b->hist[i].cat[cat].bits;
    return permille(b, bits, b->hist_n);
}

uint16_t busload_own_permille(const busload_t *b)
{
    uint64_t bits = 0;
    for (uint8_t i = 0; i < b->hist_n; i++) bits += b->hist[i].own.bits;
    return permille(b, bits, b->hist_n);
}

void busload_reset_peak(busload_t *b)
{
    b->peak_permille = 0;
}
