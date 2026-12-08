/*
 * store.h -- what clients store on the T2 link besides its settings: the display layout
 * (shared by every app and the website that connects) and the boat name (its Bluetooth
 * name). Both in NVS.
 *
 * Layout: text (JSON, the app's cards), at most GP_LAYOUT_MAX bytes. It is only checked
 * for form here (printable text, an object, not too large): the clients check its
 * content. A paired client can replace it; the flash is written only when it changed,
 * and at most once a second.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Copy the stored layout to buf (cap >= GP_LAYOUT_MAX); returns its length, 0 = none. */
size_t  store_layout_get(uint8_t *buf, size_t cap);
/* One part of a new layout from client conn (in order, offset 0 first; total 0 deletes).
 * GP_OK when the part was taken; *done set when the whole layout was stored (or deleted). */
uint8_t store_layout_put(uint16_t conn, uint16_t total, uint16_t offset, const uint8_t *data, uint16_t n,
                         bool *done, char *why, size_t why_len);
/* A client went away: a layout it was sending is dropped. */
void    store_client_gone(uint16_t conn);

/* The Bluetooth name: "Gen4Link_<boat name>", or the default "Gen4Link-XXXX" (from the
 * chip's Bluetooth address) when no name is stored. */
void    store_ble_name(char *buf, size_t cap);
/* Store the boat name (0..GP_NAME_MAX of A-Z a-z 0-9 space - _; "" = the default name).
 * The caller advertises under the new name (store_ble_name, ble_link_rename). */
uint8_t store_set_name(const char *name, char *why, size_t why_len);
