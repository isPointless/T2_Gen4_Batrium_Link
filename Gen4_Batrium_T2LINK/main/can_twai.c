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

/* non-blocking: a full transmit queue is reported as busy, the core retries */
static int tw_send(void *ctx, const can_frame_t *f)
{
    (void)ctx;
    if (!s_running) return CAN_IF_ERROR;
    if (!gen4_tx_allowed(f)) return CAN_IF_ERROR;   /* gen4_safety.h: SDO reads and listed writes only */
    return tw_put(f);
}

int can_twai_send_charger(const can_frame_t *f)
{
    if (!s_running) return CAN_IF_ERROR;
    if (!tc_tx_ok_charger_bus(f)) return CAN_IF_ERROR;   /* the TC command frame, nothing else */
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

    xQueueReset(s_rxq);
    s_state = TWAI_ERROR_ACTIVE;
    s_bus_off_flag = s_passive_flag = false;
    s_tx_next = 0;
    s_cfg = *cfg;
    s_running = true;
    ESP_LOGI(TAG, "TWAI started: %lu kbit/s, TX GPIO %d, RX GPIO %d, filter %s",
             (unsigned long)cfg->bitrate_kbit, cfg->tx_gpio, cfg->rx_gpio,
             cfg->accept_all ? "all frames" : "SDO response + EMCY of the node");
    return ESP_OK;
}

esp_err_t can_twai_stop(void)
{
    if (!s_running) return ESP_OK;
    s_running = false;
    (void)twai_node_disable(s_node);
    esp_err_t e = twai_node_delete(s_node);
    s_node = NULL;
    return e;
}

void can_twai_service(void)
{
    if (!s_running) return;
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
    const char *state = st.state == TWAI_ERROR_ACTIVE  ? "active"
                      : st.state == TWAI_ERROR_WARNING ? "warning"
                      : st.state == TWAI_ERROR_PASSIVE ? "passive" : "bus-off";
    snprintf(buf, len,
             "%s %lu kbit/s, filter %s  TEC %u REC %u  bus-err %lu rx-dropped %lu bus-off %lu",
             state, (unsigned long)s_cfg.bitrate_kbit, s_cfg.accept_all ? "all" : "node",
             (unsigned)st.tx_error_count, (unsigned)st.rx_error_count,
             (unsigned long)rec.bus_err_num, (unsigned long)s_rx_dropped, (unsigned long)s_bus_off_count);
}
