/*
 * wifi_link.c -- WiFi for the Batrium's UDP data, LAN only, receive only. See wifi_link.h.
 */
#include "wifi_link.h"

#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs.h"

#include "batrium.h"
#include "bms.h"

static const char *TAG = "wifi";

#define NS               "wifi"
#define RETRY_MS         10000u     /* not connected: scan again after this long */
#define CONNECT_MAX_MS   15000u     /* a connection attempt that takes longer: given up */

static portMUX_TYPE  s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_want;
static volatile bool s_stop_now;
static bool          s_inited, s_started;
static esp_netif_t  *s_netif;
static int           s_sock = -1;
static volatile bool s_connected, s_connecting, s_lost;
static uint32_t      s_t_try;
static volatile int  s_nets = -1;            /* saved networks; -1 = count again */
static uint32_t      s_src;                  /* the WatchMon's address once heard: nobody else is listened to */
static uint32_t      s_t_src;                /* its last decoded packet */
#define SRC_FORGET_MS    30000u              /* silent this long: learnt again (a new address from DHCP) */
static wifi_link_state_t s_st;               /* under s_mux */
static wifi_type_t   s_types[WIFI_TYPES_MAX] EXT_RAM_BSS_ATTR;
static uint8_t       s_types_n;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/* ------------------------------------------------------------------ networks */

static void key(char *k, char c, int slot) { k[0] = c; k[1] = (char)('0' + slot); k[2] = 0; }

bool wifi_link_net_get(int slot, char ssid[WIFI_SSID_MAX + 1], bool *has_pass)
{
    if (slot < 0 || slot >= WIFI_NETS) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    char k[3];
    key(k, 's', slot);
    size_t n = WIFI_SSID_MAX + 1;
    bool ok = nvs_get_str(h, k, ssid, &n) == ESP_OK && ssid[0];
    if (ok && has_pass) {
        char p[WIFI_PASS_MAX + 1];
        size_t pn = sizeof(p);
        key(k, 'p', slot);
        *has_pass = nvs_get_str(h, k, p, &pn) == ESP_OK && p[0];
        memset(p, 0, sizeof(p));
    }
    nvs_close(h);
    return ok;
}

static bool net_pass(int slot, char pass[WIFI_PASS_MAX + 1])
{
    pass[0] = 0;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    char k[3];
    key(k, 'p', slot);
    size_t n = WIFI_PASS_MAX + 1;
    bool ok = nvs_get_str(h, k, pass, &n) == ESP_OK;
    nvs_close(h);
    return ok;
}

static bool printable(const char *s)
{
    for (; *s; s++) if ((unsigned char)*s < 0x20 || *s == 0x7F) return false;
    return true;
}

bool wifi_link_net_set(int slot, const char *ssid, const char *pass)
{
    size_t sn = strlen(ssid), pn = strlen(pass);
    if (slot < 0 || slot >= WIFI_NETS || sn < 1 || sn > WIFI_SSID_MAX || pn > WIFI_PASS_MAX || (pn && pn < 8) ||
        !printable(ssid) || !printable(pass)) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    char k[3];
    key(k, 's', slot);
    esp_err_t e = nvs_set_str(h, k, ssid);
    key(k, 'p', slot);
    if (e == ESP_OK) e = nvs_set_str(h, k, pass);
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    s_nets = -1;
    if (e == ESP_OK) s_t_try = 0;                    /* try it at once */
    return e == ESP_OK;
}

