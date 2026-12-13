/*
 * app_main.c -- Gen4 + Batrium link on the LilyGO T-2Can: Gen4 controllers on the
 * TWAI bus (CANopen SDO polling), a Batrium WatchMon on CAN A (MCP2515 or MCP2518FD) (receive
 * only), and both to BLE clients (the boat's touch display, apps).
 *
 * Tasks:
 *   can     owns the TWAI driver and the gen4 bus: receives frames, runs discovery,
 *           the SDO engines, monitors and EMCY handling of all nodes. Never waits on
 *           anything but the bus. Also decides when to go to deep sleep.
 *   out     prints event lines handed over by the can task through a message
 *           buffer, so a slow USB console can't stall the bus handling.
 *   console the REPL. Commands submit requests and wait for their callback on a
 *           semaphore; only the console task waits.
 *   remote  the data protocol over BLE (remote.c, ble_link.c): the primary interface
 *           for displays and apps.
 *
 * The configuration (bit rate, timeouts, sleep, nodes, signals and periods) is kept
 * in flash (NVS) as text (gen4_cfg.h) and applied at every start, so polling
 * resumes after a reset or a wake-up without any command. After every start the
 * bus is only listened to for the boot delay (default 10 s), so the controllers
 * can finish starting before anything is asked of them.
 *
 * Output lines:
 *   M,<ms>,<node>,<key>=<value>,...      values read since the last M line of that node
 *                                        (value "n/a": the controller doesn't have it)
 *   E,<ms>,<node>,SET|CLEAR|ALLCLEAR,0x<fault>,<text>,0x<CANopen code> <class>,<data>
 *   F,<ms>,<node>,<count>,0x<fault>,...  active faults of that node changed
 *   S,<ms>,<node>,ONLINE|OFFLINE         configured node
 *   S,<ms>,<node>,PAUSED|RESUMED         another SDO client (DVT) is on the node's channel
 *   C,<ms>,<node>,0x<req>,0x<resp>,<server 2..4|default|manual>   SDO channel in use
 *   N,<ms>,<node>,<Gen4|other|no answer>,0x<vendor>,0x<product>,0x<revision>,<software>
 *                                        a node on the bus was identified
 *   R,<ms>,READY                         boot delay over: identification and polling start
 *   B,<ms>,<V>,<A>,<SoC>,<temps>,<cells> battery (Batrium), once per second
 *   Z,<ms>,SLEEP                         going to deep sleep (bus silent)
 */
#include <errno.h>
#include <inttypes.h>
#include "esp_timer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_partition.h"
#include "esp_ota_ops.h"
#include "esp_secure_boot.h"
#include "esp_app_desc.h"
#include "esp_console.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/message_buffer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "app.h"
#include "can_twai.h"
#include "emcy.h"
#include "gen4.h"
#include "gen4_cfg.h"
#include "gen4_faults.h"
#include "ble_link.h"
#include "bms.h"
#include "busload.h"
#include "gen4_link.h"
#include "gen4_proto.h"
#include "gen4_signals.h"
#include "spican.h"
#include "monitor.h"
#include "power.h"
#include "ota.h"
#include "store.h"
#include "remote.h"
#include "sdo.h"
#include "wifi_link.h"

static const char *TAG = "gen4";

#define NVS_NS  "gen4link"
#define NVS_KEY "cfg"

gen4_bus_t                   g_bus EXT_RAM_BSS_ATTR;      /* 84 KB: PSRAM (tasks only, no ISR) */
gen4_cfg_t                   g_cfg;              /* bit rate, sleep, boot delay, passkey; the rest lives in g_bus */
static MessageBufferHandle_t g_out;
static uint8_t               g_use = 0;          /* node for one-off commands */
static uint32_t              g_t_boot;
static busload_t             g_load;             /* thruster bus load (CAN task) */
static volatile uint32_t     g_t_activity;       /* last client request */
static power_wake_t          g_wake;             /* why this start */
static bool                  g_quiet_now;        /* thruster bus silenced: nobody listens */
static SemaphoreHandle_t     g_cfg_lock;         /* saving: console and remote task */

can_twai_config_t g_can = {
    .tx_gpio = CONFIG_GEN4_CAN_TX_GPIO,
    .rx_gpio = CONFIG_GEN4_CAN_RX_GPIO,
    .bitrate_kbit = 250,
    .node = 0,
    .accept_all = true,      /* discovery needs every frame */
};

/* latest active-fault sets, for the console */
static SemaphoreHandle_t g_snap_lock;
static struct { uint8_t id; bool valid; gen4_fault_set_t s; } g_snap[GEN4_MAX_NODES];

/* ------------------------------------------------------------ configuration */

static char g_cfg_text[GEN4_CFG_TEXT_MAX] EXT_RAM_BSS_ATTR;       /* cfg_load, or under g_cfg_lock */

static void cfg_load(void)
{
    gen4_cfg_defaults(&g_cfg);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGI(TAG, "no stored configuration, using defaults");
        return;
    }
    size_t len = sizeof(g_cfg_text) - 1;
    esp_err_t e = nvs_get_blob(h, NVS_KEY, g_cfg_text, &len);
    nvs_close(h);
    if (e != ESP_OK) { ESP_LOGI(TAG, "no stored configuration, using defaults"); return; }
    g_cfg_text[len] = '\0';
    int skipped = gen4_cfg_from_text(&g_cfg, g_cfg_text);
    if (skipped < 0) { ESP_LOGW(TAG, "stored configuration unreadable, using defaults"); gen4_cfg_defaults(&g_cfg); }
    else if (skipped > 0) ESP_LOGW(TAG, "%d configuration lines skipped", skipped);
}

bool app_cfg_save(void)
{
    xSemaphoreTake(g_cfg_lock, portMAX_DELAY);
    gen4_cfg_from_bus(&g_cfg, &g_bus);
    size_t len = gen4_cfg_to_text(&g_cfg, g_cfg_text, sizeof(g_cfg_text));
    esp_err_t e = len ? ESP_OK : ESP_ERR_INVALID_SIZE;
    nvs_handle_t h;
    if (e == ESP_OK) e = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (e == ESP_OK) {
        e = nvs_set_blob(h, NVS_KEY, g_cfg_text, len);
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
    }
    xSemaphoreGive(g_cfg_lock);
    if (e != ESP_OK) { ESP_LOGE(TAG, "saving the configuration failed: %s", esp_err_to_name(e)); return false; }
    remote_notify_event(GP_EV_CONFIG, 0);
    return true;
}

const char *app_fw_version(void)
{
    static char v[48];
    if (!v[0]) snprintf(v, sizeof(v), "t2link %s", esp_app_get_description()->version);
    return v;
}

static uint8_t s_key_digest[32], s_fw_sha[32];

static void fw_ids_init(void)
{
    esp_image_sig_public_key_digests_t d;
    memset(&d, 0, sizeof(d));
    if (esp_secure_boot_get_signature_blocks_for_running_app(true, &d) == ESP_OK && d.num_digests > 0)
        memcpy(s_key_digest, d.key_digests[0], 32);
    (void)esp_partition_get_sha256(esp_ota_get_running_partition(), s_fw_sha);
}

const uint8_t *app_fw_key_digest(void) { return s_key_digest; }
const uint8_t *app_fw_sha256(void) { return s_fw_sha; }

static void hex8(char *out, const uint8_t *b)
{
    for (int i = 0; i < 8; i++) sprintf(out + 2 * i, "%02x", b[i]);
}

void app_activity(void)
{
    g_t_activity = g_bus.can->now_ms(NULL);
}

void app_restart(void)
{
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
}

/* ------------------------------------------------------------ settings */

static const app_setting_t s_settings[] = {
    { GP_SET_CAN_KBIT,       "can",       "CAN bit rate, kbit/s",                                  20, 1000,    false, true  },
    { GP_SET_SDO_TIMEOUT_MS, "timeout",   "SDO timeout, ms",                                       10, 60000,   false, false },
    { GP_SET_ALIVE_MS,       "alive",     "offline after this many ms without a frame",            200, 60000,  false, false },
    { GP_SET_PROBE_MS,       "probe",     "probe an absent configured node every ms (0 = never)",  100, 600000, true,  false },
    { GP_SET_IDENT_TRIES,    "ident",     "identification attempts of a node that doesn't answer", 1, 255,      false, false },
    { GP_SET_FAILS,          "fails",     "failures in a row before a signal is suspended",        1, 100,      false, false },
    { GP_SET_RETRY_MS,       "retry",     "a suspended signal is read every ms",                   1000, 3600000, false, false },
    { GP_SET_FAULTLIST,      "faultlist", "read the fault list (0x5300) when a node comes online", 0, 1,        false, false },
    { GP_SET_SLEEP_ON,       "sleep",     "deep sleep when the bus is silent",                     0, 1,        false, false },
    { GP_SET_SLEEP_IDLE_S,   "sleepidle", "deep sleep after this many s of a silent bus",          5, 86400,    false, false },
    { GP_SET_BOOT_DELAY_S,   "bootdelay", "wait this many s after a start, and after a controller's boot-up, before talking to it", 0, GEN4_BOOT_DELAY_MAX_S, false, false },
    { GP_SET_BMS_KBIT,       "bmskbit",   "battery CAN (CAN A) bit rate, kbit/s",                125, 1000,   false, true  },
    { GP_SET_BMS_BASE,       "bmsbase",   "Batrium Native 2.0 base address (0 = detect protocol and base)", 1, 0x1FFFFFF8u, true, true },
    { GP_SET_QUIET,          "quiet",     "send nothing on the thruster bus while no app or console listens", 0, 1, false, false },
    { GP_SET_BMS_WAKE_S,     "bmswake",   "awake s after the battery bus woke it (0 = that bus doesn't wake it)", 10, 3600, true, false },
    { GP_SET_PDO,            "pdo",       "read the controllers' TPDO set-ups; values from PDOs that arrive are not polled (0 = off)", 0, 1, false, false },
    { GP_SET_CHG_CHECK_MIN,  "chgcheck",  "charger check: asleep, wake every min to listen for the charger (0 = never)", 1, 1440, true, false },
    { GP_SET_CHG_LISTEN_S,   "chglisten", "charger check: listen this many s, then sleep again unless something was heard", 2, 120, false, false },
    { GP_SET_SLEEP_CONN,     "sleepconn", "deep sleep also while an app is connected (0 = stay awake while connected)", 0, 1, false, false },
    { GP_SET_BLE_PIN,        "blepin",    "BLE pairing passkey, 0..999999 (a change forgets all pairings)", 0, 999999, false, true },
    { GP_SET_VIC_KEY0,       "vickey0",   "12 V charger (Victron) key, bytes 0-3 (hex; all four 0 = off)", 0, 0xFFFFFFFFu, false, false },
    { GP_SET_VIC_KEY1,       "vickey1",   "12 V charger (Victron) key, bytes 4-7", 0, 0xFFFFFFFFu, false, false },
    { GP_SET_VIC_KEY2,       "vickey2",   "12 V charger (Victron) key, bytes 8-11", 0, 0xFFFFFFFFu, false, false },
    { GP_SET_VIC_KEY3,       "vickey3",   "12 V charger (Victron) key, bytes 12-15", 0, 0xFFFFFFFFu, false, false },
    /* charger control (components/batrium/chgctl.h) */
    { GP_SET_CHG_BUS,        "chgbus",    "the charger's bus: 0 = CAN A (with the Batrium; listen only), 1 = CAN B (with the thrusters; the T2 link commands it, no charger-check wake-ups)", 0, 1, false, false },
    { GP_SET_CHG_V,          "chgv",      "charge voltage, 0.1 V, when the Batrium sends no command (0 = not set: no charging)", 1, 10000, true, false },
    { GP_SET_CHG_A,          "chga",      "charge current, 0.1 A (0 = not set)", 1, 3000, true, false },
    { GP_SET_CHG_LOW_A,      "chglowa",   "low-current mode: current, 0.1 A (0 = off)", 1, 3000, true, false },
    { GP_SET_CHG_LOW_MV,     "chglowmv",  "low-current mode from this highest cell voltage on, mV (0 = off)", 2000, 5000, true, false },
    { GP_SET_SPOOF,          "spoof",     "tell the Batrium a charger runs until it does (charger on CAN B: while its flags say charging is on; on CAN A: bursts, spoofn)", 0, 1, false, false },
    { GP_SET_SPOOF_V,        "spoofv",    "that status's voltage, 0.1 V (0 = the shunt's voltage)", 1, 10000, true, false },
    { GP_SET_SPOOF_A,        "spoofa",    "that status's current, 0.1 A", 1, 3000, false, false },
    { GP_SET_CHG_ON,         "chgon",     "Batrium charge flag values meaning charging is on, bit n = value n (5 = values 0 and 2)", 1, 255, false, false },
    { GP_SET_SPOOF_N,        "spoofn",    "charger on CAN A (Elcon profile): made-up statuses per burst", 1, 5, false, false },
    { GP_SET_SPOOF_PAUSE_S,  "spoofpause", "charger on CAN A: pause after a burst, s", 10, 3600, false, false },
    { GP_SET_SPOOF_TRIES,    "spooftries", "charger on CAN A: bursts while the charger stays (it charges, or comes back: new tries)", 1, 20, false, false },
    { GP_SET_WIFI,           "wifi",      "WiFi for the Batrium's UDP data while the thrusters, the charger or an app are there", 0, 1, false, false },
    { GP_SET_BLE_LOCK,       "blelock",   "hardware settings locked over BLE (CAN, Batrium address, charger, sleep, PIN, boat name); BLE can only lock", 0, 1, false, false },
};
#define N_SETTINGS (sizeof(s_settings) / sizeof(s_settings[0]))

