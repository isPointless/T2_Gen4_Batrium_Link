/*
 * gen4_faults.c -- lookup in the generated fault table (sorted by ID).
 */
#include "gen4_faults.h"

const gen4_fault_info_t *gen4_fault_find(uint16_t id)
{
    size_t lo = 0, hi = gen4_fault_table_len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        uint16_t m = gen4_fault_table[mid].id;
        if (m == id) return &gen4_fault_table[mid];
        if (m < id) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

const char *gen4_fault_message(uint16_t id)
{
    const gen4_fault_info_t *f = gen4_fault_find(id);
    return f ? f->message : "Unknown fault";
}