bool wifi_link_net_del(int slot)
{
    if (slot < 0 || slot >= WIFI_NETS) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    char k[3];
    key(k, 's', slot);
    esp_err_t e = nvs_erase_key(h, k);
    key(k, 'p', slot);
    esp_err_t e2 = nvs_erase_key(h, k);
    if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
    if (e2 == ESP_ERR_NVS_NOT_FOUND) e2 = ESP_OK;
    if (e == ESP_OK && e2 == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    s_nets = -1;
    return e == ESP_OK && e2 == ESP_OK;
}

int wifi_link_net_count(void)
{
    if (s_nets >= 0) return s_nets;
    int n = 0;
    char s[WIFI_SSID_MAX + 1];
    for (int i = 0; i < WIFI_NETS; i++) if (wifi_link_net_get(i, s, NULL)) n++;
    s_nets = n;
    return n;
}

/* ------------------------------------------------------------------ state */

static void set_why(const char *why)
{
    portENTER_CRITICAL(&s_mux);
    s_st.why = why;
    portEXIT_CRITICAL(&s_mux);
}

void wifi_link_state(wifi_link_state_t *out)
{
    portENTER_CRITICAL(&s_mux);
    *out = s_st;
    portEXIT_CRITICAL(&s_mux);
    out->wanted = s_want;
    out->running = s_started;
    out->connected = s_connected;
    if (s_connected) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) out->rssi = ap.rssi;
    }
}

size_t wifi_link_types(wifi_type_t *out, size_t max)
{
    portENTER_CRITICAL(&s_mux);
    size_t n = s_types_n < max ? s_types_n : max;
    memcpy(out, s_types, n * sizeof(*out));
    portEXIT_CRITICAL(&s_mux);
    return n;
}

void wifi_link_types_reset(void)
{
    portENTER_CRITICAL(&s_mux);
    s_types_n = 0;
    portEXIT_CRITICAL(&s_mux);
}

static void note_type(uint16_t type, const uint8_t *p, size_t len, uint32_t t)
{
    portENTER_CRITICAL(&s_mux);
    int i = 0;
    while (i < s_types_n && s_types[i].type != type) i++;
    if (i == s_types_n && s_types_n < WIFI_TYPES_MAX) {
        memset(&s_types[i], 0, sizeof(s_types[i]));
        s_types[i].type = type;
        s_types[i].t_first_ms = t;
        s_types_n++;
    }
    if (i < s_types_n) {
        s_types[i].len = (uint16_t)len;
        memcpy(s_types[i].data, p, len < WIFI_TYPE_KEEP ? len : WIFI_TYPE_KEEP);
        s_types[i].count++;
        s_types[i].t_last_ms = t;
    }
    portEXIT_CRITICAL(&s_mux);
}

/* ------------------------------------------------------------------ events */

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = data;
        ESP_LOGI(TAG, "%s (reason %u)", s_connected ? "disconnected" : "not joined", d ? d->reason : 0);
        s_connected = false;
        s_connecting = false;
        s_lost = true;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *g = data;
        portENTER_CRITICAL(&s_mux);
        s_st.ip = g->ip_info.ip.addr;
        s_st.netmask = g->ip_info.netmask.addr;
        s_st.connects++;
        s_st.t_connected_ms = now_ms();
        s_st.why = NULL;
        s_st.src = 0;
        s_src = 0;                                  /* listen for the WatchMon afresh */
        portEXIT_CRITICAL(&s_mux);
        s_connected = true;
        s_connecting = false;
        ESP_LOGI(TAG, "connected to %s, " IPSTR, s_st.ssid, IP2STR(&g->ip_info.ip));
    }
}

/* ------------------------------------------------------------------ on / off */

