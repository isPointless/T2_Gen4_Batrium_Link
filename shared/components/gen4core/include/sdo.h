/*
 * sdo.h -- asynchronous CANopen SDO client (CiA 301): expedited + segmented,
 * upload and download, with a request queue. Nothing blocks.
 *
 * Requests are queued and run one at a time (the server has one SDO channel).
 * The result arrives in a callback from the CAN task.
 *
 * Protocol behaviour:
 *   - frames: upload 40 / segments 60,70; download 23|(4-n)<<2 or 21 + size;
 *     unused bytes zero
 *   - an initiate response for another index/sub-index is ignored (a late answer to
 *     an earlier request can't be mistaken for this one)
 *   - toggle bit checked; wrong command specifier = protocol error
 *   - timeout per request/response, SDO_TIMEOUT_DEFAULT unless set (timeout_ms)
 *   - on timeout an abort (0x05040000) is sent, so the server leaves a half-done
 *     segmented transfer (CiA 301 recommends this)
 *   - a 0-byte write is refused instead of sending one zero byte
 * Block transfers are not supported (only needed for firmware flashing).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "can_if.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SDO_MAX_DATA   64     /* largest upload/download handled (strings, names) */
#define SDO_QUEUE_LEN  48     /* room for a full monitor cycle (32) plus console/ops */
#define SDO_TIMEOUT_DEFAULT 50u /* ms */

typedef enum {
    SDO_OK            =  0,
    SDO_ERR_TIMEOUT   = -1,  /* no matching answer within timeout_ms        */
    SDO_ERR_ABORT     = -2,  /* aborted; code in sdo_result_t.abort_code     */
    SDO_ERR_PROTOCOL  = -3,  /* unexpected server command specifier          */
    SDO_ERR_TOGGLE    = -4,  /* toggle bit error in a segment                 */
    SDO_ERR_OVERFLOW  = -5,  /* object larger than SDO_MAX_DATA               */
    SDO_ERR_CAN       = -6,  /* CAN controller refused the frame (bus-off)    */
    SDO_ERR_ARG       = -7,  /* bad argument                                  */
    SDO_ERR_CANCELLED = -8,  /* removed from the queue by sdo_cancel()        */
    SDO_ERR_QUEUE     = -9,  /* queue full (returned by the submit call)      */
    SDO_ERR_REFUSED   = -10, /* write not allowed (gen4_safety.h): not sent   */
} sdo_err_t;

typedef struct {
    int      err;
    uint32_t abort_code;
    uint16_t idx;
    uint8_t  sub;
    bool     write;
    size_t   len;                    /* bytes read (uploads)            */
    uint8_t  data[SDO_MAX_DATA];
} sdo_result_t;

typedef void (*sdo_cb_t)(void *user, const sdo_result_t *r);

typedef struct {
    bool     write;
    uint16_t idx;
    uint8_t  sub;
    uint8_t  tag;                    /* owner, for sdo_cancel()          */
    size_t   len;
    uint8_t  data[SDO_MAX_DATA];
    sdo_cb_t cb;
    void    *user;
} sdo_req_t;

typedef enum { SDO_ST_IDLE, SDO_ST_WAIT_INIT, SDO_ST_WAIT_SEG } sdo_state_t;

typedef struct {
    const can_if_t *can;
    uint16_t cob_req;                /* client -> server, 0x600 + node by default */
    uint16_t cob_resp;               /* server -> client, 0x580 + node by default */
    uint16_t new_req, new_resp;      /* requested channel, applied between transfers */
    bool     chan_pending;
    uint32_t timeout_ms;

    /* queue (protected by can->lock) */
    sdo_req_t q[SDO_QUEUE_LEN];
    uint8_t   q_head, q_count;

    /* active transfer (CAN task only) */
    sdo_state_t  st;
    sdo_req_t    cur;
    sdo_result_t res;
    uint8_t      toggle;
    size_t       off;                /* bytes transferred so far         */
    size_t       seg_len;            /* bytes in the last download segment */
    uint8_t      frame[8];           /* frame waiting to be sent         */
    bool         frame_pending;
    uint32_t     t_sent;

    /* statistics */
    uint32_t transfers, failures, timeouts;
} sdo_engine_t;

void sdo_init(sdo_engine_t *e, const can_if_t *can, uint8_t node_id);
/* Use another SDO channel (any task). Takes effect before the next transfer starts,
 * never in the middle of one. */
void sdo_set_channel(sdo_engine_t *e, uint16_t cob_req, uint16_t cob_resp);
/* The default server of node_id: 0x600 + node / 0x580 + node. */
void sdo_set_node(sdo_engine_t *e, uint8_t node_id);

/* Submit. Return SDO_OK when queued (the callback will follow), or an error
 * (no callback). cb may be NULL. */
int sdo_read(sdo_engine_t *e, uint16_t idx, uint8_t sub, uint8_t tag, sdo_cb_t cb, void *user);
int sdo_write(sdo_engine_t *e, uint16_t idx, uint8_t sub, const uint8_t *data, size_t len,
              uint8_t tag, sdo_cb_t cb, void *user);
/* little-endian unsigned write of 1, 2 or 4 bytes */
int sdo_write_u(sdo_engine_t *e, uint16_t idx, uint8_t sub, uint32_t value, size_t width,
                uint8_t tag, sdo_cb_t cb, void *user);

/* Drop queued (not yet started) requests with this tag; their callbacks get
 * SDO_ERR_CANCELLED. Returns how many were dropped. */
int    sdo_cancel(sdo_engine_t *e, uint8_t tag);
size_t sdo_pending(sdo_engine_t *e);     /* queued + active */

/* CAN task only. Give up at once and send nothing more: every queued request and
 * the active transfer complete with SDO_ERR_CANCELLED. No abort is sent: used when
 * another client takes over this server. */
void   sdo_halt(sdo_engine_t *e);

/* CAN task only. */
void sdo_on_frame(sdo_engine_t *e, const can_frame_t *f);
void sdo_tick(sdo_engine_t *e);

/* Decode an upload result as an integer of its received size (1..4 bytes). */
int  sdo_result_int(const sdo_result_t *r, bool is_signed, int64_t *out);

const char *sdo_strerror(int err);
const char *sdo_abort_text(uint32_t code);

#ifdef __cplusplus
}
#endif
