/*
 * gen4_proto.h -- the Gen4 link data protocol: messages, encoding, decoding,
 * fragmentation. Portable C99, no dependencies; used by the device (server) and
 * by C clients (e.g. an ESP32 display). clients/PROTOCOL.md is the specification;
 * clients/js/gen4link.js implements the same in JavaScript.
 *
 * Layers:
 *   message   type byte + payload, little-endian, at most GP_MAX_MSG bytes
 *   fragment  1 header byte (FIRST / FINAL / 6-bit sequence) + part of a message;
 *             one fragment per BLE write or notification, any MTU
 *
 * Requests (client -> device) start with type and a request id; the device answers
 * every request with RESULT (same id), after any data messages it asked for.
 * Events (SAMPLES, FAULTS, EMCY, NODE, EVENT) are pushed to every subscribed client.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GP_VERSION 1

/* BLE GATT: service, request characteristic (write), event characteristic (notify) */
#define GP_UUID_SERVICE "7a3c0001-5d0e-4b8f-9b6a-2f6c1e4d8a10"
#define GP_UUID_REQUEST "7a3c0002-5d0e-4b8f-9b6a-2f6c1e4d8a10"
#define GP_UUID_EVENT   "7a3c0003-5d0e-4b8f-9b6a-2f6c1e4d8a10"
/* the same, least significant byte first (NimBLE BLE_UUID128_INIT order) */
#define GP_UUID128_LE(last) 0x10, 0x8a, 0x4d, 0x1e, 0x6c, 0x2f, 0x6a, 0x9b, \
                            0x8f, 0x4b, 0x0e, 0x5d, (last), 0x00, 0x3c, 0x7a
#define GP_UUID_SERVICE_LE GP_UUID128_LE(0x01)
#define GP_UUID_REQUEST_LE GP_UUID128_LE(0x02)
#define GP_UUID_EVENT_LE   GP_UUID128_LE(0x03)

#define GP_MAX_MSG    1024
#define GP_STR_MAX    48      /* decoded strings are cut to GP_STR_MAX - 1 bytes */
#define GP_MAX_ITEMS  48      /* list entries per message */

/* ---------------------------------------------------------------- types */

/* device -> client */
enum {
    GP_INFO      = 0x01,
    GP_SIGNAL    = 0x02,     /* one catalog entry                          */
    GP_NODE      = 0x03,     /* one node: heard, identified, configured     */
    GP_SELECTION = 0x04,     /* signals and periods of one configured node  */
    GP_SETTINGS  = 0x05,
    GP_SAMPLES   = 0x06,     /* event: values of one node                   */
    GP_FAULTS    = 0x07,     /* event / reply: active faults of one node    */
    GP_EMCY      = 0x08,     /* event                                       */
    GP_EVENT     = 0x09,     /* event: online, offline, ...                 */
    GP_RESULT    = 0x0A,     /* end of the answer to a request              */
    GP_BMS       = 0x0B,     /* event / reply: battery (Batrium) state        */
    GP_LAYOUT    = 0x0C,     /* reply: part of the stored display layout (since 1.3.6) */
    GP_WIFI      = 0x0D,     /* reply: WiFi state and the saved networks, no passwords (since 1.5.0) */
};

