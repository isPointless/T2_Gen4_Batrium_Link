/*
 * pdo.c -- transmit PDO mapping and decoding. See pdo.h.
 */
#include "pdo.h"

bool gen4_pdo_value(const gen4_pdo_entry_t *e, const uint8_t *data, uint8_t dlc, bool is_signed, int64_t *raw)
{
    if (e->bits == 0 || e->bits > 64 || (unsigned)e->pos + e->bits > (unsigned)dlc * 8u) return false;
    uint64_t v = 0;
    for (unsigned i = 0; i < e->bits; i++) {
        unsigned bit = e->pos + i;
        if (data[bit / 8] & (1u << (bit % 8))) v |= 1ULL << i;
    }
    if (is_signed && e->bits < 64 && (v & (1ULL << (e->bits - 1)))) v |= ~0ULL << e->bits;
    *raw = (int64_t)v;
    return true;
}

uint32_t gen4_pdo_hold_ms(const gen4_pdo_t *p)
{
    if (p->rx < 3 || p->interval_ms == 0) return 0;
    return 2u * p->interval_ms + 20u;
}

void gen4_pdo_seen(gen4_pdo_t *p, uint32_t now_ms)
{
    if (p->rx) {
        uint32_t d = now_ms - p->t_last;
        p->interval_ms = p->rx == 1 ? d : (3u * p->interval_ms + d) / 4u;
    }
    p->rx++;
    p->t_last = now_ms;
}

bool gen4_pdo_map(gen4_pdo_t *p, uint32_t entry)
{
    uint8_t bits = (uint8_t)entry;
    unsigned pos = p->n ? (unsigned)p->e[p->n - 1].pos + p->e[p->n - 1].bits : 0u;
    if (p->n >= GEN4_PDO_MAP_MAX || bits == 0 || pos + bits > 64u) return false;
    gen4_pdo_entry_t *e = &p->e[p->n++];
    e->idx = (uint16_t)(entry >> 16);
    e->sub = (uint8_t)(entry >> 8);
    e->bits = bits;
    e->pos = (uint8_t)pos;
    p->bytes = (uint8_t)((pos + bits + 7u) / 8u);
    return true;
}