const app_setting_t *app_setting(uint8_t id)
{
    for (size_t i = 0; i < N_SETTINGS; i++) if (s_settings[i].id == id) return &s_settings[i];
    return NULL;
}

const app_setting_t *app_setting_by_cmd(const char *cmd)
{
    for (size_t i = 0; i < N_SETTINGS; i++) if (strcmp(s_settings[i].cmd, cmd) == 0) return &s_settings[i];
    return NULL;
}

uint32_t app_setting_get(uint8_t id)
{
    switch (id) {
    case GP_SET_CAN_KBIT:       return g_cfg.kbit;
    case GP_SET_SDO_TIMEOUT_MS: return g_bus.sdo_timeout_ms;
    case GP_SET_ALIVE_MS:       return g_bus.alive_ms;
    case GP_SET_PROBE_MS:       return g_bus.probe_ms;
    case GP_SET_IDENT_TRIES:    return g_bus.ident_tries;
    case GP_SET_FAILS:          return g_bus.max_fails;
    case GP_SET_RETRY_MS:       return g_bus.retry_ms;
    case GP_SET_FAULTLIST:      return g_bus.fault_list_auto ? 1 : 0;
    case GP_SET_SLEEP_ON:       return g_cfg.sleep_on ? 1 : 0;
    case GP_SET_SLEEP_IDLE_S:   return g_cfg.sleep_idle_s;
    case GP_SET_BOOT_DELAY_S:   return g_cfg.boot_delay_s;
    case GP_SET_BMS_KBIT:       return g_cfg.bms_kbit;
    case GP_SET_BMS_BASE:       return g_cfg.bms_base;
    case GP_SET_QUIET:          return g_cfg.quiet ? 1 : 0;
    case GP_SET_BMS_WAKE_S:     return g_cfg.bms_wake_s;
    case GP_SET_CHG_CHECK_MIN:  return g_cfg.chg_check_min;
    case GP_SET_PDO:            return g_bus.use_pdo;
    case GP_SET_CHG_LISTEN_S:   return g_cfg.chg_listen_s;
    case GP_SET_SLEEP_CONN:     return g_cfg.sleep_conn ? 1 : 0;
    case GP_SET_BLE_PIN:        return (uint32_t)g_cfg.ble_passkey;
    case GP_SET_VIC_KEY0: case GP_SET_VIC_KEY1: case GP_SET_VIC_KEY2: case GP_SET_VIC_KEY3: {
        const uint8_t *k = &g_cfg.vic_key[4 * (id - GP_SET_VIC_KEY0)];
        return (uint32_t)k[0] << 24 | (uint32_t)k[1] << 16 | (uint32_t)k[2] << 8 | k[3];
    }
    case GP_SET_CHG_BUS:        return g_cfg.chg_bus;
    case GP_SET_CHG_V:          return g_cfg.chg_v_dv;
    case GP_SET_CHG_A:          return g_cfg.chg_a_da;
    case GP_SET_CHG_LOW_A:      return g_cfg.chg_low_a_da;
    case GP_SET_CHG_LOW_MV:     return g_cfg.chg_low_mv;
    case GP_SET_SPOOF:          return g_cfg.chg_spoof ? 1 : 0;
    case GP_SET_SPOOF_V:        return g_cfg.chg_spoof_v_dv;
    case GP_SET_SPOOF_A:        return g_cfg.chg_spoof_a_da;
    case GP_SET_CHG_ON:         return g_cfg.chg_on_values;
    case GP_SET_BLE_LOCK:       return g_cfg.ble_lock ? 1 : 0;
    case GP_SET_SPOOF_N:        return g_cfg.chg_spoof_n;
    case GP_SET_SPOOF_PAUSE_S:  return g_cfg.chg_spoof_pause_s;
    case GP_SET_SPOOF_TRIES:    return g_cfg.chg_spoof_tries;
    case GP_SET_WIFI:           return g_cfg.wifi_on ? 1 : 0;
    default:                    return 0;
    }
}

static bool kbit_ok(uint32_t v)
{
    return v == 20 || v == 50 || v == 100 || v == 125 || v == 250 || v == 500 || v == 800 || v == 1000;
}

uint8_t app_setting_set(uint8_t id, uint32_t v)
{
    const app_setting_t *st = app_setting(id);
    if (!st) return GP_E_SETTING;
    if ((v < st->lo || v > st->hi) && !(st->zero_ok && v == 0)) return GP_E_RANGE;
    if (id == GP_SET_CAN_KBIT && !kbit_ok(v)) return GP_E_RANGE;
    if (id == GP_SET_BMS_KBIT && v != 125 && v != 250 && v != 500 && v != 1000) return GP_E_RANGE;
    if (app_setting_get(id) == v) return GP_OK;               /* nothing to do, no flash write */
    switch (id) {
    case GP_SET_CAN_KBIT:       g_cfg.kbit = v; break;
    case GP_SET_SDO_TIMEOUT_MS: gen4_bus_set_sdo_timeout(&g_bus, v); break;
    case GP_SET_ALIVE_MS:       g_bus.alive_ms = v; break;
    case GP_SET_PROBE_MS:       g_bus.probe_ms = v; break;
    case GP_SET_IDENT_TRIES:    g_bus.ident_tries = (uint8_t)v; break;
    case GP_SET_FAILS:          g_bus.max_fails = (uint8_t)v; break;
    case GP_SET_RETRY_MS:       g_bus.retry_ms = v; break;
    case GP_SET_FAULTLIST:      g_bus.fault_list_auto = v != 0; break;
    case GP_SET_SLEEP_ON:       g_cfg.sleep_on = v != 0; break;
    case GP_SET_SLEEP_IDLE_S:   g_cfg.sleep_idle_s = v; break;
    case GP_SET_BOOT_DELAY_S:   g_cfg.boot_delay_s = v; g_bus.node_boot_ms = v * 1000u; break;
    case GP_SET_BMS_KBIT:       g_cfg.bms_kbit = v; break;
    case GP_SET_BMS_BASE:       g_cfg.bms_base = v; break;
    case GP_SET_QUIET:          g_cfg.quiet = v != 0; break;
    case GP_SET_BMS_WAKE_S:     g_cfg.bms_wake_s = v; break;
    case GP_SET_CHG_CHECK_MIN:  g_cfg.chg_check_min = v; break;
    case GP_SET_PDO:            g_bus.use_pdo = (uint8_t)v; break;
    case GP_SET_CHG_LISTEN_S:   g_cfg.chg_listen_s = v; break;
    case GP_SET_SLEEP_CONN:     g_cfg.sleep_conn = v != 0; break;
    case GP_SET_BLE_PIN:        g_cfg.ble_passkey = (int32_t)v; break;
    case GP_SET_VIC_KEY0: case GP_SET_VIC_KEY1: case GP_SET_VIC_KEY2: case GP_SET_VIC_KEY3: {
        uint8_t *k = &g_cfg.vic_key[4 * (id - GP_SET_VIC_KEY0)];
        k[0] = (uint8_t)(v >> 24); k[1] = (uint8_t)(v >> 16); k[2] = (uint8_t)(v >> 8); k[3] = (uint8_t)v;
        bms_victron_key(g_cfg.vic_key);
        break;
    }
    case GP_SET_CHG_BUS:        g_cfg.chg_bus = (uint8_t)v; break;
    case GP_SET_CHG_V:          g_cfg.chg_v_dv = (uint16_t)v; break;
    case GP_SET_CHG_A:          g_cfg.chg_a_da = (uint16_t)v; break;
    case GP_SET_CHG_LOW_A:      g_cfg.chg_low_a_da = (uint16_t)v; break;
    case GP_SET_CHG_LOW_MV:     g_cfg.chg_low_mv = (uint16_t)v; break;
    case GP_SET_SPOOF:          g_cfg.chg_spoof = v != 0; break;
    case GP_SET_SPOOF_V:        g_cfg.chg_spoof_v_dv = (uint16_t)v; break;
    case GP_SET_SPOOF_A:        g_cfg.chg_spoof_a_da = (uint16_t)v; break;
    case GP_SET_CHG_ON:         g_cfg.chg_on_values = (uint8_t)v; break;
    case GP_SET_BLE_LOCK:       g_cfg.ble_lock = v != 0; break;
    case GP_SET_SPOOF_N:        g_cfg.chg_spoof_n = (uint8_t)v; break;
    case GP_SET_SPOOF_PAUSE_S:  g_cfg.chg_spoof_pause_s = (uint16_t)v; break;
    case GP_SET_SPOOF_TRIES:    g_cfg.chg_spoof_tries = (uint8_t)v; break;
    case GP_SET_WIFI:           g_cfg.wifi_on = v != 0; break;
    default:                    return GP_E_SETTING;
    }
    if (!app_cfg_save()) return GP_E_STORAGE;
    return st->restart ? GP_OK_RESTARTING : GP_OK;
}

