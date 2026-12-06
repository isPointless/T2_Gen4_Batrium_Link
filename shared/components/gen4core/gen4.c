/*
 * gen4.c -- asynchronous Gen4 operations (identify, login, faults). See gen4.h.
 *
 * Bookkeeping: op.pending counts outstanding SDO requests plus one "guard" held
 * by the starter while it submits, so an early completion in the CAN task can't
 * end the operation before all requests are queued. The first timeout drops the
 * operation's remaining requests (node gone), so a dead node costs one timeout.
 */
#include "gen4.h"
#include <string.h>

/* ------------------------------------------------------------ bookkeeping */

static void lock(gen4_op_t *op)   { if (op->e->can->lock)   op->e->can->lock(op->e->can->ctx); }
static void unlock(gen4_op_t *op) { if (op->e->can->unlock) op->e->can->unlock(op->e->can->ctx); }

static void op_begin(gen4_op_t *op, sdo_engine_t *e, uint8_t tag, gen4_done_cb cb, void *user)
{
    op->e = e; op->cb = cb; op->user = user; op->tag = tag;
    op->err = SDO_OK; op->abort_code = 0; op->done = false;
    op->pending = 1;                                     /* the guard */
}

/* one request (or the guard) is finished; the last one completes the operation */
static void op_step(gen4_op_t *op)
{
    bool fire = false;
    lock(op);
    if (op->pending) op->pending--;
    if (op->pending == 0 && !op->done) { op->done = true; fire = true; }
    unlock(op);
    if (fire && op->cb) op->cb(op->user, op->err);
}

static void op_record(gen4_op_t *op, const sdo_result_t *r)
{
    if (op->err == SDO_OK && r->err != SDO_OK && r->err != SDO_ERR_CANCELLED) {
        op->err = r->err;
        op->abort_code = r->abort_code;
    }
}

/* node not answering: remember why and drop what is still queued */
static void op_fail(gen4_op_t *op, const sdo_result_t *r)
{
    op_record(op, r);
    (void)sdo_cancel(op->e, op->tag);
}

static bool node_gone(const sdo_result_t *r)
{
    return r->err == SDO_ERR_TIMEOUT || r->err == SDO_ERR_CAN;
}

static bool op_read(gen4_op_t *op, uint16_t idx, uint8_t sub, sdo_cb_t cb, void *user)
{
    lock(op); op->pending++; unlock(op);
    int r = sdo_read(op->e, idx, sub, op->tag, cb, user);
    if (r != SDO_OK) {
        if (op->err == SDO_OK) op->err = r;
        op_step(op);
        return false;
    }
    return true;
}

static bool op_write_u(gen4_op_t *op, uint16_t idx, uint8_t sub, uint32_t v, size_t width,
                       sdo_cb_t cb, void *user)
{
    lock(op); op->pending++; unlock(op);
    int r = sdo_write_u(op->e, idx, sub, v, width, op->tag, cb, user);
    if (r != SDO_OK) {
        if (op->err == SDO_OK) op->err = r;
        op_step(op);
        return false;
    }
    return true;
}

static void copy_string(char *dst, size_t cap, const sdo_result_t *r)
{
    size_t n = r->len < cap - 1 ? r->len : cap - 1;
    memcpy(dst, r->data, n);
    dst[n] = '\0';
    n = strlen(dst);
    while (n > 0 && dst[n - 1] == ' ') dst[--n] = '\0';
}

/* login type: an object "exists" unless the read times out or aborts with
 * 0x06090011 / 0x06020000. Reading the write-only password gives another abort. */
static bool object_exists(const sdo_result_t *r)
{
    if (r->err == SDO_OK) return true;
    if (r->err == SDO_ERR_ABORT)
        return r->abort_code != 0x06090011u && r->abort_code != 0x06020000u;
    return false;
}

/* ---------------------------------------------------------------- identify */

