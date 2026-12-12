/*
 * remote.c -- the data protocol service. See remote.h and clients/PROTOCOL.md.
 *
 * Tasks:
 *   remote_req  executes client requests one at a time and answers the client that
 *               asked (data messages, then RESULT). Changes are saved at once.
 *   remote_evt  sends bus events to the subscribed clients. The CAN task only
 *               encodes them into a message buffer and never waits.
 */
#include "remote.h"

#include <string.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/message_buffer.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "app.h"
#include "ble_link.h"
#include "bms.h"
#include "gen4_proto.h"
#include "gen4_signals.h"
#include "monitor.h"
#include "ota.h"
#include "store.h"
#include "wifi_link.h"

static const char *TAG = "remote";

typedef struct { uint16_t conn; uint16_t len; uint8_t msg[GP_MAX_MSG]; } req_t;  /* len 0: client disconnected */

/* views: which client set the view of each node (ends when that client goes) */
static struct { bool on; uint16_t conn; } s_view[128];

static QueueHandle_t         s_reqq;
static MessageBufferHandle_t s_evt;          /* [class][message] */
static SemaphoreHandle_t     s_evt_lock;     /* message buffers allow one writer at a time */

/* ------------------------------------------------------------- filling */

static uint8_t sample_status(const monitor_item_t *p)
{
    uint8_t s;
    if (p->state == MON_SIG_UNSUPPORTED) s = GP_S_NA;
    else if (p->err == SDO_OK) s = GP_S_OK;
    else if (p->err == SDO_ERR_TIMEOUT) s = GP_S_TIMEOUT;
    else if (p->err == SDO_ERR_ABORT) s = GP_S_ABORT;
    else s = GP_S_ERROR;
    if (p->state == MON_SIG_SUSPENDED) s |= GP_S_SUSPENDED;
    return s;
}

static void fill_node(gp_msg_t *m, uint8_t id)
{
    memset(m, 0, sizeof(*m));
    m->type = GP_NODE;
    const gen4_seen_t *s = &g_bus.seen[id];
    gen4_node_t *n = gen4_bus_node(&g_bus, id);
    m->u.node.id = id;
    m->u.node.flags = (s->seen ? GP_N_SEEN : 0) | (gen4_bus_alive(&g_bus, id) ? GP_N_ALIVE : 0) |
                      (n ? GP_N_CONFIGURED : 0) | (n && n->online ? GP_N_ONLINE : 0);
    m->u.node.id_state = s->id_state;
    m->u.node.nmt = s->seen ? s->nmt : 0xFF;
    m->u.node.heard = s->src;
    m->u.node.vendor = s->vendor;
    m->u.node.product = s->product;
    m->u.node.revision = s->revision;
    m->u.node.ago_ms = s->seen ? g_bus.can->now_ms(NULL) - s->t_last : 0xFFFFFFFFu;
    memcpy(m->u.node.sw, s->sw, sizeof(s->sw) < GP_STR_MAX ? sizeof(s->sw) : GP_STR_MAX - 1);
    m->u.node.sw[GP_STR_MAX - 1] = '\0';
}

static void fill_selection(gp_msg_t *m, gen4_node_t *n)
{
    memset(m, 0, sizeof(*m));
    m->type = GP_SELECTION;
    m->u.selection.node = n->id;
    m->u.selection.resync_ms = n->fault_resync_ms;
    m->u.selection.flags = n->mon.view ? GP_SEL_VIEW : 0;
    for (size_t i = 0; i < MONITOR_MAX_SIGNALS && m->u.selection.n < GP_MAX_ITEMS; i++) {
        const monitor_item_t *p = &n->mon.it[i];
        if (!p->used || !p->period_ms) continue;        /* the stored selection, not a view */
        gp_sel_t *s = &m->u.selection.s[m->u.selection.n++];
        s->sig = (uint8_t)(p->sig - gen4_signals);
        s->period_ms = p->period_ms;
        s->state = (p->state == MON_SIG_UNSUPPORTED ? GP_S_NA : GP_S_OK) |
                   (p->state == MON_SIG_SUSPENDED ? GP_S_SUSPENDED : 0);
    }
}

