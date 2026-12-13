/*
 * ble_link.c -- BLE transport of the data protocol (NimBLE GATT server). See ble_link.h.
 */
#include "ble_link.h"

#include <string.h>
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "gen4_proto.h"

void ble_store_config_init(void);                   /* NimBLE store (bonds in NVS), no header */

static const char *TAG = "ble";

#ifndef CONFIG_BT_NIMBLE_MAX_CONNECTIONS
#define CONFIG_BT_NIMBLE_MAX_CONNECTIONS 1
#endif
#define MAX_CONN CONFIG_BT_NIMBLE_MAX_CONNECTIONS

typedef struct {
    bool       used;
    uint16_t   handle;
    uint16_t   mtu;
    bool       notify;          /* CCCD set on the event characteristic */
    uint8_t    mask;            /* GP_SUB_* */
    uint8_t    tx_seq;
    int64_t    t_conn;          /* ms, when it connected */
    bool       itvl_asked;      /* the normal connection interval asked for */
    gp_reasm_t rx;
} conn_t;

static conn_t            s_conn[MAX_CONN];
static SemaphoreHandle_t s_tx_lock;                /* keeps one message's fragments together */
static uint16_t          s_evt_handle;
static ble_link_rx_fn    s_rx;
static ble_link_gone_fn  s_gone;
static uint32_t          s_passkey;
static uint8_t           s_own_addr_type;
static char              s_name[32];          /* "Gen4Link_" + a 20-character boat name */

static const ble_uuid128_t UUID_SVC = BLE_UUID128_INIT(GP_UUID_SERVICE_LE);
static const ble_uuid128_t UUID_REQ = BLE_UUID128_INIT(GP_UUID_REQUEST_LE);
static const ble_uuid128_t UUID_EVT = BLE_UUID128_INIT(GP_UUID_EVENT_LE);

static void advertise(void);

static conn_t *find_conn(uint16_t handle)
{
    for (int i = 0; i < MAX_CONN; i++) if (s_conn[i].used && s_conn[i].handle == handle) return &s_conn[i];
    return NULL;
}

static bool secure_enough(uint16_t handle)
{
    struct ble_gap_conn_desc d;
    return ble_gap_conn_find(handle, &d) == 0 && d.sec_state.encrypted && d.sec_state.authenticated;
}

/* ------------------------------------------------------------------ GATT */

static int req_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)attr; (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    conn_t *c = find_conn(conn);
    if (!c) return BLE_ATT_ERR_UNLIKELY;
    uint8_t frag[GP_MAX_MSG + 1];
    uint16_t len = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, frag, sizeof(frag), &len) != 0) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    size_t n = gp_reasm_feed(&c->rx, frag, len);
    if (n && !c->itvl_asked) {
        /* the client's first request: its set-up (pairing, MTU, discovery) is done; only now the
         * interval for normal use, so that nothing else is in flight during the set-up (a
         * bonded client's subscription is back at pairing already). A tablet that "lost its MTU
         * answer" was Android's own service discovery colliding with it: see BleBridge.kt */
        c->itvl_asked = true;
        ble_link_fast(conn, false);
    }
    if (n && s_rx) s_rx(conn, c->rx.buf, n);
    return 0;
}

static int evt_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn; (void)attr; (void)ctxt; (void)arg;
    return BLE_ATT_ERR_READ_NOT_PERMITTED;          /* notify only */
}

static struct ble_gatt_chr_def s_chrs[3];
static struct ble_gatt_svc_def s_svcs[2];

