/*
 * sdo.c -- asynchronous CANopen SDO client (CiA 301). See sdo.h.
 */
#include "gen4_safety.h"
#include "sdo.h"
#include <string.h>

#define CS_MASK      0xE0u
/* client command specifiers */
#define CCS_DL_SEG   0x00u
#define CCS_DL_INIT  0x20u
#define CCS_UL_INIT  0x40u
#define CCS_UL_SEG   0x60u
#define CS_ABORT     0x80u
/* server command specifiers */
#define SCS_UL_SEG   0x00u
#define SCS_DL_SEG   0x20u
#define SCS_UL_INIT  0x40u
#define SCS_DL_INIT  0x60u

#define ABORT_TOGGLE      0x05030000u
#define ABORT_TIMEOUT     0x05040000u
#define ABORT_BAD_CS      0x05040001u
#define ABORT_OUT_OF_MEM  0x05040005u

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t now(const sdo_engine_t *e) { return e->can->now_ms(e->can->ctx); }
static void lock(const sdo_engine_t *e)    { if (e->can->lock)   e->can->lock(e->can->ctx); }
static void unlock(const sdo_engine_t *e)  { if (e->can->unlock) e->can->unlock(e->can->ctx); }

void sdo_set_channel(sdo_engine_t *e, uint16_t cob_req, uint16_t cob_resp)
{
    lock(e);
    e->new_req = cob_req;
    e->new_resp = cob_resp;
    e->chan_pending = true;
    unlock(e);
}

void sdo_set_node(sdo_engine_t *e, uint8_t node_id)
{
    sdo_set_channel(e, (uint16_t)(0x600u + node_id), (uint16_t)(0x580u + node_id));
}

void sdo_init(sdo_engine_t *e, const can_if_t *can, uint8_t node_id)
{
    memset(e, 0, sizeof(*e));
    e->can = can;
    e->timeout_ms = SDO_TIMEOUT_DEFAULT;
    e->cob_req = (uint16_t)(0x600u + node_id);
    e->cob_resp = (uint16_t)(0x580u + node_id);
}

/* ------------------------------------------------------------------ queue */

static int submit(sdo_engine_t *e, const sdo_req_t *r)
{
    int rc = SDO_OK;
    lock(e);
    if (e->q_count >= SDO_QUEUE_LEN) {
        rc = SDO_ERR_QUEUE;
    } else {
        e->q[(e->q_head + e->q_count) % SDO_QUEUE_LEN] = *r;
        e->q_count++;
    }
    unlock(e);
    return rc;
}

int sdo_read(sdo_engine_t *e, uint16_t idx, uint8_t sub, uint8_t tag, sdo_cb_t cb, void *user)
{
    sdo_req_t r;
    memset(&r, 0, sizeof(r));
    r.idx = idx; r.sub = sub; r.tag = tag; r.cb = cb; r.user = user;
    return submit(e, &r);
}

int sdo_write(sdo_engine_t *e, uint16_t idx, uint8_t sub, const uint8_t *data, size_t len,
              uint8_t tag, sdo_cb_t cb, void *user)
{
    if (!data || len == 0 || len > SDO_MAX_DATA) return SDO_ERR_ARG;
    if (!gen4_write_allowed(idx, sub) || len > 4) return SDO_ERR_REFUSED;   /* gen4_safety.h */
    sdo_req_t r;
    memset(&r, 0, sizeof(r));
    r.write = true; r.idx = idx; r.sub = sub; r.tag = tag; r.cb = cb; r.user = user;
    r.len = len;
    memcpy(r.data, data, len);
    return submit(e, &r);
}

int sdo_write_u(sdo_engine_t *e, uint16_t idx, uint8_t sub, uint32_t value, size_t width,
                uint8_t tag, sdo_cb_t cb, void *user)
{
    if (width != 1 && width != 2 && width != 4) return SDO_ERR_ARG;
    uint8_t d[4];
    wr_le32(d, value);
    return sdo_write(e, idx, sub, d, width, tag, cb, user);
}

int sdo_cancel(sdo_engine_t *e, uint8_t tag)
{
    struct { sdo_cb_t cb; void *user; uint16_t idx; uint8_t sub; bool write; } dropped[SDO_QUEUE_LEN];
    int nd = 0;

    lock(e);
    uint8_t keep = 0;
    for (uint8_t i = 0; i < e->q_count; i++) {
        sdo_req_t *r = &e->q[(e->q_head + i) % SDO_QUEUE_LEN];
        if (r->tag == tag) {
            dropped[nd].cb = r->cb; dropped[nd].user = r->user;
            dropped[nd].idx = r->idx; dropped[nd].sub = r->sub; dropped[nd].write = r->write;
            nd++;
        } else {
            if (keep != i) e->q[(e->q_head + keep) % SDO_QUEUE_LEN] = *r;
            keep++;
        }
    }
    e->q_count = keep;
    unlock(e);

    for (int i = 0; i < nd; i++) {
        if (!dropped[i].cb) continue;
        sdo_result_t r;
        memset(&r, 0, sizeof(r));
        r.err = SDO_ERR_CANCELLED;
        r.idx = dropped[i].idx; r.sub = dropped[i].sub; r.write = dropped[i].write;
        dropped[i].cb(dropped[i].user, &r);
    }
    return nd;
}

