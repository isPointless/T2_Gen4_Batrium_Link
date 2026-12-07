/*
 * batrium.h -- Batrium WatchMon CAN messages, receive only. Two protocols, both
 * extended (29-bit) identifiers, little-endian, default 500 kbit/s. Which one a
 * WatchMon sends depends on its firmware / CAN settings; the decoder detects it.
 *
 * "Native 2.0" (docs/watchmon-native2-canbus-messaging---v1.0.pdf, 2018):
 *   base address + message number:
 *   +0x00  device versioning        10 s     hardware, firmware, serial
 *   +0x01  cell voltage limits      100 ms   min / max / avg mV, cell numbers
 *   +0x02  cell temperature limits  1 s      min / max / avg degC (+40 offset), cell numbers
 *   +0x03  cell bypass summary      1 s      cells in bypass / initial / final
 *   +0x04  shunt power              100 ms   V (0.1 V), A (0.1 A, + = charge), power
 *   +0x05  shunt state              1 s      SoC, SoH (0.01 %), remaining / nominal Ah (0.01 Ah)
 *   +0x06  remote control targets   100 ms   charge / discharge target V and A (scale per WatchMon config)
 *   +0x07  control flags            100 ms   critical, charge, discharge, heat, cool, balancing
 *   The document gives no default base address. With base 0 the decoder finds it:
 *   the first ID X for which X, X+3 and X+6 are all seen (base+1, +4, +7: the 100 ms
 *   messages) gives base = X - 1.
 *   Shunt power (+0x04, bytes 4-5) is documented as int16 at 10 mW/bit but also as
 *   +/-150 kW, which int16 can't hold at that resolution: kept raw, use V x A.
 *
 * "WatchMon CAN messages" v1.4 (docs/watchmon-canbus-messaging---v1.4.pdf, 2016):
 *   fixed identifiers (decoded here):
 *   0x00111100  cell voltage limits      100 ms   min / max mV, cell numbers
 *   0x00111200  cell temperature limits  1 s      min / max degC, cell numbers
 *   0x00111300  cell bypass limits       1 s      cells in bypass / initial / final
 *   0x00111500  shunt                    100 ms   SoC (0.5 %/bit, -10 %), shunt degC, V (10 mV), A (float, mA)
 *   0x00111600  supervisor               1 s      supply V, ambient degC
 *   0x00111700  estimated time to full   10 s     minutes
 *   0x00111800  estimated time to empty  10 s     minutes
 *   0x00111900  capacity to limits       10 s     mAh to full, mAh to empty (floats)
 *   0x00140100  critical / warning       1 s      relay states and what tripped them
 *   0x00140200  thermal                  1 s      heat / cool
 *   0x00140300  charging                 1 s      charge flags, targets
 *   0x00140400  discharging              1 s      discharge flags, target
 *   The document's summary lists the control messages at 0x0012xx00, its sections at
 *   0x0014xx00: both are accepted. The current's sign isn't stated; taken as in Native
 *   2.0 (+ = charge). There is no SoH, no average cell voltage / temperature and no
 *   version message. The per cell-monitor messages (0x001D1101..) are not decoded.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "can_if.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BATRIUM_DEFAULT_KBIT 500

enum { BAT_PROTO_UNKNOWN = 0, BAT_PROTO_V14 = 1, BAT_PROTO_NATIVE2 = 2 };

/* control flags (flags[]), byte index; bit 0 = relay state in both protocols */
enum { BAT_FLAG_CRITICAL = 0, BAT_FLAG_CHARGE, BAT_FLAG_DISCHARGE, BAT_FLAG_HEAT, BAT_FLAG_COOL, BAT_FLAG_BALANCE };
#define BAT_F_ON          0x01u   /* critical: OK state; others: on (relay) */
#define BAT_F_TRANSITION  0x02u   /* Native 2.0 */
#define BAT_F_LIMITED     0x04u   /* critical: precharge (Native 2.0); charge/discharge: limited / low power */

/* which messages have been received (have) */
#define BAT_HAVE_VERSION 0x01u
#define BAT_HAVE_CELLS   0x02u
#define BAT_HAVE_TEMPS   0x04u
#define BAT_HAVE_BYPASS  0x08u
#define BAT_HAVE_SHUNT   0x10u
#define BAT_HAVE_STATE   0x20u    /* SoC known */
#define BAT_HAVE_TARGETS 0x40u
#define BAT_HAVE_FLAGS   0x80u
/* which values exist (have2): they differ between the protocols */
#define BAT_HAVE2_CELL_AVG   0x01u
#define BAT_HAVE2_TEMP_AVG   0x02u
#define BAT_HAVE2_SOH        0x04u
#define BAT_HAVE2_SHUNT_TEMP 0x08u
#define BAT_HAVE2_TIME       0x10u    /* minutes to full / empty */
#define BAT_HAVE2_WARNINGS   0x20u    /* warning relay and monitor flags */
#define BAT_HAVE2_SUPERVISOR 0x40u
#define BAT_HAVE2_CAPACITY   0x80u    /* remaining / nominal Ah */

