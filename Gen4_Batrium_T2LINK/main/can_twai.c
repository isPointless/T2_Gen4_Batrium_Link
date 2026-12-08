/*
 * can_twai.c -- can_if_t on the ESP32-S3 TWAI controller, ESP-IDF 6 esp_twai driver.
 *
 * Notes on the esp_twai node API (checked against ESP-IDF 6.1 sources):
 *   - twai_node_transmit() queues a POINTER to the frame and its buffer; they must
 *     stay valid until sent. Frames are therefore built in a ring of TX_SLOTS slots,
 *     more than the driver can hold (queue depth + 1 in hardware).
 *   - received frames are only available in the rx_done callback (ISR); they are
 *     copied into a FreeRTOS queue that can_twai_receive() reads.
 *   - bus-off is reported by the state-change callback; recovery is started from
 *     can_twai_service() in the CAN task.
 * Everything TWAI-specific is in this one file.
 *
 * Containment of the thruster bus:
 *   - Listen-only first. The controller starts in listen-only mode: it doesn't
 *     acknowledge, send or signal errors. Only after LISTEN_FRAMES valid frames (the bit
 *     rate is right) does it go to normal mode. At a wrong bit rate (a mistake, or set
 *     over BLE) it stays silent: no error flags that destroy the thrusters' frames, on
 *     every start and wake-up. Back to listen-only when, in normal mode, it is error
 *     passive or bus-off and hasn't received a valid frame for BACK_SILENT_MS.
 *   - Paced. Our SDO requests are limited to about SDO_LOAD_PCT % of the bus (a token
 *     bucket); beyond that the driver answers busy and the SDO engine waits. Whatever
 *     clients ask for, the T2 link never fills the bus above the heartbeats' priority.
 */
#include "gen4_safety.h"
#include "tc_charger.h"
#include "can_twai.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "can";

void (*can_twai_on_tx)(const can_frame_t *f) = NULL;

#define TX_QUEUE_DEPTH 8
#define TX_SLOTS       16          /* > TX_QUEUE_DEPTH + 1 frame in hardware */
#define RX_QUEUE_LEN   64

static SemaphoreHandle_t   s_lock;
static QueueHandle_t       s_rxq;
static twai_node_handle_t  s_node;
static volatile bool       s_running;
static can_twai_config_t   s_cfg;

static twai_frame_t        s_tx[TX_SLOTS];
static uint8_t             s_txbuf[TX_SLOTS][8];
static uint8_t             s_tx_next;

static volatile twai_error_state_t s_state = TWAI_ERROR_ACTIVE;
static volatile bool       s_bus_off_flag, s_passive_flag;
static volatile uint32_t   s_rx_dropped;
static uint32_t            s_bus_off_count;

#define LISTEN_FRAMES   2          /* valid frames before acknowledging / sending */
#define BACK_SILENT_MS  3000       /* error passive / bus-off this long without a frame: listen only */
#define SDO_LOAD_PCT    20         /* our requests: at most this share of the bus (with the answers) */
#define SDO_BITS        260        /* request + answer, 8 data bytes each, with stuffing */
#define SDO_BURST       16         /* requests that may go at once */
static bool                s_listen;          /* listen-only now */
static volatile uint32_t   s_rx_valid;        /* valid frames since the start */
static volatile uint32_t   s_t_rx;            /* last valid frame, ms (32 bits: written whole by the ISR) */
static bool                s_want;            /* started (and not stopped): a failed restart is retried */
static uint32_t            s_t_retry;
static uint32_t            s_silenced;        /* times it went back to listen-only */
static int64_t             s_tok_t;           /* token bucket: last refill, us */
static int32_t             s_tok_milli;       /* tokens x 1000 */
static uint32_t            s_paced;           /* requests held back by the pacing */

static esp_err_t start_node(const can_twai_config_t *cfg, bool listen);

/* Round up, so a 1..9 ms wait never becomes 0 ticks. */
static TickType_t ms_to_ticks(uint32_t ms)
{
    if (ms == 0) return 0;
    TickType_t t = (TickType_t)((ms + portTICK_PERIOD_MS - 1) / portTICK_PERIOD_MS);
    return t ? t : 1;
}

/* ------------------------------------------------------------ ISR callbacks */

