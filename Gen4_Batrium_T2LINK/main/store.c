/*
 * store.c -- the display layout and the boat name in NVS. See store.h.
 */
#include "store.h"

#include <stdio.h>
#include <string.h>
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "nvs.h"
#include "gen4_proto.h"

static const char *TAG = "store";

#define NS          "store"
#define KEY_LAYOUT  "layout"
#define KEY_NAME    "name"
#define WRITE_GAP_MS 1000                    /* flash writes of the layout at most this often */

static uint8_t  s_in[GP_LAYOUT_MAX] EXT_RAM_BSS_ATTR;         /* the layout being received (request task only) */
static uint16_t s_in_total, s_in_next;
static uint16_t s_in_conn;
static bool     s_in_active;
static int64_t  s_t_write;

static uint8_t fail(char *why, size_t n, const char *text)
{
    if (why && n) snprintf(why, n, "%s", text);
    ESP_LOGW(TAG, "%s", text);
    return GP_E_RANGE;
}

size_t store_layout_get(uint8_t *buf, size_t cap)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return 0;
    size_t len = cap;
    esp_err_t e = nvs_get_blob(h, KEY_LAYOUT, buf, &len);
    nvs_close(h);
    return e == ESP_OK ? len : 0;
}

/* only text a JSON object can be: printable (UTF-8 allowed), no control characters */
static bool layout_ok(const uint8_t *b, size_t n)
{
    if (n < 2 || b[0] != '{' || b[n - 1] != '}') return false;
    for (size_t i = 0; i < n; i++)
        if (b[i] < 0x20 && b[i] != '\n' && b[i] != '\r' && b[i] != '\t') return false;
    return true;
}

/* NVS entries (32 bytes) kept free for what matters more: the pairings, the settings, the
 * rollback limit. A layout that would eat into them is refused. */
#define NVS_RESERVE_ENTRIES 160

static uint8_t layout_write(const uint8_t *b, size_t n, bool *done, char *why, size_t why_len)
{
    static uint8_t cur[GP_LAYOUT_MAX] EXT_RAM_BSS_ATTR;
    size_t cur_n = store_layout_get(cur, sizeof(cur));
    if (cur_n == n && (n == 0 || memcmp(cur, b, n) == 0)) { *done = true; return GP_OK; }   /* unchanged: no write */
    nvs_stats_t ns;
    if (n && nvs_get_stats(NULL, &ns) == ESP_OK && ns.free_entries < n / 32 + 8 + NVS_RESERVE_ENTRIES) {
        if (why && why_len) snprintf(why, why_len, "flash nearly full: layout not stored");
        ESP_LOGW(TAG, "layout refused: %u NVS entries free", (unsigned)ns.free_entries);
        return GP_E_STORAGE;
    }
    int64_t t = esp_timer_get_time() / 1000;
    if (s_t_write && t - s_t_write < WRITE_GAP_MS) {
        if (why && why_len) snprintf(why, why_len, "stored a moment ago: try again");
        return GP_E_BUSY;
    }
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return GP_E_STORAGE;
    esp_err_t e = n ? nvs_set_blob(h, KEY_LAYOUT, b, n) : nvs_erase_key(h, KEY_LAYOUT);
    if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) return GP_E_STORAGE;
    s_t_write = t;
    *done = true;
    if (n) ESP_LOGI(TAG, "display layout stored (%u bytes)", (unsigned)n);
    else ESP_LOGI(TAG, "display layout deleted");
    return GP_OK;
}

uint8_t store_layout_put(uint16_t conn, uint16_t total, uint16_t offset, const uint8_t *data, uint16_t n,
                         bool *done, char *why, size_t why_len)
{
    *done = false;
    if (total == 0) { s_in_active = false; return layout_write(NULL, 0, done, why, why_len); }
    if (total > GP_LAYOUT_MAX) return fail(why, why_len, "layout too large");
    if (offset == 0) {                                   /* a new one (also from another client) */
        s_in_active = true;
        s_in_conn = conn;
        s_in_total = total;
        s_in_next = 0;
    }
    if (!s_in_active || conn != s_in_conn || total != s_in_total) return fail(why, why_len, "layout: start at offset 0");
    if (offset != s_in_next) {
        if (offset + n == s_in_next) return GP_OK;       /* a part sent again (answer lost) */
        s_in_active = false;
        return fail(why, why_len, "layout: part out of order");
    }
    if ((uint32_t)offset + n > total) { s_in_active = false; return fail(why, why_len, "layout: more than announced"); }
    memcpy(s_in + offset, data, n);
    s_in_next = (uint16_t)(offset + n);
    if (s_in_next < total) return GP_OK;
    s_in_active = false;
    if (!layout_ok(s_in, total)) return fail(why, why_len, "layout: not a JSON object of text");
    return layout_write(s_in, total, done, why, why_len);
}

void store_client_gone(uint16_t conn)
{
    if (s_in_active && s_in_conn == conn) s_in_active = false;
}

static bool name_ok(const char *s)
{
    size_t n = strlen(s);
    if (n > GP_NAME_MAX) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' || c == '-' || c == '_'))
            return false;
    }
    return n == 0 || (s[0] != ' ' && s[n - 1] != ' ');
}

void store_ble_name(char *buf, size_t cap)
{
    char name[GP_NAME_MAX + 1] = "";
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(name);
        if (nvs_get_str(h, KEY_NAME, name, &len) != ESP_OK || !name_ok(name)) name[0] = '\0';
        nvs_close(h);
    }
    if (name[0]) { snprintf(buf, cap, "Gen4Link_%s", name); return; }
    uint8_t mac[6] = { 0 };
    (void)esp_read_mac(mac, ESP_MAC_BT);
    snprintf(buf, cap, "Gen4Link-%02X%02X", mac[4], mac[5]);
}

uint8_t store_set_name(const char *name, char *why, size_t why_len)
{
    if (!name_ok(name)) return fail(why, why_len, "name: up to 20 of A-Z 0-9 space - _");
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return GP_E_STORAGE;
    esp_err_t e = name[0] ? nvs_set_str(h, KEY_NAME, name) : nvs_erase_key(h, KEY_NAME);
    if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) return GP_E_STORAGE;
    ESP_LOGI(TAG, "boat name %s%s", name[0] ? "set to " : "cleared", name);
    return GP_OK;
}
