/*
 * sim_test.c -- host test of the portable core (components/gen4core) against
 * simulated Gen4 controllers on a simulated CAN bus with a virtual clock.
 *
 * Build and run (any C99 compiler), from the project root:
 *   cc -std=c99 -Wall -Wextra -Icomponents/gen4core/include tests/host/sim_test.c
 *      components/gen4core/[all .c files] -lm -o sim_test && ./sim_test
 * macOS / Linux: tests/host/run.sh. Windows: tests/host/run.ps1 (uses Zig's clang).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "emcy.h"
#include "gen4.h"
#include "gen4_faults.h"
#include "gen4_safety.h"
#include "gen4_cfg.h"
#include "gen4_link.h"
#include "gen4_signals.h"
#include "monitor.h"
#include "sdo.h"

/* ------------------------------------------------------------------ harness */

static int g_checks, g_fails;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t g_now;                 /* virtual milliseconds */
static uint32_t g_frames_on_bus[0x800];

/* ---------------------------------------------------------- simulated Gen4s */

#define PASSWORD 0x1234
#define SIM_NODES 6          /* 1, 2: configured Gen4; 3: Gen4 not configured; 4: Gen4 without heartbeat;
                                5: other product of the same vendor; 6: other vendor, Gen4-like product code */

typedef struct { uint16_t idx; uint8_t sub; uint8_t len; uint8_t data[40]; bool wo; bool ro; bool silent; } od_entry_t;

typedef struct {               /* one SDO server channel's transfer state */
    int mode;                  /* 0 idle, 1 segmented upload, 2 segmented download */
    od_entry_t *cur;
    uint8_t buf[64];
    size_t len, off;
    uint8_t toggle;
} srv_state_t;

typedef struct {
    uint8_t  id;
    od_entry_t od[64];
    int      od_n;
    bool     unplugged;
    bool     no_heartbeat;
    uint32_t t_hb;
    uint32_t sdo_requests;     /* frames received on the default server */
    uint32_t latency, extra_delay_once;
    uint8_t  level;
    uint16_t fault_index, event_id;
    uint16_t active[8];
    int      n_active;
    uint32_t srv_cob[4][2];    /* server 1..4: [rx req, tx resp], bit 31 = invalid */
    srv_state_t st[4];
    int      srv_dead;         /* server index 1..3 configured but not answering, 0 = none */
    uint16_t pdo_ms;           /* TPDO1 (if configured) sent every ... ms; 0 = not sent */
    uint32_t t_pdo;
    uint32_t reads_606c;       /* SDO reads of the speed (0x606C) */
    uint32_t t_starting_until; /* still starting: every SDO request is aborted until then */
} sim_node_t;

static sim_node_t sims[SIM_NODES];

typedef struct { can_frame_t f; uint32_t due; } pending_t;
static pending_t outq[512];
static int outq_n;

static void sim_emit(const can_frame_t *f, uint32_t delay)
{
    if (outq_n < 512) { outq[outq_n].f = *f; outq[outq_n].due = g_now + delay; outq_n++; }
}

static od_entry_t *od_find(sim_node_t *s, uint16_t idx, uint8_t sub, bool *idx_exists)
{
    *idx_exists = false;
    for (int i = 0; i < s->od_n; i++) {
        if (s->od[i].idx == idx) { *idx_exists = true; if (s->od[i].sub == sub) return &s->od[i]; }
    }
    return NULL;
}

