/*
 * gen4link_client.c -- ESP32 BLE client of the Gen4 link data protocol (NimBLE
 * central). See gen4link_client.h.
 *
 * Connection sequence:
 *   scan (service UUID, name) -> connect -> [pair] -> MTU exchange -> find service
 *   -> find request / event characteristics -> find the event CCCD -> enable
 *   notifications -> SUBSCRIBE request -> on_connect
 */
#include "gen4link_client.h"

#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

void ble_store_config_init(void);                   /* NimBLE store (bonds in NVS), no header */

static const char *TAG = "gen4c";

static const ble_uuid128_t UUID_SVC = BLE_UUID128_INIT(GP_UUID_SERVICE_LE);
static const ble_uuid128_t UUID_REQ = BLE_UUID128_INIT(GP_UUID_REQUEST_LE);
static const ble_uuid128_t UUID_EVT = BLE_UUID128_INIT(GP_UUID_EVENT_LE);

static gen4c_config_t    s_cfg;
static uint8_t           s_own_addr_type;
static uint16_t          s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t          s_svc_start, s_svc_end, s_req_handle, s_evt_handle, s_cccd_handle;
static uint16_t          s_mtu = 23;
static volatile bool     s_ready;
static gp_reasm_t        s_rx;
static uint8_t           s_tx_seq, s_req_id;
static SemaphoreHandle_t s_write_done, s_send_lock;
static volatile int      s_write_status;
static TaskHandle_t      s_task;                   /* runs on_connect / on_disconnect */
static ble_addr_t        s_cand;                   /* advertises the service; name pending */
static bool              s_cand_valid;

#define NOTE_UP   1u
#define NOTE_DOWN 2u

static void scan(void);
static void discover_service(void);