/* ------------------------------------------------------------ output task */

static SemaphoreHandle_t g_out_lock;               /* message buffers allow one writer at a time */

void app_out_line(const char *s)
{
    if (!g_out) return;
    if (xSemaphoreTake(g_out_lock, pdMS_TO_TICKS(5)) != pdTRUE) return;
    (void)xMessageBufferSend(g_out, s, strlen(s), 0);    /* drop if the console can't keep up */
    xSemaphoreGive(g_out_lock);
}
#define out_line app_out_line

static void out_task(void *arg)
{
    (void)arg;
    static char buf[1024];
    for (;;) {
        size_t n = xMessageBufferReceive(g_out, buf, sizeof(buf) - 1, portMAX_DELAY);
        if (n == 0) continue;
        buf[n] = '\0';
        printf("%s\n", buf);
    }
}

/* a node's SDO channel; a change that waits for the engine to be idle counts already */
static void channel_text(const gen4_node_t *n, char *buf, size_t cap, const char *sep)
{
    unsigned req = n->sdo.chan_pending ? n->sdo.new_req : n->sdo.cob_req;
    unsigned resp = n->sdo.chan_pending ? n->sdo.new_resp : n->sdo.cob_resp;
    char how[12];
    if (n->server) snprintf(how, sizeof(how), "server %u", n->server);
    else snprintf(how, sizeof(how), "%s", req == 0x600u + n->id ? "default" : "manual");
    snprintf(buf, cap, "0x%03X%s0x%03X%s%s", req, sep, resp, sep, how);
}

/* ------------------------------------------------------------ bus events (can task) */

static void on_event(void *user, const gen4_event_t *ev)
{
    (void)user;
    static char line[1024];
    int n = 0;
    gen4_node_t *nd = ev->node;

    remote_bus_event(ev);                            /* BLE clients */

    switch (ev->type) {
    case GEN4_EVT_READY:
        snprintf(line, sizeof(line), "R,%" PRIu32 ",READY", ev->t_ms);
        break;

    case GEN4_EVT_ONLINE:
    case GEN4_EVT_OFFLINE:
        snprintf(line, sizeof(line), "S,%" PRIu32 ",%u,%s", ev->t_ms, ev->node_id,
                 ev->type == GEN4_EVT_ONLINE ? "ONLINE" : "OFFLINE");
        break;

    case GEN4_EVT_PAUSED:
    case GEN4_EVT_RESUMED:
        snprintf(line, sizeof(line), "S,%" PRIu32 ",%u,%s", ev->t_ms, ev->node_id,
                 ev->type == GEN4_EVT_PAUSED ? "PAUSED" : "RESUMED");
        break;

    case GEN4_EVT_PDO: {
        int o = snprintf(line, sizeof(line), "P,%" PRIu32 ",%u,%s%u TPDO", ev->t_ms, nd->id,
                         nd->pdo.state == GEN4_PDO_READY ? "" : "set-up not readable,", nd->pdo.n);
        for (uint8_t k = 0; k < nd->pdo.n && o > 0 && o < (int)sizeof(line) - 24; k++)
            o += snprintf(line + o, sizeof(line) - (size_t)o, ",0x%03X:%u", nd->pdo.p[k].cob, nd->pdo.p[k].n);
        break;
    }

    case GEN4_EVT_CHANNEL: {
        char ch[40];
        channel_text(nd, ch, sizeof(ch), ",");
        snprintf(line, sizeof(line), "C,%" PRIu32 ",%u,%s", ev->t_ms, nd->id, ch);
        break;
    }

    case GEN4_EVT_SEEN:
        return;                                      /* identification follows */

    case GEN4_EVT_IDENT: {
        const gen4_seen_t *s = ev->seen;
        snprintf(line, sizeof(line), "N,%" PRIu32 ",%u,%s,0x%08" PRIX32 ",0x%08" PRIX32 ",0x%08" PRIX32 ",%.*s",
                 ev->t_ms, ev->node_id, gen4_id_state_name(s->id_state), s->vendor, s->product, s->revision,
                 (int)sizeof(s->sw), s->sw);
        break;
    }

    case GEN4_EVT_EMCY: {
        const gen4_emcy_t *m = ev->emcy;
        bool gen4 = ev->seen && ev->seen->id_state == GEN4_ID_GEN4;
        const char *kind = m->kind == EMCY_FAULT_SET ? "SET" : m->kind == EMCY_FAULT_CLEARED ? "CLEAR" : "ALLCLEAR";
        const char *text = m->kind == EMCY_ALL_CLEARED ? "No faults"
                         : gen4 ? gen4_fault_message(m->fault_id) : "(not a Gen4)";
        snprintf(line, sizeof(line), "E,%" PRIu32 ",%u,%s,0x%04X,%s,0x%04X %s,%02X %02X %02X",
                 ev->t_ms, m->node, kind, m->fault_id, text, m->error_code,
                 canopen_error_class(m->error_code), m->data[0], m->data[1], m->data[2]);
        break;
    }

    case GEN4_EVT_FAULTS: {
        size_t slot = (size_t)(nd - g_bus.nodes);
        xSemaphoreTake(g_snap_lock, portMAX_DELAY);
        g_snap[slot].id = nd->id;
        g_snap[slot].valid = true;
        g_snap[slot].s = nd->faults;
        xSemaphoreGive(g_snap_lock);
        n = snprintf(line, sizeof(line), "F,%" PRIu32 ",%u,%u", ev->t_ms, nd->id, nd->faults.n);
        for (uint8_t i = 0; i < nd->faults.n && n < (int)sizeof(line) - 8; i++)
            n += snprintf(line + n, sizeof(line) - (size_t)n, ",0x%04X", nd->faults.id[i]);
        break;
    }

    case GEN4_EVT_MONITOR: {
        const monitor_t *m = &nd->mon;
        n = snprintf(line, sizeof(line), "M,%" PRIu32 ",%u", ev->t_ms, nd->id);
        for (size_t i = 0; i < MONITOR_MAX_SIGNALS && n < (int)sizeof(line) - 32; i++) {
            const monitor_item_t *p = &m->it[i];
            if (!p->used || !p->fresh) continue;
            if (p->err == SDO_OK)
                n += snprintf(line + n, sizeof(line) - (size_t)n, ",%s=%.5g", p->sig->key, (double)p->value);
            else
                n += snprintf(line + n, sizeof(line) - (size_t)n, ",%s=%s", p->sig->key,
                              p->state == MON_SIG_UNSUPPORTED ? "n/a"
                              : p->err == SDO_ERR_ABORT ? "abort" : p->err == SDO_ERR_TIMEOUT ? "timeout" : "err");
        }
        break;
    }
    default:
        return;
    }
    out_line(line);
}

/* --------------------------------------------------------------- can task */

/* BLE stays off after a charger-check wake-up (timer) until there is something to show:
 * thruster traffic, the charger, or a computer on USB. Any other start: on at once. */
static bool g_ble_on;

static void ble_start(uint32_t t, const char *why)
{
    if (g_ble_on) return;
    g_ble_on = true;
    static char name[32];
    store_ble_name(name, sizeof(name));             /* Gen4Link_<boat name>, or Gen4Link-XXXX */
    remote_init(name, (uint32_t)g_cfg.ble_passkey);
    char line[64];
    snprintf(line, sizeof(line), "Z,%" PRIu32 ",BLE ON,%s", t, why);
    out_line(line);
}

static void ble_check(uint32_t t)
{
    if (g_ble_on) return;
    tc_charger_t c;
    if (g_bus.t_rx_any) ble_start(t, "thruster bus");
    else if (bms_charger(&c)) ble_start(t, "charger");
    else if (power_usb_connected()) ble_start(t, "USB");
}

/* WiFi (the Batrium's UDP data) while there is someone or something to show it to: thruster
 * traffic, the charger heard, or an app connected; and a minute after. A charger check
 * (timer wake-up) that hears nothing: no WiFi, no BLE. Not while Native 2.0 on CAN A gives the
 * battery: the radio stays BLE's (and WiFi comes back by itself when CAN goes quiet). */
#define WIFI_HOLD_MS 60000u

static void wifi_check(uint32_t t)
{
    static uint32_t t_reason;
    tc_charger_t c;
    bool reason = (g_bus.t_rx_any && t - g_bus.t_rx_any < 3000u) || bms_charger(&c) || ble_link_paired_connections() > 0;
    if (reason) t_reason = t ? t : 1;
    /* not during a firmware update either: the radio is all Bluetooth's then */
    wifi_link_want(g_cfg.wifi_on && !bms_can_battery() && !ota_active() && t_reason && t - t_reason < WIFI_HOLD_MS);
}

/* Deep sleep when the thruster bus has been quiet for sleepidle s. Not while an app is
 * connected (unless sleepconn), nor in the first 5 min after power-up, nor while the charger is heard (charger check on: it
 * keeps reading a charging battery). After a battery-bus wake-up it stays awake at
 * least bmswake s; after a charger check (timer) with nothing heard, only chglisten s.
 *
 * Wake-up sources: the thruster bus always; the battery bus when it is quiet now
 * (bmswake > 0); otherwise the timer every chgcheck min, to listen for the charger (the
 * Batrium talks all the time, so its bus can't be the wake-up then). With the charger on
 * CAN B (chgbus 1) its own messages wake the T2 link on that bus: no timer wake-ups, and
 * awake as long as it talks (the T2 link commands it). */
#define COLD_AWAKE_MS (5u * 60u * 1000u)          /* awake after power-up (not after a wake-up) */

static void sleep_check(uint32_t t)
{
    if (!g_cfg.sleep_on || power_usb_connected() || ota_active()) return;
    if (!g_cfg.sleep_conn && ble_link_paired_connections() > 0) return;
    /* freshly powered: time to connect the app and set things up */
    if (g_wake == POWER_WAKE_COLD && t - g_t_boot < COLD_AWAKE_MS) return;
    tc_charger_t c;
    if ((g_cfg.chg_check_min || bms_charger_on_b()) && bms_charger(&c)) return;
    if (g_wake == POWER_WAKE_TIMER && !g_ble_on) {
        if (t - g_t_boot < g_cfg.chg_listen_s * 1000u) return;      /* charger check: nothing heard */
    } else {
        uint32_t idle_ms = g_cfg.sleep_idle_s * 1000u;
        uint32_t last = g_bus.t_rx_any ? g_bus.t_rx_any : g_t_boot;
        if (t - g_t_boot < idle_ms || t - last < idle_ms) return;
        if (g_t_activity && t - g_t_activity < idle_ms) return;   /* a client is configuring */
        if (g_wake == POWER_WAKE_CAN_A && t - g_t_boot < g_cfg.bms_wake_s * 1000u) return;
    }

    int a_gpio = g_cfg.bms_wake_s && !bms_bus_active(3000) ? SPICAN_INT_GPIO : -1;
    uint32_t check_s = bms_charger_on_b() ? 0 : g_cfg.chg_check_min * 60u;   /* charger on CAN B: it wakes us */
    uint32_t timer_s = a_gpio < 0 ? check_s : 0;
    char line[96];
    snprintf(line, sizeof(line), "Z,%" PRIu32 ",SLEEP,wake on CAN B%s%s", t, a_gpio >= 0 ? " + CAN A" : "",
             timer_s ? " + charger check" : "");
    out_line(line);
    remote_notify_event(GP_EV_SLEEP, 0);
    vTaskDelay(pdMS_TO_TICKS(300));                     /* let the out task and BLE send it */
    if (!bms_sleep(a_gpio >= 0)) {                      /* no CAN A controller: it can't wake us */
        a_gpio = -1;
        timer_s = check_s;
    }
    wifi_link_stop_now();
    can_twai_stop();
    power_deep_sleep(g_can.tx_gpio, g_can.rx_gpio, a_gpio, timer_s);
    /* only back here if sleep couldn't be set up */
    g_cfg.sleep_on = false;
    (void)can_twai_start(&g_can);
}

