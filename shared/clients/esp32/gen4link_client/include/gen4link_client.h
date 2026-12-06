/*
 * gen4link_client.h -- ESP32 client of the Gen4 link data protocol over BLE
 * (NimBLE central), e.g. for a standalone display. See clients/PROTOCOL.md.
 *
 * It scans for a device advertising the Gen4 link service (optionally with a given
 * name), connects, negotiates the MTU, pairs if a passkey is set, subscribes to
 * events, and hands every decoded message to on_message. After a disconnect it
 * scans again.
 *
 * Threads: on_message runs in the NimBLE host task: keep it short, copy what you
 * need, and don't call gen4c_request there (it waits for the host task).
 * on_connect / on_disconnect run in the client's own task, where requests are fine.
 *
 *   static void on_msg(void *u, const gp_msg_t *m) { ... GP_SAMPLES, GP_SIGNAL ... }
 *   static void on_up(void *u) { gen4c_request(GP_REQ_CATALOG, 0, 0, 0); ... }
 *   gen4c_config_t c = GEN4C_CONFIG_DEFAULT();
 *   c.on_message = on_msg; c.on_connect = on_up;
 *   gen4c_start(&c);
 *
 * Requests are answered by a GP_RESULT message with the request id that
 * gen4c_request returned, after any data messages they asked for.
 *
 * sdkconfig: CONFIG_BT_ENABLED, CONFIG_BT_NIMBLE_ENABLED, CONFIG_BT_NIMBLE_ROLE_CENTRAL,
 * CONFIG_BT_NIMBLE_ROLE_OBSERVER (see examples/esp32_client/sdkconfig.defaults).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "gen4_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *name;           /* connect only to this advertised name (NULL = first device found) */
    int32_t     passkey;        /* the device's BLE passkey (0..999999), or -1 when it has none */
    uint8_t     subscribe;      /* GP_SUB_* classes wanted (sent before on_connect if not all) */
    uint16_t    conn_min_ms;    /* BLE connection interval asked for: shorter = less delay, more */
    uint16_t    conn_max_ms;    /* notifications per second; longer = less power (7.5 .. 4000 ms) */
    void (*on_message)(void *user, const gp_msg_t *m);
    void (*on_connect)(void *user);      /* subscribed: requests can be sent (client task) */
    void (*on_disconnect)(void *user);
    void *user;
} gen4c_config_t;

#define GEN4C_CONFIG_DEFAULT() { .name = NULL, .passkey = -1, .subscribe = GP_SUB_ALL, \
                                 .conn_min_ms = 15, .conn_max_ms = 30, \
                                 .on_message = NULL, .on_connect = NULL, .on_disconnect = NULL, .user = NULL }

/* Start BLE and look for the device. Call once. */
esp_err_t gen4c_start(const gen4c_config_t *cfg);

bool gen4c_connected(void);

/* Send a request (any task except the NimBLE host task; waits up to 1 s for the
 * write). Fields used per type, see gen4_proto.h: node, sig (signal or setting id),
 * value. Returns the request id, or -1 when not connected / the write failed. */
int gen4c_request(uint8_t type, uint8_t node, uint8_t sig, uint32_t value);

/* Send an already filled request (its req_id is overwritten). */
int gen4c_send(gp_msg_t *req);

#ifdef __cplusplus
}
#endif
