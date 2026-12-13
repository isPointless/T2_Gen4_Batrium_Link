/*
 * ble_link.h -- BLE transport of the data protocol (components/gen4proto): a NimBLE
 * GATT server with one service and two characteristics:
 *   request  (write)  : client -> device fragments
 *   event    (notify) : device -> client fragments
 * Up to CONFIG_BT_NIMBLE_MAX_CONNECTIONS clients at once (e.g. a display and a phone).
 * Each connection has its own reassembly, MTU and subscription mask.
 *
 * Pairing with the passkey (bonded, MITM, LE secure connections) is required to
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

/* Start BLE and advertise as `name`. passkey: 0..999999 (pairing is always required; a new
 * passkey makes it forget the devices paired before). */
void ble_link_init(const char *name, uint32_t passkey, ble_link_rx_fn rx, ble_link_gone_fn gone);

/* Send one message to one connection, waiting up to wait_ms for buffers.
 * Any task except the NimBLE host task. */
bool ble_link_send(uint16_t conn, const uint8_t *msg, size_t len, uint32_t wait_ms);

/* Send one message to every connection subscribed to class cls (GP_SUB_*). */
void ble_link_broadcast(uint8_t cls, const uint8_t *msg, size_t len);

/* Is any connection subscribed to class cls? (cheap; to skip encoding) */
bool ble_link_wants(uint8_t cls);

/* Manufacturer data of an advertisement heard while scanning (NimBLE host task). */
typedef void (*ble_link_mfg_fn)(const uint8_t *data, size_t len);
/* Passive scanning (e.g. the Victron charger's Instant Readout). Any task.
 *   OFF
 *   LIGHT  40 ms of every 320 ms: little radio time, but a device that advertises about
 *          once a second drifts in and out of step with it (runs of misses)
 *   BURST  without a break for BLE_SCAN_BURST_MS, every BLE_SCAN_EVERY_MS: hears every
 *          device that advertises at least once a second, at a quarter of the radio time */
typedef enum { BLE_SCAN_OFF, BLE_SCAN_LIGHT, BLE_SCAN_BURST } ble_scan_mode_t;
#define BLE_SCAN_BURST_MS 1500
#define BLE_SCAN_EVERY_MS 6000
void ble_link_scan(ble_scan_mode_t mode, ble_link_mfg_fn fn);

void ble_link_set_mask(uint16_t conn, uint8_t mask);
int  ble_link_connections(void);
/* Connections that are paired (encrypted, authenticated): only these count as a listener
 * (no sleep while one is connected, no quiet bus); an unpaired one can't keep it awake. */
int  ble_link_paired_connections(void);
/* Wrong passkeys in a row, and how long new pairings are still refused (s; 0 = not). */
void ble_link_pairing(int *fails, uint32_t *locked_s);
const char *ble_link_name(void);

/* Advertise under another name from now on (the connections stay). */
void ble_link_rename(const char *name);
/* Connection interval: normal (45-60 ms: the app's values at 5 per second, and the radio free
 * for WiFi in between; asked for once a client is paired) or fast (7.5-15 ms, a firmware update). */
void ble_link_fast(uint16_t conn, bool fast);
