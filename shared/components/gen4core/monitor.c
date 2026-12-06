/*
 * monitor.c -- per-signal-period polling of one node. See monitor.h.
 */
#include "monitor.h"
#include "gen4.h"
#include <string.h>

static uint32_t now(const monitor_t *m) { return m->sdo->can->now_ms(m->sdo->can->ctx); }
static void lock(monitor_t *m)   { if (m->sdo->can->lock)   m->sdo->can->lock(m->sdo->can->ctx); }
static void unlock(monitor_t *m) { if (m->sdo->can->unlock) m->sdo->can->unlock(m->sdo->can->ctx); }
static bool due(uint32_t t, uint32_t at) { return (int32_t)(t - at) >= 0; }

void monitor_init(monitor_t *m, sdo_engine_t *sdo, monitor_batch_cb on_batch, void *user)
{
    memset(m, 0, sizeof(*m));
    m->sdo = sdo;
    m->on_batch = on_batch;
    m->user = user;
    m->running = true;
    m->max_fails = MONITOR_MAX_FAILS_DEFAULT;
    m->retry_ms = MONITOR_RETRY_MS_DEFAULT;
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) m->it[i].m = m;
}

uint32_t monitor_item_period(const monitor_t *m, const monitor_item_t *p)
{
    if (!p->used) return 0;
    return m->view ? p->view_ms : p->period_ms;
}

/* item for sig, or a new one (lock held). NULL when full. */
static monitor_item_t *item_for(monitor_t *m, const gen4_signal_t *sig)
{
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++)
        if (m->it[i].used && m->it[i].sig == sig) return &m->it[i];
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) {
        monitor_item_t *p = &m->it[i];
        if (!p->used && !p->in_flight) {                          /* a slot no callback refers to */
            p->sig = sig;
            p->period_ms = 0;
            p->view_ms = 0;
            p->scale = gen4_signal_scale(sig, m->od_revision);
            p->state = MON_SIG_OK;
            p->fails = 0;
            p->t_next = now(m);
            p->fresh = false;
            p->err = SDO_ERR_CANCELLED;                           /* not read yet */
            p->reads = p->late = 0;
            p->used = true;
            return p;
        }
    }
    return NULL;
}

/* drop items in neither set (lock held) */
static void tidy(monitor_t *m)
{
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++)
        if (m->it[i].period_ms == 0 && m->it[i].view_ms == 0) m->it[i].used = false;
}

int monitor_add(monitor_t *m, const gen4_signal_t *sig, uint32_t period_ms)
{
    if (!sig || period_ms == 0) return -1;
    lock(m);
    monitor_item_t *p = item_for(m, sig);
    if (p) {
        if (p->period_ms == 0 && !m->view) p->t_next = now(m);   /* newly polled: due now */
        p->period_ms = period_ms;
    }
    unlock(m);
    return p ? 0 : -1;
}

int monitor_remove(monitor_t *m, const gen4_signal_t *sig)
{
    int rc = -1;
    lock(m);
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) {
        if (m->it[i].used && m->it[i].sig == sig && m->it[i].period_ms) { m->it[i].period_ms = 0; rc = 0; }
    }
    tidy(m);
    unlock(m);
    return rc;
}

void monitor_clear(monitor_t *m)
{
    lock(m);
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) m->it[i].period_ms = 0;
    tidy(m);
    unlock(m);
}

size_t monitor_count(monitor_t *m)
{
    size_t n = 0;
    lock(m);
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) if (m->it[i].used && m->it[i].period_ms) n++;
    unlock(m);
    return n;
}

size_t monitor_active_count(monitor_t *m)
{
    size_t n = 0;
    lock(m);
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) if (monitor_item_period(m, &m->it[i])) n++;
    unlock(m);
    return n;
}

int monitor_view(monitor_t *m, const gen4_signal_t *const *sigs, const uint32_t *periods_ms, size_t n)
{
    for (size_t k = 0; k < n; k++) if (!sigs[k] || periods_ms[k] == 0) return -1;
    uint32_t t = now(m);
    lock(m);
    uint32_t old[MONITOR_MAX_SIGNALS];
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) {
        old[i] = monitor_item_period(m, &m->it[i]);
        m->it[i].view_ms = 0;
    }
    int rc = 0;
    for (size_t k = 0; k < n; k++) {
        monitor_item_t *p = item_for(m, sigs[k]);
        if (!p) { rc = -1; break; }
        p->view_ms = periods_ms[k];
    }
    m->view = true;
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) {           /* newly polled, or faster: due now */
        monitor_item_t *p = &m->it[i];
        if (p->used && p->view_ms && (old[i] == 0 || p->view_ms < old[i])) p->t_next = t;
    }
    tidy(m);
    unlock(m);
    return rc;
}

void monitor_view_end(monitor_t *m)
{
    uint32_t t = now(m);
    lock(m);
    if (m->view) {
        for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) {
            monitor_item_t *p = &m->it[i];
            if (p->used && p->period_ms && p->view_ms == 0) p->t_next = t;   /* was paused by the view */
            p->view_ms = 0;
        }
        m->view = false;
        tidy(m);
    }
    unlock(m);
}

void monitor_start(monitor_t *m) { m->running = true; }
void monitor_stop(monitor_t *m)  { m->running = false; }

void monitor_set_revision(monitor_t *m, uint32_t od_revision)
{
    lock(m);
    m->od_revision = od_revision;
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++)
        if (m->it[i].sig) m->it[i].scale = gen4_signal_scale(m->it[i].sig, od_revision);
    unlock(m);
}

