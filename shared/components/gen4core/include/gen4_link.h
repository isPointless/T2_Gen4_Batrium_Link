/*
 * gen4_link.h -- a CAN bus with Gen4 controllers: discovery, identification,
 * per-node polling, EMCY and faults.
 *
 * Discovery (passive, nothing is sent for it):
 *   every node ID heard on the bus is listed in bus->seen[]. A node is heard by its
 *   heartbeat / boot-up (0x700 + id), its EMCY (0x80 + id) or an SDO response
 *   (0x580 + id). Gen4 sends a heartbeat every 500 ms by default (0x1017).
 *
 * Identification (reads only, once per node):
 *   each node that is heard is identified once through a shared "scout" SDO
 *   channel: 0x1018,1 vendor, 0x1018,2 product code, 0x1018,3 revision, 0x100A
 *   software version. It is a Gen4 when vendor == 0x1E and the top byte of the
 *   product code is 0x07 (0x07AAVVSS: AA = application, e.g. 01 induction FV
 *   (0703.xxxx), 05 PMAC (0705.xxxx), 06 induction slip (0706.xxxx)). The device
 *   name (0x1008) is not used: older firmware doesn't put a vendor name in it.
 *   A node that is not a Gen4 is never read again until it sends a new boot-up.
 *   A node that doesn't answer is tried ident_tries times in all (retries after
 *   2 s, 10 s, 30 s, 60 s, then every 5 min), then given up until it sends a boot-up.
 *
 * Configured nodes (gen4_bus_add_node) have their own SDO engine, monitor and
 * fault set. A configured node is online while it is heard (within alive_ms) and
 * identified as a Gen4; only then are its signals polled. While a configured node
 * isn't heard but the bus is active, it is probed (0x1001) every probe_ms (0 = never);
 * on a silent bus nothing is sent at all. When a node comes online its active-fault
 * list is read from 0x5300 (fault_list_auto; that writes the list index 0x5300,2).
 *
 * Start-up hold (gen4_bus_hold): for a while after power-up or wake-up the
 * controllers may still be starting. During the hold the bus is only listened to:
 * nodes are heard, but nothing is identified, probed, polled or read automatically.
 * Requests submitted directly (console reads) still run. GEN4_EVT_READY marks
 * the end of the hold. The same wait applies to one controller after its boot-up
 * message (its key switched on while the bus runs): node_boot_ms, then it is identified.
 *
 * Own SDO server (auto_server, default on): after identifying a configured node, its
 * SDO servers 2..4 (0x1201..0x1203, readable without login) are read through the
 * default server. A server with valid 11-bit COB-IDs is used only after it answers a
 * read of the node's serial number (0x1018,4) with the same value; otherwise the node
 * stays on the default server. Two configured nodes with the same COB-IDs both stay on
 * the default server. This is repeated at every identification (so after each boot-up);
 * nothing is written. A channel set with gen4_node_set_sdo_channel() or
 * gen4_node_default_channel() is left alone until gen4_node_auto_channel().
 * GEN4_EVT_CHANNEL reports the choice.
 *
 * Yielding to another SDO client (yield_ms > 0): a Gen4 drops requests and aborts
 * transfers when two clients overlap on one server. So an SDO request that the core
 * didn't send itself pauses what shares its channel:
 *   - on a default server (0x601..0x67F): identification and every node polled through
 *     its default server (DVT connected);
 *   - on a configured node's own server: that node.
 * Transfers are given up without sending anything more, until no such request has been
 * seen for yield_ms. A node with its own server keeps being polled while DVT works.
 * The bus is still listened to. GEN4_EVT_PAUSED / GEN4_EVT_RESUMED report it per node.
 * The platform must not feed the core its own transmissions back. The core can't tell
 * DVT from any other SDO client: if something on the bus uses SDO all the time (a
 * vehicle master, say), what shares that channel stays paused.
 *
 * The settings in gen4_bus_t (timeouts, probe_ms, ...) may be changed from any task;
 * gen4_cfg_apply() sets them all.
 *
 * The CAN task calls gen4_bus_on_frame() for every received frame and
 * gen4_bus_tick() every few milliseconds. Events arrive in the event callback, in
 * the CAN task; keep it short (copy, hand over to another task).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "can_if.h"
#include "emcy.h"
#include "gen4.h"
#include "monitor.h"
#include "pdo.h"
#include "sdo.h"

#ifdef __cplusplus
extern "C" {
#endif

#define GEN4_MAX_NODES           8
#define GEN4_SDO_TIMEOUT_DEFAULT 50u      /* ms, per request/response */
#define GEN4_ALIVE_DEFAULT       1500u    /* ms without a frame before a node is offline */
#define GEN4_PROBE_DEFAULT       2000u    /* ms between probes of an absent configured node */
#define GEN4_IDENT_TRIES_DEFAULT 6u       /* identification attempts of a silent node   */
#define GEN4_VENDOR_ID           0x0000001Eu
#define GEN4_HAS_YIELD           1
#define GEN4_HAS_AUTO_SERVER     1
#define GEN4_YIELD_DEFAULT       5000u    /* ms of quiet from other SDO clients before resuming */

