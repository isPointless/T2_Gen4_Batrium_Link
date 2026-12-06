/*
 * main.c -- example ESP32 client of the Gen4 link: connects to the first Gen4 link
 * device it finds, loads the signal catalog and the selection, and prints every
 * value as it arrives. The starting point of a standalone display.
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "gen4link_client.h"

/* catalog: key and unit per signal index (filled from GP_SIGNAL) */
static struct { char key[16]; char unit[8]; } s_sig[64];

static void on_message(void *user, const gp_msg_t *m)
{
    (void)user;
    switch (m->type) {
    case GP_INFO:
        printf("device: %s, %s, %u signals%s\n", m->u.info.board, m->u.info.fw, m->u.info.n_signals,
               m->u.info.flags & 1 ? " (boot delay: listening only)" : "");
        break;
    case GP_SIGNAL:
        if (m->u.signal.sig < 64) {
            strlcpy(s_sig[m->u.signal.sig].key, m->u.signal.key, sizeof(s_sig[0].key));
            strlcpy(s_sig[m->u.signal.sig].unit, m->u.signal.unit, sizeof(s_sig[0].unit));
        }
        break;
    case GP_SELECTION:
        printf("node %u polls %u signal(s)\n", m->u.selection.node, m->u.selection.n);
        break;
    case GP_SAMPLES:
        for (uint8_t i = 0; i < m->u.samples.n; i++) {
            const gp_sample_t *s = &m->u.samples.s[i];
            const char *key = s->sig < 64 && s_sig[s->sig].key[0] ? s_sig[s->sig].key : "?";
            if ((s->status & 0x7F) == GP_S_OK)
                printf("node %u %s = %.5g %s\n", m->u.samples.node, key, (double)s->value, s_sig[s->sig < 64 ? s->sig : 0].unit);
            else
                printf("node %u %s: %s\n", m->u.samples.node, key, (s->status & 0x7F) == GP_S_NA ? "n/a" : "no value");
        }
        break;
    case GP_EVENT:
        printf("event %u node %u\n", m->u.event.kind, m->u.event.node);
        break;
    case GP_FAULTS:
        printf("node %u: %u active fault(s)\n", m->u.faults.node, m->u.faults.n);
        break;
    case GP_RESULT:
        if (m->u.result.status != GP_OK) printf("request %u: %s\n", m->u.result.req_id, gp_status_text(m->u.result.status));
        break;
    default:
        break;
    }
}

static void on_connect(void *user)
{
    (void)user;
    gen4c_request(GP_REQ_INFO, 0, 0, 0);
    gen4c_request(GP_REQ_CATALOG, 0, 0, 0);
    gen4c_request(GP_REQ_SELECTION, 0, 0, 0);
}

static void on_disconnect(void *user)
{
    (void)user;
    printf("disconnected, looking for the device again\n");
}

void app_main(void)
{
    esp_err_t e = nvs_flash_init();                 /* BLE bonds */
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    gen4c_config_t c = GEN4C_CONFIG_DEFAULT();
    c.on_message = on_message;
    c.on_connect = on_connect;
    c.on_disconnect = on_disconnect;
    /* c.name = "Gen4Link-1A2B";  c.passkey = 123456; */
    ESP_ERROR_CHECK(gen4c_start(&c));
}