static void fill_faults(gp_msg_t *m, const gen4_node_t *n)
{
    memset(m, 0, sizeof(*m));
    m->type = GP_FAULTS;
    m->u.faults.node = n->id;
    for (uint8_t i = 0; i < n->faults.n && i < GP_MAX_ITEMS; i++) m->u.faults.id[m->u.faults.n++] = n->faults.id[i];
}

/* Apps poll a value at most every 200 ms (faster requests are slowed down to that): the
 * Gen4s answer about 100-200 reads per second, shared by everything polled. The USB
 * console may still ask for faster, for bench work. */
#define POLL_MIN_MS 200u
#define MIN_PERIOD(ms) ((ms) < POLL_MIN_MS ? POLL_MIN_MS : (ms))

/* ------------------------------------------------------------- events */

static void push(uint8_t cls, const gp_msg_t *m, bool may_wait)
{
    static uint8_t buf[GP_MAX_MSG + 1];          /* under s_evt_lock */
    if (!s_evt || !ble_link_wants(cls)) return;
    if (xSemaphoreTake(s_evt_lock, may_wait ? portMAX_DELAY : 0) != pdTRUE) return;
    size_t n = gp_encode(m, buf + 1, GP_MAX_MSG);
    if (n) {
        buf[0] = cls;
        (void)xMessageBufferSend(s_evt, buf, n + 1, 0);   /* full: dropped */
    }
    xSemaphoreGive(s_evt_lock);
}

void remote_push(uint8_t cls, const gp_msg_t *m)
{
    push(cls, m, true);
}

void remote_notify_event(uint8_t kind, uint8_t node)
{
    gp_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GP_EVENT;
    m.u.event.kind = kind;
    m.u.event.node = node;
    push(GP_SUB_STATE, &m, true);
}

void remote_bus_event(const gen4_event_t *ev)
{
    static gp_msg_t m;                           /* CAN task only */
    gen4_node_t *nd = ev->node;

    switch (ev->type) {
    case GEN4_EVT_MONITOR: {
        if (!ble_link_wants(GP_SUB_SAMPLES)) return;
        memset(&m, 0, sizeof(m));
        m.type = GP_SAMPLES;
        m.u.samples.node = nd->id;
        m.u.samples.t_ms = ev->t_ms;
        for (size_t i = 0; i < MONITOR_MAX_SIGNALS && m.u.samples.n < GP_MAX_ITEMS; i++) {
            const monitor_item_t *p = &nd->mon.it[i];
            if (!p->used || !p->fresh) continue;
            gp_sample_t *s = &m.u.samples.s[m.u.samples.n++];
            s->sig = (uint8_t)(p->sig - gen4_signals);
            s->status = sample_status(p);
            s->value = p->err == SDO_OK ? p->value : 0.0f;
        }
        if (m.u.samples.n) push(GP_SUB_SAMPLES, &m, false);
        return;
    }
    case GEN4_EVT_FAULTS:
        fill_faults(&m, nd);
        push(GP_SUB_FAULTS, &m, false);
        return;
    case GEN4_EVT_EMCY:
        memset(&m, 0, sizeof(m));
        m.type = GP_EMCY;
        m.u.emcy.node = ev->emcy->node;
        m.u.emcy.kind = (uint8_t)ev->emcy->kind;
        m.u.emcy.fault_id = ev->emcy->fault_id;
        m.u.emcy.error_code = ev->emcy->error_code;
        m.u.emcy.error_reg = ev->emcy->error_reg;
        memcpy(m.u.emcy.data, ev->emcy->data, 3);
        push(GP_SUB_FAULTS, &m, false);
        return;
    case GEN4_EVT_ONLINE:
    case GEN4_EVT_OFFLINE:
        memset(&m, 0, sizeof(m));
        m.type = GP_EVENT;
        m.u.event.kind = ev->type == GEN4_EVT_ONLINE ? GP_EV_ONLINE : GP_EV_OFFLINE;
        m.u.event.node = ev->node_id;
        push(GP_SUB_STATE, &m, false);
        /* fall through: the node's state changed */
    case GEN4_EVT_SEEN:
    case GEN4_EVT_IDENT:
        fill_node(&m, ev->node_id);
        push(GP_SUB_STATE, &m, false);
        return;
    case GEN4_EVT_READY:
        memset(&m, 0, sizeof(m));
        m.type = GP_EVENT;
        m.u.event.kind = GP_EV_READY;
        push(GP_SUB_STATE, &m, false);
        return;
    default:
        return;
    }
}

