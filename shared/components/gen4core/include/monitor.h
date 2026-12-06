/*
 * monitor.h -- polling of one node's signals, each at its own period, asynchronous.
 *
 * Every selected signal has its own period. When it is due (and its previous read
 * has finished), one SDO read is queued. Reads that are due at the same moment
 * form a batch; when a batch is complete, on_batch() is called and the samples
 * read in it have `fresh` set. Signals whose period can't be met (still being read
 * when due again) count as `late`.
 *
 * Signals the controller doesn't have:
 *   - an abort "object / sub-index does not exist" (or "write only") marks the
 *     signal UNSUPPORTED on this node. It is reported once (fresh, err = ABORT)
 *     and then not read again until monitor_reset(m, true) (new identification);
 *   - max_fails failures in a row (timeouts, other aborts; default
 *     MONITOR_MAX_FAILS_DEFAULT) mark it SUSPENDED: it is then read only once
 *     every retry_ms (default MONITOR_RETRY_MS_DEFAULT), so a signal
 *     that never answers doesn't cost a timeout every period. A good read makes it
 *     OK again.
 * A timeout also drops the rest of the batch: if the node is gone, that costs one
 * timeout per batch until the bus layer sees the node offline and stops calling
 * monitor_tick.
 *
 * Two sets of signals:
 *   stored selection  monitor_add / remove / clear: the configuration, saved by the
 *                     application (period_ms > 0)
 *   view              monitor_view / monitor_view_end: a temporary set with its own
 *                     periods, e.g. while a client shows a details screen. While a view
 *                     is active only its signals are polled (an empty view pauses the
 *                     node); the stored selection is kept and comes back at the end.
 *                     A view is never saved.
 *
 * Whether the node is there is not the monitor's business: the bus layer
 * (gen4_link) calls monitor_tick only while the node is online and identified.
 *
 * monitor_add/remove/clear may be called from any task (they take the CAN lock);
 * monitor_tick, monitor_reset, monitor_set_revision and the callbacks belong to
 * the CAN task.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "gen4_signals.h"
#include "sdo.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MONITOR_MAX_SIGNALS 48     /* >= the signal table: stored + view always fit */
#define MONITOR_MAX_FAILS_DEFAULT 3u
#define MONITOR_RETRY_MS_DEFAULT  30000u

typedef enum {
    MON_SIG_OK = 0,
    MON_SIG_UNSUPPORTED,     /* the controller doesn't have this object */
    MON_SIG_SUSPENDED,       /* failed max_fails times in a row */
} monitor_sig_state_t;

struct monitor;
typedef void (*monitor_batch_cb)(void *user, struct monitor *m);

typedef struct {
    /* configuration (under the CAN lock) */
    bool                 used;       /* in the stored selection or in the view */
    const gen4_signal_t *sig;
    uint32_t             period_ms;  /* stored selection period, 0 = not stored */
    uint32_t             view_ms;    /* view period, 0 = not in the view */
    /* state (CAN task) */
    float     scale;        /* for this node's firmware (gen4_signal_scale) */
    uint8_t   state;        /* monitor_sig_state_t */
    uint8_t   fails;        /* failures in a row */
    uint32_t  t_next;
    bool      in_flight;
    bool      fresh;        /* read in the batch being reported */
    int64_t   raw;
    float     value;
    int       err;          /* SDO_OK, or SDO_ERR_* of the last read */
    uint32_t  abort_code;
    uint32_t  t_ms;         /* when it was last read */
    uint32_t  reads, late;
    uint32_t  pdo;          /* values taken from a PDO (see pdo.h) */
    uint32_t  t_pdo;        /* when the last one came */
    struct monitor *m;
} monitor_item_t;

typedef struct monitor {
    sdo_engine_t   *sdo;
    monitor_item_t  it[MONITOR_MAX_SIGNALS];

    volatile bool   running;         /* false = paused (mon stop)        */
    volatile bool   view;            /* a view replaces the stored selection */
    volatile uint8_t  max_fails;     /* failures in a row before SUSPENDED */
    volatile uint32_t retry_ms;      /* read interval while SUSPENDED      */
    uint32_t        od_revision;     /* 0x1018,3 of the node, 0 = unknown */
    uint8_t         outstanding;     /* reads queued or in progress      */
    uint32_t        t_report;        /* last on_batch                    */
    uint32_t        batches;
    bool            pdo_fresh;       /* PDO values not reported yet */

    monitor_batch_cb on_batch;
    void            *user;
} monitor_t;

void monitor_init(monitor_t *m, sdo_engine_t *sdo, monitor_batch_cb on_batch, void *user);
/* Add a signal with its period, or change the period if already selected.
 * 0 ok, -1 full / bad argument. */
int  monitor_add(monitor_t *m, const gen4_signal_t *sig, uint32_t period_ms);
int  monitor_remove(monitor_t *m, const gen4_signal_t *sig);   /* 0 ok, -1 not selected */
void monitor_clear(monitor_t *m);
size_t monitor_count(monitor_t *m);           /* stored selection */
size_t monitor_active_count(monitor_t *m);    /* polled now (view or stored) */

/* Any task. Poll only these signals at these periods until monitor_view_end
 * (n = 0: poll nothing). Returns 0, or -1 for a bad argument. */
int  monitor_view(monitor_t *m, const gen4_signal_t *const *sigs, const uint32_t *periods_ms, size_t n);
void monitor_view_end(monitor_t *m);
/* Period the item is polled at now, 0 = not polled. */
uint32_t monitor_item_period(const monitor_t *m, const monitor_item_t *p);
void monitor_start(monitor_t *m);
void monitor_stop(monitor_t *m);

/* CAN task. The node's firmware revision: rescales the signals. */
void monitor_set_revision(monitor_t *m, uint32_t od_revision);
/* CAN task. Node (re)connected: everything due now, failure counts cleared.
 * forget_unsupported: also retry UNSUPPORTED signals (node re-identified). */
void monitor_reset(monitor_t *m, bool forget_unsupported);
/* CAN task: queue reads that are due. Only while the node is online. */
void monitor_tick(monitor_t *m);

/* CAN task: a value of object idx,sub arrived in a PDO: raw_bits are the mapped bits
 * (bits wide, as received). Every polled signal on that object takes it (signed
 * signals sign-extended), and is not read again for max(its period, hold_ms).
 * Reported to on_batch at most every MONITOR_PDO_REPORT_MS. Returns how many signals took it. */
#define MONITOR_PDO_REPORT_MS 100u
int  monitor_feed(monitor_t *m, uint16_t idx, uint8_t sub, uint64_t raw_bits, uint8_t bits, uint32_t hold_ms);

#ifdef __cplusplus
}
#endif