/* quiet: no thruster-bus transmissions while nobody receives the data (no BLE client,
 * no computer on USB); 5 s grace so a reconnecting app doesn't toggle it */
static void quiet_check(uint32_t t)
{
    static uint32_t t_listener;
    bool listener = ble_link_paired_connections() > 0 || power_usb_connected();
    if (listener || !t_listener) t_listener = t;
    bool want = g_cfg.quiet && !listener && t - t_listener >= 5000;
    if (want == g_quiet_now) return;
    g_quiet_now = want;
    gen4_bus_set_silent(&g_bus, want);
    char line[48];
    snprintf(line, sizeof(line), "Q,%" PRIu32 ",%s", t, want ? "QUIET" : "ACTIVE");
    out_line(line);
}


static void on_tx(const can_frame_t *f)
{
    busload_frame(&g_load, f, true, g_bus.can->now_ms(NULL));
}

static void can_task(void *arg)
{
    (void)arg;
    uint32_t t_service = 0, t_sleep = 0, t_quiet = 0, t_confirm = 0;
    for (;;) {
        can_frame_t f;
        if (can_twai_receive(&f, 2) == CAN_IF_OK) {
            uint32_t tr = g_bus.can->now_ms(NULL);
            busload_frame(&g_load, &f, false, tr);
            gen4_bus_on_frame(&g_bus, &f);
            if (f.ext) bms_on_bus_b_frame(&f);           /* the charger, when it is on CAN B */
            for (int i = 0; i < 32 && can_twai_receive(&f, 0) == CAN_IF_OK; i++) {
                busload_frame(&g_load, &f, false, tr);
                gen4_bus_on_frame(&g_bus, &f);
                if (f.ext) bms_on_bus_b_frame(&f);
            }
        }
        gen4_bus_tick(&g_bus);
        {
            can_frame_t c;                               /* the charger's command (charger on CAN B) */
            while (bms_charger_tx(&c)) if (can_twai_send_charger(&c) == CAN_IF_OK) busload_frame(&g_load, &c, true, g_bus.can->now_ms(NULL));
        }

        uint32_t t = g_bus.can->now_ms(NULL);
        busload_tick(&g_load, t);
        if (t - t_service >= 100 || can_twai_listening()) {
            t_service = t;
            can_twai_service();
        }
        if (t - t_sleep >= 1000) {
            t_sleep = t;
            sleep_check(t);
        }
        if (t - t_quiet >= 200) {
            t_quiet = t;
            quiet_check(t);
            ble_check(t);
            {   /* the 12 V charger: only while the TC charger is heard (the two are on shore power
                 * together); not during a firmware update (the radio is its). Calm: the thrusters'
                 * bus quiet as well (charging): more radio time for it */
                tc_charger_t c;
                bool thrusters = g_bus.t_rx_any && t - g_bus.t_rx_any < 3000u;
                bms_victron_tick(g_ble_on && !ota_active() && bms_charger(&c), !thrusters);
            }
            wifi_check(t);
        }
        if (!t_confirm && t - g_t_boot >= 30000) {     /* running fine for 30 s: keep this firmware */
            t_confirm = t;
            ota_confirm();
        }
    }
}

/* ------------------------------------------------------- console helpers */

static SemaphoreHandle_t g_done;
static volatile uint32_t g_seq;
static sdo_result_t      g_res;
static int               g_op_err;

static void sdo_done(void *user, const sdo_result_t *r)
{
    if ((uint32_t)(uintptr_t)user != g_seq) return;     /* answer to an abandoned command */
    g_res = *r;
    xSemaphoreGive(g_done);
}

static void op_done(void *user, int err)
{
    if ((uint32_t)(uintptr_t)user != g_seq) return;
    g_op_err = err;
    xSemaphoreGive(g_done);
}

static void *begin_cmd(void)
{
    g_seq++;
    (void)xSemaphoreTake(g_done, 0);                    /* clear a stale signal */
    return (void *)(uintptr_t)g_seq;
}

static bool wait_cmd(gen4_node_t *n)
{
    uint32_t ms = n->sdo.timeout_ms * 12 + 1000;
    if (xSemaphoreTake(g_done, pdMS_TO_TICKS(ms)) == pdTRUE) return true;
    g_seq++;                                            /* ignore a late callback */
    printf("no result within %" PRIu32 " ms\n", ms);
    return false;
}

/* a number 0..0xFFFFFFFF (decimal or 0x hex): no sign, nothing after it, nothing that wraps */
static bool parse_u32(const char *s, uint32_t *v)
{
    char *end;
    if (!s || !*s || *s == '-' || *s == '+' || *s == ' ') return false;
    errno = 0;
    unsigned long long x = strtoull(s, &end, 0);
    if (*end || errno || x > 0xFFFFFFFFull) return false;
    *v = (uint32_t)x;
    return true;
}

static void print_err(const char *what, int err, uint32_t abort_code)
{
    if (err == SDO_ERR_ABORT)
        printf("%s: Abort 0x%08" PRIX32 " - %s\n", what, abort_code, sdo_abort_text(abort_code));
    else
        printf("%s: %s\n", what, sdo_strerror(err));
}

/* node given as argument, or the "use" node */
static gen4_node_t *node_arg(const char *s)
{
    uint32_t id = g_use;
    if (s && !parse_u32(s, &id)) { printf("bad node id %s\n", s); return NULL; }
    gen4_node_t *n = gen4_bus_node(&g_bus, (uint8_t)id);
    if (!n) printf("node %" PRIu32 " not configured (node add <id>)\n", id);
    return n;
}

static gen4_node_t *use_node(void) { return node_arg(NULL); }

/* synchronous read for the console (waits in the console task only) */
static int console_read(gen4_node_t *n, uint16_t idx, uint8_t sub)
{
    void *tok = begin_cmd();
    int r = sdo_read(&n->sdo, idx, sub, GEN4_TAG_USER, sdo_done, tok);
    if (r != SDO_OK) { g_res.err = r; return r; }
    if (!wait_cmd(n)) { g_res.err = SDO_ERR_TIMEOUT; return SDO_ERR_TIMEOUT; }
    return g_res.err;
}

static void saved(void)
{
    if (app_cfg_save()) printf("saved\n");
    else printf("saving failed\n");
}

static void restart_soon(const char *why)
{
    printf("%s; restarting\n", why);
    app_restart();
}

/* apply a setting from the console and report */
static int set_and_report(uint8_t id, uint32_t v)
{
    uint8_t st = app_setting_set(id, v);
    const app_setting_t *s = app_setting(id);
    if (st == GP_E_RANGE) {
        if (id == GP_SET_CAN_KBIT) printf("bit rate: 20, 50, 100, 125, 250, 500, 800 or 1000 kbit/s\n");
        else printf("%s: %s%" PRIu32 "..%" PRIu32 "\n", s->cmd, s->zero_ok ? "0 or " : "", s->lo, s->hi);
        return 1;
    }
    if (st != GP_OK && st != GP_OK_RESTARTING) { printf("%s\n", gp_status_text(st)); return 1; }
    printf("saved\n");
    if (st == GP_OK_RESTARTING) restart_soon("takes effect after a restart");
    return 0;
}

/* timeout, alive, probe, ident, fails, retry, bootdelay: <cmd> [value] */
static int cmd_setting(int argc, char **argv)
{
    const app_setting_t *s = app_setting_by_cmd(argv[0]);
    if (!s) return 1;
    if (argc >= 2) {
        uint32_t v;
        if (!parse_u32(argv[1], &v)) { printf("usage: %s [value]\n", s->cmd); return 1; }
        if (set_and_report(s->id, v)) return 1;
    }
    printf("%s: %" PRIu32 "\n", s->what, app_setting_get(s->id));
    return 0;
}

/* ---------------------------------------------------------------- commands */

static int cmd_can(int argc, char **argv)
{
    uint32_t v;
    if (argc >= 2) {
        if (!parse_u32(argv[1], &v)) { printf("usage: can [kbit]\n"); return 1; }
        return set_and_report(GP_SET_CAN_KBIT, v);
    }
    char buf[192];
    can_twai_describe(buf, sizeof(buf));
    printf("%s\nTX GPIO %d, RX GPIO %d, %" PRIu32 " frames received\n", buf, g_can.tx_gpio, g_can.rx_gpio, g_bus.rx_frames);
    busload_t l = g_load;
    printf("bus load %u.%u %% (last s), %u.%u %% (10 s), peak %u.%u %%; our own share %u.%u %%  (busload: details)\n",
           busload_last_permille(&l) / 10, busload_last_permille(&l) % 10, busload_avg_permille(&l) / 10,
           busload_avg_permille(&l) % 10, l.peak_permille / 10, l.peak_permille % 10,
           busload_own_permille(&l) / 10, busload_own_permille(&l) % 10);
    return 0;
}

static const char *seen_how(uint8_t src)
{
    static char s[16];
    snprintf(s, sizeof(s), "%s%s%s", src & GEN4_SEEN_HEARTBEAT ? "hb " : "",
             src & GEN4_SEEN_EMCY ? "emcy " : "", src & GEN4_SEEN_SDO ? "sdo" : "");
    return s;
}

static int cmd_nodes(int argc, char **argv)
{
    (void)argc; (void)argv;
    uint32_t t = g_bus.can->now_ms(NULL);
    int shown = 0;
    printf("  id  heard     how            state        product     rev       software\n");
    for (uint8_t id = 1; id < 128; id++) {
        const gen4_seen_t *s = &g_bus.seen[id];
        gen4_node_t *n = gen4_bus_node(&g_bus, id);
        if (!s->seen && !n) continue;
        char ago[16];
        if (!s->seen) snprintf(ago, sizeof(ago), "never");
        else if (gen4_bus_alive(&g_bus, id)) snprintf(ago, sizeof(ago), "live");
        else snprintf(ago, sizeof(ago), "%" PRIu32 " s ago", (t - s->t_last) / 1000u);
        printf("%c %3u  %-9s %-14s %-12s 0x%08" PRIX32 "  0x%04" PRIX32 "    %.*s\n",
               n ? '*' : ' ', id, ago, seen_how(s->src), gen4_id_state_name(s->id_state),
               s->product, s->revision & 0xFFFFu, (int)sizeof(s->sw), s->sw);
        shown++;
    }
    if (!shown) printf("  nothing heard on the bus yet\n");
    printf("* = configured (node add <id>)\n");
    return 0;
}

