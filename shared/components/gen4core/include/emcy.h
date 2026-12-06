/*
 * emcy.h -- CANopen EMCY messages from a Gen4 (COB-ID 0x80 + node).
 *
 * Frame layout (CiA 301, with Gen4's manufacturer-specific part):
 *   bytes 0-1  CANopen error code (little-endian)
 *   byte  2    error register (0x1001)
 *   bytes 3-4  Gen4 fault ID (little-endian), described in gen4_faults.h
 *   bytes 5-7  fault data
 *
 * Meaning:
 *   error code != 0                  -> that fault was set
 *   error code == 0, fault ID != 0   -> that fault was cleared
 *   error code == 0, fault ID == 0   -> all faults cleared
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "can_if.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GEN4_MAX_ACTIVE_FAULTS 32

typedef enum { EMCY_FAULT_SET, EMCY_FAULT_CLEARED, EMCY_ALL_CLEARED } emcy_kind_t;

typedef struct {
    uint8_t     node;
    emcy_kind_t kind;
    uint16_t    error_code;   /* CANopen error code      */
    uint8_t     error_reg;
    uint16_t    fault_id;     /* Gen4 fault ID           */
    uint8_t     data[3];
} gen4_emcy_t;

/* True when f is an EMCY frame (0x81..0xFF, standard, not remote). */
bool gen4_emcy_decode(const can_frame_t *f, gen4_emcy_t *out);

/* CiA 301 error code class, e.g. "Device temperature" for 0x42xx. */
const char *canopen_error_class(uint16_t error_code);

/* The set of active faults of one node. */
typedef struct {
    uint16_t id[GEN4_MAX_ACTIVE_FAULTS];
    uint8_t  n;
    bool     overflow;        /* more active faults than fit */
} gen4_fault_set_t;

void gen4_fault_set_clear(gen4_fault_set_t *s);
bool gen4_fault_set_add(gen4_fault_set_t *s, uint16_t id);     /* false if already there */
bool gen4_fault_set_remove(gen4_fault_set_t *s, uint16_t id);  /* false if not there     */
/* Apply an EMCY. Returns true when the set changed. */
bool gen4_fault_set_apply(gen4_fault_set_t *s, const gen4_emcy_t *m);

#ifdef __cplusplus
}
#endif