/* client -> device: [type, request id, payload] */
enum {
    GP_REQ_INFO        = 0x81,
    GP_REQ_CATALOG     = 0x82,   /* -> SIGNAL x n                       */
    GP_REQ_NODES       = 0x83,   /* -> NODE x n                         */
    GP_REQ_SELECTION   = 0x84,   /* u8 node (0 = all) -> SELECTION x n  */
    GP_REQ_SETTINGS    = 0x85,   /* -> SETTINGS                         */
    GP_REQ_NODE_ADD    = 0x86,   /* u8 node                             */
    GP_REQ_NODE_DEL    = 0x87,   /* u8 node                             */
    GP_REQ_SIG_SET     = 0x88,   /* u8 node, u8 signal, u32 period ms   */
    GP_REQ_SIG_DEL     = 0x89,   /* u8 node, u8 signal                  */
    GP_REQ_SIG_CLEAR   = 0x8A,   /* u8 node                             */
    GP_REQ_SET         = 0x8B,   /* u8 setting, u32 value               */
    GP_REQ_MON_RESET   = 0x8C,   /* u8 node (0 = all)                   */
    GP_REQ_FAULTS      = 0x8D,   /* u8 node -> FAULTS                   */
    GP_REQ_RESYNC      = 0x8E,   /* u8 node, u32 ms                     */
    GP_REQ_SUBSCRIBE   = 0x8F,   /* u8 GP_SUB_* mask                    */
    GP_REQ_BMS         = 0x90,   /* -> BMS                              */
    GP_REQ_VIEW        = 0x91,   /* u8 node, u8 n, n x {u8 signal, u32 period ms}: temporary polling set */
    GP_REQ_VIEW_END    = 0x92,   /* u8 node (0 = all): back to the stored selection */
    GP_REQ_OTA_BEGIN   = 0x93,   /* u32 image size: start a firmware update */
    GP_REQ_OTA_DATA    = 0x94,   /* u32 offset, u16 n, n bytes: next part of the image (in order) */
    GP_REQ_OTA_END     = 0x95,   /* check the image, make it the boot image, restart (OK_RESTARTING) */
    GP_REQ_OTA_ABORT   = 0x96,   /* give up the update */
    GP_REQ_CHG_TEST    = 0x97,   /* u32 s (0 = stop, at most 60): send the made-up charger status
                                    to the Batrium (CAN A) now, whatever its flags say: does it react? */
    /* since 1.3.6 */
    GP_REQ_LAYOUT_GET  = 0x98,   /* -> LAYOUT x n (none when nothing is stored): the display layout */
    GP_REQ_LAYOUT_PUT  = 0x99,   /* u16 total, u16 offset, u16 n, n bytes: store it (parts in order;
                                    total 0 = delete). EVENT LAYOUT to every client when stored */
    GP_REQ_NAME        = 0x9A,   /* str boat name (0..GP_NAME_MAX, letters, digits, space - _; empty =
                                    the default): advertised as "Gen4Link_<name>" from now on */
    /* since 1.5.0 */
    GP_REQ_WIFI_GET    = 0x9B,   /* -> WIFI */
    GP_REQ_WIFI_SET    = 0x9C,   /* u8 slot (1..GP_WIFI_NETS), str SSID (empty: delete), str password (empty:
                                    an open network, or 8..64): a saved network (locked with blelock) */
};
#define GP_WIFI_NETS     3
#define GP_WIFI_SSID_MAX 32
#define GP_WIFI_PASS_MAX 64
#define GP_LAYOUT_MAX    3072    /* bytes of the stored display layout (text, JSON); the app's
                                    largest possible one is about 2.7 KB */
#define GP_LAYOUT_CHUNK  900     /* bytes per LAYOUT / LAYOUT_PUT */
#define GP_NAME_MAX      20
#define GP_OTA_CHUNK_MAX 960     /* bytes per OTA_DATA (fits GP_MAX_MSG with room) */

/* RESULT status */
enum {
    GP_OK = 0, GP_E_BAD_REQUEST, GP_E_NODE, GP_E_SIGNAL, GP_E_FULL, GP_E_RANGE,
    GP_E_BUSY, GP_E_STORAGE, GP_E_SETTING, GP_OK_RESTARTING, GP_E_UPDATE,
};

