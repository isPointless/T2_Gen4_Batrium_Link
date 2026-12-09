/*
 * ota.c -- firmware update over BLE. See ota.h.
 */
#include "ota.h"

#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "nvs.h"
#include "app.h"
#include "gen4_proto.h"

static const char *TAG = "ota";

static esp_ota_handle_t       s_h;
static const esp_partition_t *s_part;
static bool                   s_active;
static uint16_t               s_conn;
static uint32_t               s_size, s_next;
static int64_t                s_t0;
static int64_t                s_t_last;          /* last part received, us */

static uint8_t fail(char *why, size_t n, const char *text)
{
    if (why && n) snprintf(why, n, "%s", text);
    ESP_LOGW(TAG, "%s", text);
    return GP_E_UPDATE;
}

/* An image that was refused or left half-way must not stay bootable: the bootloader checks
 * only its hash, not its signature, and boots this slot on a rollback (the running firmware
 * fails in its first 30 s). Erasing its first sector makes it no image at all. The slot's
 * previous firmware was already overwritten by the update. */
static void wipe(void)
{
    if (!s_part) return;
    esp_err_t e = esp_partition_erase_range(s_part, 0, 4096);
    if (e != ESP_OK) ESP_LOGE(TAG, "refused image in %s not erased: %s", s_part->label, esp_err_to_name(e));
}

void ota_abort(void)
{
    if (!s_active) return;
    esp_ota_abort(s_h);
    s_active = false;
    if (s_next) wipe();
    ESP_LOGW(TAG, "update aborted at %lu of %lu bytes", (unsigned long)s_next, (unsigned long)s_size);
}

/* Rollback limit. NVS "ota": "high" = the highest version confirmed on this device,
 * "floor" = the version it ran before that one. An update older than the floor is refused:
 * one step back (to the version before the newest) stays possible, further back not, so
 * a paired client can't bring back an old release with a fixed bug. Versions packed as
 * major << 20 | minor << 10 | patch; 0 = unknown. A USB flash is not limited. */
static uint32_t ver_pack(const char *s)
{
    unsigned a, b, c;
    if (!s || sscanf(s, "%u.%u.%u", &a, &b, &c) != 3 || a > 1023 || b > 1023 || c > 1023) return 0;
    return (uint32_t)a << 20 | (uint32_t)b << 10 | (uint32_t)c;
}

static void ver_text(uint32_t v, char *buf, size_t n)
{
    snprintf(buf, n, "%u.%u.%u", (unsigned)(v >> 20), (unsigned)(v >> 10 & 1023u), (unsigned)(v & 1023u));
}

static void floor_get(uint32_t *high, uint32_t *floor)
{
    *high = *floor = 0;
    nvs_handle_t h;
    if (nvs_open("ota", NVS_READONLY, &h) != ESP_OK) return;
    nvs_get_u32(h, "high", high);
    nvs_get_u32(h, "floor", floor);
    nvs_close(h);
}

