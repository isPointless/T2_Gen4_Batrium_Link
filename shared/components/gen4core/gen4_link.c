/*
 * gen4_link.c -- the bus: discovery, identification, online state, polling, EMCY
 * and faults per node. See gen4_link.h.
 */
#include "gen4_link.h"
#include <string.h>

#define BUS_ACTIVE_MS     3000u    /* "bus active": any frame within this time     */

static const uint32_t ident_backoff_ms[] = { 2000u, 10000u, 30000u, 60000u, 300000u };

static uint32_t now(const gen4_bus_t *b) { return b->can->now_ms(b->can->ctx); }
static void lock(gen4_bus_t *b)   { if (b->can->lock)   b->can->lock(b->can->ctx); }
static void unlock(gen4_bus_t *b) { if (b->can->unlock) b->can->unlock(b->can->ctx); }
static bool due(uint32_t t, uint32_t at) { return (int32_t)(t - at) >= 0; }

static void emit(gen4_bus_t *b, gen4_evt_type_t type, uint8_t node_id, gen4_node_t *n,
                 const gen4_emcy_t *emcy, const gen4_seen_t *seen)
{
    if (!b->cb) return;
    gen4_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.t_ms = now(b);
    ev.node_id = node_id;
    ev.node = n;
    ev.emcy = emcy;
    ev.seen = seen;
    b->cb(b->user, &ev);
}

const char *gen4_id_state_name(uint8_t s)
{
    switch (s) {
    case GEN4_ID_UNKNOWN:   return "unknown";
    case GEN4_ID_BUSY:      return "identifying";
    case GEN4_ID_GEN4:      return "Gen4";
    case GEN4_ID_OTHER:     return "other";
    case GEN4_ID_NO_ANSWER: return "no answer";
    default:                return "?";
    }
}

/* configured node by id, also while it is being removed (frames still routed) */
static gen4_node_t *find_node(gen4_bus_t *b, uint8_t id)
{
    for (int i = 0; i < GEN4_MAX_NODES; i++)
        if (b->nodes[i].used && !b->nodes[i].remove_req && b->nodes[i].id == id) return &b->nodes[i];
    return NULL;
}

/* ------------------------------------------------------------- discovery */

static void heard(gen4_bus_t *b, uint8_t id, uint8_t src, uint32_t t)
{
    if (id < 1 || id > 127) return;
    gen4_seen_t *s = &b->seen[id];
    bool first = !s->seen;
    bool back = s->seen && t - s->t_last >= b->alive_ms;     /* heard again after it went offline */
    if (first) {
        memset(s, 0, sizeof(*s));
        s->nmt = 0xFF;
        s->t_first = t;
        s->t_id_next = t;
        s->seen = true;
    }
    s->src |= src;
    s->t_last = t;
    /* first heard, or back (a key switched on again): clients see it alive before it is
     * identified and polled ("starting up") */
    if (first || back) emit(b, GEN4_EVT_SEEN, id, find_node(b, id), NULL, s);
}

bool gen4_bus_alive(const gen4_bus_t *b, uint8_t id)
{
    if (id < 1 || id > 127 || !b->seen[id].seen) return false;
    return now(b) - b->seen[id].t_last < b->alive_ms;
}

static bool bus_active(const gen4_bus_t *b, uint32_t t)
{
    return b->t_rx_any != 0 && t - b->t_rx_any < BUS_ACTIVE_MS;
}

/* ------------------------------------------------------------- identification */

enum { SCOUT_IDENT, SCOUT_SERVERS, SCOUT_TRY };

static void scout_servers_start(gen4_bus_t *b);

static bool is_gen4(const gen4_bus_t *b)
{
    return b->scout_has_vendor && b->scout_vendor == GEN4_VENDOR_ID &&
           b->scout_has_product && (b->scout_product >> 24) == 0x07u;
}