/* settings (GP_REQ_SET, GP_SETTINGS) */
enum {
    GP_SET_CAN_KBIT = 1,   /* restarts the device */
    GP_SET_SDO_TIMEOUT_MS,
    GP_SET_ALIVE_MS,
    GP_SET_PROBE_MS,
    GP_SET_IDENT_TRIES,
    GP_SET_FAILS,
    GP_SET_RETRY_MS,
    GP_SET_FAULTLIST,      /* 0 / 1 */
    GP_SET_SLEEP_ON,       /* 0 / 1 */
    GP_SET_SLEEP_IDLE_S,
    GP_SET_BOOT_DELAY_S,
    GP_SET_BMS_KBIT,       /* Batrium CAN bit rate; restarts the device */
    GP_SET_BMS_BASE,       /* Batrium base address, 0 = detect */
    GP_SET_QUIET,          /* 0 / 1: send nothing on the thruster bus while no client listens */
    GP_SET_BMS_WAKE_S,     /* awake this long after the battery bus woke the device; 0 = it doesn't wake it */
    GP_SET_CHG_CHECK_MIN,  /* charger check: while asleep, wake every ... min to listen for the charger; 0 = never */
    GP_SET_PDO,            /* PDOs: 0 not used, 1 listen first, 2 read the set-ups when a node comes online */
    GP_SET_CHG_LISTEN_S,   /* charger check: listen this many s */
    GP_SET_SLEEP_CONN,     /* 0 / 1: deep sleep also while an app is connected */
    GP_SET_BLE_PIN,        /* BLE passkey 0..999999 (always required); restarts the device, forgets the pairings */
    GP_SET_VIC_KEY0,       /* Victron Instant Readout key (12 V charger), 4 x 32 bits, bytes 0-3 big-endian */
    GP_SET_VIC_KEY1,
    GP_SET_VIC_KEY2,
    GP_SET_VIC_KEY3,
    /* charger control (since 1.3.4; components/batrium/chgctl.h) */
    GP_SET_CHG_BUS,        /* 25: the charger's bus: 0 = CAN A (listen only), 1 = CAN B (the device commands it) */
    GP_SET_CHG_V,          /* charge voltage, 0.1 V (when the Batrium sends no command); 0 = not set */
    GP_SET_CHG_A,          /* charge current, 0.1 A; 0 = not set */
    GP_SET_CHG_LOW_A,      /* low-current mode current, 0.1 A; 0 = off */
    GP_SET_CHG_LOW_MV,     /* ... from this highest cell voltage on, mV; 0 = off */
    GP_SET_SPOOF,          /* 1: tell the Batrium a charger runs until it does */
    GP_SET_SPOOF_V,        /* that status's voltage, 0.1 V; 0 = the shunt's voltage */
    GP_SET_SPOOF_A,        /* its current, 0.1 A */
    GP_SET_CHG_ON,         /* charge flag values meaning "charging on", bit n = value n (default 5: 0 and 2) */
    GP_SET_BLE_LOCK,       /* 34 (since 1.3.6): 1 = hardware settings locked (CAN, Batrium address, charger,
                              sleep, PIN, boat name). A client can set 1; 0 only over USB (console, web flasher) */
    /* since 1.5.0 */
    GP_SET_SPOOF_N,        /* 35: charger on CAN A (Elcon profile): made-up statuses per burst, 1..5 */
    GP_SET_SPOOF_PAUSE_S,  /* ... pause after a burst, s */
    GP_SET_SPOOF_TRIES,    /* ... bursts per charger session */
    GP_SET_WIFI,           /* 0 / 1: WiFi (Batrium UDP) with thruster traffic, the charger or an app; networks over USB only for now */
    GP_SET_COUNT_          /* last + 1 */
};

/* sample status (low bits) + flag */
enum { GP_S_OK = 0, GP_S_NA, GP_S_TIMEOUT, GP_S_ABORT, GP_S_ERROR };
#define GP_S_SUSPENDED 0x80u

/* NODE flags */
#define GP_N_SEEN       0x01u
#define GP_N_ALIVE      0x02u
#define GP_N_CONFIGURED 0x04u
#define GP_N_ONLINE     0x08u

/* NODE id_state */
enum { GP_ID_UNKNOWN = 0, GP_ID_BUSY, GP_ID_GEN4, GP_ID_OTHER, GP_ID_NO_ANSWER };

/* EVENT kinds */
enum { GP_EV_ONLINE = 1, GP_EV_OFFLINE, GP_EV_READY, GP_EV_SLEEP, GP_EV_CONFIG, GP_EV_LAYOUT };

/* GP_REQ_SUBSCRIBE mask (all on after connecting) */
#define GP_SUB_SAMPLES 0x01u   /* SAMPLES          */
#define GP_SUB_FAULTS  0x02u   /* FAULTS, EMCY     */
#define GP_SUB_STATE   0x04u   /* NODE, EVENT      */
#define GP_SUB_BMS     0x08u   /* BMS              */
#define GP_SUB_ALL     0x0Fu

/* SELECTION flags */
#define GP_SEL_VIEW    0x01u   /* a view is active: the node polls the view, not this selection */

/* WIFI / BMS wifi_flags */
#define GP_WIFI_WANTED    0x01u /* wanted now: thruster traffic, the charger or an app, and the setting on */
#define GP_WIFI_ON        0x02u /* the radio is on */
#define GP_WIFI_CONNECTED 0x04u /* joined a network (it has an address) */
#define GP_WIFI_NET_PASS  0x01u /* WIFI network flags: a password is saved */