static bool on_rx_done(twai_node_handle_t h, const twai_rx_done_event_data_t *e, void *ctx)
{
    (void)e; (void)ctx;
    uint8_t buf[8];
    twai_frame_t rx;
    memset(&rx, 0, sizeof(rx));
    rx.buffer = buf;
    rx.buffer_len = sizeof(buf);
    if (twai_node_receive_from_isr(h, &rx) != ESP_OK) return false;

    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = rx.header.id;
    f.ext = rx.header.ide;
    f.rtr = rx.header.rtr;
    f.dlc = rx.header.dlc > 8 ? 8 : (uint8_t)rx.header.dlc;
    if (!f.rtr) memcpy(f.data, buf, f.dlc);

    s_rx_valid++;
    s_t_rx = (uint32_t)(esp_timer_get_time() / 1000);
    BaseType_t woken = pdFALSE;
    if (xQueueSendFromISR(s_rxq, &f, &woken) != pdTRUE) s_rx_dropped++;
    return woken == pdTRUE;
}

static bool on_state_change(twai_node_handle_t h, const twai_state_change_event_data_t *e, void *ctx)
{
    (void)h; (void)ctx;
    s_state = e->new_sta;
    if (e->new_sta == TWAI_ERROR_BUS_OFF) s_bus_off_flag = true;
    if (e->new_sta == TWAI_ERROR_PASSIVE) s_passive_flag = true;
    return false;
}

/* ------------------------------------------------------------------ can_if */

/* the frame to the driver (checked by the callers) */
static int tw_put(const can_frame_t *f)
{
    twai_frame_t *t = &s_tx[s_tx_next];
    uint8_t *b = s_txbuf[s_tx_next];
    uint8_t dlc = f->dlc > 8 ? 8 : f->dlc;
    memset(t, 0, sizeof(*t));
    memcpy(b, f->data, dlc);
    t->header.id = f->id;
    t->header.ide = f->ext ? 1 : 0;
    t->header.rtr = f->rtr ? 1 : 0;
    t->header.dlc = dlc;
    t->buffer = b;
    t->buffer_len = f->rtr ? 0 : dlc;

    esp_err_t e = twai_node_transmit(s_node, t, 0);
    if (e == ESP_OK) {
        s_tx_next = (uint8_t)((s_tx_next + 1) % TX_SLOTS);
        if (can_twai_on_tx) can_twai_on_tx(f);
        return CAN_IF_OK;
    }
    if (e == ESP_ERR_TIMEOUT) return CAN_IF_BUSY;
    return CAN_IF_ERROR;                          /* bus-off, invalid state */
}

/* one SDO request may go now (token bucket at SDO_LOAD_PCT % of the bit rate) */
static bool pace_take(void)
{
    int64_t t = esp_timer_get_time();
    int32_t per_s = (int32_t)(s_cfg.bitrate_kbit * 1000u * SDO_LOAD_PCT / 100u / SDO_BITS);   /* requests/s */
    if (per_s < 1) per_s = 1;
    int64_t add = (t - s_tok_t) * per_s / 1000;                  /* milli-tokens */
    if (add > 0) {
        s_tok_milli = (int32_t)(s_tok_milli + add > SDO_BURST * 1000 ? SDO_BURST * 1000 : s_tok_milli + add);
        s_tok_t = t;
    }
    if (s_tok_milli < 1000) { s_paced++; return false; }
    s_tok_milli -= 1000;
    return true;
}

/* non-blocking: a full transmit queue (or listen-only, or the pacing) is reported as
 * busy, the core retries */
static int tw_send(void *ctx, const can_frame_t *f)
{
    (void)ctx;
    if (!s_running) return CAN_IF_ERROR;
    if (!gen4_tx_allowed(f)) return CAN_IF_ERROR;   /* gen4_safety.h: SDO reads and listed writes only */
    if (s_listen || !pace_take()) return CAN_IF_BUSY;
    return tw_put(f);
}

int can_twai_send_charger(const can_frame_t *f)
{
    if (!s_running) return CAN_IF_ERROR;
    if (!tc_tx_ok_charger_bus(f)) return CAN_IF_ERROR;   /* the TC command frame, nothing else */
    if (s_listen) return CAN_IF_BUSY;
    return tw_put(f);
}

