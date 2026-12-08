/*
 * can_twai.h -- ESP32-S3 TWAI (CAN 2.0) port of can_if_t.
 *
 * All calls except can_twai_if()/describe belong to the CAN task, including
 * start/stop: the driver must not be uninstalled while that task is blocked in it.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "can_if.h"

typedef struct {
    int      tx_gpio;
    int      rx_gpio;
    uint32_t bitrate_kbit;   /* 20, 50, 100, 125, 250, 500, 800, 1000 */
    uint8_t  node;           /* hardware filter: SDO response + EMCY of this node */
    bool     accept_all;     /* no hardware filter */
} can_twai_config_t;

esp_err_t       can_twai_start(const can_twai_config_t *cfg);
esp_err_t       can_twai_stop(void);
const can_if_t *can_twai_if(void);

/* Next received frame, waiting up to timeout_ms. CAN_IF_OK / CAN_IF_TIMEOUT / CAN_IF_ERROR. */
int             can_twai_receive(can_frame_t *f, uint32_t timeout_ms);

/* Bus-off recovery and warnings. Call every ~100 ms from the CAN task. */
void            can_twai_service(void);
/* Listen-only still (no valid frames yet): call can_twai_service() often then, so it
 * acknowledges soon (a lone controller repeats an unacknowledged frame back to back). */
bool            can_twai_listening(void);

/* One-line driver state. */
void            can_twai_describe(char *buf, size_t len);

/* The charger's command (charger on CAN B, chgctl.h), CAN task only. Sends exactly the TC
 * command frame (tc_tx_ok_charger_bus) and nothing else: it doesn't go through
 * gen4_tx_allowed(), which stays the only way to the controllers. CAN_IF_OK / BUSY / ERROR. */
int             can_twai_send_charger(const can_frame_t *f);

/* Called for every frame handed to the driver for sending (CAN task). NULL: none. */
extern void (*can_twai_on_tx)(const can_frame_t *f);