/* how a node was heard (gen4_seen_t.src) */
#define GEN4_SEEN_HEARTBEAT 0x01u
#define GEN4_SEEN_EMCY      0x02u
#define GEN4_SEEN_SDO       0x04u

typedef enum {
    GEN4_ID_UNKNOWN = 0,     /* not identified yet               */
    GEN4_ID_BUSY,            /* being identified                 */
    GEN4_ID_GEN4,            /* vendor 0x1E, product 0x07xxxxxx   */
    GEN4_ID_OTHER,           /* answered, but not a Gen4          */
    GEN4_ID_NO_ANSWER,       /* no identity read: no answer, or aborts while it starts (retried) */
} gen4_id_state_t;

typedef struct {
    bool     seen;
    uint8_t  src;            /* GEN4_SEEN_* bits, ever          */
    uint8_t  nmt;            /* state from the last heartbeat, 0xFF = none */
    uint8_t  id_state;       /* gen4_id_state_t                  */
    uint8_t  id_fails;
    bool     boot_again;     /* a boot-up came while it was being identified: once more after */
    uint32_t t_first, t_last, t_heartbeat;
    uint32_t t_id_next;
    uint32_t vendor, product, revision;
    char     sw[24];
} gen4_seen_t;

struct gen4_bus;

typedef struct gen4_node {
    struct gen4_bus *bus;
    volatile bool    used;
    volatile bool    remove_req;
    uint8_t          id;

    sdo_engine_t     sdo;
    monitor_t        mon;

    gen4_fault_set_t faults;
    bool             faults_valid;
    gen4_faultlist_op_t faults_op;
    bool             faults_busy;
    volatile bool    faults_req;
    volatile uint32_t fault_resync_ms;
    uint32_t         t_faults;

    bool             online, online_known;
    uint32_t         t_probe;
    bool             probe_busy;
    volatile bool    mon_reset_req;    /* gen4_node_reset_monitor() */

    /* SDO channel */
    uint8_t          server;           /* SDO server found and in use: 2..4, 0 = none */
    volatile bool    chan_manual;      /* channel set by hand: not changed automatically */
    volatile bool    reident_req;      /* gen4_node_auto_channel() */
    bool             srv_known;        /* srv_cfg has been read */
    uint32_t         srv_cfg[3][2];    /* its 0x1201..0x1203, sub 1 and 2 */

    /* transmit PDOs (pdo.h): read when it comes online */
    gen4_pdo_set_t   pdo;

    /* yielding to other SDO clients */
    bool             yielding;         /* paused now */
    bool             own_busy;         /* another client on this node's own server */
    uint32_t         t_own_busy;
} gen4_node_t;

typedef enum {
    GEN4_EVT_ONLINE,     /* configured node heard and identified as Gen4   */
    GEN4_EVT_OFFLINE,    /* configured node no longer heard                 */
    GEN4_EVT_EMCY,       /* ev.emcy (node NULL when not configured)         */
    GEN4_EVT_FAULTS,     /* ev.node->faults changed                         */
    GEN4_EVT_MONITOR,    /* ev.node->mon: samples with `fresh` were read    */
    GEN4_EVT_SEEN,       /* ev.seen: a node ID was heard for the first time */
    GEN4_EVT_IDENT,      /* ev.seen: identification finished (id_state)     */
    GEN4_EVT_READY,      /* start-up hold is over: identification and polling start */
    GEN4_EVT_PDO,        /* ev.node: its TPDO set-up has been read (node->pdo)          */
    GEN4_EVT_PAUSED,     /* ev.node: another SDO client on its channel, not polled   */
    GEN4_EVT_RESUMED,    /* ev.node: it has been quiet for yield_ms                   */
    GEN4_EVT_CHANNEL,    /* ev.node: SDO channel chosen (node->server, 0 = default)   */
} gen4_evt_type_t;

typedef struct {
    gen4_evt_type_t    type;
    uint32_t           t_ms;
    uint8_t            node_id;
    gen4_node_t       *node;      /* configured node, or NULL */
    const gen4_emcy_t *emcy;
    const gen4_seen_t *seen;
} gen4_event_t;

typedef void (*gen4_event_cb)(void *user, const gen4_event_t *ev);