static void scout_finish(gen4_bus_t *b)
{
    uint8_t id = b->scout_id;
    gen4_seen_t *s = &b->seen[id];
    uint32_t t = now(b);
    b->scout_id = 0;

    /* no vendor ID read: it didn't answer, or it aborted the reads (a Gen4 does while it
     * is still starting after the key is switched on). Not "another device": try again
     * later. Every CANopen device has 0x1018 sub 1. */
    if (!b->scout_has_vendor) {
        s->id_state = GEN4_ID_NO_ANSWER;
        uint8_t k = s->id_fails < sizeof(ident_backoff_ms) / sizeof(ident_backoff_ms[0])
                  ? s->id_fails : (uint8_t)(sizeof(ident_backoff_ms) / sizeof(ident_backoff_ms[0]) - 1);
        s->t_id_next = t + ident_backoff_ms[k];
        if (s->id_fails < 255) s->id_fails++;
    } else {
        s->vendor = b->scout_vendor;
        s->product = b->scout_product;
        s->revision = b->scout_rev;
        memcpy(s->sw, b->scout_sw, sizeof(s->sw));
        bool gen4 = is_gen4(b);
        s->id_state = gen4 ? GEN4_ID_GEN4 : GEN4_ID_OTHER;
        s->id_fails = 0;
        gen4_node_t *n = find_node(b, id);
        if (n && gen4) {
            monitor_set_revision(&n->mon, s->revision);
            monitor_reset(&n->mon, true);                /* new identification: retry all */
        }
    }
    gen4_node_t *n = find_node(b, id);
    emit(b, GEN4_EVT_IDENT, id, n, NULL, s);
    if (n && s->id_state == GEN4_ID_GEN4) emit(b, GEN4_EVT_CHANNEL, id, n, NULL, s);
    if (s->boot_again) {                                 /* it restarted meanwhile: once more */
        s->boot_again = false;
        s->id_state = GEN4_ID_UNKNOWN;
        s->id_fails = 0;
        s->t_id_next = t + b->node_boot_ms;
    }
}

/* -------------------------------------------------- the node's own SDO server */

static void channel_default(gen4_node_t *n)
{
    n->server = 0;
    sdo_set_node(&n->sdo, n->id);
}

/* usable settings of an SDO server: sub 1 and 2 of 0x1201..0x1203 of node id */
static bool server_usable(const uint32_t cob[2], uint8_t id, uint16_t *req, uint16_t *resp)
{
    uint32_t r = cob[0], a = cob[1];
    if ((r & 0xA0000000u) || (a & 0xA0000000u)) return false;        /* invalid or 29-bit */
    if (r == 0 || a == 0 || r > 0x7FFu || a > 0x7FFu || r == a) return false;
    if (r == 0x600u + id) return false;
    *req = (uint16_t)r;
    *resp = (uint16_t)a;
    return true;
}

/* Two nodes with the same COB-IDs would both answer: neither may use them. Looks at
 * what the other configured nodes have set up, and takes it away from those using it. */
static bool server_clash(gen4_bus_t *b, const gen4_node_t *n, uint16_t req, uint16_t resp)
{
    bool clash = false;
    for (int i = 0; i < GEN4_MAX_NODES; i++) {
        gen4_node_t *o = &b->nodes[i];
        if (!o->used || o->remove_req || o == n) continue;
        bool same = false;
        for (int k = 0; o->srv_known && k < 3; k++) {
            uint16_t oreq, oresp;
            if (server_usable(o->srv_cfg[k], o->id, &oreq, &oresp) && (oreq == req || oresp == resp)) same = true;
        }
        if (!same) continue;
        clash = true;
        if (!o->server) continue;
        uint16_t uses_req = o->sdo.chan_pending ? o->sdo.new_req : o->sdo.cob_req;
        uint16_t uses_resp = o->sdo.chan_pending ? o->sdo.new_resp : o->sdo.cob_resp;
        if (uses_req != req && uses_resp != resp) continue;
        (void)sdo_cancel(&o->sdo, GEN4_TAG_MONITOR);
        channel_default(o);
        emit(b, GEN4_EVT_CHANNEL, o->id, o, NULL, &b->seen[o->id]);
    }
    return clash;
}

static void scout_try_cb(void *user, const sdo_result_t *r);

/* try the next candidate from index k on; finishes the identification if none is left */
static void scout_try(gen4_bus_t *b, int k)
{
    gen4_node_t *n = find_node(b, b->scout_id);
    for (; n && !n->chan_manual && k < 3; k++) {
        uint16_t req, resp;
        if (!server_usable(b->scout_cob[k], n->id, &req, &resp) || server_clash(b, n, req, resp)) continue;
        b->scout_phase = SCOUT_TRY;
        b->scout_cand = (uint8_t)k;
        sdo_set_channel(&b->scout, req, resp);
        if (sdo_read(&b->scout, 0x1018, 4, GEN4_TAG_IDENTIFY, scout_try_cb, b) == SDO_OK) return;
    }
    scout_finish(b);
}

static void scout_try_cb(void *user, const sdo_result_t *r)
{
    gen4_bus_t *b = (gen4_bus_t *)user;
    if (!b->scout_id || r->err == SDO_ERR_CANCELLED) return;
    int k = b->scout_cand;
    gen4_node_t *n = find_node(b, b->scout_id);
    uint16_t req, resp;
    int64_t v = 0;
    if (n && !n->chan_manual && r->err == SDO_OK && sdo_result_int(r, false, &v) == SDO_OK &&
        (uint32_t)v == b->scout_serial && server_usable(b->scout_cob[k], n->id, &req, &resp)) {
        n->server = (uint8_t)(k + 2);
        sdo_set_channel(&n->sdo, req, resp);
        scout_finish(b);
        return;
    }
    scout_try(b, k + 1);
}