/* BMS flags */
#define GP_BMS_PRESENT   0x01u /* heard recently */
#define GP_BMS_BASE_AUTO 0x02u /* base address detected */
/* BMS chg_flags (charger block) */
#define GP_CHG_STATUS    0x01u /* the charger's status (0x18FF50E5) heard recently */
#define GP_CHG_COMMAND   0x02u /* the BMS's command to the charger (0x1806E5F4) heard recently */
/* chg_status bits, as the charger sends them */
#define GP_CHG_S_HW_FAIL   0x01u
#define GP_CHG_S_OVERTEMP  0x02u
#define GP_CHG_S_INPUT     0x04u   /* input voltage wrong: stopped */
#define GP_CHG_S_NO_BATT   0x08u   /* battery not connected / reversed */
#define GP_CHG_S_COMM      0x10u   /* no command from the BMS: stopped */

/* ------------------------------------------------------------- decoded */

typedef struct { uint8_t sig; uint8_t status; float value; } gp_sample_t;
typedef struct { uint8_t sig; uint8_t state; uint32_t period_ms; } gp_sel_t;   /* state: GP_S_OK/NA + GP_S_SUSPENDED */
typedef struct { uint8_t id; uint32_t value; } gp_setting_t;
typedef struct {                                   /* GP_BMS */
    uint8_t  flags, have;                          /* GP_BMS_*; BAT_HAVE_* (which messages were received) */
    uint32_t base, age_ms;                         /* Batrium base address; ms since its last frame */
    float    voltage, current, power;              /* V; A (+ = charge); W (V x A) */
    float    soc, soh, remaining_ah, nominal_ah;
    uint16_t cell_min_mv, cell_max_mv, cell_avg_mv;
    uint8_t  cell_min_no, cell_max_no;
    int8_t   temp_min, temp_max, temp_avg;         /* degC */
    uint8_t  temp_min_no, temp_max_no;
    uint8_t  bypass;                               /* cells in bypass */
    uint8_t  ctrl[6];                              /* control flags: critical, charge, discharge, heat, cool, balance */
    uint16_t hw_version, fw_version;
    uint32_t serial;
    /* appended later (absent from older devices: 0) */
    uint8_t  proto;                                /* 0 unknown, 1 WatchMon CAN v1.4, 2 Native 2.0 */
    uint8_t  have2;                                /* BAT_HAVE2_*: which values exist in this protocol */
    int8_t   shunt_temp, ambient_temp;             /* degC (v1.4) */
    uint16_t min_to_full, min_to_empty;            /* estimates, minutes (v1.4) */
    uint8_t  crit_mon[2];                          /* v1.4: what the critical relay saw */
    uint8_t  warn[3];                              /* v1.4: warning relay (bit 0 on), monitor flags 1, 2 */
    float    supply_v;                             /* WatchMon supply (v1.4) */
    /* appended later: charger (TC / Elcon), on the same bus (absent: 0) */
    uint8_t  chg_flags;                            /* GP_CHG_* */
    uint32_t chg_age_ms;                           /* since its last status; 0xFFFFFFFF never */
    float    chg_v, chg_a;                         /* output V; A (+ = into the battery) */
    uint8_t  chg_status;                           /* GP_CHG_S_* */
    float    chg_max_v, chg_max_a;                 /* what the BMS allows */
    uint8_t  chg_control;                          /* BMS command: 0 charge, 1 stop */
    /* block 3 (since 1.3.2): the 12 V charger (Victron Blue Smart, Instant Readout over BLE) */
    uint8_t  vic_flags;                            /* 1: heard */
    uint32_t vic_age_ms;                           /* since its last advertisement */
    uint8_t  vic_state, vic_error;                 /* Victron charge state / error code */
    float    vic_v, vic_a;                         /* output 1; NAN n/a */
    int8_t   vic_temp;                             /* degC; 127 n/a */
    /* block 4 (since 1.3.4): charger control (the charger on CAN B, commanded by the device) */
    uint8_t  ctl_flags;                            /* GP_CTL_* */
    uint8_t  ctl_why;                              /* why it doesn't charge: GP_CTL_WHY_* */
    uint8_t  ctl_charge_flags;                     /* the Batrium's charge flags byte, raw */
    float    ctl_v, ctl_a;                         /* the command sent to the charger */
    /* block 5 (since 1.5.0): the spoof bursts (charger on CAN A) and the WiFi link */
    uint8_t  ctl_bursts;                           /* spoof bursts sent while this charger is there */
    uint8_t  wifi_flags;                           /* GP_WIFI_* */
    int8_t   wifi_rssi;                            /* dBm, 0 when not connected */
    uint8_t  wifi_slot;                            /* the network joined, 1..3; 0 none */
} gp_bms_t;
#define GP_BMS_V14_BLOCK 17   /* bytes of the appended blocks */
#define GP_BMS_CHG_BLOCK 23
#define GP_BMS_VIC_BLOCK 16
#define GP_BMS_CTL_BLOCK 11
#define GP_BMS_WIFI_BLOCK 4
/* ctl_flags */
#define GP_CTL_BUS_B     0x01u /* the charger is on CAN B: the device commands it */
#define GP_CTL_ALLOWED   0x02u /* the Batrium allows charging */
#define GP_CTL_ON        0x04u /* commanding the charger to charge */
#define GP_CTL_LOW       0x08u /* low-current mode */
#define GP_CTL_SPOOF     0x10u /* telling the Batrium a charger runs (made-up status) */
#define GP_CTL_BATRIUM   0x20u /* the command comes from the Batrium's own TC command */
#define GP_CTL_TEST      0x40u /* a spoof test is running (GP_REQ_CHG_TEST) */
#define GP_CTL_PAUSE     0x80u /* charger on CAN A: pausing between spoof bursts (since 1.5.0) */
/* ctl_why */
#define GP_CTL_WHY_NONE       0   /* charging, or the charger on CAN A */
#define GP_CTL_WHY_NO_BATRIUM 1   /* no Native 2.0 flags and no Batrium command */
#define GP_CTL_WHY_OFF        2   /* the Batrium's charge flags say off */
#define GP_CTL_WHY_NOT_SET    3   /* no voltage / current set */
#define GP_CTL_WHY_STOP       4   /* the Batrium's command says stop */