static void evt_task(void *arg)
{
    (void)arg;
    static uint8_t buf[GP_MAX_MSG + 1];
    for (;;) {
        size_t n = xMessageBufferReceive(s_evt, buf, sizeof(buf), portMAX_DELAY);
        if (n > 1) ble_link_broadcast(buf[0], buf + 1, n - 1);
    }
}

/* ------------------------------------------------------------- requests */

static uint16_t s_conn;                       /* client being answered */
static char     s_why[GP_STR_MAX];            /* RESULT text when execute() sets one */

static void reply(const gp_msg_t *m)
{
    static uint8_t buf[GP_MAX_MSG];
    size_t n = gp_encode(m, buf, sizeof(buf));
    if (n) (void)ble_link_send(s_conn, buf, n, 2000);
}

static void result(uint8_t req_id, uint8_t status, const char *text)
{
    gp_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = GP_RESULT;
    m.u.result.req_id = req_id;
    m.u.result.status = status;
    strlcpy(m.u.result.text, text ? text : gp_status_text(status), sizeof(m.u.result.text));
    reply(&m);
}

static gen4_node_t *configured(uint8_t id) { return id ? gen4_bus_node(&g_bus, id) : NULL; }

static uint8_t saved(void) { return app_cfg_save() ? GP_OK : GP_E_STORAGE; }

/* Flash writes caused by clients: a budget, so a client that keeps changing things can't
 * wear out the settings' flash (NVS, about 100 000 erase cycles per sector). FLASH_BURST
 * at once (a Save in the app is about 15), then one per FLASH_REFILL_MS: at that rate
 * the flash lasts years even under a deliberate flood. Checked before a request changes
 * anything, so a refused one leaves nothing half done. The USB console isn't limited. */
#define FLASH_BURST     30
#define FLASH_REFILL_MS 20000
static int32_t s_flash_tok = FLASH_BURST;
static int64_t s_flash_t;

static bool flash_take(void)
{
    int64_t t = esp_timer_get_time() / 1000;
    if (!s_flash_t) s_flash_t = t;
    int32_t add = (int32_t)((t - s_flash_t) / FLASH_REFILL_MS);
    if (add > 0) {
        s_flash_tok = s_flash_tok + add > FLASH_BURST ? FLASH_BURST : s_flash_tok + add;
        s_flash_t += (int64_t)add * FLASH_REFILL_MS;
    }
    if (s_flash_tok <= 0) return false;
    s_flash_tok--;
    return true;
}

/* With the lock on: what a client can't change. The hardware side: the thruster bus's bit
 * rate (a wrong one silences the T2 link, see can_twai.c), the battery bus, everything that
 * commands or fakes the charger, the sleep settings (battery drain), and the Bluetooth PIN
 * (and the boat name, GP_REQ_NAME).
 * A client can switch the lock on (setting blelock 1), never off: that is only over USB
 * (console "ble lock off" or "blelock 0", the web flasher). Locking only restricts. */
static bool locked_setting(uint8_t id)
{
    switch (id) {
    case GP_SET_CAN_KBIT: case GP_SET_BMS_KBIT: case GP_SET_BMS_BASE:
    case GP_SET_CHG_BUS: case GP_SET_CHG_V: case GP_SET_CHG_A: case GP_SET_CHG_LOW_A: case GP_SET_CHG_LOW_MV:
    case GP_SET_SPOOF: case GP_SET_SPOOF_V: case GP_SET_SPOOF_A: case GP_SET_CHG_ON:
    case GP_SET_SPOOF_N: case GP_SET_SPOOF_PAUSE_S: case GP_SET_SPOOF_TRIES: case GP_SET_WIFI:
    case GP_SET_BLE_PIN:
    /* sleep: kept awake for good, the T2 link drains the boat's battery */
    case GP_SET_SLEEP_ON: case GP_SET_SLEEP_IDLE_S: case GP_SET_SLEEP_CONN:
    case GP_SET_CHG_CHECK_MIN: case GP_SET_CHG_LISTEN_S: case GP_SET_BMS_WAKE_S:
        return true;
    default:
        return false;
    }
}

