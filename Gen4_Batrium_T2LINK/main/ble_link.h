/*
 * ble_link.h -- BLE transport of the data protocol (components/gen4proto): a NimBLE
 * GATT server with one service and two characteristics:
 *   request  (write)  : client -> device fragments
 *   event    (notify) : device -> client fragments
 * Up to CONFIG_BT_NIMBLE_MAX_CONNECTIONS clients at once (e.g. a display and a phone).
 * Each connection has its own reassembly, MTU and subscription mask.
 *
 * With a passkey, pairing (bonded, MITM, LE secure connections) is required to
 * write requests, and events are only sent to authenticated connections.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A complete request message arrived (NimBLE host task: copy it and return). */
typedef void (*ble_link_rx_fn)(uint16_t conn, const uint8_t *msg, size_t len);
/* A client disconnected (NimBLE host task: hand it over and return). */
typedef void (*ble_link_gone_fn)(uint16_t conn);

/* Start BLE and advertise as `name`. passkey: 0..999999, or < 0 for no pairing. */
void ble_link_init(const char *name, int32_t passkey, ble_link_rx_fn rx, ble_link_gone_fn gone);

/* Send one message to one connection, waiting up to wait_ms for buffers.
 * Any task except the NimBLE host task. */
bool ble_link_send(uint16_t conn, const uint8_t *msg, size_t len, uint32_t wait_ms);

/* Send one message to every connection subscribed to class cls (GP_SUB_*). */
void ble_link_broadcast(uint8_t cls, const uint8_t *msg, size_t len);

/* Is any connection subscribed to class cls? (cheap; to skip encoding) */
bool ble_link_wants(uint8_t cls);

void ble_link_set_mask(uint16_t conn, uint8_t mask);
int  ble_link_connections(void);
const char *ble_link_name(void);