static void scout_servers_cb(void *user, const sdo_result_t *r)
{
    gen4_bus_t *b = (gen4_bus_t *)user;
    int64_t v = 0;
    if (!b->scout_id || r->err == SDO_ERR_CANCELLED) return;
    if (r->err == SDO_OK && sdo_result_int(r, false, &v) == SDO_OK) {
        if (r->idx == 0x1018) b->scout_serial = (uint32_t)v;
        else if (r->idx >= 0x1201 && r->idx <= 0x1203 && (r->sub == 1 || r->sub == 2))
            b->scout_cob[r->idx - 0x1201][r->sub - 1] = (uint32_t)v;
    }
    if (b->scout_left) b->scout_left--;
    if (r->err == SDO_ERR_TIMEOUT || r->err == SDO_ERR_CAN) {     /* stay on the default server */
        b->scout_left = 0;
        (void)sdo_cancel(&b->scout, GEN4_TAG_IDENTIFY);
        scout_finish(b);
    } else if (b->scout_left == 0) {
        gen4_node_t *n = find_node(b, b->scout_id);
        if (n) {
            memcpy(n->srv_cfg, b->scout_cob, sizeof(n->srv_cfg));
            n->srv_known = true;
        }
        scout_try(b, 0);
    }
}

static void scout_servers_start(gen4_bus_t *b)
{
    static const struct { uint16_t idx; uint8_t sub; } steps[] = {
        { 0x1018, 4 }, { 0x1201, 1 }, { 0x1201, 2 }, { 0x1202, 1 }, { 0x1202, 2 }, { 0x1203, 1 }, { 0x1203, 2 },
    };
    b->scout_phase = SCOUT_SERVERS;
    b->scout_serial = 0;
    for (int k = 0; k < 3; k++) b->scout_cob[k][0] = b->scout_cob[k][1] = 0x80000000u;
    b->scout_left = 0;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        if (sdo_read(&b->scout, steps[i].idx, steps[i].sub, GEN4_TAG_IDENTIFY, scout_servers_cb, b) == SDO_OK)
            b->scout_left++;
    }
    if (b->scout_left == 0) scout_finish(b);
}

/* identification reads are done: look for the node's own server, or finish */
static void scout_identified(gen4_bus_t *b)
{
    gen4_node_t *n = find_node(b, b->scout_id);
    if (b->auto_server && n && !n->chan_manual && !b->scout_timeout && is_gen4(b)) scout_servers_start(b);
    else scout_finish(b);
}

static void copy_string(char *dst, size_t cap, const sdo_result_t *r)
{
    size_t n = r->len < cap - 1 ? r->len : cap - 1;
    memcpy(dst, r->data, n);
    dst[n] = '\0';
    n = strlen(dst);
    while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\0')) dst[--n] = '\0';
}

static void scout_cb(void *user, const sdo_result_t *r)
{
    gen4_bus_t *b = (gen4_bus_t *)user;
    int64_t v = 0;

    if (r->err == SDO_OK) {
        if (r->idx == 0x100A) {
            copy_string(b->scout_sw, sizeof(b->scout_sw), r);
        } else if (r->idx == 0x1018 && sdo_result_int(r, false, &v) == SDO_OK) {
            if (r->sub == 1) { b->scout_vendor = (uint32_t)v; b->scout_has_vendor = true; }
            if (r->sub == 2) { b->scout_product = (uint32_t)v; b->scout_has_product = true; }
            if (r->sub == 3) b->scout_rev = (uint32_t)v;
        }
    }
    bool gone = r->err == SDO_ERR_TIMEOUT || r->err == SDO_ERR_CAN;
    if (gone) b->scout_timeout = true;
    if (b->scout_left) b->scout_left--;
    if (gone) (void)sdo_cancel(&b->scout, GEN4_TAG_IDENTIFY);   /* callbacks re-enter here */
    else if (b->scout_left == 0 && b->scout_id && b->scout_phase == SCOUT_IDENT) scout_identified(b);
    if (gone && b->scout_left == 0 && b->scout_id && b->scout_phase == SCOUT_IDENT) scout_finish(b);
}