static uint32_t tw_now_ms(void *ctx)
{
    (void)ctx;
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void tw_lock(void *ctx)   { (void)ctx; xSemaphoreTakeRecursive(s_lock, portMAX_DELAY); }
static void tw_unlock(void *ctx) { (void)ctx; xSemaphoreGiveRecursive(s_lock); }

static const can_if_t s_if = {
    .send = tw_send, .now_ms = tw_now_ms, .lock = tw_lock, .unlock = tw_unlock, .ctx = NULL,
};

const can_if_t *can_twai_if(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateRecursiveMutex();   /* recursive: a safety net for nested core calls */
    return &s_if;
}

int can_twai_receive(can_frame_t *f, uint32_t timeout_ms)
{
    if (!s_running || !s_rxq) {
        vTaskDelay(ms_to_ticks(timeout_ms ? timeout_ms : 1));
        return CAN_IF_ERROR;
    }
    return xQueueReceive(s_rxq, f, ms_to_ticks(timeout_ms)) == pdTRUE ? CAN_IF_OK : CAN_IF_TIMEOUT;
}

/* --------------------------------------------------------------- lifecycle */

static bool bitrate_ok(uint32_t kbit)
{
    switch (kbit) {
    case 20: case 50: case 100: case 125: case 250: case 500: case 800: case 1000: return true;
    default: return false;
    }
}

esp_err_t can_twai_start(const can_twai_config_t *cfg)
{
    (void)can_twai_if();                          /* creates the lock */
    if (!s_rxq) s_rxq = xQueueCreate(RX_QUEUE_LEN, sizeof(can_frame_t));
    if (!s_rxq) return ESP_ERR_NO_MEM;
    if (s_running) can_twai_stop();
    if (!bitrate_ok(cfg->bitrate_kbit)) return ESP_ERR_INVALID_ARG;
    s_rx_valid = 0;
    s_t_rx = 0;
    xQueueReset(s_rxq);
    s_cfg = *cfg;
    s_want = true;
    return start_node(cfg, true);                 /* listen only until the bit rate proves right */
}

static esp_err_t start_node(const can_twai_config_t *cfg, bool listen)
{
    twai_onchip_node_config_t nc;
    memset(&nc, 0, sizeof(nc));
    nc.io_cfg.tx = (gpio_num_t)cfg->tx_gpio;
    nc.io_cfg.rx = (gpio_num_t)cfg->rx_gpio;
    nc.io_cfg.quanta_clk_out = (gpio_num_t)-1;
    nc.io_cfg.bus_off_indicator = (gpio_num_t)-1;
    nc.bit_timing.bitrate = cfg->bitrate_kbit * 1000u;
    nc.fail_retry_cnt = -1;                       /* normal CAN: retransmit until acknowledged */
    nc.tx_queue_depth = TX_QUEUE_DEPTH;
    nc.flags.no_receive_rtr = 1;
    nc.flags.enable_listen_only = listen ? 1 : 0;

    esp_err_t e = twai_new_node_onchip(&nc, &s_node);
    if (e != ESP_OK) { s_node = NULL; return e; }

    twai_mask_filter_config_t flt;
    if (cfg->accept_all) {
        memset(&flt, 0, sizeof(flt));             /* mask 0 = no bit has to match */
    } else {
        /* SDO response (0x580 + node) and EMCY (0x80 + node), all 11 ID bits compared */
        flt = twai_make_dual_filter(0x580u + cfg->node, TWAI_STD_ID_MASK,
                                    0x080u + cfg->node, TWAI_STD_ID_MASK, false);
    }
    e = twai_node_config_mask_filter(s_node, 0, &flt);
    /* Explicit timing: the driver's own choice at 250 kbit/s has SJW 1 (of 20 quanta),
     * too little to resynchronise with other nodes' clocks. 20 quanta per bit from the
     * 80 MHz source, sample point 85 % (CiA 301 recommends 87.5 %), SJW 3. Bit rates
     * that don't divide into 20 quanta with an even prescaler (800) keep the driver's. */
    uint32_t div = 80000000u / (cfg->bitrate_kbit * 1000u);
    if (e == ESP_OK && div % 20 == 0 && (div / 20) % 2 == 0) {
        twai_timing_advanced_config_t tm;
        memset(&tm, 0, sizeof(tm));
        tm.brp = div / 20;
        tm.prop_seg = 4;
        tm.tseg_1 = 12;
        tm.tseg_2 = 3;
        tm.sjw = 3;
        e = twai_node_reconfig_timing(s_node, &tm, NULL);
    }
    if (e == ESP_OK) {
        twai_event_callbacks_t cbs;
        memset(&cbs, 0, sizeof(cbs));
        cbs.on_rx_done = on_rx_done;
        cbs.on_state_change = on_state_change;
        e = twai_node_register_event_callbacks(s_node, &cbs, NULL);
    }
    if (e == ESP_OK) e = twai_node_enable(s_node);
    if (e != ESP_OK) {
        twai_node_delete(s_node);
        s_node = NULL;
        return e;
    }

    s_state = TWAI_ERROR_ACTIVE;
    s_bus_off_flag = s_passive_flag = false;
    s_tx_next = 0;
    s_cfg = *cfg;
    s_listen = listen;
    s_tok_t = esp_timer_get_time();
    s_tok_milli = SDO_BURST * 1000;
    s_running = true;
    ESP_LOGI(TAG, "TWAI started: %lu kbit/s, %s, TX GPIO %d, RX GPIO %d, filter %s",
             (unsigned long)cfg->bitrate_kbit, listen ? "listen only until frames arrive" : "normal",
             cfg->tx_gpio, cfg->rx_gpio, cfg->accept_all ? "all frames" : "SDO response + EMCY of the node");
    return ESP_OK;
}

/* the node again in the other mode (frames already received stay in the queue) */
static void switch_mode(bool listen)
{
    can_twai_config_t c = s_cfg;
    s_running = false;
    (void)twai_node_disable(s_node);
    (void)twai_node_delete(s_node);
    s_node = NULL;
    if (start_node(&c, listen) != ESP_OK) ESP_LOGE(TAG, "TWAI restart failed");
}

esp_err_t can_twai_stop(void)
{
    s_want = false;
    if (!s_running) return ESP_OK;
    s_running = false;
    (void)twai_node_disable(s_node);
    esp_err_t e = twai_node_delete(s_node);
    s_node = NULL;
    return e;
}

bool can_twai_listening(void) { return s_running && s_listen; }

void can_twai_service(void)
{
    if (!s_running) {
        /* a mode switch whose restart failed: try again (listen-only first) every second */
        uint32_t t = (uint32_t)(esp_timer_get_time() / 1000);
        if (s_want && !s_node && t - s_t_retry >= 1000) {
            s_t_retry = t;
            s_rx_valid = 0;
            if (start_node(&s_cfg, true) == ESP_OK) ESP_LOGW(TAG, "TWAI restarted");
        }
        return;
    }
    if (s_listen) {
        if (s_rx_valid >= LISTEN_FRAMES) {
            ESP_LOGI(TAG, "%lu valid frames at %lu kbit/s: normal mode", (unsigned long)s_rx_valid,
                     (unsigned long)s_cfg.bitrate_kbit);
            switch_mode(false);
        }
        return;
    }
    if (s_state != TWAI_ERROR_ACTIVE && s_state != TWAI_ERROR_WARNING &&
        (uint32_t)(esp_timer_get_time() / 1000) - s_t_rx > BACK_SILENT_MS) {
        /* errors and no valid frame for a while: wrong bit rate or a broken bus. Stop
         * acknowledging and signalling errors; normal again when frames are valid */
        s_silenced++;
        s_rx_valid = 0;
        s_bus_off_flag = s_passive_flag = false;
        ESP_LOGW(TAG, "errors and no valid frame for %d s: listen only (bit rate %lu kbit/s right?)",
                 BACK_SILENT_MS / 1000, (unsigned long)s_cfg.bitrate_kbit);
        switch_mode(true);
        return;
    }
    if (s_bus_off_flag) {
        s_bus_off_flag = false;
        s_bus_off_count++;
        ESP_LOGW(TAG, "bus-off, starting recovery");
        (void)twai_node_recover(s_node);
    }
    if (s_passive_flag) {
        s_passive_flag = false;
        ESP_LOGW(TAG, "error passive (no other node acknowledging?)");
    }
}

void can_twai_describe(char *buf, size_t len)
{
    if (!s_running) { snprintf(buf, len, "stopped"); return; }
    twai_node_status_t st;
    twai_node_record_t rec;
    if (twai_node_get_info(s_node, &st, &rec) != ESP_OK) { snprintf(buf, len, "status unavailable"); return; }
    const char *state = s_listen ? "listen-only (no valid frame yet)"
                      : st.state == TWAI_ERROR_ACTIVE  ? "active"
                      : st.state == TWAI_ERROR_WARNING ? "warning"
                      : st.state == TWAI_ERROR_PASSIVE ? "passive" : "bus-off";
    snprintf(buf, len,
             "%s %lu kbit/s, filter %s  TEC %u REC %u  bus-err %lu rx-dropped %lu bus-off %lu silenced %lu paced %lu",
             state, (unsigned long)s_cfg.bitrate_kbit, s_cfg.accept_all ? "all" : "node",
             (unsigned)st.tx_error_count, (unsigned)st.rx_error_count,
             (unsigned long)rec.bus_err_num, (unsigned long)s_rx_dropped, (unsigned long)s_bus_off_count,
             (unsigned long)s_silenced, (unsigned long)s_paced);
}