/* the running version is confirmed: a new highest one makes the one before it the floor */
static void floor_update(void)
{
    uint32_t me = ver_pack(esp_app_get_description()->version), high, floor;
    if (!me) return;
    floor_get(&high, &floor);
    if (me <= high) return;
    if (!high) {
        /* no history yet (first start with this check): the firmware in the other slot is
         * normally the one that ran before */
        esp_app_desc_t d;
        const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
        uint32_t ov = other && esp_ota_get_partition_description(other, &d) == ESP_OK ? ver_pack(d.version) : 0;
        if (ov < me) high = ov;
    }
    if (high > floor) floor = high;
    nvs_handle_t h;
    if (nvs_open("ota", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, "high", me);
    nvs_set_u32(h, "floor", floor);
    nvs_commit(h);
    nvs_close(h);
    char t[16];
    ver_text(floor, t, sizeof(t));
    if (floor) ESP_LOGI(TAG, "rollback limit: updates older than %s are refused", t);
}

/* While the settings are locked (blelock, see remote.c) an update may not be older than
 * the running firmware: an older version could be one without the lock (1.3.5), and
 * installing it would undo the lock. Going back needs USB (unlock, or flash over USB). */
static bool locked_downgrade(const char *version)
{
    if (!g_cfg.ble_lock) return false;
    uint32_t nv = ver_pack(version), me = ver_pack(esp_app_get_description()->version);
    return !nv || !me || nv < me;
}
#define LOCKED_TEXT "locked: older firmware only over USB"   /* fits GP_STR_MAX */

bool ota_active(void) { return s_active; }

void ota_expire(uint32_t idle_ms)
{
    if (s_active && esp_timer_get_time() - s_t_last > (int64_t)idle_ms * 1000) {
        ESP_LOGW(TAG, "no update data for %lu s", (unsigned long)(idle_ms / 1000));
        ota_abort();
    }
}
bool ota_owned_by(uint16_t conn) { return s_active && s_conn == conn; }

uint8_t ota_begin(uint16_t conn, uint32_t size, char *why, size_t n)
{
    if (s_active) {
        if (s_conn != conn) return fail(why, n, "another update is running");
        ota_abort();                                 /* the same client starts again */
    }
    s_part = esp_ota_get_next_update_partition(NULL);
    if (!s_part) return fail(why, n, "no OTA partition (flash once over USB)");
    if (size < 1024 || size > s_part->size) return fail(why, n, "image size out of range");
    /* erase sector by sector while writing: an up-front erase would block for seconds */
    esp_err_t e = esp_ota_begin(s_part, OTA_WITH_SEQUENTIAL_WRITES, &s_h);
    if (e != ESP_OK) return fail(why, n, esp_err_to_name(e));
    s_active = true;
    s_conn = conn;
    s_size = size;
    s_next = 0;
    s_t0 = esp_timer_get_time();
    s_t_last = s_t0;
    ESP_LOGI(TAG, "update started: %lu bytes into %s", (unsigned long)size, s_part->label);
    return GP_OK;
}

uint8_t ota_data(uint16_t conn, uint32_t offset, const uint8_t *data, uint16_t len, char *why, size_t n)
{
    if (!s_active || s_conn != conn) return fail(why, n, "no update running");
    if (offset != s_next) {
        /* a repeated part (answer lost) is accepted without writing it again */
        if (offset + len == s_next) return GP_OK;
        return fail(why, n, "part out of order");
    }
    if (s_next + len > s_size) { ota_abort(); return fail(why, n, "more data than announced"); }
    if (offset == 0 && (len < 1 || data[0] != 0xE9)) { ota_abort(); return fail(why, n, "not an ESP32 image"); }
    if (offset == 0 && g_cfg.ble_lock) {
        /* the image's version, from its app description (after the image and first segment
         * headers, 24 + 8 bytes): refused at once rather than after the whole transfer. Not
         * yet checked against the signature: ota_end checks it again on the verified image. */
        esp_app_desc_t d;
        if (len < 32 + sizeof(d)) { ota_abort(); return fail(why, n, "first part too short"); }
        memcpy(&d, data + 32, sizeof(d));
        d.version[sizeof(d.version) - 1] = '\0';
        if (d.magic_word != ESP_APP_DESC_MAGIC_WORD || locked_downgrade(d.version)) { ota_abort(); return fail(why, n, LOCKED_TEXT); }
    }
    esp_err_t e = esp_ota_write(s_h, data, len);
    if (e != ESP_OK) { ota_abort(); return fail(why, n, esp_err_to_name(e)); }
    s_next += len;
    s_t_last = esp_timer_get_time();
    return GP_OK;
}

uint8_t ota_end(uint16_t conn, char *why, size_t n)
{
    if (!s_active || s_conn != conn) return fail(why, n, "no update running");
    if (s_next != s_size) { ota_abort(); return fail(why, n, "image incomplete"); }
    s_active = false;
    esp_err_t e = esp_ota_end(s_h);                      /* checks format, checksum, SHA-256 */
    if (e != ESP_OK) { wipe(); return fail(why, n, e == ESP_ERR_OTA_VALIDATE_FAILED
                                            ? "refused: wrong or no signature" : esp_err_to_name(e)); }
    esp_app_desc_t d;
    if (esp_ota_get_partition_description(s_part, &d) != ESP_OK) { wipe(); return fail(why, n, "no app description"); }
    const esp_app_desc_t *me = esp_app_get_description();
    if (strncmp(d.project_name, me->project_name, sizeof(d.project_name)) != 0) { wipe(); return fail(why, n, "not T2 link firmware"); }
    if (locked_downgrade(d.version)) { wipe(); return fail(why, n, LOCKED_TEXT); }
    uint32_t high, floor, nv = ver_pack(d.version);
    floor_get(&high, &floor);
    if (floor && nv < floor) {
        char t[16], m[64];
        ver_text(floor, t, sizeof(t));
        snprintf(m, sizeof(m), "refused: older than %s (rollback limit)", t);   /* fits GP_STR_MAX */
        wipe();
        return fail(why, n, m);
    }
    e = esp_ota_set_boot_partition(s_part);
    if (e != ESP_OK) { wipe(); return fail(why, n, esp_err_to_name(e)); }
    ESP_LOGI(TAG, "update to %s done in %lld s; restarting", d.version, (esp_timer_get_time() - s_t0) / 1000000);
    if (why && n) snprintf(why, n, "version %s, restarting", d.version);
    return GP_OK_RESTARTING;
}

void ota_confirm(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "new firmware confirmed");
    }
    floor_update();
}

void ota_describe(char *buf, size_t len)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_app_desc_t *me = esp_app_get_description();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    (void)esp_ota_get_state_partition(run, &st);
    uint32_t high, floor;
    floor_get(&high, &floor);
    char lim[40] = "";
    if (floor) { char t[16]; ver_text(floor, t, sizeof(t)); snprintf(lim, sizeof(lim), ", no updates older than %s", t); }
    snprintf(buf, len, "firmware %s (%s %s), partition %s%s%s%s", me->version, me->date, me->time,
             run ? run->label : "?", st == ESP_OTA_IMG_PENDING_VERIFY ? ", not confirmed yet" : "",
             s_active ? ", update running" : "", lim);
}