static void build_gatt(void)
{
    const uint16_t sec_w = BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN;
    memset(s_chrs, 0, sizeof(s_chrs));
    memset(s_svcs, 0, sizeof(s_svcs));
    s_chrs[0].uuid = &UUID_REQ.u;
    s_chrs[0].access_cb = req_access;
    s_chrs[0].flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | sec_w;
    s_chrs[1].uuid = &UUID_EVT.u;
    s_chrs[1].access_cb = evt_access;
    s_chrs[1].flags = BLE_GATT_CHR_F_NOTIFY;
    s_chrs[1].val_handle = &s_evt_handle;
    s_svcs[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
    s_svcs[0].uuid = &UUID_SVC.u;
    s_svcs[0].characteristics = s_chrs;
}

/* ------------------------------------------------------------------ GAP */

/* Pairing lockout: after PAIR_FAILS wrong passkeys in a row, new pairings are refused
 * for PAIR_LOCK_MS (or until a restart). A static passkey leaks to someone who keeps trying
 * (each failed Bluetooth LE passkey pairing reveals a little of it); this makes that take
 * many hours. Only a wrong passkey counts: not a device that still has an old pairing
 * ("key missing", on every reconnect) nor a pairing broken off. Devices that are already
 * paired reconnect without the passkey and aren't affected. */
#define PAIR_FAILS   3
#define PAIR_LOCK_MS (10 * 60 * 1000)
static int      s_pair_fails;
static int64_t  s_pair_lock_until;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

/* Connections that don't pair. A connection takes a slot before it pairs, and advertising
 * stops when all MAX_CONN are taken: someone in range could hold them all without the PIN
 * (the owner's tablet then can't connect, and the open connections keep the T2 link
 * awake). So a connection that isn't encrypted and authenticated within AUTH_TIMEOUT_MS
 * is closed, and when the last slot is taken, the oldest such connection makes room.
 * A paired device encrypts within a second of connecting; a first pairing (PIN typed in
 * by hand) has the whole minute. */
#define AUTH_TIMEOUT_MS  60000
#define AUTH_CHECK_MS    5000
static struct ble_npl_callout s_auth_co;

static void auth_check(struct ble_npl_event *ev)
{
    (void)ev;
    int64_t t = now_ms();
    for (int i = 0; i < MAX_CONN; i++) {
        conn_t *c = &s_conn[i];
        if (c->used && t - c->t_conn > AUTH_TIMEOUT_MS && !secure_enough(c->handle)) {
            ESP_LOGW(TAG, "connection not paired after %d s: closed", AUTH_TIMEOUT_MS / 1000);
            ble_gap_terminate(c->handle, BLE_ERR_AUTH_FAIL);
            c->t_conn = t;                   /* once; the disconnect frees it */
        }
    }
    ble_npl_callout_reset(&s_auth_co, ble_npl_time_ms_to_ticks32(AUTH_CHECK_MS));
}

/* all slots taken: close the oldest connection that isn't paired (not `keep`) */
static void make_room(uint16_t keep)
{
    conn_t *old = NULL;
    for (int i = 0; i < MAX_CONN; i++) {
        conn_t *c = &s_conn[i];
        if (c->used && c->handle != keep && !secure_enough(c->handle) && (!old || c->t_conn < old->t_conn)) old = c;
    }
    if (!old) return;
    ESP_LOGW(TAG, "all connections taken: closing one that isn't paired");
    ble_gap_terminate(old->handle, BLE_ERR_REM_USER_CONN_TERM);
}


/* units of 1.25 ms; supervision timeout in 10 ms */
void ble_link_fast(uint16_t conn, bool fast)
{
    struct ble_gap_upd_params p = {
        .itvl_min = fast ? 6 : 36, .itvl_max = fast ? 12 : 48, .latency = 0, .supervision_timeout = 400,
        .min_ce_len = 0, .max_ce_len = 0,
    };
    int rc = ble_gap_update_params(conn, &p);
    if (rc) ESP_LOGW(TAG, "connection interval not asked for: %d", rc);
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            conn_t *c = NULL;
            for (int i = 0; i < MAX_CONN && !c; i++) if (!s_conn[i].used) c = &s_conn[i];
            if (c) {
                /* no s_tx_lock here: the host task must never wait for a sender that
                 * waits for buffers only the host task frees. A free slot isn't in use. */
                memset(c, 0, sizeof(*c));
                c->handle = ev->connect.conn_handle;
                c->mtu = 23;
                c->mask = GP_SUB_ALL;
                c->t_conn = now_ms();
                gp_reasm_init(&c->rx);
                c->used = true;
                ESP_LOGI(TAG, "connected (%d of %d)", ble_link_connections(), MAX_CONN);
                if (ble_link_connections() == MAX_CONN) make_room(c->handle);
            } else {
                ble_gap_terminate(ev->connect.conn_handle, BLE_ERR_CONN_LIMIT);
            }
        }
        if (ble_link_connections() < MAX_CONN) advertise();
        return 0;

    case BLE_GAP_EVENT_DISCONNECT: {
        conn_t *c = find_conn(ev->disconnect.conn.conn_handle);
        if (c) c->used = false;          /* a send in progress fails on the closed handle */
        if (s_gone) s_gone(ev->disconnect.conn.conn_handle);
        ESP_LOGI(TAG, "disconnected (reason 0x%x)", ev->disconnect.reason);
        advertise();
        return 0;
    }

    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (ble_link_connections() < MAX_CONN) advertise();
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE: {
        struct ble_gap_conn_desc d;
        if (ev->conn_update.status == 0 && ble_gap_conn_find(ev->conn_update.conn_handle, &d) == 0)
            ESP_LOGI(TAG, "connection interval %u.%02u ms", d.conn_itvl * 125 / 100, (d.conn_itvl * 125) % 100);
        return 0;
    }

    case BLE_GAP_EVENT_MTU: {
        conn_t *c = find_conn(ev->mtu.conn_handle);
        if (c) c->mtu = ev->mtu.value;
        return 0;
    }

    case BLE_GAP_EVENT_SUBSCRIBE: {
        conn_t *c = find_conn(ev->subscribe.conn_handle);
        if (c && ev->subscribe.attr_handle == s_evt_handle) c->notify = ev->subscribe.cur_notify;
        return 0;
    }

    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (now_ms() < s_pair_lock_until) {             /* locked out: no pairing now */
            ESP_LOGW(TAG, "pairing refused: locked for %d s after failed attempts",
                     (int)((s_pair_lock_until - now_ms()) / 1000));
            ble_gap_terminate(ev->passkey.conn_handle, BLE_ERR_AUTH_FAIL);
            return 0;
        }
        if (ev->passkey.params.action == BLE_SM_IOACT_DISP) {
            struct ble_sm_io io = { .action = BLE_SM_IOACT_DISP, .passkey = s_passkey };
            ble_sm_inject_io(ev->passkey.conn_handle, &io);
        }
        return 0;

    case BLE_GAP_EVENT_ENC_CHANGE: {
        int st = ev->enc_change.status;
        if (st == 0) {
            s_pair_fails = 0;
            ESP_LOGI(TAG, "paired / encrypted");
            return 0;
        }
        /* a wrong passkey makes the confirm values differ; "passkey entry failed" is also a
         * PIN dialog cancelled or closed, so it isn't counted */
        bool wrong_pin = st == BLE_HS_SM_US_ERR(BLE_SM_ERR_CONFIRM_MISMATCH) || st == BLE_HS_SM_PEER_ERR(BLE_SM_ERR_CONFIRM_MISMATCH);
        if (st == BLE_HS_SM_US_ERR(BLE_SM_ERR_PASSKEY) || st == BLE_HS_SM_PEER_ERR(BLE_SM_ERR_PASSKEY))
            ESP_LOGW(TAG, "pairing failed: no passkey entered (dialog cancelled or closed)");
        else if (st == BLE_HS_HCI_ERR(BLE_ERR_PINKEY_MISSING))
            ESP_LOGW(TAG, "encryption failed: that device has an old pairing (remove %s from its Bluetooth devices)", s_name);
        else if (wrong_pin)
            ESP_LOGW(TAG, "pairing failed: wrong passkey (%d of %d)", s_pair_fails + 1, PAIR_FAILS);
        else
            ESP_LOGW(TAG, "pairing / encryption failed: status 0x%X", st);
        if (wrong_pin && ++s_pair_fails >= PAIR_FAILS) {
            s_pair_fails = 0;
            s_pair_lock_until = now_ms() + PAIR_LOCK_MS;
            ESP_LOGW(TAG, "%d wrong passkeys: new pairings refused for %d min (or until a restart)", PAIR_FAILS, PAIR_LOCK_MS / 60000);
        }
        return 0;
    }

    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* the client lost its bond: forget ours and pair again */
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }

    default:
        return 0;
    }
}

