/*
 * bms.c -- the battery bus (CAN A): Batrium WatchMon and TC charger, and the charger's
 * control when it is on CAN B (chgctl.h). See bms.h.
 */
#include "ble_link.h"
#include <math.h>
#include "bms.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "app.h"
#include "spican.h"
#include "remote.h"
#include "wifi_link.h"

static const char *TAG = "bms";

static batrium_t         s_bat;
static tc_charger_t      s_chg;
static volatile uint32_t s_t_any, s_frames;     /* any frame on the bus */
static SemaphoreHandle_t s_lock;
static bool              s_ok;
static chgctl_t          s_ctl;                 /* charger control (under s_lock) */
static QueueHandle_t     s_chg_txq;             /* commands for CAN B, sent by the CAN task */
static volatile bool     s_chg_b_new;           /* a charger status arrived on CAN B */

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

bool bms_snapshot(batrium_t *out)
{
    if (!s_lock) { memset(out, 0, sizeof(*out)); return false; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_bat;
    xSemaphoreGive(s_lock);
    return batrium_alive(out, now_ms(), BMS_STALE_MS);
}

bool bms_charger(tc_charger_t *out)
{
    if (!s_lock) { memset(out, 0, sizeof(*out)); return false; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_chg;
    xSemaphoreGive(s_lock);
    return tc_status_alive(out, now_ms(), CHG_STALE_MS);
}

bool bms_bus_active(uint32_t max_age_ms) { return s_frames && now_ms() - s_t_any < max_age_ms; }

/* ---------------------------------------------------------- charger control */

bool bms_charger_on_b(void) { return g_cfg.chg_bus == 1; }

static void ctl_cfg(chgctl_cfg_t *c)
{
    chgctl_cfg_default(c);
    c->on_b = g_cfg.chg_bus == 1;
    c->v = g_cfg.chg_v_dv * 0.1f;
    c->a = g_cfg.chg_a_da * 0.1f;
    c->low_a = g_cfg.chg_low_a_da * 0.1f;
    c->low_mv = g_cfg.chg_low_mv;
    c->spoof = g_cfg.chg_spoof;
    c->spoof_v = g_cfg.chg_spoof_v_dv * 0.1f;
    c->spoof_a = g_cfg.chg_spoof_a_da * 0.1f;
    c->on_values = g_cfg.chg_on_values;
    c->spoof_n = g_cfg.chg_spoof_n;
    c->spoof_pause_ms = g_cfg.chg_spoof_pause_s * 1000u;
    c->spoof_tries = g_cfg.chg_spoof_tries;
}

void bms_on_bus_b_frame(const can_frame_t *f)               /* CAN task */
{
    if (!s_lock || !bms_charger_on_b() || !f->ext || f->id != TC_ID_STATUS) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    tc_on_frame(&s_chg, f, now_ms());
    xSemaphoreGive(s_lock);
    s_chg_b_new = true;
}

bool bms_charger_tx(can_frame_t *f)                          /* CAN task */
{
    return s_chg_txq && xQueueReceive(s_chg_txq, f, 0) == pdTRUE;
}

void bms_chgctl(chgctl_t *out)
{
    if (!s_lock) { chgctl_init(out); return; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_ctl;
    xSemaphoreGive(s_lock);
}

uint8_t bms_charger_test(uint32_t seconds, char *why, size_t why_len)
{
    if (!s_lock || !s_ok) { snprintf(why, why_len, "no CAN A controller"); return GP_E_UPDATE; }
    chgctl_cfg_t cc;
    ctl_cfg(&cc);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t t = now_ms();
    const char *no = seconds ? chgctl_test_ok(&cc, &s_bat, batrium_alive(&s_bat, t, BMS_STALE_MS), &s_chg, t) : NULL;
    if (no) { xSemaphoreGive(s_lock); snprintf(why, why_len, "%s", no); return GP_E_BUSY; }
    chgctl_test(&s_ctl, t, seconds);
    xSemaphoreGive(s_lock);
    char line[64];
    snprintf(line, sizeof(line), "C,%" PRIu32 ",SPOOF TEST %s", t, seconds ? "start" : "stop");
    app_out_line(line);
    return GP_OK;
}

/* about every 100 ms (BMS task): decide, then send to CAN A here and queue the command
 * for CAN B. Each frame is checked against the one ID its bus may carry. */
static bool ctl_tick(uint32_t t)
{
    chgctl_cfg_t cc;
    ctl_cfg(&cc);
    chgctl_out_t o;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool before = s_ctl.on, low = s_ctl.low, spoof = s_ctl.spoofing, test = s_ctl.testing;
    uint8_t why = s_ctl.why;
    chgctl_tick(&s_ctl, &cc, &s_bat, batrium_alive(&s_bat, t, BMS_STALE_MS), &s_chg, t, &o);
    bool changed = before != s_ctl.on || low != s_ctl.low || spoof != s_ctl.spoofing || why != s_ctl.why || test != s_ctl.testing;
    xSemaphoreGive(s_lock);
    if (o.send_a && s_ok && tc_tx_ok_battery_bus(&o.a)) (void)spican_send(&o.a);
    if (o.send_b && tc_tx_ok_charger_bus(&o.b)) (void)xQueueSend(s_chg_txq, &o.b, 0);
    if (changed) {
        char line[96];
        snprintf(line, sizeof(line), "C,%" PRIu32 ",%s%s%s,why %u,flags %u,%.1fV %.1fA", t, s_ctl.on ? "CHARGE" : "STOP",
                 s_ctl.low ? " LOW" : "", s_ctl.spoofing ? " SPOOF" : "", s_ctl.why, s_ctl.charge_flags,
                 (double)s_ctl.cmd_v, (double)s_ctl.cmd_a);
        app_out_line(line);
    }
    return changed;
}
uint32_t bms_bus_frames(void) { return s_frames; }

/* ---------------------------------------------------------- ID table (bms ids) */

static bms_id_t     s_ids[BMS_IDS_MAX];
static uint8_t      s_ids_n;
static uint32_t     s_ids_lost;                 /* frames of IDs past the table */
static portMUX_TYPE s_ids_mux = portMUX_INITIALIZER_UNLOCKED;

static void ids_note(const can_frame_t *f, uint32_t t)         /* BMS task */
{
    portENTER_CRITICAL(&s_ids_mux);
    int i = 0;
    while (i < s_ids_n && !(s_ids[i].id == f->id && s_ids[i].ext == f->ext)) i++;
    if (i == s_ids_n) {
        if (s_ids_n == BMS_IDS_MAX) { s_ids_lost++; portEXIT_CRITICAL(&s_ids_mux); return; }
        memset(&s_ids[i], 0, sizeof(s_ids[i]));
        s_ids[i].id = f->id;
        s_ids[i].ext = f->ext;
        s_ids[i].t_first_ms = t;
        s_ids_n++;
    }
    bms_id_t *e = &s_ids[i];
    e->rtr = f->rtr;
    e->dlc = f->dlc;
    memcpy(e->data, f->data, 8);
    e->t_last_ms = t;
    e->count++;
    portEXIT_CRITICAL(&s_ids_mux);
}

size_t bms_ids(bms_id_t *out, size_t max, uint32_t *lost)
{
    portENTER_CRITICAL(&s_ids_mux);
    size_t n = s_ids_n < max ? s_ids_n : max;
    memcpy(out, s_ids, n * sizeof(*out));
    if (lost) *lost = s_ids_lost;
    portEXIT_CRITICAL(&s_ids_mux);
    return n;
}

bool bms_can_battery(void)
{
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool can = s_bat.proto == BAT_PROTO_NATIVE2 && s_bat.frames && now_ms() - s_bat.t_can_ms < BAT_CAN_FRESH_MS;
    xSemaphoreGive(s_lock);
    return can;
}

bool bms_on_udp(const uint8_t *p, size_t n)
{
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t before = s_bat.frames;
    bool ok = batrium_on_udp(&s_bat, p, n, now_ms());
    xSemaphoreGive(s_lock);
    if (ok && before == 0) ESP_LOGI(TAG, "Batrium found: WiFi UDP (system %u)", s_bat.udp_system);
    return ok;
}

void bms_ids_reset(void)
{
    portENTER_CRITICAL(&s_ids_mux);
    s_ids_n = 0;
    s_ids_lost = 0;
    portEXIT_CRITICAL(&s_ids_mux);
}

/* ---------------------------------------------------------- 12 V charger (Victron) */

/* a reading counts for 30 s: a 12 V charger's state changes slowly, and the light scan (when
 * the thrusters' bus is busy) can miss a charger that advertises once a second for a while */
#define VIC_STALE_MS 30000
static uint8_t       s_vic_key[16];
static victron_ac_t  s_vic;
static uint32_t      s_vic_t, s_vic_n;
static portMUX_TYPE  s_vic_mux = portMUX_INITIALIZER_UNLOCKED;

static bool vic_key_set(void)
{
    for (int i = 0; i < 16; i++) if (s_vic_key[i]) return true;
    return false;
}

void bms_victron_key(const uint8_t key[16]) { memcpy(s_vic_key, key, 16); }

static void on_mfg(const uint8_t *d, size_t n)            /* NimBLE host task */
{
    if (n < 3 || d[0] != (VICTRON_COMPANY_ID & 0xFF) || d[1] != (VICTRON_COMPANY_ID >> 8)) return;
    victron_ac_t a;
    if (!victron_parse_ac(d + 2, n - 2, s_vic_key, &a)) return;
    portENTER_CRITICAL(&s_vic_mux);
    s_vic = a;
    s_vic_t = now_ms();
    s_vic_n++;
    portEXIT_CRITICAL(&s_vic_mux);
}

static volatile bool s_calm;                            /* charging, thrusters' bus quiet */

void bms_victron_tick(bool want, bool calm)
{
    static ble_scan_mode_t last = BLE_SCAN_OFF;
    s_calm = want && calm;
    ble_scan_mode_t m = !want || !vic_key_set() ? BLE_SCAN_OFF : calm ? BLE_SCAN_BURST : BLE_SCAN_LIGHT;
    if (m == last) return;                              /* BLE only touched on a change (it may not run) */
    last = m;
    ble_link_scan(m, on_mfg);
}

bool bms_victron(victron_ac_t *out, uint32_t *age_ms)
{
    portENTER_CRITICAL(&s_vic_mux);
    *out = s_vic;
    uint32_t n = s_vic_n, t = s_vic_t;
    portEXIT_CRITICAL(&s_vic_mux);
    *age_ms = n ? now_ms() - t : 0xFFFFFFFFu;
    return n && *age_ms < VIC_STALE_MS;
}

void bms_fill_msg(gp_msg_t *m)
{
    batrium_t b;
    bool present = bms_snapshot(&b);
    memset(m, 0, sizeof(*m));
    m->type = GP_BMS;
    m->u.bms.flags = (present ? GP_BMS_PRESENT : 0) | (b.base_auto ? GP_BMS_BASE_AUTO : 0);
    m->u.bms.have = b.have;
    m->u.bms.base = b.base;
    m->u.bms.age_ms = b.frames ? now_ms() - b.t_last_ms : 0xFFFFFFFFu;
    m->u.bms.voltage = b.voltage;
    m->u.bms.current = b.current;
    m->u.bms.power = b.voltage * b.current;          /* the reported power field is unclear, see batrium.h */
    m->u.bms.soc = b.soc;
    m->u.bms.soh = b.soh;
    m->u.bms.remaining_ah = b.remaining_ah;
    m->u.bms.nominal_ah = b.nominal_ah;
    m->u.bms.cell_min_mv = b.cell_min_mv;
    m->u.bms.cell_max_mv = b.cell_max_mv;
    m->u.bms.cell_avg_mv = b.cell_avg_mv;
    m->u.bms.cell_min_no = b.cell_min_no;
    m->u.bms.cell_max_no = b.cell_max_no;
    m->u.bms.temp_min = (int8_t)b.temp_min;
    m->u.bms.temp_max = (int8_t)b.temp_max;
    m->u.bms.temp_avg = (int8_t)b.temp_avg;
    m->u.bms.temp_min_no = b.temp_min_no;
    m->u.bms.temp_max_no = b.temp_max_no;
    m->u.bms.bypass = b.bypass;
    memcpy(m->u.bms.ctrl, b.flags, 6);
    m->u.bms.hw_version = b.hw_version;
    m->u.bms.fw_version = b.fw_version;
    m->u.bms.serial = b.serial;
    m->u.bms.proto = b.proto;
    m->u.bms.have2 = b.have2;
    /* the rest of that block (shunt and ambient temperature, times, monitor flags, supply) was
     * WatchMon CAN v1.4: 0 */

    tc_charger_t c;
    uint32_t t = now_ms();
    bool st = bms_charger(&c);
    m->u.bms.chg_flags = (st ? GP_CHG_STATUS : 0) | (tc_command_alive(&c, t, CHG_CMD_STALE_MS) ? GP_CHG_COMMAND : 0);
    m->u.bms.chg_age_ms = c.status_frames ? t - c.t_status_ms : 0xFFFFFFFFu;
    m->u.bms.chg_v = c.out_v;
    m->u.bms.chg_a = c.out_a;
    m->u.bms.chg_status = c.status;
    m->u.bms.chg_max_v = c.max_v;
    m->u.bms.chg_max_a = c.max_a;
    m->u.bms.chg_control = c.control;
    victron_ac_t v;
    uint32_t vage;
    bool vic = bms_victron(&v, &vage);
    m->u.bms.vic_flags = vic ? 1 : 0;
    m->u.bms.vic_age_ms = vage;
    m->u.bms.vic_state = v.state;
    m->u.bms.vic_error = v.error;
    m->u.bms.vic_v = v.v[0];
    m->u.bms.vic_a = v.a[0];
    m->u.bms.vic_temp = isnan(v.temp_c) ? 127 : (int8_t)v.temp_c;
    chgctl_t k;
    bms_chgctl(&k);
    m->u.bms.ctl_flags = (bms_charger_on_b() ? GP_CTL_BUS_B : 0) | (k.allowed ? GP_CTL_ALLOWED : 0) | (k.on ? GP_CTL_ON : 0) |
                         (k.low ? GP_CTL_LOW : 0) | (k.spoofing ? GP_CTL_SPOOF : 0) | (k.from_batrium ? GP_CTL_BATRIUM : 0) |
                         (k.testing ? GP_CTL_TEST : 0) | (k.pausing ? GP_CTL_PAUSE : 0);
    m->u.bms.ctl_why = k.why;
    m->u.bms.ctl_charge_flags = k.charge_flags;
    m->u.bms.ctl_v = k.cmd_v;
    m->u.bms.ctl_a = k.cmd_a;
    m->u.bms.ctl_bursts = k.bursts;
    wifi_link_state_t w;
    wifi_link_state(&w);
    m->u.bms.wifi_flags = (w.wanted ? GP_WIFI_WANTED : 0) | (w.running ? GP_WIFI_ON : 0) | (w.connected ? GP_WIFI_CONNECTED : 0);
    m->u.bms.wifi_rssi = w.connected ? w.rssi : 0;
    m->u.bms.wifi_slot = w.connected ? w.slot : 0;
}

static void bms_task(void *arg)
{
    (void)arg;
    uint32_t t_push = 0, t_line = 0, t_last_push = 0, t_ctl = 0;
    bool dirty = false, was_present = false;
    for (;;) {
        can_frame_t f;
        if (s_ok && spican_receive(&f, 50) == CAN_IF_OK) {
            s_t_any = now_ms();
            s_frames++;
            ids_note(&f, s_t_any);
            xSemaphoreTake(s_lock, portMAX_DELAY);
            bool chg = tc_on_frame(&s_chg, &f, s_t_any);
            bool bat = !chg && batrium_on_frame(&s_bat, &f, s_t_any);
            uint32_t base = s_bat.base;
            uint8_t proto = s_bat.proto;
            bool found = bat && s_bat.frames == 1;
            xSemaphoreGive(s_lock);
            if (found && proto == BAT_PROTO_NATIVE2)
                ESP_LOGI(TAG, "Batrium found: %s, base address 0x%08" PRIX32, batrium_proto_name(proto), base);
            else if (found)
                ESP_LOGI(TAG, "Batrium found: %s", batrium_proto_name(proto));
            dirty = dirty || bat || chg;
        } else if (!s_ok) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }

        uint32_t t = now_ms();
        if (t - t_ctl >= 100) {
            t_ctl = t;
            if (ctl_tick(t)) dirty = true;
        }
        if (s_chg_b_new) { s_chg_b_new = false; dirty = true; }
        batrium_t b;
        bool bat_present = bms_snapshot(&b);
        tc_charger_t c;
        bool chg_present = bms_charger(&c);
        bool present = bat_present || chg_present;     /* something to report */
        /* to clients: at most 2 per second when something changed (once a second while charging
         * with the thrusters' bus quiet: the radio listens for the 12 V charger then), and every
         * 2 s anyway (the thrusters' values go first on the radio; the battery changes slowly) */
        if ((dirty && t - t_push >= (s_calm ? 1000u : 500u)) || t - t_last_push >= 2000 || present != was_present) {
            static gp_msg_t m;
            bms_fill_msg(&m);
            remote_push(GP_SUB_BMS, &m);
            t_push = t_last_push = t;
            dirty = false;
            was_present = present;
        }
        /* console: once per second */
        if (present && t - t_line >= 1000) {
            t_line = t;
            char line[128];
            if (bat_present) {
            snprintf(line, sizeof(line), "B,%" PRIu32 ",%.1fV,%.1fA,%.1f%%,%d..%ddegC,%u..%umV",
                     t, (double)b.voltage, (double)b.current, (double)b.soc, b.temp_min, b.temp_max,
                     b.cell_min_mv, b.cell_max_mv);
            app_out_line(line);
            }
            if (chg_present) {
                snprintf(line, sizeof(line), "T,%" PRIu32 ",%.1fV,%.1fA,status 0x%02X,max %.1fV %.1fA,%s", t,
                         (double)c.out_v, (double)c.out_a, c.status, (double)c.max_v, (double)c.max_a,
                         tc_command_alive(&c, t, CHG_CMD_STALE_MS) ? (c.control ? "BMS: stop" : "BMS: charge") : "no BMS command");
                app_out_line(line);
            }
        }
    }
}

void bms_start(uint32_t kbit, uint32_t base)
{
    s_lock = xSemaphoreCreateMutex();
    s_chg_txq = xQueueCreate(4, sizeof(can_frame_t));
    batrium_init(&s_bat, base);
    tc_init(&s_chg);
    chgctl_init(&s_ctl);
    esp_err_t e = spican_start(kbit);
    s_ok = e == ESP_OK;
    if (!s_ok) ESP_LOGE(TAG, "CAN A controller start failed: %s (no battery data)", esp_err_to_name(e));
    xTaskCreatePinnedToCore(bms_task, "bms", 4096, NULL, 5, NULL, 1);
}

bool bms_sleep(bool wake)
{
    return spican_sleep(wake);
}
