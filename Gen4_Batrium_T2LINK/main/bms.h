/*
 * bms.h -- the battery bus (CAN A, receive only): a Batrium WatchMon and a TC (Elcon)
 * charger, read through the SPI CAN controller (MCP2518FD or MCP2515). Their state goes
 * to BLE clients (GP_BMS, the charger as its appended block) and the console.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "batrium.h"
#include "gen4_proto.h"
#include "tc_charger.h"

#define BMS_STALE_MS 3000u      /* nothing heard for this long: not present */
#define CHG_STALE_MS 3000u      /* the charger and the BMS's command come every 1 s */

/* Start the CAN A controller and the BMS task. base 0: detect the Batrium base address. */
void bms_start(uint32_t kbit, uint32_t base);
/* Copy of the current state (any task). Returns true when a Batrium is present. */
bool bms_snapshot(batrium_t *out);
/* Copy of the charger state. Returns true when its status was heard recently. */
bool bms_charger(tc_charger_t *out);
/* Any frame on the battery bus within max_age_ms (Batrium, charger or other). */
bool bms_bus_active(uint32_t max_age_ms);

/* 12 V charger (Victron Blue Smart, Instant Readout over BLE). Key all zero = off.
 * bms_victron_tick (CAN task, about 1 s): listens over BLE only while the TC charger is
 * heard (the two are on shore power together) and BLE is up. */
#include "victron.h"
void bms_victron_key(const uint8_t key[16]);
void bms_victron_tick(bool ble_up);
bool bms_victron(victron_ac_t *out, uint32_t *age_ms);   /* false: not heard lately */
/* Frames received on the battery bus since start (any). */
uint32_t bms_bus_frames(void);
/* The state as a protocol message. */
void bms_fill_msg(gp_msg_t *m);
/* Put the CAN A controller to sleep (before deep sleep); wake: bus activity wakes the
 * ESP32 through its INT line. false: no controller running. */
bool bms_sleep(bool wake);
