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
#define CHG_STALE_MS 3000u      /* the charger's status comes every 1 s */
#define CHG_CMD_STALE_MS 5000u  /* the Batrium's TC command: every 2.2 s (Elcon profile) */

/* Start the CAN A controller and the BMS task. base 0: detect the Batrium base address. */
void bms_start(uint32_t kbit, uint32_t base);
/* Copy of the current state (any task). Returns true when a Batrium is present. */
bool bms_snapshot(batrium_t *out);
/* Copy of the charger state. Returns true when its status was heard recently. */
bool bms_charger(tc_charger_t *out);
/* Any frame on the battery bus within max_age_ms (Batrium, charger or other). */
bool bms_bus_active(uint32_t max_age_ms);

/* 12 V charger (Victron Blue Smart, Instant Readout over BLE). Key all zero = off.
 * bms_victron_tick (about every 200 ms): listens while `want` (BLE up and the TC charger heard:
 * the two are on shore power together; not during a firmware update). `calm`: the thrusters'
 * bus is quiet as well (charging, nothing fast to send): listening in bursts (BLE_SCAN_BURST,
 * reliable) and the battery to the app at most once a second; otherwise the thrusters' data
 * comes first: the light scan and twice a second. */
#include "victron.h"
void bms_victron_key(const uint8_t key[16]);
void bms_victron_tick(bool want, bool calm);
bool bms_victron(victron_ac_t *out, uint32_t *age_ms);   /* false: not heard lately */
/* Charger control (chgctl.h): the charger on CAN B (setting chgbus 1), commanded by the
 * T2 link. The CAN task hands the charger's frames from CAN B to bms_on_bus_b_frame()
 * and sends what bms_charger_tx() gives (the command; queued by the BMS task). */
#include "chgctl.h"
bool bms_charger_on_b(void);
void bms_on_bus_b_frame(const can_frame_t *f);
bool bms_charger_tx(can_frame_t *f);
void bms_chgctl(chgctl_t *out);             /* copy of the control state */
/* Spoof test for s seconds (0 = stop): a GP_* status. GP_E_BUSY when it can't start now (why:
 * a charger is heard, no Batrium flags, or they say charging is off), GP_E_UPDATE without a
 * CAN A controller. */
uint8_t bms_charger_test(uint32_t seconds, char *why, size_t why_len);
/* Frames received on the battery bus since start (any). */
uint32_t bms_bus_frames(void);
/* Every distinct ID heard on the battery bus (the first BMS_IDS_MAX), with its last frame:
 * to see what a WatchMon profile or another device sends. */
#include <stddef.h>
#define BMS_IDS_MAX 48
typedef struct {
    uint32_t id;
    bool     ext, rtr;
    uint8_t  dlc;
    uint8_t  data[8];
    uint32_t count, t_first_ms, t_last_ms;
} bms_id_t;
size_t bms_ids(bms_id_t *out, size_t max, uint32_t *lost);   /* lost: frames of IDs past the table */
void bms_ids_reset(void);
/* Native 2.0 battery data on CAN A, fresh: WiFi isn't needed for the battery then. */
bool bms_can_battery(void);
/* A UDP packet from the WiFi link (WiFi task): fed to the Batrium decoder. True: decoded. */
bool bms_on_udp(const uint8_t *p, size_t n);
/* The state as a protocol message. */
void bms_fill_msg(gp_msg_t *m);
/* Put the CAN A controller to sleep (before deep sleep); wake: bus activity wakes the
 * ESP32 through its INT line. false: no controller running. */
bool bms_sleep(bool wake);