static void scout_start(gen4_bus_t *b, uint8_t id)
{
    static const struct { uint16_t idx; uint8_t sub; } steps[] = {
        { 0x1018, 1 }, { 0x1018, 2 }, { 0x1018, 3 }, { 0x100A, 0 },
    };
    gen4_node_t *n = find_node(b, id);
    if (n && !n->chan_manual) channel_default(n);      /* choose again after identification */
    b->scout_id = id;
    b->scout_phase = SCOUT_IDENT;
    b->scout_timeout = false;
    b->scout_has_vendor = b->scout_has_product = false;
    b->scout_vendor = b->scout_product = b->scout_rev = 0;
    b->scout_sw[0] = '\0';
    b->seen[id].id_state = GEN4_ID_BUSY;
    b->scout.timeout_ms = b->sdo_timeout_ms;
    sdo_set_node(&b->scout, id);                       /* applied before the first request */
    b->scout_left = 0;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        if (sdo_read(&b->scout, steps[i].idx, steps[i].sub, GEN4_TAG_IDENTIFY, scout_cb, b) == SDO_OK)
            b->scout_left++;
    }
    if (b->scout_left == 0) {                          /* could not queue: try again later */
        b->seen[id].id_state = GEN4_ID_UNKNOWN;
        b->scout_id = 0;
    }
}

static bool wants_ident(const gen4_bus_t *b, uint8_t id, uint32_t t)
{
    const gen4_seen_t *s = &b->seen[id];
    if (!s->seen || t - s->t_last >= b->alive_ms) return false;      /* only nodes heard now */
    if (s->id_state == GEN4_ID_UNKNOWN) return due(t, s->t_id_next);
    return s->id_state == GEN4_ID_NO_ANSWER && s->id_fails < b->ident_tries && due(t, s->t_id_next);
}

static void scout_tick(gen4_bus_t *b, uint32_t t)
{
    sdo_tick(&b->scout);
    if (b->scout_id || sdo_pending(&b->scout)) return;
    /* configured nodes first, then any other node heard */
    for (int i = 0; i < GEN4_MAX_NODES; i++) {
        gen4_node_t *n = &b->nodes[i];
        if (n->used && !n->remove_req && wants_ident(b, n->id, t)) { scout_start(b, n->id); return; }
    }
    for (uint8_t id = 1; id < 128; id++) {
        if (wants_ident(b, id, t)) { scout_start(b, id); return; }
    }
}

/* ------------------------------------------------------------ TPDO set-up */

static void pdo_next(gen4_node_t *n);

static void pdo_done(gen4_node_t *n, bool ok)
{
    n->pdo.state = ok ? GEN4_PDO_READY : GEN4_PDO_FAILED;
    if (!n->pdo.want) emit(n->bus, GEN4_EVT_PDO, n->id, n, NULL, NULL);     /* all read */
}

/* steps for TPDO k: 0 COB-ID, 1 type, 2 inhibit, 3 event timer, 4 mapping count, 5 entries */
static void pdo_cb(void *user, const sdo_result_t *r)
{
    gen4_node_t *n = (gen4_node_t *)user;
    gen4_pdo_set_t *ps = &n->pdo;
    if (ps->state != GEN4_PDO_READING || r->err == SDO_ERR_CANCELLED) return;
    int64_t v = 0;
    bool ok = r->err == SDO_OK && sdo_result_int(r, false, &v) == SDO_OK;
    bool optional = ps->step == 2 || ps->step == 3;
    bool missing = r->err == SDO_ERR_ABORT && (r->abort_code == 0x06020000u || r->abort_code == 0x06090011u);
    if (ps->step == 0 && missing) { ps->want = 0; pdo_done(n, true); return; }           /* no such TPDO: all read */
    if (!ok && !(optional && r->err == SDO_ERR_ABORT)) { ps->want = 0; pdo_done(n, false); return; }   /* not readable */
    uint16_t cob = (uint16_t)((uint32_t)v & 0x7FFu);
    switch (ps->step) {
    case 0:
        if ((uint32_t)v & 0x80000000u) { pdo_done(n, true); return; }            /* not enabled: next */
        memset(&ps->cur, 0, sizeof(ps->cur));
        ps->cur.cob = cob;
        ps->cur.num = ps->k;
        ps->step = 1;
        break;
    case 1: ps->cur.type = (uint8_t)v; ps->step = 2; break;
    case 2: ps->cur.inhibit_100us = ok ? (uint16_t)v : 0; ps->step = 3; break;
    case 3: ps->cur.event_ms = ok ? (uint16_t)v : 0; ps->step = 4; break;
    case 4:
        ps->count = (uint8_t)v;
        if (ps->count == 0 || ps->count > GEN4_PDO_MAP_MAX) { pdo_done(n, true); return; }
        ps->sub = 1;
        ps->step = 5;
        break;
    case 5:
        if (!gen4_pdo_map(&ps->cur, (uint32_t)v)) { pdo_done(n, true); return; }   /* can't use it */
        if (ps->sub++ < ps->count) break;
        for (uint8_t i = 0; i < ps->n; i++)                  /* replace an older copy */
            if (ps->p[i].num == ps->cur.num) { ps->p[i] = ps->p[--ps->n]; break; }
        if (ps->n < GEN4_PDO_MAX) ps->p[ps->n++] = ps->cur;
        pdo_done(n, true);
        return;
    }
    pdo_next(n);
}

