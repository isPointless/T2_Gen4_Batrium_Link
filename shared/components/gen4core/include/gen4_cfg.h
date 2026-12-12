/*
 * gen4_cfg.h -- the persistent configuration, as text.
 *
 * The configuration is stored as a few lines of text, so it is readable, survives
 * changes to the signal table order (signals are stored by key) and can be passed
 * as-is over another link later:
 *
 *   gen4link 1
 *   can 250              bit rate, kbit/s
 *   timeout 50           SDO timeout, ms
 *   alive 1500           node offline after this many ms without a frame
 *   sleep 1 60           deep sleep on/off, after this many s of a silent bus
 *   bootdelay 10         s after start-up / wake-up before anything is sent
 *   blepin 654321        BLE passkey (6 digits; always on)
 *   bms 500 0            second CAN bus (BMS): bit rate kbit/s, Batrium base address (0 = detect)
 *   pdo 1                read the TPDO set-ups, take values from PDOs that arrive (0 = off)
 *   quiet 1              send nothing on the thruster bus while no client (BLE app, USB console) listens
 *   bmswake 120 5        awake s after the battery bus woke the device (0 = it doesn't); charger
 *                        check: wake every ... min to listen for the charger (0 = never)
 *   chglisten 5          charger check: listen this many s
 *   sleepconn 0          1 = deep sleep also while an app is connected
 *   victron <32 hex>     12 V charger's Instant Readout key (VictronConnect); absent = off
 *   chgctl 0 0 0 0 0 0 0 10 5
 *                        charger control (components/batrium/chgctl.h): charger bus (0 = CAN A,
 *                        listen only; 1 = CAN B, the T2 link commands it), charge voltage and
 *                        current (0.1 V, 0.1 A; 0 = not set), low current (0.1 A) from this
 *                        highest cell (mV) on (0 = off), spoof (1 = on), spoof voltage (0.1 V,
 *                        0 = the shunt's) and current (0.1 A), charge flag values meaning "on"
 *                        (bit n = value n)
 *   spoofburst 3 60 5    charger on CAN A (Elcon profile): made-up statuses per burst, pause s, bursts
 *                        per charger session
 *   wifi 1               WiFi for the Batrium's UDP data while the thrusters are on (the networks
 *                        are kept apart in NVS, not in this text)
 *   probe 2000           ms between probes of an absent configured node, 0 = never
 *   ident 6              identification attempts of a node that doesn't answer
 *   fails 3              failures in a row before a signal is suspended
 *   retry 30000          ms between reads of a suspended signal
 *   faultlist 1          read the active-fault list (0x5300) when a node comes online
 *   node 1               a configured node
 *   resync 1 60000       node, re-read its fault list every this many ms (0 = only on connect)
 *   sig 1 rpm 20         node, signal key, period in ms
 *   sig 1 vbat 200
 *
 * Unknown lines and unknown signal keys are skipped (counted), so a configuration
 * written by a newer version still loads.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "gen4_link.h"
#include "monitor.h"

#define GEN4_BOOT_DELAY_MAX_S 30u

#ifdef __cplusplus
extern "C" {
#endif

#define GEN4_CFG_TEXT_MAX 6144

typedef struct {
    uint8_t  sig;            /* index into gen4_signals[] */
    uint32_t period_ms;
} gen4_cfg_sig_t;

typedef struct {
    uint8_t        id;
    uint32_t       resync_ms;    /* fault list re-read period, 0 = only on connect */
    uint8_t        n;
    gen4_cfg_sig_t s[MONITOR_MAX_SIGNALS];
} gen4_cfg_node_t;

typedef struct {
    uint32_t        kbit;
    uint32_t        sdo_timeout_ms;
    uint32_t        alive_ms;
    bool            sleep_on;
    uint32_t        sleep_idle_s;
    uint32_t        boot_delay_s;    /* 0..GEN4_BOOT_DELAY_MAX_S: after a start, and after a controller's boot-up */
    int32_t         ble_passkey;     /* 0..999999, -1 = no pairing */
    uint32_t        bms_kbit;        /* second CAN bus (BMS), kbit/s */
    uint32_t        bms_base;        /* Batrium base address, 0 = detect */
    bool            quiet;           /* no thruster-bus transmissions without a listener */
    uint8_t         use_pdo;         /* bus: PDOs (pdo.h): 0 off, 1 on */
    uint32_t        bms_wake_s;      /* awake after a battery-bus wake-up; 0 = that bus doesn't wake */
    uint32_t        chg_check_min;   /* charger check: timer wake-up every ... min; 0 = never */
    uint32_t        chg_listen_s;    /* charger check: listen this long */
    bool            sleep_conn;      /* sleep also while an app is connected */
    uint8_t         vic_key[16];     /* Victron Instant Readout key (12 V charger); all zero = off */
    /* charger control (chgctl.h) */
    uint8_t         chg_bus;         /* 0 = CAN A (listen only), 1 = CAN B (commanded) */
    uint16_t        chg_v_dv, chg_a_da;          /* charge command, 0.1 V / 0.1 A; 0 = not set */
    uint16_t        chg_low_a_da, chg_low_mv;    /* low current from this highest cell on; 0 = off */
    bool            chg_spoof;
    uint16_t        chg_spoof_v_dv, chg_spoof_a_da;  /* 0 V = the shunt's voltage */
    uint8_t         chg_on_values;   /* charge flag values meaning "charging on", bit n = value n */
    uint8_t         chg_spoof_n;     /* charger on CAN A: statuses per burst (1..5) */
    uint16_t        chg_spoof_pause_s;
    uint8_t         chg_spoof_tries; /* bursts per charger session */
    bool            wifi_on;         /* WiFi (Batrium UDP) while the thrusters are on */
    bool            ble_lock;        /* bus and charger settings only over USB (console "ble lock") */
    uint32_t        probe_ms;
    uint32_t        ident_tries;
    uint32_t        max_fails;
    uint32_t        retry_ms;
    bool            fault_list_auto;
    uint8_t         n_nodes;
    gen4_cfg_node_t node[GEN4_MAX_NODES];
} gen4_cfg_t;

void gen4_cfg_defaults(gen4_cfg_t *c);

/* Text form. Returns the length written (without the terminator), 0 if it
 * doesn't fit. */
size_t gen4_cfg_to_text(const gen4_cfg_t *c, char *buf, size_t cap);
/* Parse text into c (starting from the defaults). Returns the number of lines
 * that were skipped, or -1 when the header is missing. */
int gen4_cfg_from_text(gen4_cfg_t *c, const char *text);

/* The nodes, signals and bus settings of the bus, into c (can and sleep kept). */
void gen4_cfg_from_bus(gen4_cfg_t *c, gen4_bus_t *b);
/* Configure the bus from c: nodes, their signals and periods, bus settings.
 * Nodes not in c are removed. */
void gen4_cfg_apply(const gen4_cfg_t *c, gen4_bus_t *b);

#ifdef __cplusplus
}
#endif