static void print_node(gen4_node_t *n)
{
    const gen4_seen_t *s = &g_bus.seen[n->id];
    char ch[40];
    channel_text(n, ch, sizeof(ch), " ");
    printf("node %3u  %-8s %-11s SDO %s%s  %u signals%s  %u faults%s  "
           "%" PRIu32 " transfers, %" PRIu32 " failed%s\n",
           n->id, n->online ? "online" : "offline", gen4_id_state_name(s->id_state),
           ch, n->yielding ? " (waiting: other SDO client)" : "",
           (unsigned)monitor_count(&n->mon), n->mon.running ? "" : " (paused)",
           n->faults.n, n->faults_valid ? "" : " (not read yet)",
           n->sdo.transfers, n->sdo.failures, n->id == g_use ? "  <- use" : "");
}

static int cmd_node(int argc, char **argv)
{
    uint32_t id;
    if (argc >= 3 && strcmp(argv[1], "add") == 0) {
        for (int i = 2; i < argc; i++) {
            if (!parse_u32(argv[i], &id) || id < 1 || id > 127) { printf("node 1..127\n"); return 1; }
            if (!gen4_bus_add_node(&g_bus, (uint8_t)id)) { printf("no room for node %" PRIu32 "\n", id); return 1; }
            if (!g_use) g_use = (uint8_t)id;
        }
        saved();
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "del") == 0) {
        if (!parse_u32(argv[2], &id)) { printf("usage: node del <id>\n"); return 1; }
        gen4_bus_remove_node(&g_bus, (uint8_t)id);
        if (g_use == id) g_use = 0;
        saved();
        return 0;
    }
    for (int i = 0; i < GEN4_MAX_NODES; i++) {
        gen4_node_t *n = &g_bus.nodes[i];
        if (n->used && !n->remove_req) print_node(n);
    }
    return 0;
}

static int cmd_use(int argc, char **argv)
{
    if (argc >= 2) {
        gen4_node_t *n = node_arg(argv[1]);
        if (!n) return 1;
        g_use = n->id;
    }
    printf("using node %u\n", g_use);
    return 0;
}

static int cmd_status(int argc, char **argv)
{
    (void)argc;
    cmd_node(1, argv);
    for (size_t i = 0; i < N_SETTINGS; i++)
        printf("  %-10s %-8" PRIu32 " %s\n", s_settings[i].cmd, app_setting_get(s_settings[i].id), s_settings[i].what);
    printf("BLE: %s, %d client(s), passkey pairing\n", g_ble_on ? ble_link_name() : "off until there is traffic", ble_link_connections());
    uint32_t hold = gen4_bus_hold_left(&g_bus);
    if (hold) printf("boot delay: listening only, %" PRIu32 " ms left\n", hold);
    if (g_quiet_now) printf("quiet: nobody listens, nothing is sent on the thruster bus\n");
    char b[160];
    ota_describe(b, sizeof(b));
    printf("%s; %s\n", b, power_wake_name(g_wake));
    char k[17], h[17];
    hex8(k, s_key_digest); hex8(h, s_fw_sha);
    printf("signed with key %s%s, firmware sha256 %s...\n", k,
           s_key_digest[0] | s_key_digest[1] | s_key_digest[2] ? "..." : " (unsigned)", h);
    return cmd_can(1, argv);
}

static gen4_identify_op_t  g_ident;
static gen4_faultname_op_t g_fname;

static int cmd_info(int argc, char **argv)
{
    gen4_node_t *n = argc >= 2 ? node_arg(argv[1]) : use_node();
    if (!n) return 1;
    void *tok = begin_cmd();
    gen4_identify(&n->sdo, &g_ident, op_done, tok);
    if (!wait_cmd(n)) return 1;
    if (g_op_err != SDO_OK) { print_err("info", g_op_err, g_ident.op.abort_code); return 1; }
    static const char *lt[] = { "unknown", "gen4 (16-bit password)", "genus", "seed & key" };
    const gen4_info_t *in = &g_ident.info;
    printf("node %u\nproduct  0x%08" PRIX32 "  revision 0x%08" PRIX32 "  serial %" PRIu32 "\n",
           n->id, in->product_code, in->revision, in->serial);
    printf("software %s\nname     %s\nlogin    %s, access level %u\n",
           in->sw_version, in->device_name, lt[in->login_type], in->access_level);
    return 0;
}

static int cmd_read(int argc, char **argv)
{
    uint32_t idx, sub;
    if (argc != 3 || !parse_u32(argv[1], &idx) || !parse_u32(argv[2], &sub)) {
        printf("usage: read <idx> <sub>   (on the 'use' node)\n");
        return 1;
    }
    gen4_node_t *n = use_node();
    if (!n) return 1;
    int r = console_read(n, (uint16_t)idx, (uint8_t)sub);
    if (r != SDO_OK) { print_err("read", r, g_res.abort_code); return 1; }
    size_t len = g_res.len;
    printf("%u bytes:", (unsigned)len);
    for (size_t i = 0; i < len; i++) printf(" %02X", g_res.data[i]);
    printf("\n");
    int64_t u = 0, s = 0;
    if (len >= 1 && len <= 4 && sdo_result_int(&g_res, false, &u) == SDO_OK && sdo_result_int(&g_res, true, &s) == SDO_OK) {
        printf("= unsigned %lld  signed %lld\n", (long long)u, (long long)s);
    } else if (len > 4) {
        printf("= \"");
        for (size_t i = 0; i < len; i++) putchar(g_res.data[i] >= 32 && g_res.data[i] < 127 ? g_res.data[i] : '.');
        printf("\"\n");
    }
    return 0;
}

static int cmd_level(int argc, char **argv)
{
    gen4_node_t *n = argc >= 2 ? node_arg(argv[1]) : use_node();
    if (!n) return 1;
    int r = console_read(n, GEN4_OBJ_PASSWORD, 1);
    int64_t v = 0;
    if (r != SDO_OK || sdo_result_int(&g_res, false, &v) != SDO_OK) { print_err("level", r, g_res.abort_code); return 1; }
    printf("node %u access level %lld\n", n->id, (long long)v);
    return 0;
}

static int cmd_sig(int argc, char **argv)
{
    if (argc == 1) {
        for (size_t i = 0; i < gen4_signal_count; i++) {
            const gen4_signal_t *s = &gen4_signals[i];
            printf("%-12s %04X,%-3u %-6s %-6s %s\n", s->key, s->idx, s->sub,
                   s->unit, gen4_signal_group_name(s->group), s->name);
        }
        return 0;
    }
    const gen4_signal_t *s = gen4_signal_find(argv[1]);
    if (!s) { printf("unknown signal %s\n", argv[1]); return 1; }
    gen4_node_t *n = argc >= 3 ? node_arg(argv[2]) : use_node();
    if (!n) return 1;
    int r = console_read(n, s->idx, s->sub);
    int64_t raw = 0;
    if (r == SDO_OK) r = sdo_result_int(&g_res, s->is_signed, &raw);
    if (r != SDO_OK) { print_err(s->key, r, g_res.abort_code); return 1; }
    float v = (float)raw * gen4_signal_scale(s, g_bus.seen[n->id].revision);
    printf("node %u %s = %.5g %s  (raw %lld)\n", n->id, s->key, (double)v, s->unit, (long long)raw);
    return 0;
}

static const char *sig_state(const monitor_item_t *p)
{
    switch (p->state) {
    case MON_SIG_UNSUPPORTED: return "n/a";
    case MON_SIG_SUSPENDED:   return "suspended";
    default:                  return p->reads ? "ok" : "-";
    }
}

static int cmd_mon(int argc, char **argv)
{
    static const char *usage =
        "usage: mon <node> add <period ms> <key..> | mon <node> del <key..> | mon <node> clear\n"
        "       mon <node> list | mon start [node] | mon stop [node]   (pause, not saved)\n"
        "       mon reset [node]   poll afresh: retry n/a and suspended signals, clear counters\n";
    if (argc < 2) { printf("%s", usage); return 1; }

    /* mon start|stop [node]: all nodes when no node is given */
    if (strcmp(argv[1], "start") == 0 || strcmp(argv[1], "stop") == 0) {
        bool start = argv[1][2] == 'a';
        for (int i = 0; i < GEN4_MAX_NODES; i++) {
            gen4_node_t *n = &g_bus.nodes[i];
            if (!n->used || n->remove_req) continue;
            if (argc >= 3 && n != node_arg(argv[2])) continue;
            if (start) monitor_start(&n->mon); else monitor_stop(&n->mon);
        }
        return 0;
    }

    if (strcmp(argv[1], "reset") == 0) {
        for (int i = 0; i < GEN4_MAX_NODES; i++) {
            gen4_node_t *n = &g_bus.nodes[i];
            if (!n->used || n->remove_req) continue;
            if (argc >= 3 && n != node_arg(argv[2])) continue;
            gen4_node_reset_monitor(n);
            printf("node %u: polling afresh\n", n->id);
        }
        return 0;
    }

    gen4_node_t *n = node_arg(argv[1]);
    if (!n) return 1;
    monitor_t *m = &n->mon;
    const char *op = argc >= 3 ? argv[2] : "list";

    if (strcmp(op, "add") == 0) {
        uint32_t ms;
        if (argc < 5 || !parse_u32(argv[3], &ms) || ms < 5) { printf("%s", usage); return 1; }
        int rc = 0;
        for (int i = 4; i < argc; i++) {
            const gen4_signal_t *s = gen4_signal_find(argv[i]);
            if (!s) { printf("unknown signal %s\n", argv[i]); rc = 1; continue; }
            if (monitor_add(m, s, ms) != 0) { printf("%s: no room\n", argv[i]); rc = 1; }
        }
        saved();
        return rc;
    }
    if (strcmp(op, "del") == 0) {
        for (int i = 3; i < argc; i++) {
            const gen4_signal_t *s = gen4_signal_find(argv[i]);
            if (!s || monitor_remove(m, s) != 0) printf("%s: not selected\n", argv[i]);
        }
        saved();
        return 0;
    }
    if (strcmp(op, "clear") == 0) { monitor_clear(m); saved(); return 0; }
    if (strcmp(op, "list") == 0) {
        printf("node %u: %s, %s, %u signals%s\n", n->id, n->online ? "online" : "offline",
               m->running ? "polling" : "paused", (unsigned)monitor_count(m),
               m->view ? "  (a client's view is active: polling its own set, marked 'view')" : "");
        for (size_t i = 0; i < MONITOR_MAX_SIGNALS; i++) {
            const monitor_item_t *p = &m->it[i];
            if (!p->used) continue;
            printf("  %-12s every %5" PRIu32 " ms%s  %-9s %6" PRIu32 " reads  %4" PRIu32 " late %7" PRIu32 " PDO  last %.5g %s\n",
                   p->sig->key, p->period_ms ? p->period_ms : p->view_ms, p->period_ms ? "     " : " view",
                   sig_state(p), p->reads, p->late, p->pdo, (double)p->value, p->sig->unit);
        }
        return 0;
    }
    printf("%s", usage);
    return 1;
}

static void print_fault(uint16_t id)
{
    const gen4_fault_info_t *f = gen4_fault_find(id);
    if (!f) { printf("    0x%04X  (not in the fault table; try: fault 0x%04X ctrl)\n", id, id); return; }
    printf("    0x%04X  %s  level %u  %s\n", id, f->display, f->level, f->message);
}