static void pdo_next(gen4_node_t *n)
{
    gen4_pdo_set_t *ps = &n->pdo;
    static const uint8_t subs[] = { 1, 2, 3, 5, 0 };
    uint16_t idx = (uint16_t)((ps->step >= 4 ? 0x1A00u : 0x1800u) + ps->k);
    uint8_t sub = ps->step < 5 ? subs[ps->step] : ps->sub;
    if (sdo_read(&n->sdo, idx, sub, GEN4_TAG_PDO, pdo_cb, n) != SDO_OK) pdo_done(n, false);
}

/* read the set-up of the next TPDO (node tick) */
static void pdo_start(gen4_node_t *n)
{
    gen4_pdo_set_t *ps = &n->pdo;
    for (uint8_t k = 0; k < GEN4_PDO_MAX; k++) {
        uint8_t bit = (uint8_t)(1u << k);
        if (!(ps->want & bit)) continue;
        ps->want &= (uint8_t)~bit;
        ps->tried |= bit;
        ps->k = k;
        ps->step = 0;
        ps->state = GEN4_PDO_READING;
        pdo_next(n);
        return;
    }
}

/* forget everything (node offline: the set-up may change while it is away) */
static void pdo_clear(gen4_node_t *n)
{
    memset(&n->pdo, 0, sizeof(n->pdo));
}

/* a frame on 0x101..0x57F: decoded for a configured node whose enabled TPDO it is. A TPDO
 * may have a COB-ID of its own, also below the defaults (e.g. 0x168, set up in DVT) */
static bool pdo_frame(gen4_bus_t *b, const can_frame_t *f, uint32_t t)
{
    bool hit = false;
    for (int i = 0; i < GEN4_MAX_NODES; i++) {
        gen4_node_t *n = &b->nodes[i];
        if (!n->used || !n->online) continue;
        gen4_pdo_set_t *ps = &n->pdo;
        bool decoded = false;
        for (uint8_t k = 0; k < ps->n; k++) {
            gen4_pdo_t *p = &ps->p[k];
            if (p->cob != f->id || f->dlc < p->bytes) continue;
            gen4_pdo_seen(p, t);
            ps->frames++;
            uint32_t hold = gen4_pdo_hold_ms(p);
            for (uint8_t e = 0; e < p->n; e++) {
                int64_t raw;
                if (gen4_pdo_value(&p->e[e], f->data, f->dlc, false, &raw))
                    (void)monitor_feed(&n->mon, p->e[e].idx, p->e[e].sub, (uint64_t)raw, p->e[e].bits, hold);
            }
            decoded = true;
        }
        if ((f->id & 0x7Fu) == n->id && f->id >= 0x180u && f->id < 0x500u) ps->heard[(f->id - 0x180u) >> 8]++;
        hit |= decoded;
    }
    return hit;
}

/* ------------------------------------------------------------ node callbacks */

static void set_online(gen4_node_t *n, bool online)
{
    bool was_known = n->online_known;
    n->online_known = true;
    if (was_known && n->online == online) return;
    n->online = online;
    if (online) {
        if (n->bus->fault_list_auto) n->faults_req = true;   /* resync the fault list */
        monitor_reset(&n->mon, false);
    } else {
        (void)sdo_cancel(&n->sdo, GEN4_TAG_MONITOR);
        (void)sdo_cancel(&n->sdo, GEN4_TAG_PDO);
        pdo_clear(n);                             /* listen again when it is back (may have changed) */
    }
    if (was_known || online) emit(n->bus, online ? GEN4_EVT_ONLINE : GEN4_EVT_OFFLINE, n->id, n, NULL, NULL);
}

static void on_monitor_batch(void *user, monitor_t *m)
{
    (void)m;
    gen4_node_t *n = (gen4_node_t *)user;
    emit(n->bus, GEN4_EVT_MONITOR, n->id, n, NULL, NULL);
}

static void on_faults_read(void *user, int err)
{
    gen4_node_t *n = (gen4_node_t *)user;
    n->faults_busy = false;
    if (err != SDO_OK || !n->used) return;
    n->faults = n->faults_op.set;
    n->faults_valid = true;
    emit(n->bus, GEN4_EVT_FAULTS, n->id, n, NULL, NULL);
}

static void on_probe(void *user, const sdo_result_t *r)
{
    (void)r;                                           /* an answer is routed through heard() */
    ((gen4_node_t *)user)->probe_busy = false;
}

/* -------------------------------------------------------------- nodes */