void ble_link_pairing(int *fails, uint32_t *locked_s)
{
    int64_t left = s_pair_lock_until - now_ms();
    *fails = s_pair_fails;
    *locked_s = left > 0 ? (uint32_t)(left / 1000) : 0;
}

static void advertise(void)
{
    if (ble_gap_adv_active()) return;
    struct ble_hs_adv_fields f;
    memset(&f, 0, sizeof(f));
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.uuids128 = &UUID_SVC;
    f.num_uuids128 = 1;
    f.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&f);

    struct ble_hs_adv_fields sr;
    memset(&sr, 0, sizeof(sr));
    sr.name = (const uint8_t *)s_name;
    sr.name_len = (uint8_t)strlen(s_name);
    sr.name_is_complete = 1;
    if (rc == 0) rc = ble_gap_adv_rsp_set_fields(&sr);

    struct ble_gap_adv_params p;
    memset(&p, 0, sizeof(p));
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    if (rc == 0) rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGW(TAG, "advertising failed: %d", rc);
}

/* ------------------------------------------------------------------ scanning */

static ble_link_mfg_fn          s_mfg;
static volatile ble_scan_mode_t s_scan_mode;
static volatile bool            s_synced;
static struct ble_npl_callout   s_burst_co;          /* the next burst (set up in ble_link_init) */
static bool                     s_burst_co_init;