static bool start(void)
{
    if (!s_inited) {                    /* each step once: a failed one is tried again next time */
        static bool netif_up, loop_up, wifi_up, handlers_up;
        esp_err_t e = ESP_OK;
        const char *step = "netif";
        if (!netif_up) { e = esp_netif_init(); netif_up = e == ESP_OK; }
        if (e == ESP_OK && !loop_up) {
            step = "event loop";
            e = esp_event_loop_create_default();
            if (e == ESP_ERR_INVALID_STATE) e = ESP_OK;                  /* already there */
            loop_up = e == ESP_OK;
        }
        if (e == ESP_OK && !s_netif) {
            step = "station";
            s_netif = esp_netif_create_default_wifi_sta();
            if (!s_netif) e = ESP_FAIL;
        }
        if (e == ESP_OK && !wifi_up) {
            step = "driver";
            wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
            ic.nvs_enable = 0;                       /* the driver keeps no copy of SSID / password in flash */
            e = esp_wifi_init(&ic);
            if (e == ESP_OK) e = esp_wifi_set_storage(WIFI_STORAGE_RAM);
            nvs_handle_t h;                          /* and a copy from before 1.5.0's release builds: gone */
            if (e == ESP_OK && nvs_open("nvs.net80211", NVS_READWRITE, &h) == ESP_OK) {
                if (nvs_erase_all(h) == ESP_OK) (void)nvs_commit(h);
                nvs_close(h);
            }
            wifi_up = e == ESP_OK;
        }
        if (e == ESP_OK && !handlers_up) {
            step = "events";
            e = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_event, NULL);
            if (e == ESP_OK) e = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
            handlers_up = e == ESP_OK;
        }
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "init failed (%s): %s; %u bytes free internal", step, esp_err_to_name(e),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
            set_why("WiFi init failed");
            return false;
        }
        s_inited = true;
    }
    esp_err_t e = esp_wifi_set_mode(WIFI_MODE_STA);
    if (e == ESP_OK) e = esp_wifi_start();
    if (e != ESP_OK) { ESP_LOGE(TAG, "start failed: %s", esp_err_to_name(e)); set_why("WiFi start failed"); return false; }
    (void)esp_wifi_set_ps(WIFI_PS_MIN_MODEM);                           /* needed next to BLE */
    s_started = true;
    s_t_try = 0;
    ESP_LOGI(TAG, "on");
    return true;
}

static void close_sock(void)
{
    if (s_sock >= 0) { close(s_sock); s_sock = -1; }
}

static void stop(void)
{
    close_sock();
    if (s_started) {
        (void)esp_wifi_disconnect();
        (void)esp_wifi_stop();
        ESP_LOGI(TAG, "off");
    }
    s_started = false;
    s_connected = false;
    s_connecting = false;
    set_why("off");
}

void wifi_link_want(bool on) { s_want = on; }
void wifi_link_drop(void) { if (s_connected) (void)esp_wifi_disconnect(); }
void wifi_link_stop_now(void)
{
    s_want = false;
    s_stop_now = true;
    for (int i = 0; i < 50 && s_stop_now; i++) vTaskDelay(pdMS_TO_TICKS(10));
}

/* scan, then join the strongest saved network in range */
static void try_connect(void)
{
    s_t_try = now_ms();
    wifi_scan_config_t sc = { 0 };
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) { set_why("scan failed"); return; }
    uint16_t n = 20;
    static wifi_ap_record_t ap[20] EXT_RAM_BSS_ATTR;
    if (esp_wifi_scan_get_ap_records(&n, ap) != ESP_OK) n = 0;
    int best = -1;
    int8_t best_rssi = -128;
    int best_auth = 0, best_i = -1;
    char ssid[WIFI_SSID_MAX + 1];
    for (int slot = 0; slot < WIFI_NETS; slot++) {
        if (!wifi_link_net_get(slot, ssid, NULL)) continue;
        for (int i = 0; i < n; i++)
            if (strcmp((const char *)ap[i].ssid, ssid) == 0 && ap[i].rssi > best_rssi) { best = slot; best_rssi = ap[i].rssi; best_auth = ap[i].authmode; best_i = i; }
    }
    if (best < 0) { set_why("no saved network in range"); return; }

    wifi_config_t wc = { 0 };
    char pass[WIFI_PASS_MAX + 1];
    (void)wifi_link_net_get(best, ssid, NULL);
    (void)net_pass(best, pass);
    memcpy(wc.sta.ssid, ssid, strlen(ssid));
    memcpy(wc.sta.password, pass, strlen(pass));
    memset(pass, 0, sizeof(pass));
    wc.sta.threshold.authmode = wc.sta.password[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;   /* older WatchMons: WPA */
    wc.sta.pmf_cfg.capable = true;
    /* that access point, on its channel: no scan of its own (a slow WatchMon AP next to BLE
     * timed out in it), and a few tries at the handshake */
    memcpy(wc.sta.bssid, ap[best_i].bssid, 6);
    wc.sta.bssid_set = true;
    wc.sta.channel = ap[best_i].primary;
    wc.sta.failure_retry_cnt = 3;
    esp_err_t e = esp_wifi_set_config(WIFI_IF_STA, &wc);
    memset(&wc, 0, sizeof(wc));
    if (e == ESP_OK) e = esp_wifi_connect();
    if (e != ESP_OK) { set_why("connect failed"); return; }
    portENTER_CRITICAL(&s_mux);
    snprintf(s_st.ssid, sizeof(s_st.ssid), "%s", ssid);
    s_st.slot = (uint8_t)(best + 1);
    s_st.rssi = best_rssi;
    s_st.why = "connecting";
    portEXIT_CRITICAL(&s_mux);
    s_connecting = true;
    ESP_LOGI(TAG, "joining %s (%d dBm, security %d)", ssid, best_rssi, best_auth);
}