typedef struct {
    uint8_t type;
    union {
        struct { uint8_t version, n_signals, max_nodes, max_signals, flags;
                 uint32_t uptime_ms; char fw[GP_STR_MAX], board[GP_STR_MAX];
                 /* since 1.3: SHA-256 of the public key the running firmware is signed with
                  * (zero: unsigned) and the running firmware's own SHA-256 */
                 bool has_ids; uint8_t key_digest[32], fw_sha256[32]; } info;
        struct { uint8_t sig, sub, flags, group; uint16_t idx; float scale;
                 char key[GP_STR_MAX], name[GP_STR_MAX], unit[GP_STR_MAX], group_name[GP_STR_MAX]; } signal;
        struct { uint8_t id, flags, id_state, nmt, heard; uint32_t vendor, product, revision, ago_ms;
                 char sw[GP_STR_MAX]; } node;
        struct { uint8_t node; uint32_t resync_ms; uint8_t n; gp_sel_t s[GP_MAX_ITEMS]; uint8_t flags; } selection;
        gp_bms_t bms;
        struct { uint8_t req_id, node, n; gp_sel_t s[GP_MAX_ITEMS]; } view;   /* GP_REQ_VIEW (state unused) */
        struct { uint8_t n; gp_setting_t s[GP_MAX_ITEMS]; } settings;
        struct { uint8_t node; uint32_t t_ms; uint8_t n; gp_sample_t s[GP_MAX_ITEMS]; } samples;
        struct { uint8_t node; uint8_t n; uint16_t id[GP_MAX_ITEMS]; } faults;
        struct { uint8_t node, kind, error_reg; uint16_t fault_id, error_code; uint8_t data[3]; } emcy;
        struct { uint8_t kind, node; } event;
        struct { uint8_t req_id, status; char text[GP_STR_MAX]; } result;
        /* GP_REQ_OTA_DATA; data points into the decoded buffer (valid while it is) */
        struct { uint8_t req_id; uint32_t offset; uint16_t n; const uint8_t *data; } ota;
        /* GP_LAYOUT, GP_REQ_LAYOUT_PUT (req_id unused in LAYOUT); data as in ota */
        struct { uint8_t req_id; uint16_t total, offset, n; const uint8_t *data; } layout;
        struct { uint8_t req_id; char name[GP_STR_MAX]; } name;     /* GP_REQ_NAME */
        struct { uint8_t req_id, slot; char ssid[GP_WIFI_SSID_MAX + 1], pass[GP_WIFI_PASS_MAX + 1]; } wifi_set;
        struct { uint8_t flags, slot; int8_t rssi; uint8_t ip[4]; uint32_t packets, decoded; char status[GP_STR_MAX];
                 uint8_t n; struct { char ssid[GP_WIFI_SSID_MAX + 1]; uint8_t flags; } net[GP_WIFI_NETS]; } wifi;
        /* requests (type >= 0x80); fields used per type:
         *   node: SELECTION, NODE_ADD/DEL, SIG_SET/DEL/CLEAR, MON_RESET, FAULTS, RESYNC
         *   sig: SIG_SET/DEL;  setting: SET;  mask: SUBSCRIBE
         *   value: SIG_SET period ms, SET value, RESYNC ms, OTA_BEGIN image size */
        struct { uint8_t req_id, node, sig, setting, mask; uint32_t value; } req;
    } u;
} gp_msg_t;