static int cmd_faults(int argc, char **argv)
{
    if (argc >= 3) {                                    /* faults <node> read | resync <ms> */
        gen4_node_t *n = node_arg(argv[1]);
        if (!n) return 1;
        if (strcmp(argv[2], "read") == 0) {
            gen4_node_refresh_faults(n);
            printf("reading 0x5300 of node %u; the result follows as an F line\n", n->id);
            return 0;
        }
        uint32_t ms;
        if (strcmp(argv[2], "resync") == 0 && argc >= 4 && parse_u32(argv[3], &ms)) {
            if (ms != 0 && ms < 1000) { printf("resync: 0 (off) or >= 1000 ms\n"); return 1; }
            n->fault_resync_ms = ms;
            printf("node %u: fault list re-read %s\n", n->id, ms ? "periodically" : "only on (re)connect");
            saved();
            return 0;
        }
        printf("usage: faults [node] | faults <node> read | faults <node> resync <ms, 0 = off>\n");
        return 1;
    }
    uint32_t only = 0;
    if (argc == 2 && !parse_u32(argv[1], &only)) { printf("bad node id\n"); return 1; }
    xSemaphoreTake(g_snap_lock, portMAX_DELAY);
    for (int i = 0; i < GEN4_MAX_NODES; i++) {
        gen4_node_t *n = &g_bus.nodes[i];
        if (!n->used || n->remove_req || (only && n->id != only)) continue;
        if (!g_snap[i].valid || g_snap[i].id != n->id) { printf("node %u: fault list not read yet\n", n->id); continue; }
        printf("node %u: %u active fault(s)%s\n", n->id, g_snap[i].s.n, g_snap[i].s.overflow ? " (list full)" : "");
        for (uint8_t k = 0; k < g_snap[i].s.n; k++) print_fault(g_snap[i].s.id[k]);
    }
    xSemaphoreGive(g_snap_lock);
    return 0;
}

static int cmd_fault(int argc, char **argv)
{
    uint32_t id;
    if (argc < 2 || !parse_u32(argv[1], &id) || id > 0xFFFF) { printf("usage: fault <id> [ctrl]\n"); return 1; }
    const gen4_fault_info_t *f = gen4_fault_find((uint16_t)id);
    if (f) {
        printf("0x%04X  %s  level %u\n  %s\n  cause:  %s\n  action: %s\n",
               f->id, f->display, f->level, f->message, f->cause, f->action);
    } else {
        printf("0x%04X not in the fault table\n", (unsigned)id);
    }
    if (argc >= 3 && strcmp(argv[2], "ctrl") == 0) {
        gen4_node_t *n = use_node();
        if (!n) return 1;
        void *tok = begin_cmd();
        gen4_fault_name_read(&n->sdo, &g_fname, (uint16_t)id, op_done, tok);
        if (!wait_cmd(n)) return 1;
        if (g_op_err != SDO_OK) { print_err("controller name", g_op_err, g_fname.op.abort_code); return 1; }
        printf("  node %u says: %s\n", n->id, g_fname.name);
    }
    return 0;
}

static int cmd_sdo(int argc, char **argv)
{
    static const char *usage =
        "usage: sdo <node>                                  show channel\n"
        "       sdo <node> auto                             find the node's own server again (normal)\n"
        "       sdo <node> default                         use the default server (0x600/0x580 + node)\n"
        "       sdo <node> use <req> <resp>                 use an already configured channel\n"
        "(the T2 link doesn't configure a controller's SDO servers: it writes nothing but the fault-list index)\n";
    if (argc < 2) { printf("%s", usage); return 1; }
    gen4_node_t *n = node_arg(argv[1]);
    if (!n) return 1;
    if (argc == 2) { print_node(n); return 0; }

    uint32_t srv = 0, req = 0, resp = 0;
    if (strcmp(argv[2], "auto") == 0) {
        gen4_node_auto_channel(n);
        printf("node %u: identifying again to find its SDO server\n", n->id);
        return 0;
    }
    if (strcmp(argv[2], "default") == 0) {
        gen4_node_default_channel(n);
        return 0;
    }
    if (strcmp(argv[2], "use") == 0 && argc == 5 && parse_u32(argv[3], &req) && parse_u32(argv[4], &resp) &&
        req <= 0x7FF && resp <= 0x7FF) {
        gen4_node_set_sdo_channel(n, (uint16_t)req, (uint16_t)resp);
        return 0;
    }
    printf("%s", usage);
    return 1;
}

/* A numeric setting: show it, or check the range, set it and save. 0 is allowed
 * as well when zero_ok. Returns the console exit code; *v holds the value. */
static int setting(int argc, char **argv, uint32_t *v, uint32_t lo, uint32_t hi, bool zero_ok, const char *what)
{
    uint32_t x;
    if (argc >= 2) {
        if (!parse_u32(argv[1], &x) || ((x < lo || x > hi) && !(zero_ok && x == 0))) {
            printf("%s: %s%" PRIu32 "..%" PRIu32 "\n", argv[0], zero_ok ? "0 or " : "", lo, hi);
            return 1;
        }
        *v = x;
    }
    printf("%s: %" PRIu32 "\n", what, *v);
    return 0;
}

static int cmd_faultlist(int argc, char **argv)
{
    if (argc >= 2) {
        bool on = strcmp(argv[1], "on") == 0;
        if (!on && strcmp(argv[1], "off") != 0) { printf("usage: faultlist [on|off]\n"); return 1; }
        if (set_and_report(GP_SET_FAULTLIST, on ? 1 : 0)) return 1;
    }
    printf("active-fault list read when a node comes online: %s\n", g_bus.fault_list_auto
           ? "on (writes the list index 0x5300,2)" : "off (EMCY only, nothing is written)");
    return 0;
}

static int cmd_sleep(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        uint32_t s;
        int rc;
        if (strcmp(argv[i], "on") == 0) rc = set_and_report(GP_SET_SLEEP_ON, 1);
        else if (strcmp(argv[i], "off") == 0) rc = set_and_report(GP_SET_SLEEP_ON, 0);
        else if (parse_u32(argv[i], &s)) rc = set_and_report(GP_SET_SLEEP_IDLE_S, s);
        else { printf("usage: sleep [on|off] [seconds of silent bus]\n"); return 1; }
        if (rc) return 1;
    }
    printf("deep sleep %s, after %" PRIu32 " s without a thruster-bus frame%s%s\n", g_cfg.sleep_on ? "on" : "off",
           g_cfg.sleep_idle_s, power_usb_connected() ? " (never while USB is connected)" : "",
           g_cfg.sleep_conn ? "" : "; not while an app is connected");
    if (bms_charger_on_b())
        printf("charger on CAN B: its messages wake the T2 link, no charger-check wake-ups; awake while it is heard\n");
    else if (g_cfg.chg_check_min)
        printf("charger check: asleep, wake every %" PRIu32 " min and listen %" PRIu32 " s; awake while the charger is heard\n",
               g_cfg.chg_check_min, g_cfg.chg_listen_s);
    else printf("charger check off (chgcheck 0)\n");
    printf("battery bus wakes it when it was quiet at sleep: %s\n", g_cfg.bms_wake_s ? "yes (bmswake)" : "no");
    return 0;
}

static int cmd_busload(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "reset") == 0) { busload_reset_peak(&g_load); printf("peak reset\n"); return 0; }
    busload_t l = g_load;                              /* a copy: counted by the CAN task */
    printf("thruster bus, %" PRIu32 " kbit/s, %" PRIu32 " s measured\n", g_can.bitrate_kbit, l.seconds);
    printf("  total      %5u.%u %% (10 s)  %5u.%u %% (last s)  peak %u.%u %%\n",
           busload_avg_permille(&l) / 10, busload_avg_permille(&l) % 10,
           busload_last_permille(&l) / 10, busload_last_permille(&l) % 10, l.peak_permille / 10, l.peak_permille % 10);
    for (uint8_t c = 0; c < BL_CATS; c++) {
        uint16_t p = busload_cat_permille(&l, c);
        printf("  %-13s %4u.%u %%   %5" PRIu32 " frames/s\n", busload_category_name(c), p / 10, p % 10, l.last.cat[c].frames);
    }
    uint16_t o = busload_own_permille(&l);
    printf("  this device %4u.%u %%   %5" PRIu32 " frames/s  (SDO requests and probes; included above)\n",
           o / 10, o % 10, l.last.own.frames);
    printf("Estimate from frame lengths (stuff bits assumed ~20 %% of the stuffable bits). busload reset: clear the peak.\n");
    return 0;
}

static void print_charger(void)
{
    tc_charger_t c;
    bool on = bms_charger(&c);
    uint32_t t = g_bus.can->now_ms(NULL);
    if (!c.status_frames && !c.cmd_frames) { printf("charger  not heard (TC 0x18FF50E5 / 0x1806E5F4)\n"); return; }
    if (c.status_frames)
        printf("charger  %s%.1f V  %.1f A, status 0x%02X%s%s%s%s%s (%" PRIu32 " ms ago)\n", on ? "" : "(old) ",
               (double)c.out_v, (double)c.out_a, c.status, (c.status & TC_S_HW_FAIL) ? " hardware-failure" : "",
               (c.status & TC_S_OVERTEMP) ? " over-temperature" : "", (c.status & TC_S_INPUT) ? " input-voltage" : "",
               (c.status & TC_S_NO_BATT) ? " no-battery" : "", (c.status & TC_S_COMM) ? " no-BMS-command" : "",
               t - c.t_status_ms);
    if (c.cmd_frames)
        printf("BMS->chg max %.1f V  %.1f A, %s (%" PRIu32 " ms ago)\n", (double)c.max_v, (double)c.max_a,
               c.control ? "stop" : "charge", t - c.t_cmd_ms);
}

static void print_chgctl(void)
{
    static const char *why[] = { "", "no Batrium flags / command", "Batrium: charging off", "voltage / current not set",
                                 "Batrium's command: stop" };
    chgctl_t k;
    bms_chgctl(&k);
    if (!bms_charger_on_b()) {
        printf("charger on CAN A (Elcon profile): not commanded; spoof %s", g_cfg.chg_spoof ? "on" : "off (setting spoof)");
        if (g_cfg.chg_spoof)
            printf(": %u per burst, %u s pause, %u bursts; Batrium %s; %s, burst %u of %u, %" PRIu32 " sent",
                   g_cfg.chg_spoof_n, g_cfg.chg_spoof_pause_s, g_cfg.chg_spoof_tries,
                   k.from_batrium ? (k.allowed ? "says charge" : "says stop") : "command not heard",
                   k.spoofing ? "SPOOFING" : k.pausing ? "pausing" : "idle", k.bursts, g_cfg.chg_spoof_tries, k.sent_spoof);
        printf("\n");
        return;
    }
    printf("charger control (charger on CAN B): %s%s%s, command %.1f V %.1f A%s\n", k.on ? "CHARGE" : "STOP",
           k.low ? ", low current" : "", k.spoofing ? ", spoofing" : k.pausing ? ", spoof paused" : "",
           (double)k.cmd_v, (double)k.cmd_a, k.from_batrium ? " (Batrium's)" : " (settings)");
    printf("  Batrium charge flags %u (on values 0x%02X): charging %s; sent %" PRIu32 " commands, %" PRIu32 " spoofs, %" PRIu32 " forwarded\n",
           k.charge_flags, g_cfg.chg_on_values, k.allowed ? "allowed" : "not allowed", k.sent_b, k.sent_spoof, k.sent_fwd);
    if (k.why && k.why < 5) printf("  not charging: %s\n", why[k.why]);
}