void sdo_halt(sdo_engine_t *e)
{
    /* the queue first, bounded in case a callback submits again */
    for (int i = 0; i < SDO_QUEUE_LEN; i++) {
        lock(e);
        bool any = e->q_count != 0;
        uint8_t tag = any ? e->q[e->q_head].tag : 0;
        unlock(e);
        if (!any) break;
        (void)sdo_cancel(e, tag);
    }
    if (e->st == SDO_ST_IDLE) return;
    memset(&e->res, 0, sizeof(e->res));
    e->res.err = SDO_ERR_CANCELLED;
    e->res.idx = e->cur.idx;
    e->res.sub = e->cur.sub;
    e->res.write = e->cur.write;
    e->st = SDO_ST_IDLE;
    e->frame_pending = false;
    if (e->cur.cb) e->cur.cb(e->cur.user, &e->res);
}

size_t sdo_pending(sdo_engine_t *e)
{
    lock(e);
    size_t n = e->q_count + (e->st != SDO_ST_IDLE ? 1u : 0u);
    unlock(e);
    return n;
}

/* ------------------------------------------------------------- transfers */

static int try_send(sdo_engine_t *e)
{
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = e->cob_req;
    f.dlc = 8;
    memcpy(f.data, e->frame, 8);
    if (!gen4_tx_allowed(&f)) {          /* second check (gen4_safety.h): never sent; the transfer times out */
        e->frame_pending = false;
        return CAN_IF_ERROR;
    }
    int r = e->can->send(e->can->ctx, &f);
    if (r == CAN_IF_OK) {
        e->frame_pending = false;
        e->t_sent = now(e);              /* the response timeout starts now */
    }
    return r;
}

static void send_frame(sdo_engine_t *e, const uint8_t d[8])
{
    memcpy(e->frame, d, 8);
    e->frame_pending = true;
    e->t_sent = now(e);                  /* also bounds how long we wait for the bus */
    (void)try_send(e);                   /* if busy, sdo_tick retries */
}

/* Best effort, outside the normal frame slot. */
static void send_abort(sdo_engine_t *e, uint32_t code)
{
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = e->cob_req;
    f.dlc = 8;
    f.data[0] = CS_ABORT;
    f.data[1] = (uint8_t)e->cur.idx;
    f.data[2] = (uint8_t)(e->cur.idx >> 8);
    f.data[3] = e->cur.sub;
    wr_le32(&f.data[4], code);
    if (gen4_tx_allowed(&f)) (void)e->can->send(e->can->ctx, &f);
}

static void finish(sdo_engine_t *e, int err)
{
    e->res.err = err;
    e->res.idx = e->cur.idx;
    e->res.sub = e->cur.sub;
    e->res.write = e->cur.write;
    e->transfers++;
    if (err != SDO_OK) {
        e->failures++;
        if (err == SDO_ERR_TIMEOUT) e->timeouts++;
    }
    e->st = SDO_ST_IDLE;
    e->frame_pending = false;
    if (e->cur.cb) e->cur.cb(e->cur.user, &e->res);   /* may submit new requests */
}

static void start_next(sdo_engine_t *e)
{
    if (e->st != SDO_ST_IDLE) return;

    lock(e);
    if (e->chan_pending) {                              /* between transfers: switch channel */
        e->cob_req = e->new_req;
        e->cob_resp = e->new_resp;
        e->chan_pending = false;
    }
    if (e->q_count == 0) { unlock(e); return; }
    e->cur = e->q[e->q_head];
    e->q_head = (uint8_t)((e->q_head + 1) % SDO_QUEUE_LEN);
    e->q_count--;
    unlock(e);

    memset(&e->res, 0, sizeof(e->res));
    e->toggle = 0;
    e->off = 0;
    e->seg_len = 0;

    uint8_t d[8] = { 0, (uint8_t)e->cur.idx, (uint8_t)(e->cur.idx >> 8), e->cur.sub, 0, 0, 0, 0 };
    if (!e->cur.write) {
        d[0] = CCS_UL_INIT;
    } else if (e->cur.len <= 4) {                       /* expedited, zero padding */
        d[0] = (uint8_t)(CCS_DL_INIT | ((4u - e->cur.len) << 2) | 0x03u);
        memcpy(&d[4], e->cur.data, e->cur.len);
    } else {                                            /* segmented, size indicated */
        d[0] = (uint8_t)(CCS_DL_INIT | 0x01u);
        wr_le32(&d[4], (uint32_t)e->cur.len);
    }
    e->st = SDO_ST_WAIT_INIT;
    send_frame(e, d);
}