static void scan_start(void);

static int scan_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    if (ev->type == BLE_GAP_EVENT_DISC) {
        struct ble_hs_adv_fields f;
        if (ble_hs_adv_parse_fields(&f, ev->disc.data, ev->disc.length_data) == 0 && f.mfg_data &&
            f.mfg_data_len >= 2 && s_mfg)
            s_mfg(f.mfg_data, f.mfg_data_len);
    } else if (ev->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        if (s_scan_mode == BLE_SCAN_LIGHT) scan_start();
        else if (s_scan_mode == BLE_SCAN_BURST)       /* the rest of the period: quiet */
            ble_npl_callout_reset(&s_burst_co, ble_npl_time_ms_to_ticks32(BLE_SCAN_EVERY_MS - BLE_SCAN_BURST_MS));
    }
    return 0;
}

static void burst_next(struct ble_npl_event *ev)
{
    (void)ev;
    if (s_scan_mode == BLE_SCAN_BURST && !ble_gap_disc_active()) scan_start();
}

static void scan_start(void)
{
    const bool burst = s_scan_mode == BLE_SCAN_BURST;
    struct ble_gap_disc_params p;
    memset(&p, 0, sizeof(p));
    p.passive = 1;                      /* listen only: nothing is sent */
    /* light: every 320 ms listen 40 ms; burst: without a break (window = interval, 60 ms
     * per channel). The advertising and the connections go on either way (they come first) */
    p.itvl = burst ? 96 : 512;
    p.window = burst ? 96 : 64;
    p.filter_duplicates = 0;            /* every advertisement: the values change */
    int rc = ble_gap_disc(s_own_addr_type, burst ? BLE_SCAN_BURST_MS : BLE_HS_FOREVER, &p, scan_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGW(TAG, "scan start failed: %d", rc);
        if (burst) ble_npl_callout_reset(&s_burst_co, ble_npl_time_ms_to_ticks32(BLE_SCAN_EVERY_MS));   /* try again */
    }
}