static int cmd_chgtest(int argc, char **argv)
{
    uint32_t s = 30;
    if (argc >= 2 && !parse_u32(argv[1], &s)) { printf("usage: chgtest [seconds, 0 = stop]\n"); return 1; }
    char why[48] = "";
    uint8_t st = bms_charger_test(s, why, sizeof(why));
    if (st != GP_OK) printf("not started: %s\n", why);
    else printf(s ? "spoof test: the made-up charger status on CAN A for %" PRIu32 " s\n" : "spoof test stopped\n",
                s > CHGCTL_TEST_MAX_S ? CHGCTL_TEST_MAX_S : s);
    return st == GP_OK ? 0 : 1;
}

static int cmd_pdo(int argc, char **argv)
{
    if (argc >= 2) {
        bool on = strcmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0;
        if (!on && strcmp(argv[1], "off") != 0 && strcmp(argv[1], "0") != 0) { printf("pdo [on|off]\n"); return 1; }
        if (app_setting_set(GP_SET_PDO, on) != GP_OK) { printf("not saved\n"); return 1; }
    }
    printf("PDOs %s (setting pdo)\n", g_bus.use_pdo ? "used: TPDO set-ups are read when a controller comes online; "
           "values from PDOs that arrive are not polled" : "not used");
    uint32_t t = g_bus.can->now_ms(NULL);
    for (int i = 0; i < GEN4_MAX_NODES; i++) {
        gen4_node_t *n = &g_bus.nodes[i];
        if (!n->used) continue;
        static const char *st[] = { "set-up not read yet", "reading the set-up", "set-up read", "set-up not readable" };
        printf("node %u: %s, %u enabled TPDO(s), %" PRIu32 " frames used; frames per default COB-ID:", n->id,
               st[n->pdo.state & 3], n->pdo.n, n->pdo.frames);
        for (uint8_t k = 0; k < GEN4_PDO_DEFAULT; k++)
            printf(" 0x%03X: %" PRIu32, (unsigned)(0x180u + 0x100u * k + n->id), n->pdo.heard[k]);
        printf("\n");
        for (uint8_t k = 0; k < n->pdo.n; k++) {
            const gen4_pdo_t *p = &n->pdo.p[k];
            printf("  TPDO%u 0x%03X  type %3u  inhibit %u.%u ms  timer %4u ms  seen %" PRIu32 "x, every %" PRIu32 " ms%s\n",
                   p->num + 1, p->cob, p->type, p->inhibit_100us / 10, p->inhibit_100us % 10,
                   p->event_ms, p->rx, p->interval_ms, p->rx && t - p->t_last > 3000 ? " (not lately)" : "");
            for (uint8_t e = 0; e < p->n; e++) {
                const char *key = "";
                for (size_t g = 0; g < gen4_signal_count; g++)
                    if (gen4_signals[g].idx == p->e[e].idx && gen4_signals[g].sub == p->e[e].sub) key = gen4_signals[g].key;
                printf("    %04X,%-3u %2u bits  %s\n", p->e[e].idx, p->e[e].sub, p->e[e].bits, key);
            }
        }
    }
    return 0;
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc >= 2 && (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "off") == 0)) {
        uint8_t st = app_setting_set(GP_SET_WIFI, strcmp(argv[1], "on") == 0);
        printf("%s\n", st == GP_OK ? "saved" : "not saved");
        return st == GP_OK ? 0 : 1;
    }
    if (argc >= 4 && strcmp(argv[1], "add") == 0) {
        int slot = atoi(argv[2]) - 1;
        const char *pass = argc >= 5 ? argv[4] : "";
        if (slot < 0 || slot >= WIFI_NETS) { printf("slot 1..%d\n", WIFI_NETS); return 1; }
        if (!wifi_link_net_set(slot, argv[3], pass)) {
            printf("not saved: SSID 1..%d characters, password empty (open network) or 8..%d\n", WIFI_SSID_MAX, WIFI_PASS_MAX);
            return 1;
        }
        printf("network %d: %s saved%s\n", slot + 1, argv[3], pass[0] ? "" : " (open, no password)");
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "del") == 0) {
        int slot = atoi(argv[2]) - 1;
        if (slot < 0 || slot >= WIFI_NETS || !wifi_link_net_del(slot)) { printf("slot 1..%d\n", WIFI_NETS); return 1; }
        printf("network %d deleted\n", slot + 1);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "drop") == 0) { wifi_link_drop(); printf("connection broken (test): it joins again by itself\n"); return 0; }
    if (argc >= 3 && strcmp(argv[1], "pkt") == 0) {
        uint32_t want;
        if (!parse_u32(argv[2], &want)) { printf("usage: wifi pkt <type, e.g. 0x3E33>\n"); return 1; }
        static wifi_type_t ty[WIFI_TYPES_MAX];
        size_t n = wifi_link_types(ty, WIFI_TYPES_MAX);
        for (size_t i = 0; i < n; i++) {
            if (ty[i].type != want) continue;
            size_t len = ty[i].len < WIFI_TYPE_KEEP ? ty[i].len : WIFI_TYPE_KEEP;
            printf("0x%04X, %u bytes:\n", ty[i].type, ty[i].len);
            for (size_t k = 0; k < len; k++) printf("%s%02X%s", k % 16 == 0 ? (k ? "\n" : "") : "", ty[i].data[k], k % 16 == 15 ? "" : " ");
            printf("\n");
            return 0;
        }
        printf("not heard\n");
        return 1;
    }
    if (argc >= 2 && strcmp(argv[1], "pkts") == 0) {
        if (argc >= 3 && strcmp(argv[2], "reset") == 0) { wifi_link_types_reset(); printf("cleared\n"); return 0; }
        static wifi_type_t ty[WIFI_TYPES_MAX];
        size_t n = wifi_link_types(ty, WIFI_TYPES_MAX);
        uint32_t t = (uint32_t)(esp_timer_get_time() / 1000);
        printf("%u WatchMon message types\n", (unsigned)n);
        for (size_t i = 0; i < n; i++) {
            const wifi_type_t *e = &ty[i];
            const char *name = e->type == BAT_UDP_RAPID ? " rapid (decoded)" : e->type == BAT_UDP_FAST_V4 ? " fast v4 (Ah decoded)"
                             : e->type == BAT_UDP_DISCO ? " discovery (decoded)" : "";
            printf("0x%04X  %3u bytes  n %-6" PRIu32 " every %5" PRIu32 " ms  last %" PRIu32 " ms ago%s\n", e->type, e->len, e->count,
                   e->count > 1 ? (e->t_last_ms - e->t_first_ms) / (e->count - 1) : 0, t - e->t_last_ms, name);
        }
        return 0;
    }
    if (argc >= 2) { printf("usage: wifi | wifi on|off | wifi add <1-3> <ssid> [password] | wifi del <1-3> | wifi pkts [reset] | wifi pkt <type>\n"); return 1; }
    wifi_link_state_t s;
    wifi_link_state(&s);
    printf("WiFi (Batrium UDP, LAN only, receive only): setting %s; %s, %s\n", g_cfg.wifi_on ? "on (thrusters, charger or app)" : "off",
           s.wanted ? "wanted now" : "not wanted now (no thrusters, charger or app)", s.running ? "running" : "off");
    if (s.connected)
        printf("connected to %s, %d dBm, " IPSTR " / " IPSTR "\n", s.ssid, s.rssi, IP2STR((esp_ip4_addr_t *)&s.ip),
               IP2STR((esp_ip4_addr_t *)&s.netmask));
    else if (s.running && s.why) printf("not connected: %s\n", s.why);
    printf("UDP: %" PRIu32 " packets, %" PRIu32 " decoded, %" PRIu32 " not a WatchMon's, %" PRIu32 " from outside the LAN (dropped); %" PRIu32 " connects\n",
           s.packets, s.decoded, s.other, s.foreign, s.connects);
    printf("memory: internal %u free (largest block %u), PSRAM %u of %u free\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
    for (int i = 0; i < WIFI_NETS; i++) {
        char ssid[WIFI_SSID_MAX + 1];
        bool pw = false;
        if (wifi_link_net_get(i, ssid, &pw)) printf("network %d: %s%s\n", i + 1, ssid, pw ? "" : " (open)");
        else printf("network %d: -\n", i + 1);
    }
    return 0;
}

static int cmd_bms_ids(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[2], "reset") == 0) { bms_ids_reset(); printf("ID table cleared\n"); return 0; }
    static bms_id_t ids[BMS_IDS_MAX];
    uint32_t lost;
    size_t n = bms_ids(ids, BMS_IDS_MAX, &lost);
    uint32_t t = (uint32_t)(esp_timer_get_time() / 1000);
    printf("%u IDs on the battery bus (CAN A)%s\n", (unsigned)n, lost ? ", table full" : "");
    for (size_t i = 0; i < n; i++) {
        const bms_id_t *e = &ids[i];
        uint32_t span = e->t_last_ms - e->t_first_ms;
        printf(e->ext ? "%08" PRIX32 " " : "     %03" PRIX32 " ", e->id);
        printf("%s%u  ", e->rtr ? "RTR " : "", e->dlc);
        for (int k = 0; k < 8; k++) { if (k < e->dlc) printf("%02X ", e->data[k]); else printf("   "); }
        printf(" n %-7" PRIu32 " every %5" PRIu32 " ms  last %" PRIu32 " ms ago\n", e->count,
               e->count > 1 ? span / (e->count - 1) : 0, t - e->t_last_ms);
    }
    if (lost) printf("%" PRIu32 " frames of further IDs not listed\n", lost);
    return 0;
}