typedef struct gen4_bus {
    const can_if_t *can;
    gen4_node_t     nodes[GEN4_MAX_NODES];
    gen4_event_cb   cb;
    void           *user;

    gen4_seen_t     seen[128];         /* index = node ID (0 unused) */

    /* identification channel, one node at a time */
    sdo_engine_t    scout;
    uint8_t         scout_id;          /* 0 = idle */
    uint8_t         scout_left;        /* reads still outstanding */
    bool            scout_timeout;
    uint32_t        scout_vendor, scout_product, scout_rev;
    bool            scout_has_vendor, scout_has_product;
    char            scout_sw[24];

    volatile uint32_t sdo_timeout_ms;
    volatile uint32_t alive_ms;
    volatile uint32_t probe_ms;        /* 0 = don't probe absent nodes */
    volatile uint8_t  ident_tries;
    volatile uint32_t node_boot_ms;    /* after a node's boot-up: wait this long before identifying it */
    volatile bool     fault_list_auto; /* read 0x5300 when a node comes online */
    volatile uint8_t  use_pdo;         /* 1: read TPDO set-ups, take values from PDOs that arrive (pdo.h) */
    volatile uint8_t  max_fails;       /* -> every node's monitor */
    volatile uint32_t retry_ms;        /* -> every node's monitor */
    uint32_t        t_rx_any;          /* last frame of any kind, 0 = none since start */
    volatile bool     holding;         /* start-up hold active */
    volatile bool     silent;          /* gen4_bus_set_silent */
    volatile uint32_t t_hold_end;
    uint32_t        rx_frames;
    volatile uint32_t yield_ms;        /* pause while others use SDO; 0 = never */
    volatile bool     yielding;        /* another client is on a default server */
    uint32_t          t_foreign;       /* its last request */
    uint32_t          pauses, foreign_requests;

    volatile bool     auto_server;     /* use a configured SDO server 2..4 when it answers */
    uint8_t           scout_phase;     /* identify, read server settings, try a server */
    uint8_t           scout_cand;      /* server being tried: index 0..2 = server 2..4 */
    uint32_t          scout_serial;
    uint32_t          scout_cob[3][2]; /* 0x1201..0x1203, sub 1 and 2 */
} gen4_bus_t;

void gen4_bus_init(gen4_bus_t *b, const can_if_t *can, gen4_event_cb cb, void *user);

/* Add a node (any task); returns the existing one if already added, NULL if full. */
gen4_node_t *gen4_bus_add_node(gen4_bus_t *b, uint8_t id);
/* Remove a node (any task); finished by the CAN task once its transfers are done. */
void gen4_bus_remove_node(gen4_bus_t *b, uint8_t id);
gen4_node_t *gen4_bus_node(gen4_bus_t *b, uint8_t id);

/* SDO timeout for all nodes and the scout (any task). */
void gen4_bus_set_sdo_timeout(gen4_bus_t *b, uint32_t ms);

/* Is this node ID heard (within alive_ms)? */
bool gen4_bus_alive(const gen4_bus_t *b, uint8_t id);

/* Use another SDO channel for this node (e.g. server 2 after gen4_sdo_server_setup),
 * or the default one again with gen4_node_default_channel(). */
void gen4_node_set_sdo_channel(gen4_node_t *n, uint16_t cob_req, uint16_t cob_resp);
void gen4_node_default_channel(gen4_node_t *n);
/* Back to choosing automatically (any task): the node is identified again. */
void gen4_node_auto_channel(gen4_node_t *n);
void gen4_node_refresh_faults(gen4_node_t *n);
/* Start polling this node afresh (any task): signals marked n/a or suspended are
 * tried again, read and late counters cleared, everything due at once. */
void gen4_node_reset_monitor(gen4_node_t *n);

/* Listen only for ms milliseconds from now (any task; 0 = end the hold now). */
void gen4_bus_hold(gen4_bus_t *b, uint32_t ms);
/* Remaining hold in ms, 0 when not holding. */
uint32_t gen4_bus_hold_left(const gen4_bus_t *b);
/* Silent (e.g. while nobody receives the data): nothing is identified, probed, polled
 * or read automatically; queued automatic requests are dropped, a transfer already
 * on the bus finishes. Frames are still received (heartbeats, EMCY, boot-ups), and
 * requests with tags >= GEN4_TAG_USER (console) still run. Call from the CAN task. */
void gen4_bus_set_silent(gen4_bus_t *b, bool on);

/* CAN task */
void gen4_bus_on_frame(gen4_bus_t *b, const can_frame_t *f);
void gen4_bus_tick(gen4_bus_t *b);

const char *gen4_id_state_name(uint8_t id_state);

#ifdef __cplusplus
}
#endif