void monitor_reset(monitor_t *m, bool forget_unsupported)
{
    uint32_t t = now(m);
    lock(m);
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) {
        monitor_item_t *p = &m->it[i];
        if (p->state == MON_SIG_SUSPENDED || (forget_unsupported && p->state == MON_SIG_UNSUPPORTED))
            p->state = MON_SIG_OK;
        p->fails = 0;
        p->t_next = t;
    }
    unlock(m);
}

#define REPORT_MAX_MS 250u   /* report at least this often, even if reads keep overlapping */

static void finish_batch(monitor_t *m)
{
    m->t_report = now(m);
    bool any = false;
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS && !any; i++) any = m->it[i].fresh;
    if (!any) return;                                            /* nothing new to report */
    m->batches++;
    if (m->on_batch) m->on_batch(m->user, m);
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) m->it[i].fresh = false;
}

/* aborts meaning "this controller doesn't have it": don't ask again */
static bool not_supported(uint32_t abort_code)
{
    return abort_code == 0x06020000u      /* object does not exist      */
        || abort_code == 0x06090011u      /* sub-index does not exist   */
        || abort_code == 0x06010001u      /* write only                 */
        || abort_code == 0x06010000u;     /* unsupported access         */
}

static void item_cb(void *user, const sdo_result_t *r)
{
    monitor_item_t *p = (monitor_item_t *)user;
    monitor_t *m = p->m;

    p->in_flight = false;
    if (m->outstanding) m->outstanding--;

    if (p->used && r->err != SDO_ERR_CANCELLED) {
        int64_t raw = 0;
        int err = r->err;
        if (err == SDO_OK) err = sdo_result_int(r, p->sig->is_signed, &raw);
        p->err = err;
        p->abort_code = r->abort_code;
        p->t_ms = now(m);
        p->reads++;
        p->fresh = true;
        if (err == SDO_OK) {
            p->raw = raw;
            p->value = (float)raw * p->scale;
            if (p->state == MON_SIG_SUSPENDED) p->t_next = p->t_ms + monitor_item_period(m, p);   /* back to its rate */
            p->state = MON_SIG_OK;
            p->fails = 0;
        } else if (err == SDO_ERR_ABORT && not_supported(r->abort_code)) {
            p->state = MON_SIG_UNSUPPORTED;
        } else if (++p->fails >= (m->max_fails ? m->max_fails : 1u)) {
            p->state = MON_SIG_SUSPENDED;
            p->t_next = p->t_ms + m->retry_ms;
        }
    }

    if (r->err == SDO_ERR_TIMEOUT || r->err == SDO_ERR_CAN)
        (void)sdo_cancel(m->sdo, GEN4_TAG_MONITOR);              /* the rest of this batch */
    if (m->outstanding == 0 || due(now(m), m->t_report + REPORT_MAX_MS)) finish_batch(m);
}

int monitor_feed(monitor_t *m, uint16_t idx, uint8_t sub, uint64_t raw_bits, uint8_t bits, uint32_t hold_ms)
{
    if (!m->running) return 0;
    uint32_t t = now(m);
    int n = 0;
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) {
        monitor_item_t *p = &m->it[i];
        uint32_t period = monitor_item_period(m, p);
        if (!period || p->sig->idx != idx || p->sig->sub != sub) continue;
        int64_t raw = (int64_t)raw_bits;
        if (p->sig->is_signed && bits && bits < 64 && (raw_bits & (1ULL << (bits - 1)))) raw = (int64_t)(raw_bits | (~0ULL << bits));
        p->raw = raw;
        p->value = (float)raw * p->scale;
        p->err = SDO_OK;
        p->abort_code = 0;
        p->state = MON_SIG_OK;
        p->fails = 0;
        p->t_ms = t;
        p->t_pdo = t;
        p->pdo++;
        p->fresh = true;
        if (!p->in_flight) p->t_next = t + (hold_ms > period ? hold_ms : period);
        n++;
    }
    if (n) {
        m->pdo_fresh = true;
        if (m->outstanding == 0 && due(t, m->t_report + MONITOR_PDO_REPORT_MS)) { finish_batch(m); m->pdo_fresh = false; }
    }
    return n;
}

void monitor_tick(monitor_t *m)
{
    if (!m->running) return;
    uint32_t t = now(m);
    if (m->pdo_fresh && m->outstanding == 0 && due(t, m->t_report + MONITOR_PDO_REPORT_MS)) {
        finish_batch(m);                                         /* PDO values held back */
        m->pdo_fresh = false;
    }
    monitor_item_t *batch[MONITOR_MAX_SIGNALS];
    size_t nb = 0;

    lock(m);
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) {
        monitor_item_t *p = &m->it[i];
        uint32_t active = monitor_item_period(m, p);
        if (!active || p->state == MON_SIG_UNSUPPORTED || !due(t, p->t_next)) continue;
        if (p->in_flight) { p->late++; continue; }
        batch[nb++] = p;
        uint32_t period = p->state == MON_SIG_SUSPENDED ? m->retry_ms : active;
        p->t_next += period;
        if (due(t, p->t_next)) p->t_next = t + period;            /* fell behind: don't burst */
    }
    for (size_t i = 0; i < nb; i++) batch[i]->in_flight = true;
    unlock(m);

    if (nb == 0) return;
    bool was_idle = m->outstanding == 0;
    m->outstanding = (uint8_t)(m->outstanding + nb);
    for (size_t i = 0; i < nb; i++) {
        monitor_item_t *p = batch[i];
        if (sdo_read(m->sdo, p->sig->idx, p->sig->sub, GEN4_TAG_MONITOR, item_cb, p) != SDO_OK) {
            p->in_flight = false;
            p->err = SDO_ERR_QUEUE;
            m->outstanding--;
        }
    }
    if (was_idle && m->outstanding == 0) finish_batch(m);    /* nothing could be queued */
}
