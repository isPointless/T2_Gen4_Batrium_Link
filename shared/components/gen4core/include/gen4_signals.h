/*
 * gen4_signals.h -- the monitoring signals: a small, curated subset of the Gen4
 * object dictionary (source: "Object Dictionary for 0705.0014.xlsx").
 *
 * All objects in the table are read-only at access level N/A, so monitoring
 * needs no login. Values are read with SDO uploads, one request per signal.
 *
 * Across firmware versions (checked against the DCF/EDS files of 0703.0017,
 * 0705.0012/0014, 0706.0005, 0712.0003 and older UK0319/SN00xx releases):
 *   - no signal changes meaning;
 *   - some don't exist on older or other firmware (e.g. 0x4602,31..33 on 0703/0706,
 *     0x4602,40..42 before OD revision 0x21). The controller aborts those reads
 *     with "object/sub-index does not exist"; the monitor then stops polling them;
 *   - one scale differs: slip (0x4600,1) is 2*pi/256 rad/s per bit before OD
 *     revision 0x21 (0x1018,3 low word), 1/256 after. gen4_signal_scale() applies it.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sdo.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SIG_GRP_POWER, SIG_GRP_MOTOR, SIG_GRP_FOC, SIG_GRP_TEMP, SIG_GRP_LIMIT, SIG_GRP_STATUS,
} gen4_sig_group_t;

typedef struct {
    const char *key;        /* short name used by the console / future UI */
    const char *name;       /* object name from the OD                    */
    uint16_t    idx;
    uint8_t     sub;
    bool        is_signed;
    float       scale;      /* value = raw * scale                        */
    const char *unit;
    gen4_sig_group_t group;
} gen4_signal_t;

extern const gen4_signal_t gen4_signals[];
extern const size_t        gen4_signal_count;

const gen4_signal_t *gen4_signal_find(const char *key);
const char *gen4_signal_group_name(gen4_sig_group_t g);

/* Decode an SDO upload result of this signal: raw integer (size from the answer,
 * sign-extended when signed) and the scaled value. */
int gen4_signal_decode(const gen4_signal_t *s, const sdo_result_t *r, int64_t *raw, float *value);

/* Scale of this signal on a controller with this OD revision (0x1018,3; 0 = unknown,
 * gives the table scale). */
float gen4_signal_scale(const gen4_signal_t *s, uint32_t od_revision);

#ifdef __cplusplus
}
#endif