void gen4_bus_init(gen4_bus_t *b, const can_if_t *can, gen4_event_cb cb, void *user)
{
    memset(b, 0, sizeof(*b));
    b->can = can;
    b->cb = cb;
    b->user = user;
    b->sdo_timeout_ms = GEN4_SDO_TIMEOUT_DEFAULT;
    b->alive_ms = GEN4_ALIVE_DEFAULT;
    b->probe_ms = GEN4_PROBE_DEFAULT;
    b->ident_tries = GEN4_IDENT_TRIES_DEFAULT;
    b->fault_list_auto = true;
    b->use_pdo = true;
    b->yield_ms = GEN4_YIELD_DEFAULT;
    b->auto_server = true;
    b->max_fails = MONITOR_MAX_FAILS_DEFAULT;
    b->retry_ms = MONITOR_RETRY_MS_DEFAULT;
    sdo_init(&b->scout, can, 0);
    b->scout.timeout_ms = b->sdo_timeout_ms;
}

gen4_node_t *gen4_bus_node(gen4_bus_t *b, uint8_t id)
{
    return find_node(b, id);
}

gen4_node_t *gen4_bus_add_node(gen4_bus_t *b, uint8_t id)
{
    if (id < 1 || id > 127) return NULL;
    gen4_node_t *n = gen4_bus_node(b, id);
    if (n) return n;
    lock(b);
    for (int i = 0; i < GEN4_MAX_NODES && !n; i++) {
        if (!b->nodes[i].used) n = &b->nodes[i];
    }
    if (n) {
        memset(n, 0, sizeof(*n));
        n->bus = b;
        n->id = id;
        sdo_init(&n->sdo, b->can, id);
        n->sdo.timeout_ms = b->sdo_timeout_ms;
        monitor_init(&n->mon, &n->sdo, on_monitor_batch, n);
        if (b->seen[id].id_state == GEN4_ID_GEN4) {
            /* not monitor_set_revision(): it takes the lock we hold. The monitor is
             * empty yet, so there are no scales to update. */
            n->mon.od_revision = b->seen[id].revision;
            n->reident_req = b->auto_server;        /* identified before: look for its server */
        }
        n->t_probe = now(b);
        n->used = true;                             /* last: now the CAN task sees it */
    }
    unlock(b);
    return n;
}

void gen4_bus_remove_node(gen4_bus_t *b, uint8_t id)
{
    gen4_node_t *n = gen4_bus_node(b, id);
    if (n) { monitor_stop(&n->mon); n->remove_req = true; }
}

void gen4_bus_set_sdo_timeout(gen4_bus_t *b, uint32_t ms)
{
    b->sdo_timeout_ms = ms;
    for (int i = 0; i < GEN4_MAX_NODES; i++) b->nodes[i].sdo.timeout_ms = ms;
    b->scout.timeout_ms = ms;
}

void gen4_node_set_sdo_channel(gen4_node_t *n, uint16_t cob_req, uint16_t cob_resp)
{
    n->chan_manual = true;
    n->server = 0;
    sdo_set_channel(&n->sdo, cob_req, cob_resp);
}

void gen4_node_default_channel(gen4_node_t *n)
{
    n->chan_manual = true;
    channel_default(n);
}

void gen4_node_auto_channel(gen4_node_t *n)
{
    n->chan_manual = false;
    n->reident_req = true;                          /* done by the CAN task */
}

void gen4_node_refresh_faults(gen4_node_t *n)
{
    n->faults_req = true;                           /* started by the CAN task */
}

void gen4_node_reset_monitor(gen4_node_t *n)
{
    n->mon_reset_req = true;                        /* done by the CAN task */
}

void gen4_bus_hold(gen4_bus_t *b, uint32_t ms)
{
    b->t_hold_end = now(b) + ms;
    b->holding = ms > 0;
}

void gen4_bus_set_silent(gen4_bus_t *b, bool on)
{
    if (on == b->silent) return;
    b->silent = on;
    if (!on) return;
    for (int i = 0; i < GEN4_MAX_NODES; i++) {
        gen4_node_t *n = &b->nodes[i];
        if (!n->used) continue;
        for (uint8_t tag = GEN4_TAG_MONITOR; tag < GEN4_TAG_USER; tag++) (void)sdo_cancel(&n->sdo, tag);
    }
}

uint32_t gen4_bus_hold_left(const gen4_bus_t *b)
{
    if (!b->holding) return 0;
    int32_t left = (int32_t)(b->t_hold_end - now(b));
    return left > 0 ? (uint32_t)left : 0;
}

/* -------------------------------------------------------------- yielding */

static bool on_default_server(const gen4_node_t *n)
{
    uint16_t req = n->sdo.chan_pending ? n->sdo.new_req : n->sdo.cob_req;
    return req == 0x600u + n->id;
}