/* refused because of the lock (checked first: a refused request costs no flash budget) */
static bool refused_by_lock(const gp_msg_t *q)
{
    if (q->type == GP_REQ_SET && q->u.req.setting == GP_SET_BLE_LOCK && q->u.req.value == 0 && g_cfg.ble_lock) {
        snprintf(s_why, sizeof(s_why), "unlock over USB only");
        return true;
    }
    if (!g_cfg.ble_lock) return false;
    if ((q->type == GP_REQ_SET && locked_setting(q->u.req.setting)) || q->type == GP_REQ_NAME || q->type == GP_REQ_CHG_TEST ||
        q->type == GP_REQ_WIFI_SET) {
        snprintf(s_why, sizeof(s_why), "locked: change it over USB");
        return true;
    }
    return false;
}

/* does this request write the flash? (a setting set to its current value doesn't) */
static bool writes_flash(const gp_msg_t *q)
{
    switch (q->type) {
    case GP_REQ_NODE_ADD: case GP_REQ_NODE_DEL: case GP_REQ_SIG_SET: case GP_REQ_SIG_DEL:
    case GP_REQ_SIG_CLEAR: case GP_REQ_RESYNC: case GP_REQ_NAME: case GP_REQ_WIFI_SET:
        return true;
    case GP_REQ_SET:
        return app_setting(q->u.req.setting) && app_setting_get(q->u.req.setting) != q->u.req.value;
    case GP_REQ_LAYOUT_PUT:                              /* the last part (or a delete) is stored */
        return (uint32_t)q->u.layout.offset + q->u.layout.n >= q->u.layout.total;
    default:
        return false;
    }
}