static void send_upload_segment_request(sdo_engine_t *e)
{
    uint8_t d[8] = { (uint8_t)(CCS_UL_SEG | (e->toggle << 4)), 0, 0, 0, 0, 0, 0, 0 };
    send_frame(e, d);
}

static void send_download_segment(sdo_engine_t *e)
{
    size_t n = e->cur.len - e->off > 7u ? 7u : e->cur.len - e->off;
    uint8_t last = (e->off + n == e->cur.len) ? 1u : 0u;
    uint8_t d[8] = { 0 };
    d[0] = (uint8_t)(CCS_DL_SEG | (e->toggle << 4) | ((7u - n) << 1) | last);
    memcpy(&d[1], e->cur.data + e->off, n);
    e->seg_len = n;
    send_frame(e, d);
}

static void fail_with_abort(sdo_engine_t *e, uint32_t code, int err)
{
    send_abort(e, code);
    e->res.abort_code = code;
    finish(e, err);
}

void sdo_on_frame(sdo_engine_t *e, const can_frame_t *f)
{
    if (e->st == SDO_ST_IDLE || f->ext || f->rtr || f->id != e->cob_resp || f->dlc == 0) return;

    uint8_t d[8] = { 0 };
    memcpy(d, f->data, f->dlc > 8 ? 8 : f->dlc);
    uint8_t cs = d[0] & CS_MASK;

    if (e->st == SDO_ST_WAIT_INIT) {
        /* answers for another object are late answers to an earlier request: ignore */
        if (d[1] != (uint8_t)e->cur.idx || d[2] != (uint8_t)(e->cur.idx >> 8) || d[3] != e->cur.sub) return;

        if (cs == CS_ABORT) {
            e->res.abort_code = rd_le32(&d[4]);
            finish(e, SDO_ERR_ABORT);
        } else if (!e->cur.write) {
            if (cs != SCS_UL_INIT) {
                fail_with_abort(e, ABORT_BAD_CS, SDO_ERR_PROTOCOL);
            } else if (d[0] & 0x02u) {                  /* expedited */
                size_t n = (d[0] & 0x01u) ? 4u - ((d[0] >> 2) & 3u) : 4u;
                memcpy(e->res.data, &d[4], n);
                e->res.len = n;
                finish(e, SDO_OK);
            } else if ((d[0] & 0x01u) && rd_le32(&d[4]) > SDO_MAX_DATA) {
                fail_with_abort(e, ABORT_OUT_OF_MEM, SDO_ERR_OVERFLOW);
            } else {                                    /* segmented upload */
                e->st = SDO_ST_WAIT_SEG;
                send_upload_segment_request(e);
                return;
            }
        } else {
            if (cs != SCS_DL_INIT) {
                fail_with_abort(e, ABORT_BAD_CS, SDO_ERR_PROTOCOL);
            } else if (e->cur.len <= 4) {
                finish(e, SDO_OK);
            } else {                                    /* segmented download */
                e->st = SDO_ST_WAIT_SEG;
                send_download_segment(e);
                return;
            }
        }
    } else {                                            /* SDO_ST_WAIT_SEG */
        if (cs == CS_ABORT) {
            e->res.abort_code = rd_le32(&d[4]);
            finish(e, SDO_ERR_ABORT);
        } else if (cs != (e->cur.write ? SCS_DL_SEG : SCS_UL_SEG)) {
            fail_with_abort(e, ABORT_BAD_CS, SDO_ERR_PROTOCOL);
        } else if (((d[0] >> 4) & 1u) != e->toggle) {
            fail_with_abort(e, ABORT_TOGGLE, SDO_ERR_TOGGLE);
        } else if (!e->cur.write) {
            size_t n = 7u - ((d[0] >> 1) & 7u);
            if (e->off + n > SDO_MAX_DATA) {
                fail_with_abort(e, ABORT_OUT_OF_MEM, SDO_ERR_OVERFLOW);
            } else {
                memcpy(e->res.data + e->off, &d[1], n);
                e->off += n;
                e->res.len = e->off;
                if (d[0] & 0x01u) {
                    finish(e, SDO_OK);
                } else {
                    e->toggle ^= 1u;
                    send_upload_segment_request(e);
                    return;
                }
            }
        } else {
            e->off += e->seg_len;
            if (e->off >= e->cur.len) {
                finish(e, SDO_OK);
            } else {
                e->toggle ^= 1u;
                send_download_segment(e);
                return;
            }
        }
    }
    start_next(e);                                      /* transfer finished: next one */
}