static int cmd_bms(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "ids") == 0) return cmd_bms_ids(argc, argv);
    batrium_t b;
    bool present = bms_snapshot(&b);
    printf("battery CAN (CAN A, %s) %" PRIu32 " kbit/s, protocol %s", spican_chip_name(), g_cfg.bms_kbit, batrium_proto_name(b.proto));
    if (b.proto == BAT_PROTO_NATIVE2) printf(", base 0x%08" PRIX32 "%s%s", b.base,
                                          b.base_fmt == BAT_FMT_STD ? " standard IDs" : b.base_fmt == BAT_FMT_EXT ? " extended IDs" : "",
                                          b.base_auto ? " (detected)" : "");
    else if (b.proto == BAT_PROTO_UNKNOWN && g_cfg.bms_base == 0) printf(" (detecting)");
    printf(", %" PRIu32 " Batrium frames (%" PRIu32 " on the bus), %" PRIu32 " overflows, REC %u\n", b.frames,
           bms_bus_frames(), spican_overflows(), spican_rx_errors());
    print_charger();
    print_chgctl();
    {
        victron_ac_t v;
        uint32_t age;
        bool any = false;
        for (int i = 0; i < 16; i++) any |= g_cfg.vic_key[i] != 0;
        if (!any) printf("12 V charger (Victron): no key set (setting vickey0..3, or victron <hex> in the configuration)\n");
        else if (bms_victron(&v, &age))
            printf("12 V charger (Victron, model 0x%04X): %s, error %u, %.2f V %.1f A, %.0f degC, %" PRIu32 " ms ago\n",
                   v.model, victron_state_name(v.state), v.error, (double)v.v[0], (double)v.a[0], (double)v.temp_c, age);
        else printf("12 V charger (Victron): not heard (listens only while the TC charger is on)\n");
    }
    if (!present) { printf("no Batrium heard%s\n", b.frames ? " recently" : ""); return 0; }
    printf("pack     %.1f V  %.1f A (+ = charge)  %.0f W\n", (double)b.voltage, (double)b.current,
           (double)(b.voltage * b.current));
    printf("state    SoC %.2f %%", (double)b.soc);
    if (b.have2 & BAT_HAVE2_SOH) printf("  SoH %.2f %%", (double)b.soh);
    if (b.have2 & BAT_HAVE2_CAPACITY) printf("  %.1f / %.1f Ah", (double)b.remaining_ah, (double)b.nominal_ah);
    printf("\n");
    printf("cells    %u..%u mV (avg %u; #%u / #%u)  %u in bypass\n", b.cell_min_mv, b.cell_max_mv, b.cell_avg_mv,
           b.cell_min_no, b.cell_max_no, b.bypass);
    printf("temps    %d..%d degC (avg %d; #%u / #%u)\n", b.temp_min, b.temp_max, b.temp_avg, b.temp_min_no, b.temp_max_no);
    printf("flags    critical 0x%02X charge 0x%02X discharge 0x%02X heat 0x%02X cool 0x%02X balance 0x%02X\n",
           b.flags[0], b.flags[1], b.flags[2], b.flags[3], b.flags[4], b.flags[5]);
    printf("device   hw %u fw %u serial %" PRIu32 "\n", b.hw_version, b.fw_version, b.serial);
    return 0;
}

static int cmd_ble(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "pin") == 0) {
        char *end;
        unsigned long v = strtoul(argv[2], &end, 10);
        if (*end || strlen(argv[2]) != 6) { printf("usage: ble pin <6 digits>\n"); return 1; }
        g_cfg.ble_passkey = (int32_t)v;
        if (!app_cfg_save()) { printf("saving failed\n"); return 1; }
        restart_soon("passkey saved (pairings are forgotten)");
    }
    if (argc >= 3 && strcmp(argv[1], "lock") == 0) {           /* only here, over USB: not a BLE setting */
        bool on = strcmp(argv[2], "on") == 0;
        if (!on && strcmp(argv[2], "off") != 0) { printf("usage: ble lock on|off\n"); return 1; }
        g_cfg.ble_lock = on;
        if (!app_cfg_save()) { printf("saving failed\n"); return 1; }
    }
    printf("BLE: %s, %d client(s) connected, pairing with passkey required\n",
           g_ble_on ? ble_link_name() : "off until there is traffic", ble_link_connections());
    if (g_ble_on) {
        int fails; uint32_t locked;
        ble_link_pairing(&fails, &locked);
        if (locked) printf("pairing refused for another %" PRIu32 " s after 3 wrong passkeys (a restart clears it)\n", locked);
        else if (fails) printf("%d wrong passkey(s) in a row (3 lock pairing for 10 min)\n", fails);
    }
    printf("lock: %s\n", g_cfg.ble_lock ? "ON: CAN bit rates, Batrium address, charger and sleep settings, PIN and boat name only over USB"
                                         : "off: every setting can be changed over BLE (a client can lock; only USB unlocks)");
    printf("usage: ble pin <6 digits>   (saved, restarts, forgets all pairings)\n"
           "       ble lock on|off      (saved; buses, charger, sleep, PIN and boat name over USB only)\n");
    return 0;
}

static int cmd_config(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "reset") == 0) {
        nvs_handle_t h;
        if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
            (void)nvs_erase_key(h, NVS_KEY);
            (void)nvs_commit(h);
            nvs_close(h);
        }
        restart_soon("configuration erased");
    }
    if (argc >= 2 && strcmp(argv[1], "save") == 0) { saved(); return 0; }
    xSemaphoreTake(g_cfg_lock, portMAX_DELAY);
    gen4_cfg_from_bus(&g_cfg, &g_bus);
    if (gen4_cfg_to_text(&g_cfg, g_cfg_text, sizeof(g_cfg_text))) printf("%s", g_cfg_text);
    else printf("too large\n");
    xSemaphoreGive(g_cfg_lock);
    return 0;
}

static void register_commands(void)
{
    static const esp_console_cmd_t cmds[] = {
        { .command = "nodes",   .help = "nodes heard on the bus: Gen4 or not, product, software",       .func = cmd_nodes },
        { .command = "node",    .help = "node | node add <id..> | node del <id>   (configured nodes, saved)", .func = cmd_node },
        { .command = "mon",     .help = "mon <node> add <ms> <key..> | del | clear | list ; mon start|stop|reset [node]", .func = cmd_mon },
        { .command = "sig",     .help = "sig [key [node]]: list signals / read one",                    .func = cmd_sig },
        { .command = "can",     .help = "can [kbit]: show / set the bit rate (saved, restarts)",        .func = cmd_can },
        { .command = "sleep",   .help = "sleep [on|off] [s]: deep sleep after s of a silent bus (saved)", .func = cmd_sleep },
        { .command = "faultlist", .help = "faultlist [on|off]: read 0x5300 when a node comes online (saved)", .func = cmd_faultlist },
        { .command = "pdo",     .help = "pdo [on|off]: the controllers' transmit PDOs (read, seen) / use them (saved)", .func = cmd_pdo },
        { .command = "busload", .help = "busload [reset]: thruster bus load per kind of traffic",         .func = cmd_busload },
        { .command = "bms",     .help = "bms | bms ids [reset]: battery bus: Batrium and charger state / every ID heard on it",                    .func = cmd_bms },
        { .command = "wifi",    .help = "wifi | wifi on|off | wifi add <1-3> <ssid> [password] | wifi del <1-3> | wifi pkts [reset] | wifi pkt <type>: WiFi for the Batrium's UDP data (networks saved, USB only)", .func = cmd_wifi },
        { .command = "chgtest", .help = "chgtest [s]: spoof test, the made-up charger status on CAN A (0 = stop)", .func = cmd_chgtest },
        { .command = "ble",     .help = "ble | ble pin <6 digits> | ble lock on|off: BLE state / pairing passkey (saved, restarts) / bus and charger settings over USB only", .func = cmd_ble },
        { .command = "config",  .help = "config | config save | config reset",                         .func = cmd_config },
        { .command = "status",  .help = "nodes, settings and CAN state",                                .func = cmd_status },
        { .command = "use",     .help = "use <node>: node for read, level, fault ctrl",      .func = cmd_use },
        { .command = "info",    .help = "info [node]: identify",                                        .func = cmd_info },
        { .command = "read",    .help = "read <idx> <sub>",                                             .func = cmd_read },
        { .command = "level",   .help = "level [node]: access level",                                   .func = cmd_level },
        { .command = "faults",  .help = "faults [node] | faults <node> read | faults <node> resync <ms>", .func = cmd_faults },
        { .command = "fault",   .help = "fault <id> [ctrl]: describe a fault",                          .func = cmd_fault },
        { .command = "sdo",     .help = "sdo <node> [auto | default | use <req> <resp> | setup <srv> <req> <resp> | off <srv>]", .func = cmd_sdo },
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }
    /* plain numeric settings: <cmd> [value], from the settings table */
    static char help[N_SETTINGS][96];
    for (size_t i = 0; i < N_SETTINGS; i++) {
        const app_setting_t *st = &s_settings[i];
        if (st->id == GP_SET_CAN_KBIT || st->id == GP_SET_FAULTLIST || st->id == GP_SET_SLEEP_ON ||
            st->id == GP_SET_SLEEP_IDLE_S || st->id == GP_SET_PDO || st->id == GP_SET_WIFI) continue;                 /* own commands above */
        snprintf(help[i], sizeof(help[i]), "%s [value]: %s (saved)", st->cmd, st->what);
        esp_console_cmd_t c = { .command = st->cmd, .help = help[i], .func = cmd_setting };
        ESP_ERROR_CHECK(esp_console_cmd_register(&c));
    }
    ESP_ERROR_CHECK(esp_console_register_help_command());
}

/* ------------------------------------------------------------------- main */

void app_main(void)
{
    g_wake = power_boot(CONFIG_GEN4_CAN_TX_GPIO, CONFIG_GEN4_CAN_RX_GPIO, SPICAN_INT_GPIO);

    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        e = nvs_flash_init();
    }
    ESP_ERROR_CHECK(e);

    g_done = xSemaphoreCreateBinary();
    g_snap_lock = xSemaphoreCreateMutex();
    g_cfg_lock = xSemaphoreCreateMutex();
    g_out_lock = xSemaphoreCreateMutex();
    g_out = xMessageBufferCreate(4096);

    cfg_load();
    fw_ids_init();
    g_can.bitrate_kbit = g_cfg.kbit;
    gen4_bus_init(&g_bus, can_twai_if(), on_event, NULL);
    g_t_boot = g_bus.can->now_ms(NULL);
    busload_init(&g_load, g_can.bitrate_kbit * 1000u, g_t_boot);
    can_twai_on_tx = on_tx;
    gen4_cfg_apply(&g_cfg, &g_bus);
    gen4_bus_hold(&g_bus, g_cfg.boot_delay_s * 1000u);   /* let the controllers start first */
    for (uint8_t i = 0; i < g_cfg.n_nodes && !g_use; i++) g_use = g_cfg.node[i].id;

    ESP_LOGI(TAG, "%s, %s, %s; %u configured node(s); listening only for %" PRIu32 " s", CONFIG_GEN4_BOARD_NAME,
             app_fw_version(), power_wake_name(g_wake), g_cfg.n_nodes, g_cfg.boot_delay_s);

    /* BLE: the primary data interface; after a charger check only once there is traffic */
    if (g_wake != POWER_WAKE_TIMER) ble_start(g_t_boot, power_wake_name(g_wake));
    bms_victron_key(g_cfg.vic_key);
    bms_start(g_cfg.bms_kbit, g_cfg.bms_base);
    wifi_link_init();

    xTaskCreatePinnedToCore(out_task, "out", 3072, NULL, 3, NULL, 1);
    xTaskCreatePinnedToCore(can_task, "can", 6144, NULL, 6, NULL, 0);
    /* after the task that reads it: frames don't pile up in the queue while BLE starts */
    e = can_twai_start(&g_can);
    if (e != ESP_OK) ESP_LOGE(TAG, "CAN start failed: %s (fix with: can <kbit>)", esp_err_to_name(e));

    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "gen4>";
    rc.max_cmdline_length = 256;
    rc.task_stack_size = 8192;
#if defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG)
    esp_console_dev_usb_serial_jtag_config_t hw = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&hw, &rc, &repl));
#elif defined(CONFIG_ESP_CONSOLE_USB_CDC)
    esp_console_dev_usb_cdc_config_t hw = ESP_CONSOLE_DEV_CDC_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_usb_cdc(&hw, &rc, &repl));
#else
    esp_console_dev_uart_config_t hw = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&hw, &rc, &repl));
#endif
    register_commands();
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}
