/*
 * ota.c -- firmware update over BLE. See ota.h.
 */
#include "ota.h"

#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "gen4_proto.h"

static const char *TAG = "ota";

static esp_ota_handle_t       s_h;
static const esp_partition_t *s_part;
static bool                   s_active;
static uint16_t               s_conn;
static uint32_t               s_size, s_next;
static int64_t                s_t0;

static uint8_t fail(char *why, size_t n, const char *text)
{
    if (why && n) snprintf(why, n, "%s", text);
    ESP_LOGW(TAG, "%s", text);
    return GP_E_UPDATE;
}

void ota_abort(void)
{
    if (!s_active) return;
    esp_ota_abort(s_h);
    s_active = false;
    ESP_LOGW(TAG, "update aborted at %lu of %lu bytes", (unsigned long)s_next, (unsigned long)s_size);
}

bool ota_active(void) { return s_active; }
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
    esp_err_t e = esp_ota_write(s_h, data, len);
    if (e != ESP_OK) { ota_abort(); return fail(why, n, esp_err_to_name(e)); }
    s_next += len;
    return GP_OK;
}

uint8_t ota_end(uint16_t conn, char *why, size_t n)
{
    if (!s_active || s_conn != conn) return fail(why, n, "no update running");
    if (s_next != s_size) { ota_abort(); return fail(why, n, "image incomplete"); }
    s_active = false;
    esp_err_t e = esp_ota_end(s_h);                      /* checks format, checksum, SHA-256 */
    if (e != ESP_OK) return fail(why, n, e == ESP_ERR_OTA_VALIDATE_FAILED
                                 ? "refused: wrong or no signature" : esp_err_to_name(e));
    esp_app_desc_t d;
    if (esp_ota_get_partition_description(s_part, &d) != ESP_OK) return fail(why, n, "no app description");
    const esp_app_desc_t *me = esp_app_get_description();
    if (strncmp(d.project_name, me->project_name, sizeof(d.project_name)) != 0)
        return fail(why, n, "not T2 link firmware");
    e = esp_ota_set_boot_partition(s_part);
    if (e != ESP_OK) return fail(why, n, esp_err_to_name(e));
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
}

void ota_describe(char *buf, size_t len)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    const esp_app_desc_t *me = esp_app_get_description();
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    (void)esp_ota_get_state_partition(run, &st);
    snprintf(buf, len, "firmware %s (%s %s), partition %s%s%s", me->version, me->date, me->time,
             run ? run->label : "?", st == ESP_OTA_IMG_PENDING_VERIFY ? ", not confirmed yet" : "",
             s_active ? ", update running" : "");
}