static void fail(const char *what, int rc)
{
    ESP_LOGW(TAG, "%s failed: %d", what, rc);
    if (s_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
}

/* ------------------------------------------------------------- discovery */

static int on_cccd_written(uint16_t conn, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg)
{
    (void)conn; (void)a; (void)arg;
    if (e->status != 0) { fail("enabling notifications", e->status); return 0; }
    s_ready = true;
    ESP_LOGI(TAG, "connected, MTU %u", s_mtu);
    xTaskNotify(s_task, NOTE_UP, eSetBits);          /* on_connect from the client task */
    return 0;
}

static int on_dsc(uint16_t conn, const struct ble_gatt_error *e, uint16_t chr_val, const struct ble_gatt_dsc *d, void *arg)
{
    (void)chr_val; (void)arg;
    if (e->status == 0 && ble_uuid_cmp(&d->uuid.u, BLE_UUID16_DECLARE(BLE_GATT_DSC_CLT_CFG_UUID16)) == 0)
        s_cccd_handle = d->handle;
    if (e->status == BLE_HS_EDONE) {
        if (!s_cccd_handle) { fail("finding the event CCCD", BLE_HS_ENOENT); return 0; }
        static const uint8_t on[2] = { 0x01, 0x00 };
        int rc = ble_gattc_write_flat(conn, s_cccd_handle, on, sizeof(on), on_cccd_written, NULL);
        if (rc) fail("writing the CCCD", rc);
    } else if (e->status != 0) {
        fail("descriptor discovery", e->status);
    }
    return 0;
}

static int on_chr(uint16_t conn, const struct ble_gatt_error *e, const struct ble_gatt_chr *c, void *arg)
{
    (void)arg;
    if (e->status == 0) {
        if (ble_uuid_cmp(&c->uuid.u, &UUID_REQ.u) == 0) s_req_handle = c->val_handle;
        if (ble_uuid_cmp(&c->uuid.u, &UUID_EVT.u) == 0) s_evt_handle = c->val_handle;
    } else if (e->status == BLE_HS_EDONE) {
        if (!s_req_handle || !s_evt_handle) { fail("finding the characteristics", BLE_HS_ENOENT); return 0; }
        int rc = ble_gattc_disc_all_dscs(conn, s_evt_handle, s_svc_end, on_dsc, NULL);
        if (rc) fail("descriptor discovery", rc);
    } else {
        fail("characteristic discovery", e->status);
    }
    return 0;
}

static int on_svc(uint16_t conn, const struct ble_gatt_error *e, const struct ble_gatt_svc *s, void *arg)
{
    (void)arg;
    if (e->status == 0) {
        s_svc_start = s->start_handle;
        s_svc_end = s->end_handle;
    } else if (e->status == BLE_HS_EDONE) {
        if (!s_svc_start) { fail("finding the service", BLE_HS_ENOENT); return 0; }
        int rc = ble_gattc_disc_all_chrs(conn, s_svc_start, s_svc_end, on_chr, NULL);
        if (rc) fail("characteristic discovery", rc);
    } else {
        fail("service discovery", e->status);
    }
    return 0;
}

static int on_mtu(uint16_t conn, const struct ble_gatt_error *e, uint16_t mtu, void *arg)
{
    (void)conn; (void)arg;
    if (e->status == 0) s_mtu = mtu;
    discover_service();
    return 0;
}

static void discover_service(void)
{
    s_svc_start = s_svc_end = s_req_handle = s_evt_handle = s_cccd_handle = 0;
    int rc = ble_gattc_disc_svc_by_uuid(s_conn, &UUID_SVC.u, on_svc, NULL);
    if (rc) fail("service discovery", rc);
}

/* ------------------------------------------------------------------ GAP */

/* The device advertises the service UUID; its name is in the scan response.
 * Without a name filter the advertisement is enough; with one, the scan response
 * of a device whose advertisement had the service must carry that name. */
static bool adv_matches(const struct ble_gap_disc_desc *d)
{
    struct ble_hs_adv_fields f;
    if (ble_hs_adv_parse_fields(&f, d->data, d->length_data) != 0) return false;
    bool svc = false;
    for (int i = 0; i < f.num_uuids128; i++) svc = svc || ble_uuid_cmp(&f.uuids128[i].u, &UUID_SVC.u) == 0;
    bool same = s_cand_valid && ble_addr_cmp(&d->addr, &s_cand) == 0;
    if (svc) { s_cand = d->addr; s_cand_valid = true; same = true; }
    if (!same) return false;
    if (!s_cfg.name) return true;
    return f.name_len && strlen(s_cfg.name) == f.name_len && memcmp(s_cfg.name, f.name, f.name_len) == 0;
}

static int gap_event(struct ble_gap_event *ev, void *arg);

static void connect_to(const ble_addr_t *addr)
{
    ble_gap_disc_cancel();
    /* connection interval in 1.25 ms units; supervision timeout 4 s (10 ms units) */
    uint16_t mn = s_cfg.conn_min_ms ? s_cfg.conn_min_ms : 15, mx = s_cfg.conn_max_ms ? s_cfg.conn_max_ms : 30;
    if (mx < mn) mx = mn;
    struct ble_gap_conn_params p = {
        .scan_itvl = 0x0010, .scan_window = 0x0010,
        .itvl_min = (uint16_t)(mn * 4 / 5 < 6 ? 6 : mn * 4 / 5),
        .itvl_max = (uint16_t)(mx * 4 / 5 < 6 ? 6 : mx * 4 / 5),
        .latency = 0, .supervision_timeout = 400,
        .min_ce_len = 0, .max_ce_len = 0,
    };
    int rc = ble_gap_connect(s_own_addr_type, addr, 30000, &p, gap_event, NULL);
    if (rc) { ESP_LOGW(TAG, "connect failed: %d", rc); scan(); }
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_DISC:
        if (adv_matches(&ev->disc)) connect_to(&ev->disc.addr);
        return 0;

    case BLE_GAP_EVENT_DISC_COMPLETE:
        if (s_conn == BLE_HS_CONN_HANDLE_NONE) scan();
        return 0;

    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status != 0) { scan(); return 0; }
        s_conn = ev->connect.conn_handle;
        s_mtu = 23;
        s_tx_seq = 0;
        gp_reasm_init(&s_rx);
        if (s_cfg.passkey >= 0) {
            int rc = ble_gap_security_initiate(s_conn);     /* continue on ENC_CHANGE */
            if (rc) fail("pairing", rc);
        } else {
            ble_gattc_exchange_mtu(s_conn, on_mtu, NULL);
        }
        return 0;

    case BLE_GAP_EVENT_ENC_CHANGE:
        if (ev->enc_change.status != 0) { fail("pairing", ev->enc_change.status); return 0; }
        ble_gattc_exchange_mtu(s_conn, on_mtu, NULL);
        return 0;

    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (ev->passkey.params.action == BLE_SM_IOACT_INPUT && s_cfg.passkey >= 0) {
            struct ble_sm_io io = { .action = BLE_SM_IOACT_INPUT, .passkey = (uint32_t)s_cfg.passkey };
            ble_sm_inject_io(ev->passkey.conn_handle, &io);
        }
        return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }

    case BLE_GAP_EVENT_NOTIFY_RX: {
        if (ev->notify_rx.attr_handle != s_evt_handle) return 0;
        uint8_t frag[GP_MAX_MSG + 1];
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(ev->notify_rx.om, frag, sizeof(frag), &len) != 0) return 0;
        size_t n = gp_reasm_feed(&s_rx, frag, len);
        if (n && s_cfg.on_message) {
            static gp_msg_t m;                      /* host task only */
            if (gp_decode(s_rx.buf, n, &m)) s_cfg.on_message(s_cfg.user, &m);
        }
        return 0;
    }

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected (reason 0x%x)", ev->disconnect.reason);
        bool was_ready = s_ready;
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_ready = false;
        s_cand_valid = false;
        if (was_ready) xTaskNotify(s_task, NOTE_DOWN, eSetBits);
        scan();
        return 0;

    default:
        return 0;
    }
}