static void open_sock(void)
{
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) return;
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET;
    a.sin_port = htons(BATRIUM_UDP_PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) { close(s); return; }
    s_sock = s;
}

/* up to ~200 ms: one packet */
static void receive(void)
{
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(s_sock, &rd);
    struct timeval tv = { .tv_sec = 0, .tv_usec = 200000 };
    if (select(s_sock + 1, &rd, NULL, NULL, &tv) <= 0) return;
    static uint8_t buf[512];
    struct sockaddr_in from;
    socklen_t fl = sizeof(from);
    int n = recvfrom(s_sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fl);
    if (n <= 0) return;
    uint32_t t = now_ms();
    portENTER_CRITICAL(&s_mux);
    s_st.packets++;
    bool local = (from.sin_addr.s_addr & s_st.netmask) == (s_st.ip & s_st.netmask);
    if (!local) s_st.foreign++;
    portEXIT_CRITICAL(&s_mux);
    if (!local) return;                                                 /* LAN only */
    /* the WatchMon only: the first device whose packet decodes as one is the WatchMon until
     * the next connection; anything else on the network is dropped unread */
    uint32_t src = from.sin_addr.s_addr;
    if (s_src && t - s_t_src >= SRC_FORGET_MS) s_src = 0;
    uint16_t type = s_src && src != s_src ? 0 : batrium_udp_type(buf, (size_t)n);
    if (!type) {
        portENTER_CRITICAL(&s_mux);
        s_st.other++;
        portEXIT_CRITICAL(&s_mux);
        return;
    }
    note_type(type, buf, (size_t)n, t);
    if (bms_on_udp(buf, (size_t)n)) {
        if (!s_src) ESP_LOGI(TAG, "WatchMon at " IPSTR ": only it is listened to", IP2STR((esp_ip4_addr_t *)&src));
        s_src = src;
        s_t_src = t;
        portENTER_CRITICAL(&s_mux);
        s_st.decoded++;
        s_st.src = src;
        portEXIT_CRITICAL(&s_mux);
    }
}

static void wifi_task(void *arg)
{
    (void)arg;
    set_why("off");
    for (;;) {
        if (s_stop_now) { stop(); s_stop_now = false; }
        bool want = s_want && wifi_link_net_count() > 0;
        if (s_want && !want) set_why("no network saved");
        if (want && !s_started && !start()) { vTaskDelay(pdMS_TO_TICKS(5000)); continue; }
        if (!want && s_started) stop();
        if (!s_started) { vTaskDelay(pdMS_TO_TICKS(200)); continue; }

        if (s_lost) { s_lost = false; close_sock(); }
        uint32_t t = now_ms();
        if (s_connecting && t - s_t_try >= CONNECT_MAX_MS) {
            (void)esp_wifi_disconnect();
            s_connecting = false;
            set_why("couldn't join (password?)");
        }
        if (!s_connected && !s_connecting && (!s_t_try || t - s_t_try >= RETRY_MS)) try_connect();
        if (s_connected && s_sock < 0) open_sock();
        if (s_sock >= 0) receive();
        else vTaskDelay(pdMS_TO_TICKS(200));
    }
}

void wifi_link_init(void)
{
    xTaskCreatePinnedToCore(wifi_task, "wifi", 4096, NULL, 4, NULL, 1);
}