/* start or end pauses to match what other clients are doing */
static void yield_update(gen4_bus_t *b, uint32_t t)
{
    if (b->yielding && (!b->yield_ms || t - b->t_foreign >= b->yield_ms)) b->yielding = false;
    if (b->yielding && b->scout_id) {                       /* identification: start over later */
        uint8_t id = b->scout_id;
        b->scout_id = 0;
        if (b->seen[id].id_state == GEN4_ID_BUSY) b->seen[id].id_state = GEN4_ID_UNKNOWN;
        sdo_halt(&b->scout);
    }
    for (int i = 0; i < GEN4_MAX_NODES; i++) {
        gen4_node_t *n = &b->nodes[i];
        if (!n->used || n->remove_req) continue;
        if (n->own_busy && (!b->yield_ms || t - n->t_own_busy >= b->yield_ms)) n->own_busy = false;
        bool busy = on_default_server(n) ? b->yielding : n->own_busy;
        if (busy == n->yielding) continue;
        n->yielding = busy;
        if (busy) {
            sdo_halt(&n->sdo);
            emit(b, GEN4_EVT_PAUSED, n->id, n, NULL, NULL);
        } else {
            monitor_reset(&n->mon, false);                  /* everything due now */
            if (n->online && b->fault_list_auto) n->faults_req = true;  /* may have been cleared */
            emit(b, GEN4_EVT_RESUMED, n->id, n, NULL, NULL);
        }
    }
}

/* An SDO request the core receives is someone else's (it never receives its own).
 * Returns false if the frame is no request on a channel the core cares about. */
static bool foreign_request(gen4_bus_t *b, uint32_t id, uint32_t t)
{
    bool hit = false;
    for (int i = 0; i < GEN4_MAX_NODES; i++) {
        gen4_node_t *n = &b->nodes[i];
        if (!n->used || on_default_server(n) || id != n->sdo.cob_req) continue;
        n->own_busy = true;
        n->t_own_busy = t;
        hit = true;
    }
    if (!hit) {
        if (id < 0x601u || id > 0x67Fu) return false;       /* not a default server */
        if (!b->yielding) b->pauses++;
        b->yielding = true;
        b->t_foreign = t;
    }
    b->foreign_requests++;
    yield_update(b, t);
    return true;
}

/* -------------------------------------------------------------- routing */

void gen4_bus_on_frame(gen4_bus_t *b, const can_frame_t *f)
{
    uint32_t t = now(b);
    b->rx_frames++;
    b->t_rx_any = t ? t : 1;
    if (f->ext || f->rtr) return;

    if (b->yield_ms && foreign_request(b, f->id, t)) return;

    /* SDO responses: configured nodes' channels (default or custom), and the scout */
    bool routed = false;
    for (int i = 0; i < GEN4_MAX_NODES; i++) {
        gen4_node_t *n = &b->nodes[i];
        if (n->used && f->id == n->sdo.cob_resp) {
            sdo_on_frame(&n->sdo, f);
            heard(b, n->id, GEN4_SEEN_SDO, t);
            routed = true;
        }
    }
    if (b->scout_id && f->id == b->scout.cob_resp) {
        uint8_t id = b->scout_id;
        sdo_on_frame(&b->scout, f);
        if (!routed) heard(b, id, GEN4_SEEN_SDO, t);   /* its own server may use any identifier */
        return;
    }
    if (routed) return;

    /* not NMT, SYNC, EMCY (0x000..0x0FF) or TIME (0x100); SDO and heartbeat lie above */
    if (b->use_pdo && f->id > 0x100u && f->id < 0x580u && pdo_frame(b, f, t)) return;

    if (f->id >= 0x581u && f->id <= 0x5FFu) {                    /* someone's SDO server answers */
        heard(b, (uint8_t)(f->id - 0x580u), GEN4_SEEN_SDO, t);
        return;
    }

    if (f->id >= 0x701u && f->id <= 0x77Fu) {                    /* heartbeat / boot-up */
        uint8_t id = (uint8_t)(f->id - 0x700u);
        heard(b, id, GEN4_SEEN_HEARTBEAT, t);
        gen4_seen_t *s = &b->seen[id];
        s->t_heartbeat = t;
        if (f->dlc >= 1) {
            s->nmt = f->data[0] & 0x7Fu;
            if (f->data[0] == 0x00) {                                 /* boot-up: (re)identify */
                if (s->id_state == GEN4_ID_BUSY) s->boot_again = true;   /* after this one */
                else {
                    s->id_state = GEN4_ID_UNKNOWN;
                    s->id_fails = 0;
                    s->t_id_next = t + b->node_boot_ms;          /* let it start first */
                }
            }
        }
        return;
    }

    gen4_emcy_t m;
    if (gen4_emcy_decode(f, &m)) {
        heard(b, m.node, GEN4_SEEN_EMCY, t);
        gen4_node_t *n = find_node(b, m.node);
        emit(b, GEN4_EVT_EMCY, m.node, n, &m, &b->seen[m.node]);
        if (n && b->seen[m.node].id_state == GEN4_ID_GEN4 && gen4_fault_set_apply(&n->faults, &m))
            emit(b, GEN4_EVT_FAULTS, n->id, n, NULL, NULL);
    }
}