/* Encode any message (device message or request). Returns the length, 0 if it
 * doesn't fit in cap or the type is unknown. Strings longer than 255 are cut. */
size_t gp_encode(const gp_msg_t *m, uint8_t *buf, size_t cap);
/* Decode one complete message (device message or request).
 * false: malformed or unknown type. */
bool gp_decode(const uint8_t *msg, size_t len, gp_msg_t *out);

/* --------------------------------------------------------------- encode */

typedef struct {
    uint8_t *buf;
    size_t   cap, len;
    bool     overflow;
} gp_writer_t;

void gp_w_init(gp_writer_t *w, uint8_t *buf, size_t cap);
void gp_w_u8(gp_writer_t *w, uint8_t v);
void gp_w_u16(gp_writer_t *w, uint16_t v);
void gp_w_u32(gp_writer_t *w, uint32_t v);
void gp_w_f32(gp_writer_t *w, float v);
void gp_w_str(gp_writer_t *w, const char *s);         /* u8 length + bytes, cut at 255 */
/* length of the message, 0 if it overflowed */
size_t gp_w_done(const gp_writer_t *w);

/* Requests (client side). Return the length, 0 if buf is too small (>= 8 is enough). */
size_t gp_req(uint8_t *buf, size_t cap, uint8_t type, uint8_t req_id);                       /* no payload  */
size_t gp_req_node(uint8_t *buf, size_t cap, uint8_t type, uint8_t req_id, uint8_t node);    /* u8 node     */
size_t gp_req_sig_set(uint8_t *buf, size_t cap, uint8_t req_id, uint8_t node, uint8_t sig, uint32_t period_ms);
size_t gp_req_sig_del(uint8_t *buf, size_t cap, uint8_t req_id, uint8_t node, uint8_t sig);
size_t gp_req_set(uint8_t *buf, size_t cap, uint8_t req_id, uint8_t setting, uint32_t value);
size_t gp_req_resync(uint8_t *buf, size_t cap, uint8_t req_id, uint8_t node, uint32_t ms);
size_t gp_req_subscribe(uint8_t *buf, size_t cap, uint8_t req_id, uint8_t mask);

/* ------------------------------------------------------------ fragments */

#define GP_F_FIRST 0x40u
#define GP_F_FINAL 0x80u
#define GP_F_SEQ   0x3Fu

/* Split msg into fragments of at most frag_max bytes (header included, >= 2).
 * emit() gets each fragment; return false from it to stop. *seq is the running
 * sequence counter of this direction. Returns false if stopped. */
typedef bool (*gp_emit_fn)(void *user, const uint8_t *frag, size_t len);
bool gp_fragment(const uint8_t *msg, size_t len, size_t frag_max, uint8_t *seq,
                 gp_emit_fn emit, void *user);

typedef struct {
    uint8_t buf[GP_MAX_MSG];
    size_t  len;
    bool    active;
    uint8_t next_seq;
    bool    seq_known;
    uint32_t dropped;      /* messages lost to gaps / overflow */
} gp_reasm_t;

void gp_reasm_init(gp_reasm_t *r);
/* Feed one fragment. Returns the message length when this fragment completes
 * a message (in r->buf), 0 otherwise. */
size_t gp_reasm_feed(gp_reasm_t *r, const uint8_t *frag, size_t len);

const char *gp_status_text(uint8_t status);

#ifdef __cplusplus
}
#endif