void sdo_tick(sdo_engine_t *e)
{
    start_next(e);
    if (e->st == SDO_ST_IDLE) return;

    if (e->frame_pending && try_send(e) == CAN_IF_ERROR) {
        finish(e, SDO_ERR_CAN);
        start_next(e);
        return;
    }
    if (now(e) - e->t_sent >= e->timeout_ms) {
        if (e->frame_pending) {
            finish(e, SDO_ERR_CAN);                     /* never got onto the bus */
        } else {
            send_abort(e, ABORT_TIMEOUT);
            finish(e, SDO_ERR_TIMEOUT);
        }
        start_next(e);
    }
}

/* ------------------------------------------------------------------ helpers */

int sdo_result_int(const sdo_result_t *r, bool is_signed, int64_t *out)
{
    size_t n = r->len;
    if (n > 4) return SDO_ERR_OVERFLOW;
    if (n == 0) { *out = 0; return SDO_OK; }
    uint32_t u = 0;
    for (size_t i = 0; i < n; i++) u |= (uint32_t)r->data[i] << (8u * i);
    if (is_signed) {
        if (n < 4) {
            uint32_t sign = 1u << (8u * n - 1u);
            if (u & sign) u |= ~((sign << 1) - 1u);
        }
        *out = (int64_t)(int32_t)u;
    } else {
        *out = (int64_t)u;
    }
    return SDO_OK;
}

const char *sdo_strerror(int err)
{
    switch (err) {
    case SDO_OK:            return "OK";
    case SDO_ERR_TIMEOUT:   return "Timeout";
    case SDO_ERR_ABORT:     return "Abort";
    case SDO_ERR_PROTOCOL:  return "Invalid SDO server command specifier";
    case SDO_ERR_TOGGLE:    return "SDO toggle bit error";
    case SDO_ERR_OVERFLOW:  return "Object larger than buffer";
    case SDO_ERR_CAN:       return "CAN transmit error";
    case SDO_ERR_ARG:       return "Invalid argument";
    case SDO_ERR_CANCELLED: return "Cancelled";
    case SDO_ERR_QUEUE:     return "SDO queue full";
    case SDO_ERR_REFUSED:   return "Refused: the T2 link doesn't write this object";
    default:                return "Unknown error";
    }
}

const char *sdo_abort_text(uint32_t code)
{
    switch (code) {
    case 0x05030000u: return "Toggle bit not alternated";
    case 0x05040000u: return "SDO protocol timed out";
    case 0x05040001u: return "Client/server command specifier not valid or unknown";
    case 0x05040002u: return "Invalid block size";
    case 0x05040003u: return "Invalid sequence number";
    case 0x05040004u: return "CRC error";
    case 0x05040005u: return "Out of memory";
    case 0x06010000u: return "Unsupported access to an object";
    case 0x06010001u: return "Attempt to read a write only object";
    case 0x06010002u: return "Attempt to write a read only object";
    case 0x06020000u: return "Object does not exist in the object dictionary";
    case 0x06040041u: return "Object cannot be mapped to a PDO";
    case 0x06040042u: return "Mapped objects would exceed PDO length";
    case 0x06040043u: return "General parameter incompatibility";
    case 0x06040047u: return "General internal incompatibility in the device";
    case 0x06060000u: return "Access failed due to a hardware error";
    case 0x06070010u: return "Data type does not match, length does not match";
    case 0x06070012u: return "Data type does not match, length too high";
    case 0x06070013u: return "Data type does not match, length too low";
    case 0x06090011u: return "Sub-index does not exist";
    case 0x06090030u: return "Value of parameter written is invalid";
    case 0x06090031u: return "Value of parameter written too high";
    case 0x06090032u: return "Value of parameter written too low";
    case 0x06090036u: return "Maximum value is less than minimum value";
    case 0x060A0023u: return "Resource not available: SDO connection";
    case 0x08000000u: return "General error";
    case 0x08000020u: return "Data cannot be transferred or stored to the application";
    case 0x08000021u: return "Data cannot be transferred or stored because of local control";
    case 0x08000022u: return "Data cannot be transferred or stored because of the present device state";
    case 0x08000023u: return "Object dictionary not present";
    case 0x08000024u: return "No data available";
    default:          return "Unknown abort code";
    }
}