/* v1.4 monitor flags (crit_mon[0] / warn[1]) */
#define BAT_MON1_LOW_CELL_V    0x01u
#define BAT_MON1_HIGH_CELL_V   0x02u
#define BAT_MON1_LOW_CELL_T    0x04u
#define BAT_MON1_HIGH_CELL_T   0x08u
#define BAT_MON1_LOW_SUPPLY_V  0x10u
#define BAT_MON1_HIGH_SUPPLY_V 0x20u
#define BAT_MON1_LOW_AMB_T     0x40u
#define BAT_MON1_HIGH_AMB_T    0x80u
/* crit_mon[1]: low shunt V, high shunt V, low idle V, max charge A, max discharge A (bits 0..4)
 * warn[2]:     low shunt V, high shunt V, low SoC, high SoC, max charge A, max discharge A (bits 0..5) */

typedef struct {
    uint8_t  proto;             /* BAT_PROTO_* */
    uint32_t base;              /* Native 2.0 base in use; 0 = not found yet */
    bool     base_auto;         /* found by detection */
    uint8_t  have, have2;       /* BAT_HAVE_*, BAT_HAVE2_* */
    uint32_t t_last_ms;         /* last decoded frame */
    uint32_t frames;

    uint16_t hw_version, fw_version;   /* Native 2.0; e.g. 400 = 4.00 */
    uint32_t serial;

    uint16_t cell_min_mv, cell_max_mv, cell_avg_mv;
    uint8_t  cell_min_no, cell_max_no;
    int16_t  temp_min, temp_max, temp_avg;    /* degC */
    uint8_t  temp_min_no, temp_max_no;
    uint8_t  bypass, bypass_initial, bypass_final;

    float    voltage;           /* V */
    float    current;           /* A, + = charge, - = discharge */
    int16_t  power_raw;         /* Native 2.0, as sent; see the note above */
    float    soc, soh;          /* % */
    float    remaining_ah, nominal_ah;
    int16_t  shunt_temp;        /* degC (v1.4) */
    float    supply_v;          /* WatchMon supply (v1.4) */
    int16_t  ambient_temp;      /* degC (v1.4) */
    uint16_t min_to_full, min_to_empty;   /* estimates (v1.4) */
    uint16_t target_raw[4];     /* charge V, charge A, discharge V, discharge A (raw, scale per config) */
    uint8_t  flags[6];          /* BAT_FLAG_* bytes */
    uint8_t  crit_mon[2];       /* v1.4: what the critical relay saw */
    uint8_t  warn[3];           /* v1.4: warning relay flags (bit 0 = on), monitor flags 1, 2 */

    /* Native 2.0 base detection: recent extended IDs; a pattern seen at t_cand_ms is
     * decided BAT_DETECT_SETTLE_MS later (see batrium.c) */
    uint32_t seen_id[32];
    uint8_t  seen_n, seen_next;
    bool     cand;
    uint32_t t_cand_ms;
    uint32_t t_pref_ms;         /* when BAT_BASE_PREFERRED first matched (0 = not) */
} batrium_t;

#define BAT_DETECT_SETTLE_MS 500u
/* The base address tried first (the boat's WatchMon: base, remote and group address 10):
 * taken once its pattern has held for BAT_PREF_SETTLE_MS (one 100 ms cycle and a bit),
 * and preferred when several bases would match. */
#define BAT_BASE_PREFERRED   0x0000000Au
#define BAT_PREF_SETTLE_MS   150u

/* base = 0: detect the protocol (and the Native 2.0 base address).
 * base != 0: Native 2.0 at that base address only. */
void batrium_init(batrium_t *b, uint32_t base);
/* Feed a received frame. Returns true when it was a Batrium message (state updated). */
bool batrium_on_frame(batrium_t *b, const can_frame_t *f, uint32_t now_ms);
/* Has a Batrium been heard within max_age_ms? */
bool batrium_alive(const batrium_t *b, uint32_t now_ms, uint32_t max_age_ms);
const char *batrium_proto_name(uint8_t proto);

#ifdef __cplusplus
}
#endif