void ble_link_scan(ble_scan_mode_t mode, ble_link_mfg_fn fn)
{
    s_mfg = fn;
    if (mode == s_scan_mode) return;
    s_scan_mode = mode;
    if (!s_synced || !s_burst_co_init) return;          /* BLE not (yet) running: on_sync starts it */
    ble_npl_callout_stop(&s_burst_co);
    if (ble_gap_disc_active()) ble_gap_disc_cancel();   /* no completion event after a cancel */
    if (mode != BLE_SCAN_OFF) scan_start();
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    s_synced = true;
    advertise();
    if (s_scan_mode != BLE_SCAN_OFF) scan_start();
    ESP_LOGI(TAG, "advertising as %s (passkey pairing)", s_name);
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset: %d", reason);
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ------------------------------------------------------------------ API */

/* The pairings were made with the passkey of their time: after a change of passkey they
 * are forgotten, so every device has to pair with the new one. The passkey the stored
 * pairings belong to is kept next to them (NVS "ble_pin"). */
static void forget_pairings_if_new_pin(void)
{
    nvs_handle_t h;
    if (nvs_open("ble_pin", NVS_READWRITE, &h) != ESP_OK) return;
    int32_t was = -1;
    nvs_get_i32(h, "pin", &was);
    if (was != (int32_t)s_passkey) {
        if (was >= 0) {                                 /* unknown before (first start): keep them */
            int rc = ble_store_clear();
            ESP_LOGW(TAG, "passkey changed: all pairings forgotten (%d)", rc);
        }
        nvs_set_i32(h, "pin", (int32_t)s_passkey);
        nvs_commit(h);
    }
    nvs_close(h);
}

void ble_link_init(const char *name, uint32_t passkey, ble_link_rx_fn rx, ble_link_gone_fn gone)
{
    s_tx_lock = xSemaphoreCreateMutex();
    s_rx = rx;
    s_gone = gone;
    s_passkey = passkey % 1000000u;
    strlcpy(s_name, name, sizeof(s_name));

    esp_err_t e = nimble_port_init();
    if (e != ESP_OK) { ESP_LOGE(TAG, "NimBLE init failed: %s", esp_err_to_name(e)); return; }

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_DISP_ONLY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    build_gatt();
    int rc = ble_gatts_count_cfg(s_svcs);
    if (rc == 0) rc = ble_gatts_add_svcs(s_svcs);
    if (rc != 0) { ESP_LOGE(TAG, "GATT setup failed: %d", rc); return; }
    ble_svc_gap_device_name_set(s_name);
    ble_store_config_init();
    forget_pairings_if_new_pin();
    ble_npl_callout_init(&s_auth_co, nimble_port_get_dflt_eventq(), auth_check, NULL);
    ble_npl_callout_reset(&s_auth_co, ble_npl_time_ms_to_ticks32(AUTH_CHECK_MS));
    ble_npl_callout_init(&s_burst_co, nimble_port_get_dflt_eventq(), burst_next, NULL);
    s_burst_co_init = true;
    nimble_port_freertos_init(host_task);
}

typedef struct { uint16_t conn; uint32_t wait_ms; } emit_ctx_t;

/* Only to a paired connection, checked for every fragment: the controller gives a freed
 * connection handle to the next connection, so an answer still on its way to a client that
 * left (a queued request, a long list) would otherwise go to whoever connected next, paired
 * or not (subscribing needs no pairing). The settings include the PIN. */
static bool notify_frag(void *user, const uint8_t *frag, size_t len)
{
    emit_ctx_t *x = (emit_ctx_t *)user;
    uint32_t waited = 0;
    if (!secure_enough(x->conn)) return false;
    for (;;) {
        struct os_mbuf *om = ble_hs_mbuf_from_flat(frag, (uint16_t)len);
        int rc = om ? ble_gatts_notify_custom(x->conn, s_evt_handle, om) : BLE_HS_ENOMEM;
        if (rc == 0) return true;
        if (rc != BLE_HS_ENOMEM || waited >= x->wait_ms) return false;   /* gone, or congested too long */
        vTaskDelay(pdMS_TO_TICKS(5));
        waited += 5;
    }
}

static bool send_locked(conn_t *c, const uint8_t *msg, size_t len, uint32_t wait_ms)
{
    size_t frag_max = c->mtu > 3 ? (size_t)c->mtu - 3 : 20;
    emit_ctx_t x = { c->handle, wait_ms };
    return gp_fragment(msg, len, frag_max, &c->tx_seq, notify_frag, &x);
}

bool ble_link_send(uint16_t conn, const uint8_t *msg, size_t len, uint32_t wait_ms)
{
    if (!s_tx_lock) return false;
    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    conn_t *c = find_conn(conn);
    bool ok = c && c->notify && send_locked(c, msg, len, wait_ms);
    xSemaphoreGive(s_tx_lock);
    return ok;
}

void ble_link_broadcast(uint8_t cls, const uint8_t *msg, size_t len)
{
    if (!s_tx_lock) return;
    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    for (int i = 0; i < MAX_CONN; i++) {
        conn_t *c = &s_conn[i];
        if (c->used && c->notify && (c->mask & cls) && secure_enough(c->handle))
            (void)send_locked(c, msg, len, 50);
    }
    xSemaphoreGive(s_tx_lock);
}

bool ble_link_wants(uint8_t cls)
{
    for (int i = 0; i < MAX_CONN; i++)
        if (s_conn[i].used && s_conn[i].notify && (s_conn[i].mask & cls)) return true;
    return false;
}

void ble_link_set_mask(uint16_t conn, uint8_t mask)
{
    conn_t *c = find_conn(conn);
    if (c) c->mask = mask;
}

int ble_link_connections(void)
{
    int n = 0;
    for (int i = 0; i < MAX_CONN; i++) n += s_conn[i].used ? 1 : 0;
    return n;
}

int ble_link_paired_connections(void)
{
    int n = 0;
    for (int i = 0; i < MAX_CONN; i++) n += s_conn[i].used && secure_enough(s_conn[i].handle) ? 1 : 0;
    return n;
}

const char *ble_link_name(void) { return s_name; }

/* the rename runs in the host task, like everything else that touches the advertising */
static char                 s_new_name[sizeof(s_name)];
static portMUX_TYPE         s_name_mux = portMUX_INITIALIZER_UNLOCKED;
static struct ble_npl_event s_rename_ev;

static void rename_now(struct ble_npl_event *ev)
{
    (void)ev;
    taskENTER_CRITICAL(&s_name_mux);
    strlcpy(s_name, s_new_name, sizeof(s_name));
    taskEXIT_CRITICAL(&s_name_mux);
    ble_svc_gap_device_name_set(s_name);
    if (!s_synced) return;                          /* advertising starts with it later */
    if (ble_gap_adv_active()) ble_gap_adv_stop();
    if (ble_link_connections() < MAX_CONN) advertise();
    ESP_LOGI(TAG, "advertising as %s", s_name);
}

void ble_link_rename(const char *name)
{
    taskENTER_CRITICAL(&s_name_mux);
    strlcpy(s_new_name, name, sizeof(s_new_name));
    taskEXIT_CRITICAL(&s_name_mux);
    static bool inited;
    if (!inited) { ble_npl_event_init(&s_rename_ev, rename_now, NULL); inited = true; }
    if (!ble_npl_event_is_queued(&s_rename_ev))      /* queued already: it takes the newest name */
        ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_rename_ev);
}