static void identify_cb(void *user, const sdo_result_t *r)
{
    gen4_identify_op_t *op = (gen4_identify_op_t *)user;
    gen4_info_t *in = &op->info;
    int64_t v = 0;

    if (node_gone(r)) {
        op_fail(&op->op, r);
    } else if (r->err == SDO_OK || r->err == SDO_ERR_ABORT) {
        bool ok = r->err == SDO_OK;
        if (r->idx == 0x1018) {
            if (ok && sdo_result_int(r, false, &v) == SDO_OK) {
                if (r->sub == 2) in->product_code = (uint32_t)v;
                if (r->sub == 3) in->revision = (uint32_t)v;
                if (r->sub == 4) in->serial = (uint32_t)v;
            }
        } else if (r->idx == 0x100A) {
            if (ok) copy_string(in->sw_version, sizeof(in->sw_version), r);
        } else if (r->idx == 0x1008) {
            if (ok) copy_string(in->device_name, sizeof(in->device_name), r);
        } else if (r->idx == GEN4_OBJ_PASSWORD && r->sub == 1) {
            if (ok && sdo_result_int(r, false, &v) == SDO_OK) in->access_level = (uint8_t)v;
        } else if (r->idx == GEN4_OBJ_PASSWORD) {
            int k = r->sub == 2 ? 0 : r->sub == 4 ? 1 : 2;
            op->has_sub[k] = object_exists(r);
            in->login_type = op->has_sub[0] ? GEN4_LOGIN_GEN4
                           : op->has_sub[1] ? GEN4_LOGIN_GENUS
                           : op->has_sub[2] ? GEN4_LOGIN_SEEDKEY : GEN4_LOGIN_UNKNOWN;
        }
    }
    op_step(&op->op);
}

int gen4_identify(sdo_engine_t *e, gen4_identify_op_t *op, gen4_done_cb cb, void *user)
{
    static const struct { uint16_t idx; uint8_t sub; } steps[] = {
        { 0x1018, 2 }, { 0x1018, 3 }, { 0x1018, 4 }, { 0x100A, 0 }, { 0x1008, 0 },
        { GEN4_OBJ_PASSWORD, 1 }, { GEN4_OBJ_PASSWORD, 2 }, { GEN4_OBJ_PASSWORD, 4 },
        { GEN4_OBJ_PASSWORD, 9 },
    };
    memset(&op->info, 0, sizeof(op->info));
    memset(op->has_sub, 0, sizeof(op->has_sub));
    op_begin(&op->op, e, GEN4_TAG_IDENTIFY, cb, user);
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        if (!op_read(&op->op, steps[i].idx, steps[i].sub, identify_cb, op)) break;
    }
    op_step(&op->op);                                    /* release the guard */
    return SDO_OK;
}

/* ------------------------------------------------------------ login/logout */

static void login_cb(void *user, const sdo_result_t *r)
{
    gen4_login_op_t *op = (gen4_login_op_t *)user;
    int64_t v = 0;

    if (node_gone(r)) {
        op_fail(&op->op, r);
    } else if (r->sub == 3) {
        /* user ID: aborts until a password is accepted, ignored */
    } else if (r->sub == 2) {
        op_record(&op->op, r);                           /* password refused etc. */
    } else if (r->sub == 1) {
        if (r->err == SDO_OK && sdo_result_int(r, false, &v) == SDO_OK) op->level = (uint8_t)v;
        else op_record(&op->op, r);
    }
    op_step(&op->op);
}

int gen4_login(sdo_engine_t *e, gen4_login_op_t *op, uint16_t password, uint16_t user_id,
               gen4_done_cb cb, void *user)
{
    op->level = 0;
    op->stage = 0;
    op_begin(&op->op, e, GEN4_TAG_LOGIN, cb, user);
    if (op_write_u(&op->op, GEN4_OBJ_PASSWORD, 3, user_id, 2, login_cb, op) &&
        op_write_u(&op->op, GEN4_OBJ_PASSWORD, 2, password, 2, login_cb, op)) {
        (void)op_read(&op->op, GEN4_OBJ_PASSWORD, 1, login_cb, op);
    }
    op_step(&op->op);
    return SDO_OK;
}

/* logout: write 0x0000 to 0x5000,2; only if that worked, write 0x0001 */
static void logout_cb(void *user, const sdo_result_t *r)
{
    gen4_login_op_t *op = (gen4_login_op_t *)user;
    op_record(&op->op, r);
    if (r->err == SDO_OK && op->stage == 0) {
        op->stage = 1;
        (void)op_write_u(&op->op, GEN4_OBJ_PASSWORD, 2, 0x0001u, 2, logout_cb, op);
    }
    op_step(&op->op);
}

int gen4_logout(sdo_engine_t *e, gen4_login_op_t *op, gen4_done_cb cb, void *user)
{
    op->level = 0;
    op->stage = 0;
    op_begin(&op->op, e, GEN4_TAG_LOGIN, cb, user);
    (void)op_write_u(&op->op, GEN4_OBJ_PASSWORD, 2, 0x0000u, 2, logout_cb, op);
    op_step(&op->op);
    return SDO_OK;
}

