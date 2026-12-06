/*
 * pdo.h -- a node's transmit PDOs, so that values it broadcasts anyway are not also
 * polled by SDO.
 *
 * When a configured node comes online, the set-up of its TPDO1..8 is read once (SDO,
 * reads only, about 40 reads): per TPDO the COB-ID (0x1800+n-1,1; bit 31 set = not
 * enabled: skipped), the transmission type (,2), the inhibit time (,3, optional), the
 * event timer (,5, optional) and the mapping (0x1A00+n-1: sub 0 = count, then idx << 16 |
 * sub << 8 | bits). It stops at the first TPDO that doesn't exist. Nothing is written.
 *
 * Being enabled is not enough: a value is only taken from a PDO while its frames actually
 * arrive (below). Frames on the default TPDO COB-IDs (0x180/0x280/0x380/0x480 + node id)
 * are counted for the console either way.
 *
 * Every received frame on a valid TPDO's COB-ID is then decoded, and each mapped object
 * that is being polled gets its value from it (monitor_feed). That also moves the
 * signal's next poll ahead: by its period, or, once the PDO has been seen a few times,
 * by about twice the PDO's interval when that is longer. So a cyclic PDO replaces the
 * polling of what it carries, at whatever rate it comes; when it stops (node not
 * operational, mapping changed), polling resumes by itself within that time.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GEN4_PDO_MAX     8     /* TPDO1..8 */
#define GEN4_PDO_DEFAULT 4     /* TPDO1..4 have a default COB-ID */
#define GEN4_PDO_MAP_MAX 8     /* mapped objects per TPDO */

typedef struct { uint16_t idx; uint8_t sub, bits, pos; } gen4_pdo_entry_t;   /* pos: first bit */

typedef struct {
    uint16_t cob;
    uint8_t  type;             /* transmission type: 1..240 every n SYNC, 254/255 event / timer */
    uint16_t event_ms;         /* event timer, 0 = none / unknown */
    uint16_t inhibit_100us;    /* inhibit time, 0 = none / unknown */
    uint8_t  num;              /* TPDO number - 1 (0..7) */
    uint8_t  n;
    gen4_pdo_entry_t e[GEN4_PDO_MAP_MAX];
    uint8_t  bytes;            /* DLC the mapping needs */
    /* observed */
    uint32_t rx, t_last, interval_ms;   /* frames, last one, average interval */
} gen4_pdo_t;

/* UNREAD: not read yet; READING; READY: read, the enabled TPDOs are decoded;
 * FAILED: the set-up could not be read (access level?), tried again when the node is back */
typedef enum { GEN4_PDO_UNREAD = 0, GEN4_PDO_READING, GEN4_PDO_READY, GEN4_PDO_FAILED } gen4_pdo_state_t;

typedef struct {
    uint8_t    state;          /* gen4_pdo_state_t */
    uint8_t    n;              /* TPDOs decoded */
    gen4_pdo_t p[GEN4_PDO_MAX];
    uint8_t    want, tried;    /* TPDO bits: set-up still to read / read attempted */
    uint32_t   heard[GEN4_PDO_DEFAULT];   /* frames per default COB-ID, decoded or not */
    /* reader */
    uint8_t    k, step, sub, count;
    gen4_pdo_t cur;
    uint32_t   frames;         /* PDO frames decoded */
} gen4_pdo_set_t;

/* Raw value of entry i from a frame (little-endian bit field), sign-extended when
 * is_signed. false if the frame is too short. */
bool gen4_pdo_value(const gen4_pdo_entry_t *e, const uint8_t *data, uint8_t dlc, bool is_signed, int64_t *raw);
/* How long a value from this PDO stays good: about two intervals once the PDO has been
 * seen a few times, 0 before. */
uint32_t gen4_pdo_hold_ms(const gen4_pdo_t *p);
/* Note a received frame (interval statistics). */
void gen4_pdo_seen(gen4_pdo_t *p, uint32_t now_ms);
/* Add mapping entry (0x1A0x value: idx << 16 | sub << 8 | bits). false: doesn't fit. */
bool gen4_pdo_map(gen4_pdo_t *p, uint32_t entry);

#ifdef __cplusplus
}
#endif
