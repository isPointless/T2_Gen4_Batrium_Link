/*
 * app.h -- what the console (app_main.c) and the BLE service (remote.c) share:
 * the bus, the stored configuration and the settings.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "can_twai.h"
#include "gen4_cfg.h"
#include "gen4_link.h"

/* "t2link <version>", the version from ../VERSION (esp_app_desc) */
const char *app_fw_version(void);
/* SHA-256 of the public key the running firmware is signed with (all zero: unsigned),
 * and the running firmware's SHA-256 (the image's own hash). 32 bytes each. */
const uint8_t *app_fw_key_digest(void);
const uint8_t *app_fw_sha256(void);

extern gen4_bus_t        g_bus;
extern gen4_cfg_t        g_cfg;      /* bit rate, sleep, boot delay, passkey; the rest lives in g_bus */
extern can_twai_config_t g_can;

/* Store the current configuration in flash (any task). Also tells BLE clients
 * that the configuration changed. */
bool app_cfg_save(void);

/* Settings, by protocol id (GP_SET_*). One table for console and BLE: same ranges,
 * same effect, saved at once. */
typedef struct {
    uint8_t     id;
    const char *cmd;        /* console command                */
    const char *what;       /* shown by the console           */
    uint32_t    lo, hi;
    bool        zero_ok;    /* 0 allowed as well ("off")      */
    bool        restart;    /* takes effect after a restart   */
} app_setting_t;

const app_setting_t *app_setting(uint8_t id);
const app_setting_t *app_setting_by_cmd(const char *cmd);
uint32_t app_setting_get(uint8_t id);
/* Check, apply and save. Returns a GP_* status: GP_OK, GP_OK_RESTARTING (caller
 * calls app_restart() after answering), GP_E_RANGE, GP_E_SETTING, GP_E_STORAGE. */
uint8_t app_setting_set(uint8_t id, uint32_t value);

/* A line for the console output (any task; dropped if the console can't keep up). */
void app_out_line(const char *s);

/* A client did something: keeps the device awake for one sleep period. */
void app_activity(void);
/* Restart after a short delay (lets replies go out). */
void app_restart(void);