/* returns the RESULT status */
static uint8_t execute(const gp_msg_t *q)
{
    static gp_msg_t m;
    const uint8_t node = q->u.req.node;
    gen4_node_t *n;

    if (refused_by_lock(q)) return GP_E_BUSY;
    if (writes_flash(q) && !flash_take()) {
        snprintf(s_why, sizeof(s_why), "too many changes: try again in a minute");
        return GP_E_BUSY;
    }

    switch (q->type) {
    case GP_REQ_INFO:
        memset(&m, 0, sizeof(m));
        m.type = GP_INFO;
        m.u.info.version = GP_VERSION;
        m.u.info.n_signals = (uint8_t)gen4_signal_count;
        m.u.info.max_nodes = GEN4_MAX_NODES;
        m.u.info.max_signals = MONITOR_MAX_SIGNALS;
        {
            batrium_t b;
            m.u.info.flags = (gen4_bus_hold_left(&g_bus) ? 0x01 : 0) | (bms_snapshot(&b) ? 0x02 : 0);
        }
        m.u.info.uptime_ms = (uint32_t)(esp_timer_get_time() / 1000);
        strlcpy(m.u.info.fw, app_fw_version(), sizeof(m.u.info.fw));
        strlcpy(m.u.info.board, CONFIG_GEN4_BOARD_NAME, sizeof(m.u.info.board));
        m.u.info.has_ids = true;
        memcpy(m.u.info.key_digest, app_fw_key_digest(), 32);
        memcpy(m.u.info.fw_sha256, app_fw_sha256(), 32);
        reply(&m);
        return GP_OK;

    case GP_REQ_CATALOG:
        for (size_t i = 0; i < gen4_signal_count; i++) {
            const gen4_signal_t *s = &gen4_signals[i];
            memset(&m, 0, sizeof(m));
            m.type = GP_SIGNAL;
            m.u.signal.sig = (uint8_t)i;
            m.u.signal.idx = s->idx;
            m.u.signal.sub = s->sub;
            m.u.signal.flags = s->is_signed ? 1 : 0;
            m.u.signal.group = (uint8_t)s->group;
            m.u.signal.scale = s->scale;
            strlcpy(m.u.signal.key, s->key, GP_STR_MAX);
            strlcpy(m.u.signal.name, s->name, GP_STR_MAX);
            strlcpy(m.u.signal.unit, s->unit, GP_STR_MAX);
            strlcpy(m.u.signal.group_name, gen4_signal_group_name(s->group), GP_STR_MAX);
            reply(&m);
        }
        return GP_OK;

    case GP_REQ_NODES:
        for (uint8_t id = 1; id < 128; id++) {
            if (!g_bus.seen[id].seen && !configured(id)) continue;
            fill_node(&m, id);
            reply(&m);
        }
        return GP_OK;

    case GP_REQ_SELECTION:
        if (node && !(n = configured(node))) return GP_E_NODE;
        for (int i = 0; i < GEN4_MAX_NODES; i++) {
            gen4_node_t *x = &g_bus.nodes[i];
            if (!x->used || x->remove_req || (node && x->id != node)) continue;
            fill_selection(&m, x);
            reply(&m);
        }
        return GP_OK;

    case GP_REQ_SETTINGS:
        memset(&m, 0, sizeof(m));
        m.type = GP_SETTINGS;
        for (uint8_t id = 1; id < GP_SET_COUNT_; id++) {
            if (!app_setting(id)) continue;
            m.u.settings.s[m.u.settings.n].id = id;
            m.u.settings.s[m.u.settings.n].value = app_setting_get(id);
            m.u.settings.n++;
        }
        reply(&m);
        return GP_OK;

    case GP_REQ_NODE_ADD:
        if (node < 1 || node > 127) return GP_E_RANGE;
        if (!gen4_bus_add_node(&g_bus, node)) return GP_E_FULL;
        return saved();

    case GP_REQ_NODE_DEL:
        if (!configured(node)) return GP_E_NODE;
        gen4_bus_remove_node(&g_bus, node);
        return saved();

    case GP_REQ_SIG_SET:
        if (!(n = configured(node))) return GP_E_NODE;
        if (q->u.req.sig >= gen4_signal_count) return GP_E_SIGNAL;
        if (q->u.req.value < 5 || q->u.req.value > 3600000) return GP_E_RANGE;
        if (monitor_add(&n->mon, &gen4_signals[q->u.req.sig], MIN_PERIOD(q->u.req.value)) != 0) return GP_E_FULL;
        return saved();

    case GP_REQ_SIG_DEL:
        if (!(n = configured(node))) return GP_E_NODE;
        if (q->u.req.sig >= gen4_signal_count || monitor_remove(&n->mon, &gen4_signals[q->u.req.sig]) != 0)
            return GP_E_SIGNAL;
        return saved();

    case GP_REQ_SIG_CLEAR:
        if (!(n = configured(node))) return GP_E_NODE;
        monitor_clear(&n->mon);
        return saved();

    case GP_REQ_SET:
        return app_setting_set(q->u.req.setting, q->u.req.value);

    case GP_REQ_MON_RESET:
        if (node && !configured(node)) return GP_E_NODE;
        for (int i = 0; i < GEN4_MAX_NODES; i++) {
            gen4_node_t *x = &g_bus.nodes[i];
            if (x->used && !x->remove_req && (!node || x->id == node)) gen4_node_reset_monitor(x);
        }
        return GP_OK;

    case GP_REQ_FAULTS:
        if (!(n = configured(node))) return GP_E_NODE;
        fill_faults(&m, n);
        reply(&m);
        return GP_OK;

    case GP_REQ_RESYNC:
        if (!(n = configured(node))) return GP_E_NODE;
        if (q->u.req.value != 0 && q->u.req.value < 1000) return GP_E_RANGE;
        n->fault_resync_ms = q->u.req.value;
        return saved();

    case GP_REQ_SUBSCRIBE:
        ble_link_set_mask(s_conn, q->u.req.mask);
        return GP_OK;

    case GP_REQ_BMS:
        bms_fill_msg(&m);
        reply(&m);
        return GP_OK;

    case GP_REQ_CHG_TEST:
        return bms_charger_test(q->u.req.value, s_why, sizeof(s_why));

    case GP_REQ_OTA_BEGIN:
    {
        uint8_t st = ota_begin(s_conn, q->u.req.value, s_why, sizeof(s_why));
        if (st == GP_OK) ble_link_fast(s_conn, true);              /* back to normal when it ends */
        return st;
    }
    case GP_REQ_OTA_DATA: case GP_REQ_OTA_END: {
        uint8_t st = q->type == GP_REQ_OTA_DATA ? ota_data(s_conn, q->u.ota.offset, q->u.ota.data, q->u.ota.n, s_why, sizeof(s_why))
                                                : ota_end(s_conn, s_why, sizeof(s_why));
        if (st != GP_OK && st != GP_OK_RESTARTING && !ota_owned_by(s_conn)) ble_link_fast(s_conn, false);   /* refused: normal again */
        return st;
    }
    case GP_REQ_OTA_ABORT:
        if (ota_owned_by(s_conn)) { ota_abort(); ble_link_fast(s_conn, false); }
        return GP_OK;

    case GP_REQ_LAYOUT_GET: {
        static uint8_t lay[GP_LAYOUT_MAX] EXT_RAM_BSS_ATTR;               /* request task only */
        size_t len = store_layout_get(lay, sizeof(lay));
        for (size_t off = 0; off < len; off += GP_LAYOUT_CHUNK) {
            memset(&m, 0, sizeof(m));
            m.type = GP_LAYOUT;
            m.u.layout.total = (uint16_t)len;
            m.u.layout.offset = (uint16_t)off;
            m.u.layout.n = (uint16_t)(len - off < GP_LAYOUT_CHUNK ? len - off : GP_LAYOUT_CHUNK);
            m.u.layout.data = lay + off;
            reply(&m);
        }
        return GP_OK;
    }
    case GP_REQ_LAYOUT_PUT: {
        bool done = false;
        uint8_t st = store_layout_put(s_conn, q->u.layout.total, q->u.layout.offset, q->u.layout.data, q->u.layout.n,
                                      &done, s_why, sizeof(s_why));
        if (st == GP_OK && done) remote_notify_event(GP_EV_LAYOUT, 0);   /* every client loads it */
        return st;
    }
    case GP_REQ_NAME: {
        uint8_t st = store_set_name(q->u.name.name, s_why, sizeof(s_why));
        if (st == GP_OK) {
            char name[32];
            store_ble_name(name, sizeof(name));
            ble_link_rename(name);                      /* at once; the connections stay */
        }
        return st;
    }

    case GP_REQ_WIFI_GET: {
        wifi_link_state_t w;
        wifi_link_state(&w);
        memset(&m, 0, sizeof(m));
        m.type = GP_WIFI;
        m.u.wifi.flags = (w.wanted ? GP_WIFI_WANTED : 0) | (w.running ? GP_WIFI_ON : 0) | (w.connected ? GP_WIFI_CONNECTED : 0);
        m.u.wifi.rssi = w.connected ? w.rssi : 0;
        m.u.wifi.slot = w.connected ? w.slot : 0;
        if (w.connected) memcpy(m.u.wifi.ip, &w.ip, 4);
        m.u.wifi.packets = w.packets;
        m.u.wifi.decoded = w.decoded;
        strlcpy(m.u.wifi.status, w.connected ? (w.src ? "connected, WatchMon heard" : "connected, no WatchMon heard yet")
                                 : w.why ? w.why : "off", sizeof(m.u.wifi.status));
        m.u.wifi.n = GP_WIFI_NETS;
        for (int i = 0; i < GP_WIFI_NETS; i++) {          /* the names only: passwords never leave the device */
            bool pw = false;
            if (wifi_link_net_get(i, m.u.wifi.net[i].ssid, &pw)) m.u.wifi.net[i].flags = pw ? GP_WIFI_NET_PASS : 0;
            else m.u.wifi.net[i].ssid[0] = '\0';
        }
        reply(&m);
        return GP_OK;
    }
    case GP_REQ_WIFI_SET: {
        int slot = q->u.wifi_set.slot - 1;
        bool ok = q->u.wifi_set.ssid[0] ? wifi_link_net_set(slot, q->u.wifi_set.ssid, q->u.wifi_set.pass) : wifi_link_net_del(slot);
        if (!ok) {
            snprintf(s_why, sizeof(s_why), "network 1-3; name 1-32, password none or 8-64");
            return GP_E_RANGE;
        }
        ESP_LOGI(TAG, "WiFi network %d %s over BLE", slot + 1, q->u.wifi_set.ssid[0] ? "saved" : "deleted");
        remote_notify_event(GP_EV_CONFIG, 0);
        return GP_OK;
    }

    case GP_REQ_VIEW: {
        if (!(n = configured(q->u.view.node))) return GP_E_NODE;
        const gen4_signal_t *sigs[GP_MAX_ITEMS];
        uint32_t per[GP_MAX_ITEMS];
        for (uint8_t i = 0; i < q->u.view.n; i++) {
            if (q->u.view.s[i].sig >= gen4_signal_count) return GP_E_SIGNAL;
            if (q->u.view.s[i].period_ms < 5 || q->u.view.s[i].period_ms > 3600000) return GP_E_RANGE;
            sigs[i] = &gen4_signals[q->u.view.s[i].sig];
            per[i] = MIN_PERIOD(q->u.view.s[i].period_ms);
        }
        if (monitor_view(&n->mon, sigs, per, q->u.view.n) != 0) return GP_E_FULL;
        s_view[n->id].on = true;
        s_view[n->id].conn = s_conn;
        return GP_OK;
    }

    case GP_REQ_VIEW_END:
        if (node && !configured(node)) return GP_E_NODE;
        for (int i = 0; i < GEN4_MAX_NODES; i++) {
            gen4_node_t *x = &g_bus.nodes[i];
            if (!x->used || x->remove_req || (node && x->id != node)) continue;
            monitor_view_end(&x->mon);
            s_view[x->id].on = false;
        }
        return GP_OK;

    default:
        return GP_E_BAD_REQUEST;
    }
}

