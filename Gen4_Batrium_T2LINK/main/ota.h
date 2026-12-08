/*
 * ota.h -- firmware update over the data protocol (GP_REQ_OTA_*), into the other OTA
 * partition. The image is checked (esp_ota_end: format, checksum, SHA-256; and it must
 * be this project's), then booted. With rollback enabled, a new image that doesn't
 * reach ota_confirm() (it crashes or resets first) is replaced by the previous one at
 * the next start. Rollback limit: an image older than the version this device ran before
 * its newest one is refused (one step back is allowed, further not; see ota.c).
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* All return a GP_* status; why (may be NULL) gets a reason on failure. */
uint8_t ota_begin(uint16_t conn, uint32_t size, char *why, size_t why_len);
uint8_t ota_data(uint16_t conn, uint32_t offset, const uint8_t *data, uint16_t n, char *why, size_t why_len);
/* GP_OK_RESTARTING: the caller restarts after answering */
uint8_t ota_end(uint16_t conn, char *why, size_t why_len);
void    ota_abort(void);
/* An update is running (no deep sleep meanwhile); conn: whose. */
bool    ota_active(void);
/* An update that got no data for idle_ms is given up (it would keep the device awake).
 * Call from the task that runs the update. */
void    ota_expire(uint32_t idle_ms);
bool    ota_owned_by(uint16_t conn);
/* Mark the running image good (first start after an update) and move the rollback limit
 * up when this version is the newest so far; call once all is up. */
void    ota_confirm(void);
/* For the console: running version, partition, state. */
void    ota_describe(char *buf, size_t len);
