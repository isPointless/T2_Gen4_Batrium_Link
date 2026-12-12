/*
 * batrium.h -- Batrium WatchMon messages, receive only: Native 2.0 on CAN (little-endian,
 * default 500 kbit/s), and the WatchMon's WiFi broadcasts (below).
 *
 * "Native 2.0" (docs/watchmon-native2-canbus-messaging---v1.0.pdf, 2018):
 *   base address + message number. The document doesn't say standard or extended: the
 *   boat's WatchMon (base 10) sends standard (11-bit) IDs 0x00A..0x011, a simulator
 *   extended ones. Detection keeps the two apart and takes the base in the format it
 *   was seen in; a base set by hand (bmsbase) is taken in either.
 *   +0x00  device versioning        10 s (5 s on the boat)    hardware, firmware, serial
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
 * (The older "WatchMon CAN messages" v1.4 protocol, fixed IDs 0x0011xx00 / 0x0014xx00, was
 * decoded up to 1.3.8; the boat's WatchMon speaks Native 2.0 or its Elcon charger profile.)
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "can_if.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BATRIUM_DEFAULT_KBIT 500

enum { BAT_PROTO_UNKNOWN = 0, BAT_PROTO_NATIVE2 = 2, BAT_PROTO_WIFI = 3 };   /* 1 was WatchMon CAN v1.4 */

/* Native 2.0 ID format at the base */
enum { BAT_FMT_ANY = 0, BAT_FMT_EXT = 1, BAT_FMT_STD = 2 };

/* control flags (flags[]), byte index; bit 0 = relay state */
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
/* which values exist (have2): they differ between CAN and WiFi */
#define BAT_HAVE2_CELL_AVG   0x01u
#define BAT_HAVE2_TEMP_AVG   0x02u
#define BAT_HAVE2_SOH        0x04u
#define BAT_HAVE2_CAPACITY   0x80u    /* remaining / nominal Ah */

typedef struct {
    uint8_t  proto;             /* BAT_PROTO_* */
    uint32_t base;              /* Native 2.0 base in use; 0 = not found yet */
    bool     base_auto;         /* found by detection */
    uint8_t  base_fmt;          /* BAT_FMT_*: the IDs' format at that base */
    uint8_t  have, have2;       /* BAT_HAVE_*, BAT_HAVE2_* */
    uint32_t t_last_ms;         /* last decoded frame */
    uint32_t t_can_ms;          /* last Native 2.0 frame (CAN wins over WiFi while fresh) */
    uint32_t t_udp_fast_ms;     /* last 0x3F34 (WiFi): its V, A and SoC win over 0x5732's */
    uint32_t t_udp_rapid_ms;    /* last 0x3E33: its cells and temperatures win over 0x5732's */
    uint32_t frames;

    uint16_t hw_version, fw_version;   /* Native 2.0; e.g. 400 = 4.00 */
    uint32_t serial;
    uint16_t udp_system;        /* WiFi: the WatchMon's system ID */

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
    uint16_t target_raw[4];     /* charge V, charge A, discharge V, discharge A (raw, scale per config) */
    uint8_t  flags[6];          /* BAT_FLAG_* bytes */

    /* Native 2.0 base detection: recent IDs (standard ones as id | BAT_KEY_STD); a pattern seen at t_cand_ms is
     * decided BAT_DETECT_SETTLE_MS later (see batrium.c) */
    uint32_t seen_id[32];
    uint8_t  seen_n, seen_next;
    bool     cand;
    uint32_t t_cand_ms;
    uint32_t t_pref_ms;         /* when BAT_BASE_PREFERRED first matched (0 = not) */
} batrium_t;

#define BAT_DETECT_SETTLE_MS 500u
#define BAT_CAN_FRESH_MS     3000u   /* Native 2.0 on CAN this recent: WiFi packets aren't taken */
#define BAT_UDP_FAST_FRESH_MS 3000u  /* 0x3F34 / 0x3E33 this recent: their values, not 0x5732's
                                        (two sources of one value would flicker between them) */
#define BAT_KEY_STD          0x20000000u   /* above any 29-bit ID */
/* The base address tried first (the boat's WatchMon: base, remote and group address 10):
 * taken once its pattern has held for BAT_PREF_SETTLE_MS (one 100 ms cycle and a bit),
 * and preferred when several bases would match. */
#define BAT_BASE_PREFERRED   0x0000000Au
#define BAT_PREF_SETTLE_MS   150u

/* WiFi UDP (docs/watchmon-wifi-udp-protocol-v0.5.pdf, software 1.0.24, 2017): the
 * WatchMon broadcasts to UDP port 18542. Each packet: ':' (0x3A), the message type
 * (uint16 little-endian, bytes 1-2: 0x5732 is sent 32 57), ',' (0x2C), system ID (uint16),
 * hub ID (uint16), then the fields at the offsets the document gives (from the start of
 * the packet). Only what Native 2.0 carries is decoded:
 *   0x5732  system discovery       2 s     states (critical OK, charge / discharge rate: 0 off,
 *           (version 2)                    2 limited, 4 normal, heat, cool), versions, cells min /
 *                                          max / avg mV, lowest temp (only while 0x3E33 is
 *                                          missing), SoC (0.5 %, -5 %), shunt V (0.01 V), A (float,
 *                                          mA) (only while 0x3F34 is missing: BAT_UDP_FAST_FRESH_MS)
 *   0x3E33  combined status rapid  0.3 s   cell numbers, temps min / max / avg, cells in bypass
 *           (cell stats, version 3)        (bytes 38-47: bypass session Ah, not read)
 *   0x3F34  combined status fast   0.3 s   shunt V (0.01 V, byte 12), A (float, mA, 14), SoC
 *           (shunt, version 4)             (int16, 0.01 %, 22), mAh to full / to empty (floats,
 *                                          26 / 30)
 * The type is the message byte and its version byte ("3" = 0x33): the layouts above are from
 * Batrium's own listener (github.com/Batrium/WatchMonUdpListener, payload/Msg_5732, _3e33,
 * _3f34), checked against the boat's WatchMon (firmware 3588) on 2026-12-12. Another version
 * of a message isn't decoded (its layout may differ): "wifi pkts" shows what arrives.
 * The rest (cells one by one, set-ups, sessions, the document's older 0x3E5A / 0x3F33; ~15
 * more types) is not decoded. Used while the CAN bus gives no Batrium data (Elcon profile
 * there): Native 2.0 on CAN wins while it is fresh (BAT_CAN_FRESH_MS); a switch of source
 * forgets what the other one sent (have, have2). */
#define BATRIUM_UDP_PORT 18542
#define BAT_UDP_DISCO    0x5732u
#define BAT_UDP_RAPID    0x3E33u
#define BAT_UDP_FAST_V4  0x3F34u
/* The packet's message type, 0 when it isn't a WatchMon packet. */
uint16_t batrium_udp_type(const uint8_t *p, size_t n);
/* Feed a received packet. Returns true when it was decoded (state updated). */
bool batrium_on_udp(batrium_t *b, const uint8_t *p, size_t n, uint32_t now_ms);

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
