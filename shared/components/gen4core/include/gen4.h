/*
 * gen4.h -- Gen4 operations built from SDO requests, all asynchronous.
 *
 * Each operation uses a caller-owned op struct (keep it alive until the callback),
 * submits its SDO requests, and calls cb(user, err) once from the CAN task.
 * Run only one operation per op struct at a time.
 *
 * Login:
 *   1. user ID -> 0x5000,3 (u16); aborts until a password is accepted, ignored
 *   2. password -> 0x5000,2 (u16)
 *   3. access level <- 0x5000,1 (u8)
 * The user types the password; nothing is stored in the firmware, no seed & key.
 *
 * Active faults: count <- 0x5300,1, then for i = 0..count-1:
 *   i -> 0x5300,2 (u16), fault ID <- 0x5300,3.
 * Fault names from the controller: ID -> 0x5610,1 (u16), name <- 0x5610,2 (string).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "emcy.h"
#include "sdo.h"

#ifdef __cplusplus
extern "C" {
#endif

/* SDO request tags (for sdo_cancel) */
enum {
    GEN4_TAG_NONE = 0,
    GEN4_TAG_MONITOR,
    GEN4_TAG_IDENTIFY,
    GEN4_TAG_LOGIN,
    GEN4_TAG_FAULTS,
    GEN4_TAG_FAULT_NAME,
    GEN4_TAG_PROBE,
    GEN4_TAG_SETUP,
    GEN4_TAG_PDO,           /* reading the TPDO set-up */
    GEN4_TAG_USER,          /* first tag free for the application */
};

#define GEN4_OBJ_PASSWORD   0x5000u
#define GEN4_OBJ_FAULTS     0x5300u
#define GEN4_OBJ_EVENT_INFO 0x5610u

typedef void (*gen4_done_cb)(void *user, int err);

typedef enum {
    GEN4_LOGIN_UNKNOWN = 0,
    GEN4_LOGIN_GEN4,        /* 0x5000,2 exists (16-bit password) */
    GEN4_LOGIN_GENUS,       /* 0x5000,4 exists (not handled)     */
    GEN4_LOGIN_SEEDKEY,     /* 0x5000,9 exists (not handled)     */
} gen4_login_type_t;

typedef struct {
    uint32_t product_code;     /* 0x1018,2 */
    uint32_t revision;         /* 0x1018,3 */
    uint32_t serial;           /* 0x1018,4 */
    char     sw_version[32];   /* 0x100A   */
    char     device_name[32];  /* 0x1008   */
    uint8_t  access_level;     /* 0x5000,1 */
    gen4_login_type_t login_type;
} gen4_info_t;

/* common bookkeeping of an operation */
typedef struct {
    sdo_engine_t *e;
    gen4_done_cb  cb;
    void         *user;
    int           err;          /* first error (SDO_ERR_*)            */
    uint32_t      abort_code;   /* when err == SDO_ERR_ABORT          */
    uint8_t       pending;
    bool          done;
    uint8_t       tag;
} gen4_op_t;

/* ---- identify ---- */
typedef struct {
    gen4_op_t   op;
    gen4_info_t info;
    bool        has_sub[3];     /* 0x5000,2 / ,4 / ,9 exist */
} gen4_identify_op_t;
int gen4_identify(sdo_engine_t *e, gen4_identify_op_t *op, gen4_done_cb cb, void *user);

/* ---- login / logout ---- */
typedef struct {
    gen4_op_t op;
    uint8_t   level;            /* access level after the attempt */
    uint8_t   stage;            /* logout: 0 = writing 0x0000, 1 = writing 0x0001 */
} gen4_login_op_t;
int gen4_login(sdo_engine_t *e, gen4_login_op_t *op, uint16_t password, uint16_t user_id,
               gen4_done_cb cb, void *user);
int gen4_logout(sdo_engine_t *e, gen4_login_op_t *op, gen4_done_cb cb, void *user);

/* ---- active fault list (0x5300) ---- */
typedef struct {
    gen4_op_t        op;
    gen4_fault_set_t set;
    uint16_t         count;
    uint16_t         next;
} gen4_faultlist_op_t;
int gen4_read_faults(sdo_engine_t *e, gen4_faultlist_op_t *op, gen4_done_cb cb, void *user);

/* ---- extra SDO server channel (0x1201..0x1203) ----
 * Gen4 has SDO servers 2..4 next to the fixed default one. Their COB-IDs are
 * writable at access level 4 (log in first) and are not stored unless 0x1010 is
 * written, so a setup lasts until the controller is powered off. Sent through the
 * engine's current channel (normally the default one); afterwards point the node
 * at the new channel with gen4_node_set_sdo_channel(). Sequence (CiA 301: a COB-ID
 * may only change while its "invalid" bit 31 is set):
 *   sub1 = 0x80000000|req, sub2 = 0x80000000|resp, sub2 = resp, sub1 = req
 * With enable == false both COB-IDs are just marked invalid (server switched off). */
int gen4_sdo_server_setup(sdo_engine_t *e, gen4_op_t *op, uint8_t server, uint16_t cob_req,
                          uint16_t cob_resp, bool enable, gen4_done_cb cb, void *user);

/* ---- fault name from the controller (0x5610) ---- */
typedef struct {
    gen4_op_t op;
    uint16_t  id;
    char      name[48];
} gen4_faultname_op_t;
int gen4_fault_name_read(sdo_engine_t *e, gen4_faultname_op_t *op, uint16_t id,
                         gen4_done_cb cb, void *user);

#ifdef __cplusplus
}
#endif