static void od_set(sim_node_t *s, uint16_t idx, uint8_t sub, const void *data, uint8_t len, bool ro, bool wo)
{
    od_entry_t *e = NULL;
    for (int i = 0; i < s->od_n && !e; i++) if (s->od[i].idx == idx && s->od[i].sub == sub) e = &s->od[i];   /* change it */
    if (!e) e = &s->od[s->od_n++];
    memset(e, 0, sizeof(*e));
    e->idx = idx; e->sub = sub; e->len = len; e->ro = ro; e->wo = wo;
    memcpy(e->data, data, len);
}
static void od_u(sim_node_t *s, uint16_t idx, uint8_t sub, uint32_t v, uint8_t len, bool ro)
{
    uint8_t d[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    od_set(s, idx, sub, d, len, ro, false);
}
static void od_str(sim_node_t *s, uint16_t idx, uint8_t sub, const char *str)
{
    od_set(s, idx, sub, str, (uint8_t)strlen(str), true, false);
}

static uint32_t le(const uint8_t *p, size_t n) { uint32_t v = 0; for (size_t i = 0; i < n; i++) v |= (uint32_t)p[i] << (8 * i); return v; }

static void reply(sim_node_t *s, int srv, const uint8_t d[8])
{
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = s->srv_cob[srv][1] & 0x7FF; f.dlc = 8;
    memcpy(f.data, d, 8);
    sim_emit(&f, s->latency + s->extra_delay_once);
    s->extra_delay_once = 0;
}

static void abort_reply(sim_node_t *s, int srv, uint16_t idx, uint8_t sub, uint32_t code)
{
    uint8_t d[8] = { 0x80, (uint8_t)idx, (uint8_t)(idx >> 8), sub,
                     (uint8_t)code, (uint8_t)(code >> 8), (uint8_t)(code >> 16), (uint8_t)(code >> 24) };
    s->st[srv].mode = 0;
    reply(s, srv, d);
}

/* side effects of writes, like the real controller */
static uint32_t sim_write(sim_node_t *s, od_entry_t *e, const uint8_t *d, size_t n)
{
    if (e->ro) return 0x06010002u;
    if (e->idx == 0x5000 && e->sub == 2) {
        uint16_t pw = (uint16_t)le(d, n);
        if (pw == PASSWORD) s->level = 4;
        else if (pw == 0x0000 || pw == 0x0001) s->level = 0;
        else return 0x08000020u;
        return 0;
    }
    if (e->idx == 0x5000 && e->sub == 3) return 0x08000020u;   /* user ID aborts, as on Gen4 */
    if (e->idx == 0x5300 && e->sub == 2) { s->fault_index = (uint16_t)le(d, n); return 0; }
    if (e->idx == 0x5610 && e->sub == 1) { s->event_id = (uint16_t)le(d, n); return 0; }
    if (e->idx >= 0x1201 && e->idx <= 0x1203 && (e->sub == 1 || e->sub == 2)) {
        if (s->level < 4) return 0x08000020u;                   /* L4 objects */
        uint32_t v = le(d, n);
        uint32_t *slot = &s->srv_cob[e->idx - 0x1200][e->sub - 1];
        /* CiA 301: a valid COB-ID may only be replaced via the invalid state */
        if (!(*slot & 0x80000000u) && !(v & 0x80000000u) && (*slot & 0x7FF) != (v & 0x7FF)) return 0x06090030u;
        *slot = v;
        return 0;
    }
    if (n != e->len && e->len <= 4) return 0x06070010u;
    memcpy(e->data, d, n);
    e->len = (uint8_t)n;
    return 0;
}

/* values computed on read */
static void sim_refresh(sim_node_t *s, od_entry_t *e)
{
    if (e->idx == 0x5000 && e->sub == 1) e->data[0] = s->level;
    if (e->idx == 0x5300 && e->sub == 1) { e->data[0] = (uint8_t)s->n_active; e->data[1] = 0; }
    if (e->idx == 0x5300 && e->sub == 3) {
        uint16_t id = s->fault_index < s->n_active ? s->active[s->fault_index] : 0;
        e->data[0] = (uint8_t)id; e->data[1] = (uint8_t)(id >> 8);
    }
    if (e->idx == 0x5610 && e->sub == 2) {
        const char *name = s->event_id == 0x7777 ? "Controller-only fault" : "Some event";
        e->len = (uint8_t)strlen(name);
        memcpy(e->data, name, e->len);
    }
    if (e->idx >= 0x1201 && e->idx <= 0x1203 && (e->sub == 1 || e->sub == 2)) {
        uint32_t v = s->srv_cob[e->idx - 0x1200][e->sub - 1];
        for (int i = 0; i < 4; i++) e->data[i] = (uint8_t)(v >> (8 * i));
    }
}

static void sim_server(sim_node_t *s, int srv, const can_frame_t *f)
{
    srv_state_t *st = &s->st[srv];
    const uint8_t *d = f->data;
    uint8_t ccs = d[0] & 0xE0;
    uint16_t idx = (uint16_t)(d[1] | (d[2] << 8));
    uint8_t sub = d[3];
    bool idx_exists;

    if (ccs == 0x80) { st->mode = 0; return; }                  /* client abort */
    if ((int32_t)(s->t_starting_until - g_now) > 0) {           /* starting: "device state" */
        st->mode = 0;
        abort_reply(s, srv, idx, sub, 0x08000022u);
        return;
    }

    if (ccs == 0x40) {                                          /* upload initiate */
        od_entry_t *e = od_find(s, idx, sub, &idx_exists);
        if (!e) { abort_reply(s, srv, idx, sub, idx_exists ? 0x06090011u : 0x06020000u); return; }
        if (e->silent) return;                                  /* never answers */
        if (e->wo) { abort_reply(s, srv, idx, sub, 0x06010001u); return; }
        if (idx == 0x606C) s->reads_606c++;
        sim_refresh(s, e);
        uint8_t r[8] = { 0, d[1], d[2], d[3], 0, 0, 0, 0 };
        if (e->len <= 4) {
            r[0] = (uint8_t)(0x43 | ((4 - e->len) << 2));
            memcpy(&r[4], e->data, e->len);
        } else {
            r[0] = 0x41;
            r[4] = e->len;
            st->mode = 1; st->cur = e; st->off = 0; st->toggle = 0;
        }
        reply(s, srv, r);
        return;
    }
    if (ccs == 0x60 && st->mode == 1) {                         /* upload segment */
        uint8_t t = (d[0] >> 4) & 1;
        if (t != st->toggle) { abort_reply(s, srv, st->cur->idx, st->cur->sub, 0x05030000u); return; }
        size_t n = st->cur->len - st->off; if (n > 7) n = 7;
        uint8_t c = st->off + n == st->cur->len;
        uint8_t r[8] = { 0 };
        r[0] = (uint8_t)((t << 4) | ((7 - n) << 1) | c);
        memcpy(&r[1], st->cur->data + st->off, n);
        st->off += n; st->toggle ^= 1;
        if (c) st->mode = 0;
        reply(s, srv, r);
        return;
    }
    if (ccs == 0x20) {                                          /* download initiate */
        od_entry_t *e = od_find(s, idx, sub, &idx_exists);
        if (!e) { abort_reply(s, srv, idx, sub, idx_exists ? 0x06090011u : 0x06020000u); return; }
        uint8_t r[8] = { 0x60, d[1], d[2], d[3], 0, 0, 0, 0 };
        if (d[0] & 0x02) {                                      /* expedited */
            size_t n = (d[0] & 1) ? 4 - ((d[0] >> 2) & 3) : 4;
            uint32_t ab = sim_write(s, e, &d[4], n);
            if (ab) { abort_reply(s, srv, idx, sub, ab); return; }
            reply(s, srv, r);
        } else {
            st->mode = 2; st->cur = e; st->len = 0; st->toggle = 0;
            reply(s, srv, r);
        }
        return;
    }
    if (ccs == 0x00 && st->mode == 2) {                         /* download segment */
        uint8_t t = (d[0] >> 4) & 1;
        size_t n = 7 - ((d[0] >> 1) & 7);
        memcpy(st->buf + st->len, &d[1], n);
        st->len += n;
        uint8_t r[8] = { (uint8_t)(0x20 | (t << 4)), 0, 0, 0, 0, 0, 0, 0 };
        if (d[0] & 1) {
            st->mode = 0;
            uint32_t ab = sim_write(s, st->cur, st->buf, st->len);
            if (ab) { abort_reply(s, srv, st->cur->idx, st->cur->sub, ab); return; }
        }
        reply(s, srv, r);
        return;
    }
    abort_reply(s, srv, idx, sub, 0x05040001u);
}

static void sim_rx(const can_frame_t *f)
{
    g_frames_on_bus[f->id & 0x7FF]++;
    for (int k = 0; k < SIM_NODES; k++) {
        sim_node_t *s = &sims[k];
        if (s->unplugged) continue;
        for (int srv = 0; srv < 4; srv++) {
            if (srv && srv == s->srv_dead) continue;
            if (!(s->srv_cob[srv][0] & 0x80000000u) && (s->srv_cob[srv][0] & 0x7FF) == f->id) {
                if (srv == 0) s->sdo_requests++;
                sim_server(s, srv, f);
            }
        }
    }
}

static void sim_emcy(sim_node_t *s, uint16_t code, uint16_t fault, uint8_t d0)
{
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = 0x80u + s->id; f.dlc = 8;
    f.data[0] = (uint8_t)code; f.data[1] = (uint8_t)(code >> 8); f.data[2] = code ? 0x01 : 0;
    f.data[3] = (uint8_t)fault; f.data[4] = (uint8_t)(fault >> 8); f.data[5] = d0;
    sim_emit(&f, 0);
}

static od_entry_t *od_get(sim_node_t *s, uint16_t idx, uint8_t sub)
{
    bool ex;
    return od_find(s, idx, sub, &ex);
}

static void od_remove(sim_node_t *s, uint16_t idx, uint8_t sub)
{
    for (int i = 0; i < s->od_n; i++) {
        if (s->od[i].idx == idx && s->od[i].sub == sub) {
            memmove(&s->od[i], &s->od[i + 1], (size_t)(s->od_n - i - 1) * sizeof(s->od[0]));
            s->od_n--;
            return;
        }
    }
}

static void sim_frame(uint32_t id, uint8_t b0)
{
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = id; f.dlc = 1; f.data[0] = b0;
    sim_emit(&f, 0);
}

static void sim_bootup(sim_node_t *s) { sim_frame(0x700u + s->id, 0x00); s->t_hb = g_now; }

static uint32_t od_value(sim_node_t *s, uint16_t idx, uint8_t sub)
{
    bool x;
    od_entry_t *e = od_find(s, idx, sub, &x);
    return e ? le(e->data, e->len) : 0;
}

/* TPDO1 as configured in 0x1800/0x1A00 (mapping entries: idx << 16 | sub << 8 | bits) */
static void sim_pdos(void)
{
    for (int k = 0; k < SIM_NODES; k++) {
        sim_node_t *s = &sims[k];
        if (s->unplugged || !s->pdo_ms || g_now - s->t_pdo < s->pdo_ms) continue;
        s->t_pdo = g_now;
        uint32_t cob = od_value(s, 0x1800, 1);
        if (cob & 0x80000000u) continue;
        can_frame_t f;
        memset(&f, 0, sizeof(f));
        f.id = cob & 0x7FF;
        unsigned pos = 0;
        uint32_t n = od_value(s, 0x1A00, 0);
        for (uint32_t i = 1; i <= n; i++) {
            uint32_t m = od_value(s, 0x1A00, (uint8_t)i);
            uint32_t v = od_value(s, (uint16_t)(m >> 16), (uint8_t)(m >> 8));
            for (unsigned b = 0; b < (m & 0xFF); b++, pos++) if (v & (1u << b)) f.data[pos / 8] |= (uint8_t)(1u << (pos % 8));
        }
        f.dlc = (uint8_t)((pos + 7) / 8);
        sim_emit(&f, 0);
    }
}

/* heartbeat every 500 ms, as Gen4's default 0x1017 */
static void sim_heartbeats(void)
{
    sim_pdos();
    for (int k = 0; k < SIM_NODES; k++) {
        sim_node_t *s = &sims[k];
        if (s->unplugged || s->no_heartbeat || g_now - s->t_hb < 500) continue;
        s->t_hb = g_now;
        sim_frame(0x700u + s->id, 0x05);
    }
}

static void sim_init_node(sim_node_t *s, uint8_t id, uint16_t vbat_raw, int32_t rpm)
{
    memset(s, 0, sizeof(*s));
    s->id = id;
    s->latency = 2;
    s->srv_cob[0][0] = 0x600u + id; s->srv_cob[0][1] = 0x580u + id;     /* default server, fixed */
    for (int i = 1; i < 4; i++) { s->srv_cob[i][0] = 0x80000000u; s->srv_cob[i][1] = 0x80000000u; }
    od_u(s, 0x1001, 0, 0, 1, true);
    od_u(s, 0x1018, 1, 0x1E, 4, true);
    od_u(s, 0x1018, 2, 0x07055023, 4, true);
    od_u(s, 0x1018, 3, 0x0001002C, 4, true);
    od_u(s, 0x1018, 4, 100000u + id, 4, true);
    od_str(s, 0x100A, 0, "0705.0015");
    od_str(s, 0x1008, 0, "Gen4 Size 4");
    od_u(s, 0x5000, 1, 0, 1, true);
    od_set(s, 0x5000, 2, "\0\0", 2, false, true);               /* write-only */
    od_u(s, 0x5000, 3, 0, 2, false);
    od_u(s, 0x5100, 1, vbat_raw, 2, true);
    od_u(s, 0x5100, 3, 770, 2, true);                           /* 48.125 V */
    od_u(s, 0x5100, 2, (uint16_t)-80, 2, true);                 /* -5 A */
    od_u(s, 0x606C, 0, (uint32_t)rpm, 4, true);
    od_u(s, 0x4600, 7, (uint16_t)-50, 2, true);                 /* Id -3.125 A */
    od_u(s, 0x4602, 11, 400, 2, true);                          /* 25 Nm */
    od_u(s, 0x4602, 12, 320, 2, true);                          /* 20 Nm */
    od_u(s, 0x4602, 40, 0x8000, 2, true);                       /* cutback 0.5 */
    od_u(s, 0x4600, 1, 256, 2, true);                           /* slip raw 256 */
    od_u(s, 0x5100, 4, (uint8_t)-5, 1, true);                   /* heatsink -5 degC */
    od_u(s, 0x5300, 1, 0, 2, true);
    od_u(s, 0x5300, 2, 0, 2, false);
    od_u(s, 0x5300, 3, 0, 2, true);
    od_u(s, 0x5610, 1, 0, 2, false);
    od_str(s, 0x5610, 2, "");
    od_set(s, 0x2F00, 1, "0123456789", 10, false, false);       /* a writable string */
    for (uint16_t k = 0x1201; k <= 0x1203; k++) { od_u(s, k, 1, 0, 4, false); od_u(s, k, 2, 0, 4, false); }
}

/* ------------------------------------------------------------- can_if for the core */

static uint32_t g_tx_frames;           /* frames sent by the core */
static int if_send(void *ctx, const can_frame_t *f) { (void)ctx; g_tx_frames++; sim_rx(f); return CAN_IF_OK; }
static uint32_t if_now(void *ctx) { (void)ctx; return g_now; }
/* The lock is a plain (non-recursive) mutex on the ESP32: taking it twice deadlocks.
 * Count the depth so a nested lock() fails the test instead. */
static int g_lock_depth, g_lock_nested;
static void if_lock(void *ctx)   { (void)ctx; if (++g_lock_depth > 1) g_lock_nested++; }
static void if_unlock(void *ctx) { (void)ctx; g_lock_depth--; }
static const can_if_t g_if = { if_send, if_now, if_lock, if_unlock, NULL };

static gen4_bus_t g_bus;
static gen4_node_t *N1, *N2;

/* recorded events per node */
static int ev_online[128], ev_offline[128], ev_emcy[128], ev_faults[128], ev_monitor[128], ev_seen[128], ev_ident[128];
static gen4_emcy_t last_emcy;
static int ev_ready;
static int ev_paused[128], ev_resumed[128], ev_channel[128];

static int ev_pdo[128];
static void on_event(void *user, const gen4_event_t *ev)
{
    (void)user;
    uint8_t id = ev->node_id & 0x7F;
    switch (ev->type) {
    case GEN4_EVT_ONLINE:  ev_online[id]++; break;
    case GEN4_EVT_OFFLINE: ev_offline[id]++; break;
    case GEN4_EVT_EMCY:    ev_emcy[id]++; last_emcy = *ev->emcy; break;
    case GEN4_EVT_FAULTS:  ev_faults[id]++; break;
    case GEN4_EVT_MONITOR: ev_monitor[id]++; break;
    case GEN4_EVT_SEEN:    ev_seen[id]++; break;
    case GEN4_EVT_IDENT:   ev_ident[id]++; break;
    case GEN4_EVT_READY:   ev_ready++; break;
    case GEN4_EVT_PAUSED:  ev_paused[id]++; break;
    case GEN4_EVT_RESUMED: ev_resumed[id]++; break;
    case GEN4_EVT_CHANNEL: ev_channel[id]++; break;
    case GEN4_EVT_PDO: ev_pdo[id]++; break;
    }
}

static void run(uint32_t ms)
{
    for (uint32_t i = 0; i < ms; i++) {
        g_now++;
        sim_heartbeats();
        for (int k = 0; k < outq_n;) {
            if ((int32_t)(g_now - outq[k].due) >= 0) {
                can_frame_t f = outq[k].f;
                memmove(&outq[k], &outq[k + 1], (size_t)(outq_n - k - 1) * sizeof(outq[0]));
                outq_n--;
                g_frames_on_bus[f.id & 0x7FF]++;
                gen4_bus_on_frame(&g_bus, &f);
            } else {
                k++;
            }
        }
        gen4_bus_tick(&g_bus);
    }
}

static bool done_flag;
static int  done_err;
static sdo_result_t done_res;
static void op_done(void *u, int err) { (void)u; done_flag = true; done_err = err; }
static void sdo_done(void *u, const sdo_result_t *r) { (void)u; done_flag = true; done_res = *r; }
static bool run_until_done(uint32_t max_ms)
{
    for (uint32_t i = 0; i < max_ms && !done_flag; i++) run(1);
    return done_flag;
}

static monitor_item_t *item(gen4_node_t *n, const char *key)
{
    const gen4_signal_t *s = gen4_signal_find(key);
    for (int i = 0; i < MONITOR_MAX_SIGNALS; i++) if (n->mon.it[i].used && n->mon.it[i].sig == s) return &n->mon.it[i];
    return NULL;
}

/* ------------------------------------------------------------------ tests */

static void test_discovery(void)
{
    printf("discovery and identification\n");
    CHECK(ev_online[1] == 1 && ev_online[2] == 1, "both configured nodes online: %d / %d", ev_online[1], ev_online[2]);
    CHECK(g_bus.seen[1].id_state == GEN4_ID_GEN4 && g_bus.seen[2].id_state == GEN4_ID_GEN4, "1, 2 are Gen4");
    CHECK(g_bus.seen[3].id_state == GEN4_ID_GEN4 && ev_seen[3] == 1 && ev_ident[3] == 1, "3: heard, identified as Gen4");
    CHECK(g_bus.seen[5].id_state == GEN4_ID_OTHER && ev_ident[5] == 1, "5: not a Gen4 (state %d)", g_bus.seen[5].id_state);
    CHECK(g_bus.seen[5].vendor == 0x1E && g_bus.seen[5].product == 0x04021814, "5: vendor 0x%X product 0x%X",
          (unsigned)g_bus.seen[5].vendor, (unsigned)g_bus.seen[5].product);
    CHECK(g_bus.seen[6].id_state == GEN4_ID_OTHER, "6: other vendor is not a Gen4 (state %d)", g_bus.seen[6].id_state);
    CHECK(strcmp(g_bus.seen[1].sw, "0705.0015") == 0 && g_bus.seen[1].revision == 0x0001002C, "1: sw '%s'", g_bus.seen[1].sw);
    CHECK(g_bus.seen[1].src & GEN4_SEEN_HEARTBEAT && g_bus.seen[1].nmt == 0x05, "1: heartbeat, operational");
    CHECK(!g_bus.seen[4].seen, "4 (no heartbeat, not configured) can't be heard");

    /* 4 reads; the software version (9 bytes) is a segmented upload: 6 request frames */
    uint32_t r3 = sims[2].sdo_requests, r5 = sims[4].sdo_requests;
    CHECK(r3 == 6 && r5 == 6, "identification costs 4 reads: node 3 %u, node 5 %u frames", (unsigned)r3, (unsigned)r5);
    run(10000);
    CHECK(sims[2].sdo_requests == r3, "unconfigured Gen4 not polled: %u more", (unsigned)(sims[2].sdo_requests - r3));
    CHECK(sims[4].sdo_requests == r5, "non-Gen4 not polled again: %u more", (unsigned)(sims[4].sdo_requests - r5));
    CHECK(gen4_bus_alive(&g_bus, 5) && gen4_bus_alive(&g_bus, 3), "3 and 5 listed as alive");

    /* a configured node that isn't a Gen4 is never polled */
    gen4_node_t *n5 = gen4_bus_add_node(&g_bus, 5);
    monitor_add(&n5->mon, gen4_signal_find("vbat"), 20);
    run(3000);
    CHECK(!n5->online && sims[4].sdo_requests == r5, "configured non-Gen4: online %d, %u reads", n5->online,
          (unsigned)(sims[4].sdo_requests - r5));
    gen4_bus_remove_node(&g_bus, 5);

    /* boot-up of the non-Gen4: identified once more, then left alone again */
    sim_bootup(&sims[4]);
    run(2000);
    CHECK(sims[4].sdo_requests == r5 + 6 && ev_ident[5] == 2, "re-identified after boot-up: %u reads",
          (unsigned)(sims[4].sdo_requests - r5));
}

static void test_no_heartbeat(void)
{
    printf("configured node without heartbeat is found by probing\n");
    gen4_node_t *n4 = gen4_bus_add_node(&g_bus, 4);
    monitor_add(&n4->mon, gen4_signal_find("vbat"), 100);
    run(3000);
    CHECK(n4->online && g_bus.seen[4].id_state == GEN4_ID_GEN4, "node 4 online %d, state %d", n4->online, g_bus.seen[4].id_state);
    CHECK(item(n4, "vbat")->reads >= 5, "node 4 polled: %u", (unsigned)item(n4, "vbat")->reads);
    monitor_clear(&n4->mon);
    run(5000);
    CHECK(n4->online, "stays online with nothing to poll (keep-alive read)");
    gen4_bus_remove_node(&g_bus, 4);
    run(100);
}

static void test_identify(void)
{
    printf("identify\n");
    static gen4_identify_op_t op;
    done_flag = false;
    gen4_identify(&N1->sdo, &op, op_done, NULL);
    CHECK(run_until_done(500), "identify did not finish");
    CHECK(done_err == SDO_OK, "err %d", done_err);
    CHECK(op.info.product_code == 0x07055023, "product 0x%08X", (unsigned)op.info.product_code);
    CHECK(op.info.serial == 100001, "serial %u", (unsigned)op.info.serial);
    CHECK(strcmp(op.info.sw_version, "0705.0015") == 0, "sw '%s' (segmented upload)", op.info.sw_version);
    CHECK(strcmp(op.info.device_name, "Gen4 Size 4") == 0, "name '%s'", op.info.device_name);
    CHECK(op.info.login_type == GEN4_LOGIN_GEN4, "login type %d", op.info.login_type);
}

/* The write whitelist (gen4_safety.h): nothing but the fault-list selectors is written,
 * and no frame other than an SDO request leaves the engine. */
static void test_write_whitelist(void)
{
    printf("safety: write whitelist, frame guard\n");
    static gen4_login_op_t op;
    uint32_t frames = g_tx_frames;
    done_flag = false;
    gen4_login(&N1->sdo, &op, PASSWORD, 0, op_done, NULL);
    CHECK(run_until_done(500) && done_err == SDO_ERR_REFUSED, "login refused: err %d", done_err);
    CHECK(sims[0].level == 0, "sim not logged in (level %u)", sims[0].level);
    static const struct { uint16_t idx; uint8_t sub; } bad[] = {
        { 0x6040, 0 }, { 0x6071, 0 }, { 0x5000, 2 }, { 0x1201, 1 }, { 0x1017, 0 }, { 0x1010, 1 }, { 0x5300, 1 }, { 0x2F00, 1 } };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        CHECK(sdo_write_u(&N1->sdo, bad[i].idx, bad[i].sub, 1, 2, GEN4_TAG_USER, sdo_done, NULL) == SDO_ERR_REFUSED,
              "write 0x%04X,%u refused", bad[i].idx, bad[i].sub);
    const char *s13 = "ABCDEFGHIJKLM";
    CHECK(sdo_write(&N1->sdo, 0x5300, 2, (const uint8_t *)s13, 13, GEN4_TAG_USER, sdo_done, NULL) == SDO_ERR_REFUSED,
          "segmented write refused, even to a listed object");
    run(200);
    uint32_t polled = g_tx_frames - frames;
    CHECK(gen4_write_allowed(0x5300, 2) && gen4_write_allowed(0x5610, 1), "the two selectors are allowed");

    /* the frame guard */
    can_frame_t f = { .id = 0x601, .dlc = 8, .data = { 0x40, 0x00, 0x51, 0x01 } };
    CHECK(gen4_tx_allowed(&f), "SDO read allowed");
    f.data[0] = 0x2B; f.data[1] = 0x00; f.data[2] = 0x53; f.data[3] = 0x02;
    CHECK(gen4_tx_allowed(&f), "expedited write 0x5300,2 allowed");
    f.data[0] = 0x2B; f.data[1] = 0x40; f.data[2] = 0x60; f.data[3] = 0x00;
    CHECK(!gen4_tx_allowed(&f), "write 0x6040 (controlword) refused");
    f.data[0] = 0x21; f.data[1] = 0x00; f.data[2] = 0x53; f.data[3] = 0x02;
    CHECK(!gen4_tx_allowed(&f), "segmented initiate refused");
    f.data[0] = 0x00;
    CHECK(!gen4_tx_allowed(&f), "download segment refused");
    f.data[0] = 0xC6;
    CHECK(!gen4_tx_allowed(&f), "block download refused");
    can_frame_t nmt = { .id = 0x000, .dlc = 2, .data = { 0x01, 0x00 } };
    CHECK(!gen4_tx_allowed(&nmt), "NMT refused");
    can_frame_t sync = { .id = 0x080, .dlc = 0 };
    CHECK(!gen4_tx_allowed(&sync), "SYNC refused");
    can_frame_t pdo = { .id = 0x201, .dlc = 8 };
    CHECK(!gen4_tx_allowed(&pdo), "RPDO refused");
    can_frame_t hb = { .id = 0x701, .dlc = 1 };
    CHECK(!gen4_tx_allowed(&hb), "heartbeat refused");
    can_frame_t ext = { .id = 0x601, .ext = true, .dlc = 8, .data = { 0x40 } };
    CHECK(!gen4_tx_allowed(&ext), "extended frame refused");
    (void)polled;
}

static void test_faults_on_online(void)
{
    printf("active faults read on (re)connect, per node\n");
    CHECK(N1->faults_valid && N1->faults.n == 2 && N1->faults.id[0] == 0x5041 && N1->faults.id[1] == 0x4681,
          "node 1 faults n=%u", N1->faults.n);
    CHECK(N2->faults_valid && N2->faults.n == 1 && N2->faults.id[0] == 0x4602, "node 2 faults n=%u", N2->faults.n);
}

static void test_rates_two_nodes(void)
{
    printf("per-signal rates on two nodes in parallel\n");
    monitor_add(&N1->mon, gen4_signal_find("rpm"), 20);
    monitor_add(&N1->mon, gen4_signal_find("vbat"), 100);
    monitor_add(&N1->mon, gen4_signal_find("t_hs"), 500);
    monitor_add(&N1->mon, gen4_signal_find("ibat"), 100);
    monitor_add(&N1->mon, gen4_signal_find("id"), 50);
    monitor_add(&N2->mon, gen4_signal_find("rpm"), 20);
    monitor_add(&N2->mon, gen4_signal_find("vbat"), 200);
    CHECK(monitor_add(&N1->mon, gen4_signal_find("vbat"), 100) == 0 && monitor_count(&N1->mon) == 5,
          "re-adding changes the period, not the count");
    run(1000);

    monitor_item_t *r1 = item(N1, "rpm"), *v1 = item(N1, "vbat"), *t1 = item(N1, "t_hs"), *i1 = item(N1, "id");
    monitor_item_t *r2 = item(N2, "rpm"), *v2 = item(N2, "vbat");
    CHECK(r1->reads >= 48 && r1->reads <= 51, "node 1 rpm @20 ms: %u reads in 1 s", (unsigned)r1->reads);
    CHECK(v1->reads >= 10 && v1->reads <= 11, "node 1 vbat @100 ms: %u reads", (unsigned)v1->reads);
    CHECK(t1->reads >= 2 && t1->reads <= 3, "node 1 t_hs @500 ms: %u reads", (unsigned)t1->reads);
    CHECK(i1->reads >= 19 && i1->reads <= 21, "node 1 id @50 ms: %u reads", (unsigned)i1->reads);
    CHECK(r2->reads >= 48 && r2->reads <= 51, "node 2 rpm @20 ms: %u reads", (unsigned)r2->reads);
    CHECK(v2->reads >= 5 && v2->reads <= 6, "node 2 vbat @200 ms: %u reads", (unsigned)v2->reads);
    CHECK(r1->late == 0 && r2->late == 0, "late reads: %u / %u", (unsigned)r1->late, (unsigned)r2->late);
    CHECK(r1->value == -1234.0f && r2->value == 2500.0f, "rpm values %g / %g", (double)r1->value, (double)r2->value);
    CHECK(v1->value == 48.25f && v2->value == 50.0f, "vbat values %g / %g", (double)v1->value, (double)v2->value);
    CHECK(i1->value == -3.125f && t1->value == -5.0f, "id %g, t_hs %g", (double)i1->value, (double)t1->value);
    CHECK(ev_monitor[1] >= 40 && ev_monitor[2] >= 40, "monitor reports %d / %d", ev_monitor[1], ev_monitor[2]);

    /* a period the node can't keep up with is counted as late, not queued up */
    sims[0].latency = 30;
    uint32_t late0 = r1->late;
    run(500);
    CHECK(r1->late > late0, "slow node: rpm late %u -> %u", (unsigned)late0, (unsigned)r1->late);
    CHECK(sdo_pending(&N1->sdo) <= 6, "queue did not pile up: %u pending", (unsigned)sdo_pending(&N1->sdo));
    sims[0].latency = 2;
    run(200);

    /* removing a signal while it is being read */
    monitor_remove(&N1->mon, gen4_signal_find("rpm"));
    run(200);
    CHECK(item(N1, "rpm") == NULL && monitor_count(&N1->mon) == 4, "rpm removed, %u left", (unsigned)monitor_count(&N1->mon));
}

static void test_missing_and_silent_objects(void)
{
    printf("objects missing on older firmware, objects that never answer\n");
    /* node 2 runs older firmware: no 0x4602,40, slip in 2*pi/256 rad/s */
    monitor_add(&N2->mon, gen4_signal_find("cb_ibat_mot"), 50);
    monitor_add(&N2->mon, gen4_signal_find("slip"), 100);
    monitor_add(&N1->mon, gen4_signal_find("cb_ibat_mot"), 100);
    monitor_add(&N1->mon, gen4_signal_find("slip"), 100);
    run(2000);
    monitor_item_t *c2 = item(N2, "cb_ibat_mot"), *s2 = item(N2, "slip"), *c1 = item(N1, "cb_ibat_mot"), *s1 = item(N1, "slip");
    CHECK(c2->state == MON_SIG_UNSUPPORTED && c2->reads == 1 && c2->abort_code == 0x06090011u,
          "node 2 cb_ibat_mot: state %u after %u reads", c2->state, (unsigned)c2->reads);
    CHECK(c1->state == MON_SIG_OK && c1->value == 0.5f, "node 1 cb_ibat_mot = %g", (double)c1->value);
    CHECK(s1->value == 1.0f, "node 1 slip (rev 0x2C): %g rad/s", (double)s1->value);
    CHECK(s2->value > 6.28f && s2->value < 6.29f, "node 2 slip (rev 0x1E): %g rad/s", (double)s2->value);

    /* an object that never answers: suspended after 3 tries, then once per 30 s */
    od_get(&sims[0], 0x4602, 12)->silent = true;
    monitor_add(&N1->mon, gen4_signal_find("trq_act"), 20);
    uint32_t to0 = N1->sdo.timeouts;
    run(2000);
    monitor_item_t *ta = item(N1, "trq_act");
    CHECK(ta->state == MON_SIG_SUSPENDED && ta->reads == MONITOR_MAX_FAILS_DEFAULT, "trq_act: state %u, %u reads",
          ta->state, (unsigned)ta->reads);
    CHECK(N1->sdo.timeouts - to0 == MONITOR_MAX_FAILS_DEFAULT, "%u timeouts", (unsigned)(N1->sdo.timeouts - to0));
    CHECK(N1->online && item(N1, "vbat")->state == MON_SIG_OK, "node and other signals unaffected");
    run(30000);
    CHECK(ta->reads == MONITOR_MAX_FAILS_DEFAULT + 1, "one retry after 30 s: %u reads", (unsigned)ta->reads);
    od_get(&sims[0], 0x4602, 12)->silent = false;
    run(31000);
    CHECK(ta->state == MON_SIG_OK && ta->value == 20.0f && ta->reads > 100, "recovered: state %u, %u reads",
          ta->state, (unsigned)ta->reads);
    monitor_remove(&N1->mon, gen4_signal_find("trq_act"));
    monitor_remove(&N1->mon, gen4_signal_find("slip"));
    monitor_remove(&N1->mon, gen4_signal_find("cb_ibat_mot"));
    monitor_remove(&N2->mon, gen4_signal_find("slip"));
    run(100);
}

static void test_emcy(void)
{
    printf("EMCY per node\n");
    int f1 = ev_faults[1], f2 = ev_faults[2];
    sim_emcy(&sims[1], 0x4200, 0x4602, 0x7F);       /* node 2: already active -> no change */
    sim_emcy(&sims[0], 0x4200, 0x4602, 0x7F);       /* node 1: device too hot */
    run(5);
    CHECK(ev_emcy[1] == 1 && ev_emcy[2] == 1, "emcy events %d / %d", ev_emcy[1], ev_emcy[2]);
    CHECK(N1->faults.n == 3 && ev_faults[1] == f1 + 1, "node 1 fault set n=%u", N1->faults.n);
    CHECK(N2->faults.n == 1 && ev_faults[2] == f2, "node 2 unchanged n=%u", N2->faults.n);
    CHECK(last_emcy.kind == EMCY_FAULT_SET && last_emcy.node == 1 && last_emcy.data[0] == 0x7F, "decode");
    CHECK(strcmp(gen4_fault_message(0x4602), "Device too hot") == 0, "message '%s'", gen4_fault_message(0x4602));

    sim_emcy(&sims[0], 0x0000, 0x4602, 0);          /* cleared */
    run(5);
    CHECK(last_emcy.kind == EMCY_FAULT_CLEARED && N1->faults.n == 2, "clear: n=%u", N1->faults.n);
    sim_emcy(&sims[0], 0x0000, 0x0000, 0);          /* all cleared */
    run(5);
    CHECK(last_emcy.kind == EMCY_ALL_CLEARED && N1->faults.n == 0 && N2->faults.n == 1, "all clear only node 1");

    can_frame_t f;                                  /* EMCY of a node we don't manage */
    memset(&f, 0, sizeof(f));
    f.id = 0x85; f.dlc = 8; f.data[0] = 0x10; f.data[3] = 0x41; f.data[4] = 0x50;
    sim_emit(&f, 0);
    run(2);
    CHECK(ev_emcy[5] == 1, "foreign EMCY reported");
}

static void test_one_node_offline(void)
{
    printf("one node offline, the other keeps running\n");
    int off2 = ev_offline[2], on2 = ev_online[2];
    uint32_t r1_before = item(N1, "vbat")->reads;
    uint32_t to0 = N2->sdo.timeouts;
    sims[1].unplugged = true;
    run(3000);
    CHECK(ev_offline[2] == off2 + 1 && ev_offline[1] == 0, "offline events node2 %d node1 %d", ev_offline[2] - off2, ev_offline[1]);
    CHECK(N2->sdo.timeouts - to0 <= 40, "node 2: %u timeouts in 3 s", (unsigned)(N2->sdo.timeouts - to0));
    CHECK(item(N1, "vbat")->reads - r1_before >= 29, "node 1 kept polling: %u reads",
          (unsigned)(item(N1, "vbat")->reads - r1_before));
    uint32_t to1 = N2->sdo.timeouts;
    run(4000);
    CHECK(N2->sdo.timeouts - to1 <= 2, "offline: only a probe every 2 s: %u timeouts in 4 s", (unsigned)(N2->sdo.timeouts - to1));

    sims[1].unplugged = false;
    sims[1].active[0] = 0x52C2; sims[1].n_active = 1;
    run(2500);
    CHECK(ev_online[2] == on2 + 1, "node 2 back online");
    CHECK(N2->faults.n == 1 && N2->faults.id[0] == 0x52C2, "node 2 faults re-read: 0x%04X", N2->faults.id[0]);
    CHECK(item(N2, "rpm")->state == MON_SIG_OK && item(N2, "cb_ibat_mot")->state == MON_SIG_UNSUPPORTED,
          "back online: suspensions cleared, unsupported kept");
}

static void test_reboot(void)
{
    printf("boot-up: node identified again\n");
    int id2 = ev_ident[2], on2 = ev_online[2];
    od_u(&sims[1], 0x4602, 40, 0x4000, 2, true);    /* new firmware has the object */
    od_get(&sims[1], 0x1018, 3)->data[0] = 0x2C;
    sim_bootup(&sims[1]);
    run(500);
    CHECK(ev_ident[2] == id2 + 1 && ev_online[2] == on2 + 1, "re-identified (%d) and online again (%d)",
          ev_ident[2] - id2, ev_online[2] - on2);
    monitor_item_t *c2 = item(N2, "cb_ibat_mot");
    CHECK(c2->state == MON_SIG_OK && c2->value == 0.25f, "cb_ibat_mot now read: %g", (double)c2->value);
    CHECK(N2->mon.it[0].scale == item(N2, "rpm")->scale, "rescaled");
    monitor_remove(&N2->mon, gen4_signal_find("cb_ibat_mot"));
}

/* key off and on: the controller is silent, sends its boot-up and then aborts every SDO
 * request for a while (still starting). It must not end up as "not a Gen4". */
static void test_key_cycle(void)
{
    printf("key cycle: aborts while the controller starts, then identified\n");
    int id2 = ev_ident[2], on2 = ev_online[2];
    sims[1].unplugged = true;
    run(3000);
    CHECK(!N2->online, "key off: node 2 offline");
    int seen0 = ev_seen[2];
    sims[1].unplugged = false;
    sims[1].t_starting_until = g_now + 1500;
    sim_bootup(&sims[1]);
    run(500);
    CHECK(ev_seen[2] == seen0 + 1, "heard again: reported (clients show it starting up): %d", ev_seen[2] - seen0);
    CHECK(g_bus.seen[2].id_state != GEN4_ID_OTHER, "aborts while starting: not taken for another device (state %d)",
          g_bus.seen[2].id_state);
    run(15000);
    CHECK(g_bus.seen[2].id_state == GEN4_ID_GEN4 && N2->online, "identified as Gen4 and online again (state %d, online %d)",
          g_bus.seen[2].id_state, N2->online);
    CHECK(ev_ident[2] > id2 && ev_online[2] == on2 + 1, "online once more: %d", ev_online[2] - on2);

    /* a boot-up while it is being identified: identified again afterwards */
    sims[1].latency = 30;
    sim_bootup(&sims[1]);
    run(5);
    CHECK(g_bus.seen[2].id_state == GEN4_ID_BUSY, "identifying (state %d)", g_bus.seen[2].id_state);
    int id3 = ev_ident[2];
    sim_bootup(&sims[1]);
    run(3000);
    sims[1].latency = 2;
    CHECK(ev_ident[2] >= id3 + 2 && g_bus.seen[2].id_state == GEN4_ID_GEN4 && N2->online,
          "boot-up during identification: identified again (%d), online %d", ev_ident[2] - id3, N2->online);

    /* boot delay: after its boot-up the controller is left alone that long */
    g_bus.node_boot_ms = 2000;
    int id4 = ev_ident[2];
    uint32_t r = sims[1].sdo_requests;
    sim_bootup(&sims[1]);
    run(1800);
    CHECK(ev_ident[2] == id4 && sims[1].sdo_requests == r, "boot delay: nothing sent for 2 s (%u requests)",
          (unsigned)(sims[1].sdo_requests - r));
    run(1000);
    CHECK(ev_ident[2] == id4 + 1 && N2->online, "then identified (%d), online %d", ev_ident[2] - id4, N2->online);
    g_bus.node_boot_ms = 0;
}

static void test_sdo_server_2(void)
{
    printf("SDO server 2 on node 1\n");
    static gen4_op_t op;
    static gen4_login_op_t lop;

    done_flag = false;                                          /* the T2 link doesn't set it up: refused */
    gen4_sdo_server_setup(&N1->sdo, &op, 2, 0x641, 0x5C1, true, op_done, NULL);
    CHECK(run_until_done(500) && done_err == SDO_ERR_REFUSED, "setup refused: err %d", done_err);
    CHECK(sims[0].srv_cob[1][0] & 0x80000000u, "sim server 2 untouched");
    (void)lop;

    sims[0].srv_cob[1][0] = 0x641; sims[0].srv_cob[1][1] = 0x5C1;   /* as configured with the service tool */

    gen4_node_set_sdo_channel(N1, 0x641, 0x5C1);
    run(50);
    uint32_t dflt = g_frames_on_bus[0x601], ch2 = g_frames_on_bus[0x641];
    uint32_t reads = item(N1, "vbat")->reads;
    run(1000);
    CHECK(g_frames_on_bus[0x601] == dflt, "default channel still used: %u frames", (unsigned)(g_frames_on_bus[0x601] - dflt));
    CHECK(g_frames_on_bus[0x641] - ch2 >= 30, "server 2 carries the polling: %u frames", (unsigned)(g_frames_on_bus[0x641] - ch2));
    CHECK(item(N1, "vbat")->reads - reads >= 9 && item(N1, "vbat")->value == 48.25f, "values via server 2");
    CHECK(!g_bus.seen[0x41].seen, "custom channel 0x5C1 not taken for node 0x41");

    done_flag = false;                                          /* segmented transfer over server 2 */
    sdo_read(&N1->sdo, 0x100A, 0, GEN4_TAG_USER, sdo_done, NULL);
    CHECK(run_until_done(500) && done_res.err == SDO_OK && done_res.len == 9 && memcmp(done_res.data, "0705.0015", 9) == 0,
          "segmented read over server 2: err %d", done_res.err);

    gen4_node_default_channel(N1);
    run(300);
    CHECK(g_frames_on_bus[0x601] > dflt, "back on the default channel");
}

static void test_late_answer(void)
{
    printf("late answer is not taken for the next request\n");
    monitor_stop(&N1->mon);
    run(200);
    N1->sdo.timeout_ms = 50;
    sims[0].extra_delay_once = 120;
    done_flag = false;
    sdo_read(&N1->sdo, 0x5100, 1, GEN4_TAG_USER, sdo_done, NULL);
    CHECK(run_until_done(500) && done_res.err == SDO_ERR_TIMEOUT, "first read err %d", done_res.err);
    N1->sdo.timeout_ms = 1000;
    sims[0].latency = 100;
    done_flag = false;
    sdo_read(&N1->sdo, 0x5100, 3, GEN4_TAG_USER, sdo_done, NULL);
    CHECK(run_until_done(500), "second read did not finish");
    sims[0].latency = 2;
    N1->sdo.timeout_ms = GEN4_SDO_TIMEOUT_DEFAULT;
    int64_t v = 0;
    sdo_result_int(&done_res, false, &v);
    CHECK(done_res.err == SDO_OK && v == 770, "second read got %lld (err %d), expected 770", (long long)v, done_res.err);
    monitor_start(&N1->mon);
}

static void test_segmented_and_aborts(void)
{
    printf("aborts, queue limit\n");

    done_flag = false;
    sdo_read(&N1->sdo, 0x2F00, 9, GEN4_TAG_USER, sdo_done, NULL);
    CHECK(run_until_done(500) && done_res.abort_code == 0x06090011u, "missing sub: abort 0x%08X", (unsigned)done_res.abort_code);
    done_flag = false;
    sdo_read(&N1->sdo, 0x5000, 2, GEN4_TAG_USER, sdo_done, NULL);
    CHECK(run_until_done(500) && done_res.abort_code == 0x06010001u, "write-only: abort 0x%08X", (unsigned)done_res.abort_code);

    int queued = 0, refused = 0;
    for (int i = 0; i < SDO_QUEUE_LEN + 5; i++) {
        if (sdo_read(&N1->sdo, 0x1001, 0, GEN4_TAG_USER, NULL, NULL) == SDO_OK) queued++; else refused++;
    }
    CHECK(refused >= 5, "queue limit: %d queued, %d refused", queued, refused);
    CHECK(sdo_cancel(&N1->sdo, GEN4_TAG_USER) >= queued - 1, "cancel");
    run(50);
}

static void test_resync_and_remove(void)
{
    printf("periodic fault resync, removing a node\n");
    N2->fault_resync_ms = 500;
    sims[1].active[1] = 0x4681; sims[1].n_active = 2;          /* appears without an EMCY */
    run(700);
    CHECK(N2->faults.n == 2, "resync picked up the new fault: n=%u", N2->faults.n);
    N2->fault_resync_ms = 0;

    gen4_bus_remove_node(&g_bus, 2);
    run(100);
    CHECK(gen4_bus_node(&g_bus, 2) == NULL, "node 2 still there");
    uint32_t f602 = g_frames_on_bus[0x602];
    run(1000);
    CHECK(g_frames_on_bus[0x602] == f602, "removed node still polled");
    N2 = gen4_bus_add_node(&g_bus, 2);
    CHECK(N2 != NULL, "re-add");
    run(1500);
    CHECK(N2->online && N2->faults_valid, "re-added node online with faults");
}

static void test_fault_table(void)
{
    printf("fault names and table\n");
    static gen4_faultname_op_t op;
    done_flag = false;
    gen4_fault_name_read(&N1->sdo, &op, 0x7777, op_done, NULL);
    CHECK(run_until_done(500) && done_err == SDO_OK && strcmp(op.name, "Controller-only fault") == 0, "name '%s'", op.name);
    CHECK(gen4_fault_table_len > 100, "table has %u entries", (unsigned)gen4_fault_table_len);
    for (size_t i = 1; i < gen4_fault_table_len; i++)
        CHECK(gen4_fault_table[i - 1].id < gen4_fault_table[i].id, "table not sorted at %u", (unsigned)i);
    CHECK(strcmp(gen4_fault_message(0x538A), "Device under temperature") == 0, "typo fix: '%s'", gen4_fault_message(0x538A));
}

static void test_config(void)
{
    printf("configuration as text\n");
    static gen4_cfg_t c, c2;
    static char txt[GEN4_CFG_TEXT_MAX], txt2[GEN4_CFG_TEXT_MAX];
    gen4_cfg_defaults(&c);
    CHECK(c.kbit == 250 && c.sdo_timeout_ms == 50 && c.alive_ms == 1500 && c.n_nodes == 0, "defaults");

    monitor_add(&N2->mon, gen4_signal_find("t_hs"), 1000);
    gen4_cfg_from_bus(&c, &g_bus);
    CHECK(c.n_nodes == 2, "%u nodes from the bus", c.n_nodes);
    size_t n = gen4_cfg_to_text(&c, txt, sizeof(txt));
    CHECK(n > 0 && strstr(txt, "sig 2 t_hs 1000\n") && strstr(txt, "sig 1 vbat 100\n"), "text:\n%s", txt);

    CHECK(gen4_cfg_from_text(&c2, txt) == 0, "parse back");
    CHECK(gen4_cfg_to_text(&c2, txt2, sizeof(txt2)) == n && strcmp(txt, txt2) == 0, "round trip");

    int skipped = gen4_cfg_from_text(&c2, "gen4link 1\ncan 500\ntimeout 75\nnode 9\nsig 9 rpm 20\nsig 9 nosuchsignal 20\nfuture 1 2 3\nsig 9 vbat 3\n");
    CHECK(skipped == 3 && c2.kbit == 500 && c2.sdo_timeout_ms == 75 && c2.n_nodes == 1 && c2.node[0].n == 1,
          "unknown lines skipped: %d skipped, %u nodes", skipped, c2.n_nodes);
    CHECK(gen4_cfg_from_text(&c2, "garbage") == -1 && c2.n_nodes == 0, "no header");
    CHECK(c.boot_delay_s == 10 && c.ble_passkey == 654321 && strstr(txt, "bootdelay 10\nbms 500 0x00000000\nquiet 1\npdo 1\nbmswake 120 5\nchglisten 5\nsleepconn 0\nchgctl 0 0 0 0 0 0 0 10 5\nspoofburst 3 60 5\nwifi 1\nblepin 654321\n"), "boot delay, passkey defaults");
    CHECK(gen4_cfg_from_text(&c2, "gen4link 1\nspoofburst 5 120 3\nwifi 0\n") == 0 && c2.chg_spoof_n == 5 &&
          c2.chg_spoof_pause_s == 120 && c2.chg_spoof_tries == 3 && !c2.wifi_on, "spoofburst, wifi");
    CHECK(gen4_cfg_from_text(&c2, "gen4link 1\nspoofburst 6 120 3\n") == 1 && c2.chg_spoof_n == 3, "spoofburst out of range");
    CHECK(gen4_cfg_from_text(&c2, "gen4link 1\nchglisten -5\nbms 500 0x1FFFFFFFF\nalive 99999999999999999999\n") == 3 &&
          c2.chg_listen_s == 5 && c2.bms_base == 0, "negative / too large numbers taken");
    CHECK(gen4_cfg_from_text(&c2, "gen4link 1\nquiet 0\npdo 0\nbmswake 0 30\nchglisten 8\nsleepconn 1\n") == 0 && !c2.quiet &&
          !c2.use_pdo && c2.bms_wake_s == 0 && c2.chg_check_min == 30 && c2.chg_listen_s == 8 && c2.sleep_conn,
          "quiet, bmswake, chglisten, sleepconn");
    CHECK(gen4_cfg_from_text(&c2, "gen4link 1\npdo 2\n") == 0 && c2.use_pdo == 1, "pdo 2 (1.3.0 mode) read as on");
    CHECK(gen4_cfg_from_text(&c2, "gen4link 1\npdo 3\n") == 1, "pdo 3 refused");
    CHECK(!c.ble_lock && !strstr(txt, "blelock"), "no lock by default (and no line for it)");
    CHECK(gen4_cfg_from_text(&c2, "gen4link 1\nblelock 1\n") == 0 && c2.ble_lock, "blelock 1 read");
    {
        char t2[GEN4_CFG_TEXT_MAX];
        gen4_cfg_to_text(&c2, t2, sizeof(t2));
        CHECK(strstr(t2, "\nblelock 1\n") != NULL, "blelock written back");
    }
    CHECK(gen4_cfg_from_text(&c2, "gen4link 1\nblelock 2\n") == 1, "blelock 2 refused");
    CHECK(gen4_cfg_from_text(&c2, "gen4link 1\nbootdelay 600\n") == 0 && c2.boot_delay_s == GEN4_BOOT_DELAY_MAX_S,
          "bootdelay 600 (older) cut to %u", (unsigned)c2.boot_delay_s);
    CHECK(gen4_cfg_from_text(&c2, "gen4link 1\nbmswake 5000 1\n") == 1, "bmswake range");
    skipped = gen4_cfg_from_text(&c2, "gen4link 1\nbootdelay 0\nblepin 012345\n");
    CHECK(skipped == 0 && c2.boot_delay_s == 0 && c2.ble_passkey == 12345, "bootdelay 0, passkey with leading zero: %ld",
          (long)c2.ble_passkey);
    CHECK(gen4_cfg_to_text(&c2, txt2, sizeof(txt2)) && strstr(txt2, "blepin 012345\n"), "passkey written with 6 digits");
    CHECK(c.bms_kbit == 500 && c.bms_base == 0 && strstr(txt, "bms 500 0x00000000\n"), "bms defaults");
    CHECK(gen4_cfg_from_text(&c2, "gen4link 1\nbms 250 0x00112230\n") == 0 && c2.bms_kbit == 250 && c2.bms_base == 0x112230,
          "bms line");
    /* charger control: defaults, a round trip, bad values */
    CHECK(c.chg_bus == 0 && c.chg_spoof_a_da == 10 && c.chg_on_values == 5 && strstr(txt, "chgctl 0 0 0 0 0 0 0 10 5\n"),
          "charger control defaults");
    skipped = gen4_cfg_from_text(&c2, "gen4link 1\nchgctl 1 576 250 30 3500 1 0 20 4\n");
    CHECK(skipped == 0 && c2.chg_bus == 1 && c2.chg_v_dv == 576 && c2.chg_a_da == 250 && c2.chg_low_a_da == 30 &&
          c2.chg_low_mv == 3500 && c2.chg_spoof && c2.chg_spoof_v_dv == 0 && c2.chg_spoof_a_da == 20 && c2.chg_on_values == 4,
          "chgctl read");
    CHECK(gen4_cfg_to_text(&c2, txt2, sizeof(txt2)) && strstr(txt2, "chgctl 1 576 250 30 3500 1 0 20 4\n"), "chgctl written");
    skipped = gen4_cfg_from_text(&c2, "gen4link 1\nchgctl 2 576 250 30 3500 1 0 20 4\nchgctl 1 576 250\n");
    CHECK(skipped == 2 && c2.chg_bus == 0, "chgctl bad bus / too short skipped: %d", skipped);
    skipped = gen4_cfg_from_text(&c2, "gen4link 1\nbootdelay 601\nblepin 12345\nblepin 1234567\nblepin 12a456\nblepin off\n");
    CHECK(skipped == 5 && c2.boot_delay_s == 10 && c2.ble_passkey == 654321, "bad values (and PIN off) skipped: %d", skipped);

    /* apply: node 2 dropped, node 9 added, node 1 signals replaced, timeout set */
    gen4_cfg_from_text(&c2, "gen4link 1\ntimeout 80\nnode 1\nsig 1 rpm 40\nnode 9\nsig 9 vbat 500\n");
    gen4_cfg_apply(&c2, &g_bus);
    g_bus.node_boot_ms = 0;          /* the tests' boot-ups: no wait (tested in test_key_cycle) */
    run(200);
    CHECK(gen4_bus_node(&g_bus, 2) == NULL && gen4_bus_node(&g_bus, 9) != NULL, "nodes replaced");
    CHECK(monitor_count(&N1->mon) == 1 && item(N1, "rpm") && item(N1, "rpm")->period_ms == 40, "node 1 signals replaced");
    CHECK(N1->sdo.timeout_ms == 80 && g_bus.scout.timeout_ms == 80, "timeout applied");
}

static void test_settings(void)
{
    printf("stored settings: probe, ident, fails, retry, faultlist, resync\n");
    static gen4_cfg_t c;
    static char txt[GEN4_CFG_TEXT_MAX];
    gen4_cfg_from_bus(&c, &g_bus);
    CHECK(c.probe_ms == 2000 && c.ident_tries == 6 && c.max_fails == 3 && c.retry_ms == 30000 && c.fault_list_auto,
          "defaults from the bus");

    int skipped = gen4_cfg_from_text(&c, "gen4link 1\nprobe 0\nident 2\nfails 1\nretry 5000\nfaultlist 0\n"
                                         "node 1\nresync 1 60000\nsig 1 rpm 40\nnode 9\nretry 10\nprobe 50\n");
    CHECK(skipped == 2 && c.probe_ms == 0 && c.ident_tries == 2 && c.max_fails == 1 && c.retry_ms == 5000 &&
          !c.fault_list_auto && c.node[0].resync_ms == 60000, "parsed (%d skipped: out of range)", skipped);
    CHECK(gen4_cfg_to_text(&c, txt, sizeof(txt)) && strstr(txt, "probe 0\n") && strstr(txt, "faultlist 0\n") &&
          strstr(txt, "node 1\nresync 1 60000\n"), "written:\n%s", txt);
    gen4_cfg_apply(&c, &g_bus);
    g_bus.node_boot_ms = 0;          /* the tests' boot-ups: no wait (tested in test_key_cycle) */
    run(10);
    CHECK(g_bus.probe_ms == 0 && g_bus.ident_tries == 2 && g_bus.max_fails == 1 && g_bus.retry_ms == 5000 &&
          !g_bus.fault_list_auto && N1->fault_resync_ms == 60000 && N1->mon.max_fails == 1 && N1->mon.retry_ms == 5000,
          "applied to the bus and the monitors");

    /* fails 1, retry 5 s */
    od_get(&sims[0], 0x4602, 12)->silent = true;
    monitor_add(&N1->mon, gen4_signal_find("trq_act"), 20);
    run(1000);
    monitor_item_t *ta = item(N1, "trq_act");
    CHECK(ta->state == MON_SIG_SUSPENDED && ta->reads == 1, "suspended after 1 failure: %u reads", (unsigned)ta->reads);
    run(5000);
    CHECK(ta->reads == 2, "retried after 5 s: %u reads", (unsigned)ta->reads);
    od_get(&sims[0], 0x4602, 12)->silent = false;
    monitor_remove(&N1->mon, gen4_signal_find("trq_act"));

    /* probe 0: node 9 (configured, absent) is never probed on an active bus */
    gen4_node_t *n9 = gen4_bus_node(&g_bus, 9);
    uint32_t tr9 = n9->sdo.transfers;
    run(6000);
    CHECK(n9->sdo.transfers == tr9, "absent node probed %u times", (unsigned)(n9->sdo.transfers - tr9));

    /* faultlist off: reconnect doesn't read 0x5300 */
    uint8_t nf = N1->faults.n;
    int ef = ev_faults[1];
    sims[0].active[0] = 0x52C2; sims[0].n_active = 1;
    sims[0].unplugged = true;
    run(2500);
    sims[0].unplugged = false;
    run(2000);
    CHECK(N1->online && N1->faults.n == nf && ev_faults[1] == ef, "no fault-list read: n=%u, %d events",
          N1->faults.n, ev_faults[1] - ef);

    gen4_cfg_defaults(&c);                          /* back to defaults, keep nodes 1 and 9 */
    gen4_cfg_from_text(&c, "gen4link 1\nnode 1\nsig 1 rpm 40\nnode 9\n");
    gen4_cfg_apply(&c, &g_bus);
    g_bus.node_boot_ms = 0;          /* the tests' boot-ups: no wait (tested in test_key_cycle) */
    run(10);
    CHECK(g_bus.probe_ms == 2000 && g_bus.fault_list_auto && N1->fault_resync_ms == 0, "defaults restored");
}

static void test_silent_bus(void)
{
    printf("silent bus: nothing is sent\n");
    for (int k = 0; k < SIM_NODES; k++) sims[k].unplugged = true;
    run(5000);
    uint32_t tx = g_tx_frames;
    run(20000);
    CHECK(g_tx_frames == tx, "%u frames sent on a silent bus", (unsigned)(g_tx_frames - tx));
    CHECK(!N1->online, "node 1 offline");
    for (int k = 0; k < SIM_NODES; k++) { sims[k].unplugged = false; sim_bootup(&sims[k]); }
    run(1000);
    CHECK(N1->online, "node 1 back after boot-up");
}

static void test_silent(void)
{
    printf("silent: nothing sent without a listener\n");
    run(2000);
    CHECK(N1->online, "node 1 online before");
    uint32_t r0 = N1->mon.it[0].reads, f0 = N1->sdo.failures;
    gen4_bus_set_silent(&g_bus, true);
    run(200);                                                   /* a transfer on the bus finishes */
    uint32_t tx = g_tx_frames;
    run(10000);
    CHECK(g_tx_frames == tx, "%u frames sent while silent", (unsigned)(g_tx_frames - tx));
    CHECK(N1->online, "node 1 still online (heartbeats heard)");
    done_flag = false;                                          /* the console still works */
    sdo_read(&N1->sdo, 0x5100, 1, GEN4_TAG_USER, sdo_done, NULL);
    CHECK(run_until_done(200) && done_res.err == SDO_OK, "console read while silent: err %d", done_res.err);
    uint32_t r1 = N1->mon.it[0].reads;
    gen4_bus_set_silent(&g_bus, false);
    run(2000);
    CHECK(N1->mon.it[0].reads > r1 && r1 >= r0, "polling resumes: %u -> %u", (unsigned)r1, (unsigned)N1->mon.it[0].reads);
    CHECK(N1->online && N1->sdo.failures == f0, "no failures from the silence: %u", (unsigned)(N1->sdo.failures - f0));
}

static void test_pdo(void)
{
    printf("PDOs: values from a cyclic TPDO, no SDO polling of them\n");
    sim_node_t *s = &sims[0];
    /* TPDO1 on 0x181, every 20 ms: speed (32 bit), battery voltage (16), battery current (16) */
    od_u(s, 0x1800, 1, 0x181, 4, false);
    od_u(s, 0x1800, 2, 254, 1, false);
    od_u(s, 0x1800, 5, 20, 2, false);
    od_u(s, 0x1A00, 0, 3, 1, false);
    od_u(s, 0x1A00, 1, 0x606C0020u, 4, false);
    od_u(s, 0x1A00, 2, 0x51000110u, 4, false);
    od_u(s, 0x1A00, 3, 0x51000210u, 4, false);
    od_u(s, 0x1801, 1, 0x281u, 4, false);                      /* TPDO2 valid, but never sent */
    od_u(s, 0x1801, 2, 254, 1, false);
    od_u(s, 0x1A01, 0, 1, 1, false);
    od_u(s, 0x1A01, 1, 0x51000110u, 4, false);
    od_u(s, 0x1802, 1, 0x80000381u, 4, false);                 /* TPDO3 not enabled */
    /* a new start: the set-ups are read when the node comes online */
    s->unplugged = true; run(2500); s->unplugged = false; sim_bootup(s); run(1500);
    CHECK(N1->online && N1->pdo.state == GEN4_PDO_READY && N1->pdo.n == 2 && !N1->pdo.want,
          "set-ups read on online: state %u, %u enabled TPDOs", N1->pdo.state, N1->pdo.n);
    CHECK(N1->pdo.p[0].cob == 0x181 && N1->pdo.p[0].num == 0 && N1->pdo.p[0].n == 3 && N1->pdo.p[0].bytes == 8 &&
          N1->pdo.p[0].event_ms == 20 && N1->pdo.p[0].e[1].pos == 32, "mapping");
    CHECK(N1->pdo.p[1].cob == 0x281 && N1->pdo.p[1].num == 1, "TPDO2 (enabled, never sent) known, TPDO3 skipped");
    const gen4_signal_t *sigs[3] = { gen4_signal_find("rpm"), gen4_signal_find("vbat"), gen4_signal_find("t_hs") };
    const uint32_t per[3] = { 100, 100, 200 };
    CHECK(monitor_view(&N1->mon, sigs, per, 3) == 0, "view");
    run(500);                                                    /* PDO not sent yet: rpm polled */
    uint32_t polled = s->reads_606c;
    CHECK(polled >= 3, "speed polled without a PDO: %u", (unsigned)polled);
    CHECK(item(N1, "vbat")->pdo == 0, "enabled but silent TPDO2: vbat still polled, not taken from it");
    s->pdo_ms = 20;
    run(300);
    CHECK(N1->pdo.heard[0] > 5 && N1->pdo.heard[1] == 0, "frames counted per COB-ID");
    uint32_t r0 = s->reads_606c, hs0 = item(N1, "t_hs")->reads;
    run(3000);
    CHECK(s->reads_606c == r0, "speed read %u times while the PDO comes", (unsigned)(s->reads_606c - r0));
    CHECK(item(N1, "t_hs")->reads > hs0 + 10, "not mapped: still polled (%u)", (unsigned)(item(N1, "t_hs")->reads - hs0));
    monitor_item_t *rp = item(N1, "rpm"), *vb = item(N1, "vbat");
    CHECK(rp->pdo > 100 && rp->value == -1234.0f && rp->err == SDO_OK, "speed from the PDO: %g (%u)", (double)rp->value, (unsigned)rp->pdo);
    CHECK(vb->pdo > 100 && vb->value > 48.0f && vb->value < 48.5f, "voltage from the PDO: %g", (double)vb->value);
    CHECK(N1->pdo.p[0].interval_ms >= 19 && N1->pdo.p[0].interval_ms <= 21, "interval %u ms", (unsigned)N1->pdo.p[0].interval_ms);
    uint32_t b0 = N1->mon.batches;
    run(1000);
    CHECK(N1->mon.batches - b0 <= 12, "reports limited: %u per second", (unsigned)(N1->mon.batches - b0));
    /* a slow PDO (every 500 ms) still replaces the 100 ms polling */
    s->pdo_ms = 500;
    run(2000);
    r0 = s->reads_606c;
    run(3000);
    CHECK(s->reads_606c == r0, "slow PDO: speed read %u times", (unsigned)(s->reads_606c - r0));
    /* PDO stops (e.g. node pre-operational): polling comes back */
    s->pdo_ms = 0;
    run(2000);
    r0 = s->reads_606c;
    run(1000);
    CHECK(s->reads_606c >= r0 + 8, "polled again after the PDO stopped: %u", (unsigned)(s->reads_606c - r0));
    /* a TPDO on a COB-ID of its own below 0x180 (as a Gen4 set up in DVT: 0x168) */
    od_u(s, 0x1800, 1, 0x168, 4, false);
    s->unplugged = true; run(2500);
    s->unplugged = false; sim_bootup(s);
    s->pdo_ms = 20;
    run(2000);
    CHECK(N1->online && N1->pdo.n >= 1 && N1->pdo.p[0].cob == 0x168, "TPDO on 0x168 read: cob 0x%X", (unsigned)N1->pdo.p[0].cob);
    CHECK(monitor_view(&N1->mon, sigs, per, 3) == 0, "view again");
    run(1000);
    r0 = s->reads_606c;
    run(3000);
    CHECK(s->reads_606c == r0 && item(N1, "rpm")->value == -1234.0f, "speed from the PDO on 0x168: read %u times",
          (unsigned)(s->reads_606c - r0));
    s->pdo_ms = 0;
    od_u(s, 0x1800, 1, 0x181, 4, false);
    monitor_view_end(&N1->mon);
    /* PDOs off: set-up not read, even with the PDO on the bus */
    g_bus.use_pdo = 0;
    s->unplugged = true; run(2500); s->unplugged = false; sim_bootup(s);
    s->pdo_ms = 20;
    run(1500);
    CHECK(N1->online && N1->pdo.state == GEN4_PDO_UNREAD && N1->pdo.n == 0, "use_pdo off: not read");
    s->pdo_ms = 0;
    g_bus.use_pdo = 1;
    od_u(s, 0x1800, 1, 0x80000181u, 4, false);                 /* leave node 1 without a valid TPDO */
    od_u(s, 0x1801, 1, 0x80000281u, 4, false);
    od_u(s, 0x1802, 1, 0x80000382u, 4, false);
}

static void test_boot_hold_and_reset(void)
{
    printf("start-up hold, polling reset\n");
    /* a fresh start: everything restarts, we hold for 10 s */
    for (int k = 0; k < SIM_NODES; k++) sims[k].unplugged = true;
    run(3000);
    gen4_bus_hold(&g_bus, 10000);
    memset(g_bus.seen, 0, sizeof(g_bus.seen));
    for (int k = 0; k < SIM_NODES; k++) { sims[k].unplugged = false; sim_bootup(&sims[k]); }
    uint32_t tx = g_tx_frames;
    int ready = ev_ready;
    run(9000);
    CHECK(g_tx_frames == tx, "%u frames sent during the hold", (unsigned)(g_tx_frames - tx));
    CHECK(g_bus.seen[1].seen && g_bus.seen[3].seen && g_bus.seen[1].id_state == GEN4_ID_UNKNOWN, "nodes heard, not identified");
    CHECK(!N1->online && gen4_bus_hold_left(&g_bus) > 0, "not polling yet, %u ms left", (unsigned)gen4_bus_hold_left(&g_bus));

    done_flag = false;                                          /* a direct request still runs */
    sdo_read(&N1->sdo, 0x5100, 1, GEN4_TAG_USER, sdo_done, NULL);
    CHECK(run_until_done(200) && done_res.err == SDO_OK, "console read during the hold: err %d", done_res.err);

    run(1500);
    CHECK(ev_ready == ready + 1 && gen4_bus_hold_left(&g_bus) == 0, "hold over");
    CHECK(N1->online && g_bus.seen[3].id_state == GEN4_ID_GEN4, "identified and online after the hold");
    CHECK(item(N1, "rpm")->reads > 10, "polling: %u reads", (unsigned)item(N1, "rpm")->reads);

    /* reset: an n/a signal is tried again, counters cleared */
    od_remove(&sims[0], 0x4602, 41);
    monitor_add(&N1->mon, gen4_signal_find("cb_ibat_reg"), 100);
    run(500);
    monitor_item_t *cr = item(N1, "cb_ibat_reg");
    CHECK(cr->state == MON_SIG_UNSUPPORTED && cr->reads == 1, "n/a: state %u", cr->state);
    od_u(&sims[0], 0x4602, 41, 0x8000, 2, true);                /* object there now */
    run(1000);
    CHECK(cr->reads == 1, "n/a not retried by itself");
    gen4_node_reset_monitor(N1);
    run(1);
    CHECK(item(N1, "rpm")->reads <= 1, "counters cleared: rpm %u", (unsigned)item(N1, "rpm")->reads);
    run(500);
    CHECK(cr->state == MON_SIG_OK && cr->value == 0.5f && cr->reads >= 4, "retried after reset: state %u, %u reads",
          cr->state, (unsigned)cr->reads);
}

static void test_views(void)
{
    printf("views: temporary polling sets\n");
    monitor_t *m = &N1->mon;
    monitor_item_t *rpm = item(N1, "rpm");
    CHECK(rpm && rpm->period_ms == 40 && !m->view, "stored: rpm every 40 ms");

    /* view: vbat fast, rpm slow; stored signals not in the view are paused */
    const gen4_signal_t *vs[] = { gen4_signal_find("vbat"), gen4_signal_find("rpm") };
    const uint32_t vp[] = { 20, 500 };
    CHECK(monitor_view(m, vs, vp, 2) == 0 && m->view, "view set");
    run(10);
    monitor_item_t *vb = item(N1, "vbat"), *cr = item(N1, "cb_ibat_reg");
    uint32_t r0 = rpm->reads, v0 = vb->reads, c0 = cr->reads;
    run(1000);
    CHECK(vb->reads - v0 >= 45, "vbat at 20 ms: %u", (unsigned)(vb->reads - v0));
    CHECK(rpm->reads - r0 <= 3, "rpm at 500 ms: %u", (unsigned)(rpm->reads - r0));
    CHECK(cr->reads == c0, "stored-only signal paused: %u", (unsigned)(cr->reads - c0));
    CHECK(monitor_count(m) == 2 && monitor_active_count(m) == 2, "stored %u, active %u",
          (unsigned)monitor_count(m), (unsigned)monitor_active_count(m));

    /* a view is not the configuration */
    static gen4_cfg_t c;
    gen4_cfg_defaults(&c);
    gen4_cfg_from_bus(&c, &g_bus);
    CHECK(c.node[0].id == 1 && c.node[0].n == 2, "stored selection unchanged: %u signals", c.node[0].n);

    /* changing the stored selection during a view: kept for later, not polled now */
    monitor_add(m, gen4_signal_find("t_hs"), 100);
    run(500);
    CHECK(item(N1, "t_hs")->reads == 0, "added during the view: waits");

    /* empty view: node paused */
    CHECK(monitor_view(m, NULL, NULL, 0) == 0, "empty view");
    run(50);
    uint32_t f = g_frames_on_bus[0x601];
    run(1000);
    CHECK(g_frames_on_bus[0x601] - f <= 2, "paused node: %u frames", (unsigned)(g_frames_on_bus[0x601] - f));
    CHECK(N1->online, "still online (heartbeat)");

    /* end: stored selection back at its rates; view-only signal gone */
    monitor_view_end(m);
    run(10);
    r0 = rpm->reads;
    run(1000);
    CHECK(!m->view && rpm->reads - r0 >= 22, "rpm back at 40 ms: %u", (unsigned)(rpm->reads - r0));
    CHECK(item(N1, "vbat") == NULL, "view-only signal dropped");
    CHECK(item(N1, "t_hs") && item(N1, "t_hs")->reads >= 9, "signal added during the view now polled");
    CHECK(monitor_view(m, vs, (const uint32_t[]){ 20, 0 }, 2) == -1, "period 0 rejected");
    monitor_view_end(m);
}

/* a request on the bus that the core didn't send: DVT, or another SDO client */
static void foreign(uint32_t id)
{
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = id; f.dlc = 8; f.data[0] = 0x40;
    gen4_bus_on_frame(&g_bus, &f);
}

static void test_own_server_and_yield(void)
{
    printf("own SDO server found automatically; yielding to other clients\n");
    N1 = gen4_bus_add_node(&g_bus, 1);              /* earlier tests may have removed them */
    N2 = gen4_bus_add_node(&g_bus, 2);
    CHECK(N1 && N2, "both nodes configured");
    run(100);
    gen4_node_auto_channel(N1);
    gen4_node_auto_channel(N2);
    for (int k = 0; k < 2; k++) for (int i = 1; i < 4; i++) sims[k].srv_cob[i][0] = sims[k].srv_cob[i][1] = 0x80000000u;
    sims[0].srv_cob[1][0] = 0x681; sims[0].srv_cob[1][1] = 0x6A1;     /* node 1: server 2 */
    sims[0].level = sims[1].level = 0;
    monitor_add(&N1->mon, gen4_signal_find("vbat"), 50);
    monitor_add(&N2->mon, gen4_signal_find("vbat"), 50);
    monitor_start(&N1->mon);
    monitor_start(&N2->mon);
    sim_bootup(&sims[0]);
    sim_bootup(&sims[1]);
    run(1500);
    CHECK(N1->server == 2 && N1->sdo.cob_req == 0x681 && N1->sdo.cob_resp == 0x6A1,
          "node 1 uses server 2: server %u 0x%X", N1->server, N1->sdo.cob_req);
    CHECK(N2->server == 0 && N2->sdo.cob_req == 0x602, "node 2 stays on the default server");
    CHECK(ev_channel[1] > 0 && N1->online && N2->online, "both online");
    uint32_t d = g_frames_on_bus[0x601], o = g_frames_on_bus[0x681];
    run(1000);
    CHECK(g_frames_on_bus[0x681] - o >= 15 && g_frames_on_bus[0x601] == d, "node 1 polled on its own server only");

    /* DVT on a default server: node 2 pauses, node 1 carries on */
    int p1 = ev_paused[1], p2 = ev_paused[2], r2 = ev_resumed[2];
    uint32_t f2 = g_frames_on_bus[0x602];
    o = g_frames_on_bus[0x681];
    foreign(0x601);
    run(1000);
    CHECK(ev_paused[2] == p2 + 1 && ev_paused[1] == p1, "node 2 paused, node 1 not");
    CHECK(g_frames_on_bus[0x602] == f2, "nothing sent to node 2: %u", (unsigned)(g_frames_on_bus[0x602] - f2));
    CHECK(g_frames_on_bus[0x681] - o >= 15, "node 1 still polled: %u", (unsigned)(g_frames_on_bus[0x681] - o));
    foreign(0x601);
    run(g_bus.yield_ms - 200);
    CHECK(N2->yielding && g_frames_on_bus[0x602] == f2, "quiet time starts again at each request");
    run(800);
    CHECK(!N2->yielding && ev_resumed[2] == r2 + 1 && g_frames_on_bus[0x602] > f2, "node 2 resumed");

    /* someone else on node 1's own server: node 1 pauses */
    o = g_frames_on_bus[0x681];
    foreign(0x681);
    run(1000);
    CHECK(N1->yielding && !N2->yielding && g_frames_on_bus[0x681] == o, "node 1 paused for its own server");
    run(g_bus.yield_ms);
    CHECK(!N1->yielding && g_frames_on_bus[0x681] > o, "node 1 resumed");

    /* configured but silent server (not yet restarted): stays on the default one */
    sims[1].srv_cob[2][0] = 0x682; sims[1].srv_cob[2][1] = 0x6A2;
    sims[1].srv_dead = 2;
    sim_bootup(&sims[1]);
    run(1500);
    CHECK(N2->server == 0 && N2->online, "silent server not used: server %u", N2->server);
    sims[1].srv_dead = 0;

    /* two nodes with the same COB-IDs: neither uses them */
    sims[1].srv_cob[2][0] = 0x681; sims[1].srv_cob[2][1] = 0x6A1;
    sim_bootup(&sims[1]);
    run(1500);
    CHECK(N1->server == 0 && N2->server == 0, "clash: both on the default server (%u, %u)", N1->server, N2->server);

    /* a channel chosen by hand stays */
    sims[1].srv_cob[2][0] = sims[1].srv_cob[2][1] = 0x80000000u;
    sim_bootup(&sims[1]);
    run(1500);
    gen4_node_default_channel(N1);
    sim_bootup(&sims[0]);
    run(1500);
    CHECK(N1->server == 0 && N1->sdo.cob_req == 0x601, "manual default kept");
    gen4_node_auto_channel(N1);
    run(1500);
    CHECK(N1->server == 2, "automatic again: server %u", N1->server);
    gen4_node_default_channel(N1);
    run(200);
}

int main(void)
{
    sim_init_node(&sims[0], 1, 772, -1234);         /* 48.25 V */
    sim_init_node(&sims[1], 2, 800, 2500);          /* 50 V */
    sim_init_node(&sims[2], 3, 800, 0);             /* Gen4, not configured */
    sim_init_node(&sims[3], 4, 900, 0);             /* Gen4 without heartbeat */
    sim_init_node(&sims[4], 5, 0, 0);               /* same vendor, other product (0x0402....) */
    sim_init_node(&sims[5], 6, 0, 0);               /* other vendor */
    sims[0].active[0] = 0x5041; sims[0].active[1] = 0x4681; sims[0].n_active = 2;
    sims[1].active[0] = 0x4602; sims[1].n_active = 1;
    /* node 2: older firmware, OD revision 0x1E, no 0x4602,40 */
    od_get(&sims[1], 0x1018, 3)->data[0] = 0x1E;
    od_remove(&sims[1], 0x4602, 40);
    sims[3].no_heartbeat = true;
    od_get(&sims[4], 0x1018, 2)->data[3] = 0x04; od_get(&sims[4], 0x1018, 2)->data[2] = 0x02;
    od_get(&sims[4], 0x1018, 2)->data[1] = 0x18; od_get(&sims[4], 0x1018, 2)->data[0] = 0x14;
    od_get(&sims[5], 0x1018, 1)->data[0] = 0x99;

    gen4_bus_init(&g_bus, &g_if, on_event, NULL);
    N1 = gen4_bus_add_node(&g_bus, 1);
    N2 = gen4_bus_add_node(&g_bus, 2);
    for (int k = 0; k < SIM_NODES; k++) if (k != 3) sim_bootup(&sims[k]);   /* node 4's boot-up was before we started */
    run(500);

    test_discovery();
    test_no_heartbeat();
    test_identify();
    test_write_whitelist();
    test_faults_on_online();
    test_rates_two_nodes();
    test_missing_and_silent_objects();
    test_emcy();
    test_one_node_offline();
    test_reboot();
    test_key_cycle();
    test_sdo_server_2();
    test_late_answer();
    test_segmented_and_aborts();
    test_resync_and_remove();
    test_fault_table();
    test_config();
    test_settings();
    test_silent_bus();
    test_silent();
    test_pdo();
    test_boot_hold_and_reset();
    test_views();
    test_own_server_and_yield();

    CHECK(g_lock_nested == 0, "the core took its lock while holding it %d time(s)", g_lock_nested);
    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
