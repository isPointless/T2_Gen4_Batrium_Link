/* gen4_safety.c -- see gen4_safety.h */
#include "gen4_safety.h"

static const struct { uint16_t idx; uint8_t sub; } WRITABLE[] = {
    { 0x5300, 2 },   /* fault list: entry index */
    { 0x5610, 1 },   /* event information: fault id */
};

bool gen4_write_allowed(uint16_t idx, uint8_t sub)
{
    for (unsigned i = 0; i < sizeof(WRITABLE) / sizeof(WRITABLE[0]); i++)
        if (WRITABLE[i].idx == idx && WRITABLE[i].sub == sub) return true;
    return false;
}

bool gen4_tx_allowed(const can_frame_t *f)
{
    if (!f || f->ext || f->rtr) return false;
    if (f->id < 0x600u || f->id > 0x6FFu) return false;      /* SDO requests only */
    if (f->dlc != 8) return false;
    switch (f->data[0] >> 5) {                                /* client command specifier */
    case 2:                                                   /* initiate upload (read) */
    case 3:                                                   /* upload segment */
    case 4:                                                   /* abort */
        return true;
    case 1:                                                   /* initiate download (write) */
        return (f->data[0] & 0x02u) &&                        /* expedited only */
               gen4_write_allowed((uint16_t)(f->data[1] | (f->data[2] << 8)), f->data[3]);
    default:                                                  /* download segment, block transfers */
        return false;
    }
}