static void node_tick(gen4_node_t *n, uint32_t t)
{
    gen4_bus_t *b = n->bus;

    if (n->remove_req) {
        /* drop everything queued; free the slot once the engine is idle */
        for (uint8_t tag = GEN4_TAG_MONITOR; tag <= GEN4_TAG_USER; tag++) (void)sdo_cancel(&n->sdo, tag);
        sdo_tick(&n->sdo);
        if (sdo_pending(&n->sdo) == 0) {
            lock(b);
            n->used = false;
            n->remove_req = false;
            unlock(b);
        }
        return;
    }

    n->mon.max_fails = b->max_fails;                  /* settings may have changed */
    n->mon.retry_ms = b->retry_ms;
    if (n->mon_reset_req) {
        n->mon_reset_req = false;
        monitor_reset(&n->mon, true);
        for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) n->mon.it[i].reads = n->mon.it[i].late = 0;
    }

    if (n->reident_req && b->scout_id != n->id) {
        n->reident_req = false;
        if (b->seen[n->id].seen) {
            b->seen[n->id].id_state = GEN4_ID_UNKNOWN;
            b->seen[n->id].id_fails = 0;
        }
    }

    const gen4_seen_t *s = &b->seen[n->id];
    bool alive = s->seen && t - s->t_last < b->alive_ms;
    set_online(n, alive && s->id_state == GEN4_ID_GEN4);
    if (n->yielding) return;                          /* also holds back console requests */

    sdo_tick(&n->sdo);

    if (n->online) {
        if (n->fault_resync_ms && t - n->t_faults >= n->fault_resync_ms) n->faults_req = true;
        if (n->faults_req && !n->faults_busy) {
            n->faults_req = false;
            n->faults_busy = true;
            n->t_faults = t;
            (void)gen4_read_faults(&n->sdo, &n->faults_op, on_faults_read, n);
        }
        if (b->use_pdo && !n->pdo.tried && !n->pdo.want) n->pdo.want = 0xFF;       /* read all on online */
        if (b->use_pdo && n->pdo.want && n->pdo.state != GEN4_PDO_READING) pdo_start(n);
        monitor_tick(&n->mon);
        /* no heartbeat and nothing polled: keep it known with a cheap read */
        if (!n->probe_busy && t - s->t_last >= b->alive_ms / 2 && sdo_pending(&n->sdo) == 0) {
            n->probe_busy = true;
            n->t_probe = t;
            if (sdo_read(&n->sdo, 0x1001, 0, GEN4_TAG_PROBE, on_probe, n) != SDO_OK) n->probe_busy = false;
        }
    } else if (!alive && s->id_state != GEN4_ID_OTHER && bus_active(b, t) && !n->probe_busy &&
               b->probe_ms && t - n->t_probe >= b->probe_ms && sdo_pending(&n->sdo) == 0) {
        /* configured node not heard while others are: maybe it has no heartbeat */
        n->probe_busy = true;
        n->t_probe = t;
        if (sdo_read(&n->sdo, 0x1001, 0, GEN4_TAG_PROBE, on_probe, n) != SDO_OK) n->probe_busy = false;
    }
}

void gen4_bus_tick(gen4_bus_t *b)
{
    uint32_t t = now(b);
    if (b->holding) {
        if (!due(t, b->t_hold_end)) {
            /* listen only; requests submitted directly (console) still run */
            for (int i = 0; i < GEN4_MAX_NODES; i++)
                if (b->nodes[i].used) sdo_tick(&b->nodes[i].sdo);
            return;
        }
        b->holding = false;
        emit(b, GEN4_EVT_READY, 0, NULL, NULL, NULL);
    }
    if (b->silent) {
        /* nothing new is started; transfers already running finish, console requests run */
        sdo_tick(&b->scout);
        for (int i = 0; i < GEN4_MAX_NODES; i++)
            if (b->nodes[i].used) sdo_tick(&b->nodes[i].sdo);
        return;
    }
    yield_update(b, t);
    if (!b->yielding) scout_tick(b, t);             /* identification uses a default server */
    for (int i = 0; i < GEN4_MAX_NODES; i++)
        if (b->nodes[i].used) node_tick(&b->nodes[i], t);
}