/* ------------------------------------------------------- active fault list */

static void faults_cb(void *user, const sdo_result_t *r);

static void faults_request(gen4_faultlist_op_t *op)
{
    if (op_write_u(&op->op, GEN4_OBJ_FAULTS, 2, op->next, 2, faults_cb, op))
        (void)op_read(&op->op, GEN4_OBJ_FAULTS, 3, faults_cb, op);
}

static void faults_cb(void *user, const sdo_result_t *r)
{
    gen4_faultlist_op_t *op = (gen4_faultlist_op_t *)user;
    int64_t v = 0;

    if (r->err == SDO_ERR_CANCELLED) {
        /* dropped (earlier failure, or node changed): the list is incomplete */
        if (op->op.err == SDO_OK) op->op.err = SDO_ERR_CANCELLED;
    } else if (r->err != SDO_OK) {
        op_fail(&op->op, r);
    } else if (r->sub == 1) {
        if (sdo_result_int(r, false, &v) == SDO_OK) {
            op->count = (uint16_t)(v > 64 ? 64 : v);
            op->next = 0;
            if (op->count > 0) faults_request(op);
        }
    } else if (r->sub == 3) {
        if (sdo_result_int(r, false, &v) == SDO_OK) (void)gen4_fault_set_add(&op->set, (uint16_t)v);
        op->next++;
        if (op->next < op->count) faults_request(op);
    }
    op_step(&op->op);
}

int gen4_read_faults(sdo_engine_t *e, gen4_faultlist_op_t *op, gen4_done_cb cb, void *user)
{
    gen4_fault_set_clear(&op->set);
    op->count = 0;
    op->next = 0;
    op_begin(&op->op, e, GEN4_TAG_FAULTS, cb, user);
    (void)op_read(&op->op, GEN4_OBJ_FAULTS, 1, faults_cb, op);
    op_step(&op->op);
    return SDO_OK;
}

/* ---------------------------------------------------- extra SDO server */

static void setup_cb(void *user, const sdo_result_t *r)
{
    gen4_op_t *op = (gen4_op_t *)user;
    if (r->err != SDO_OK && r->err != SDO_ERR_CANCELLED) op_fail(op, r);   /* stop the sequence */
    op_step(op);
}

int gen4_sdo_server_setup(sdo_engine_t *e, gen4_op_t *op, uint8_t server, uint16_t cob_req,
                          uint16_t cob_resp, bool enable, gen4_done_cb cb, void *user)
{
    if (server < 2 || server > 4 || cob_req > 0x7FF || cob_resp > 0x7FF) return SDO_ERR_ARG;
    uint16_t idx = (uint16_t)(0x1200u + server - 1u);
    op_begin(op, e, GEN4_TAG_SETUP, cb, user);
    if (op_write_u(op, idx, 1, 0x80000000u | cob_req, 4, setup_cb, op) &&
        op_write_u(op, idx, 2, 0x80000000u | cob_resp, 4, setup_cb, op) && enable &&
        op_write_u(op, idx, 2, cob_resp, 4, setup_cb, op)) {
        (void)op_write_u(op, idx, 1, cob_req, 4, setup_cb, op);
    }
    op_step(op);
    return SDO_OK;
}

/* ------------------------------------------------------------- fault name */

static void faultname_cb(void *user, const sdo_result_t *r)
{
    gen4_faultname_op_t *op = (gen4_faultname_op_t *)user;
    if (r->err != SDO_OK) {
        if (node_gone(r)) op_fail(&op->op, r); else op_record(&op->op, r);
    } else if (r->sub == 2) {
        copy_string(op->name, sizeof(op->name), r);
    }
    op_step(&op->op);
}

int gen4_fault_name_read(sdo_engine_t *e, gen4_faultname_op_t *op, uint16_t id,
                         gen4_done_cb cb, void *user)
{
    op->id = id;
    op->name[0] = '\0';
    op_begin(&op->op, e, GEN4_TAG_FAULT_NAME, cb, user);
    if (op_write_u(&op->op, GEN4_OBJ_EVENT_INFO, 1, id, 2, faultname_cb, op))
        (void)op_read(&op->op, GEN4_OBJ_EVENT_INFO, 2, faultname_cb, op);
    op_step(&op->op);
    return SDO_OK;
}