static void req_task(void *arg)
{
    (void)arg;
    static req_t r;
    static gp_msg_t q;
    for (;;) {
        bool got = xQueueReceive(s_reqq, &r, pdMS_TO_TICKS(1000)) == pdTRUE;
        ota_expire(30000);                      /* an update started and left: given up after 30 s */
        if (!got) continue;
        if (r.len == 0) {                       /* client gone: end the views it set, its update */
            if (ota_owned_by(r.conn)) ota_abort();
            store_client_gone(r.conn);
            for (int i = 0; i < GEN4_MAX_NODES; i++) {
                gen4_node_t *x = &g_bus.nodes[i];
                if (x->used && s_view[x->id].on && s_view[x->id].conn == r.conn) {
                    monitor_view_end(&x->mon);
                    s_view[x->id].on = false;
                    ESP_LOGI(TAG, "node %u: view ended (client gone)", x->id);
                }
            }
            continue;
        }
        s_conn = r.conn;
        app_activity();
        if (!gp_decode(r.msg, r.len, &q) || q.type < 0x80) {
            result(r.len >= 2 ? r.msg[1] : 0, GP_E_BAD_REQUEST, NULL);
            continue;
        }
        s_why[0] = '\0';
        uint8_t st = execute(&q);
        result(q.u.req.req_id, st, s_why[0] ? s_why : NULL);
        if (st == GP_OK_RESTARTING) app_restart();
    }
}

static void on_gone(uint16_t conn)
{
    req_t r;
    r.conn = conn;
    r.len = 0;
    (void)xQueueSend(s_reqq, &r, pdMS_TO_TICKS(100));
}

static void on_rx(uint16_t conn, const uint8_t *msg, size_t len)
{
    static req_t r;                             /* host task only; copied by the queue */
    if (len == 0 || len > sizeof(r.msg)) return;
    r.conn = conn;
    r.len = (uint16_t)len;
    memcpy(r.msg, msg, len);
    if (xQueueSend(s_reqq, &r, 0) != pdTRUE) ESP_LOGW(TAG, "request dropped (queue full)");
}

void remote_init(const char *name, uint32_t passkey)
{
    /* may start late (BLE off until there is traffic): push() tests s_evt, so it comes last */
    s_evt_lock = xSemaphoreCreateMutex();
    s_reqq = xQueueCreate(8, sizeof(req_t));
    s_evt = xMessageBufferCreate(8192);
    xTaskCreatePinnedToCore(req_task, "remote_req", 6144, NULL, 4, NULL, 1);
    xTaskCreatePinnedToCore(evt_task, "remote_evt", 6144, NULL, 4, NULL, 1);
    ble_link_init(name, passkey, on_rx, on_gone);
}