static void scan(void)
{
    if (s_conn != BLE_HS_CONN_HANDLE_NONE || ble_gap_disc_active()) return;
    struct ble_gap_disc_params p;
    memset(&p, 0, sizeof(p));
    p.passive = 0;                                  /* active: get the scan response (name) */
    p.filter_duplicates = 1;
    int rc = ble_gap_disc(s_own_addr_type, 30000, &p, gap_event, NULL);
    if (rc) ESP_LOGW(TAG, "scan failed: %d", rc);
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    scan();
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ------------------------------------------------------------------ API */

static void client_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t note = 0;
        xTaskNotifyWait(0, UINT32_MAX, &note, portMAX_DELAY);
        if (note & NOTE_DOWN && s_cfg.on_disconnect) s_cfg.on_disconnect(s_cfg.user);
        if (note & NOTE_UP && s_ready) {
            if (s_cfg.subscribe != GP_SUB_ALL) (void)gen4c_request(GP_REQ_SUBSCRIBE, 0, 0, s_cfg.subscribe);
            if (s_cfg.on_connect) s_cfg.on_connect(s_cfg.user);
        }
    }
}

esp_err_t gen4c_start(const gen4c_config_t *cfg)
{
    s_cfg = *cfg;
    s_write_done = xSemaphoreCreateBinary();
    s_send_lock = xSemaphoreCreateMutex();
    xTaskCreate(client_task, "gen4c", 4096, NULL, 5, &s_task);
    esp_err_t e = nimble_port_init();
    if (e != ESP_OK) return e;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    if (cfg->passkey >= 0) {
        ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_KEYBOARD_ONLY;
        ble_hs_cfg.sm_bonding = 1;
        ble_hs_cfg.sm_mitm = 1;
        ble_hs_cfg.sm_sc = 1;
        ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
        ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    }
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

bool gen4c_connected(void) { return s_ready; }

static int on_write(uint16_t conn, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg)
{
    (void)conn; (void)a; (void)arg;
    s_write_status = e->status;
    xSemaphoreGive(s_write_done);
    return 0;
}

static bool write_frag(void *user, const uint8_t *frag, size_t len)
{
    (void)user;
    (void)xSemaphoreTake(s_write_done, 0);
    if (ble_gattc_write_flat(s_conn, s_req_handle, frag, (uint16_t)len, on_write, NULL) != 0) return false;
    if (xSemaphoreTake(s_write_done, pdMS_TO_TICKS(1000)) != pdTRUE) return false;
    return s_write_status == 0;
}

int gen4c_send(gp_msg_t *req)
{
    if (!s_ready) return -1;
    xSemaphoreTake(s_send_lock, portMAX_DELAY);
    req->u.req.req_id = ++s_req_id;
    static uint8_t buf[256];                        /* under s_send_lock; VIEW requests are the longest */
    size_t n = gp_encode(req, buf, sizeof(buf));
    size_t frag_max = s_mtu > 3 ? (size_t)s_mtu - 3 : 20;
    bool ok = n && gp_fragment(buf, n, frag_max, &s_tx_seq, write_frag, NULL);
    int id = ok ? req->u.req.req_id : -1;
    xSemaphoreGive(s_send_lock);
    return id;
}

int gen4c_request(uint8_t type, uint8_t node, uint8_t sig, uint32_t value)
{
    gp_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.u.req.node = node;
    m.u.req.sig = sig;
    m.u.req.setting = sig;          /* GP_REQ_SET: the setting id */
    m.u.req.mask = (uint8_t)value;  /* GP_REQ_SUBSCRIBE: the mask */
    m.u.req.value = value;
    return gen4c_send(&m);
}
