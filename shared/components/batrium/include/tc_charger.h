/*
 * tc_charger.h -- TC (Tiecheng) HK-M series charger (sold as Elcon / TC chargers):
 * its standard protocol "1000" (TC HK-M series document, section 7). Decoding, and
 * encoding for charger control (chgctl.h): the command to the charger, and the
 * charger's status as passed on (or made up) for the Batrium.
 *
 *   0x1806E5F4  BMS -> charger, every 1 s: max voltage, max current (u16 big-endian,
 *               0.1 V / 0.1 A), control (0 = charge, 1 = stop)
 *   0x18FF50E5  charger -> all, every 1 s: output voltage, output current (u16
 *               big-endian, 0.1 V / 0.1 A; current's top bit: 1 = discharging), status
 *
 * The charger stops when the BMS's command is missing for 5 s (status bit 4).
 * Its standard bit rate is 250 kbit/s (125 / 500 to order); the Batrium's is 500.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "can_if.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TC_ID_COMMAND 0x1806E5F4u
#define TC_ID_STATUS  0x18FF50E5u

/* status bits */
#define TC_S_HW_FAIL   0x01u
#define TC_S_OVERTEMP  0x02u
#define TC_S_INPUT     0x04u    /* input voltage wrong: stopped */
#define TC_S_NO_BATT   0x08u    /* battery not connected / reversed */
#define TC_S_COMM      0x10u    /* no command from the BMS: stopped */

typedef struct {
    /* from the charger */
    uint32_t status_frames, t_status_ms;
    float    out_v, out_a;      /* V; A, + = into the battery */
    uint8_t  status;            /* TC_S_* */
    /* from the BMS */
    uint32_t cmd_frames, t_cmd_ms;
    float    max_v, max_a;
    uint8_t  control;           /* 0 charge, 1 stop */
} tc_charger_t;

void tc_init(tc_charger_t *c);
/* Feed a received frame. true when it was one of the two messages. */
bool tc_on_frame(tc_charger_t *c, const can_frame_t *f, uint32_t now_ms);
/* Heard within max_age_ms: the charger's status / the BMS's command */
bool tc_status_alive(const tc_charger_t *c, uint32_t now_ms, uint32_t max_age_ms);
bool tc_command_alive(const tc_charger_t *c, uint32_t now_ms, uint32_t max_age_ms);
/* Charging now: status heard, no fault bit, current above 0.2 A */
bool tc_charging(const tc_charger_t *c, uint32_t now_ms, uint32_t max_age_ms);

/* Frames (extended, 8 bytes): the command (control 0 = charge, 1 = stop) and a status */
void tc_encode_command(can_frame_t *f, float max_v, float max_a, uint8_t control);
void tc_encode_status(can_frame_t *f, float out_v, float out_a, uint8_t status);

/* The only frames the T2 link may send for the charger, one per bus (checked by the
 * senders, whatever code built the frame):
 *   battery bus (CAN A, the Batrium):  the charger's status, 0x18FF50E5
 *   charger bus when that is CAN B:    the command, 0x1806E5F4 (the Gen4s use 11-bit
 *                                      identifiers only; gen4_safety.h is not widened) */
bool tc_tx_ok_battery_bus(const can_frame_t *f);
bool tc_tx_ok_charger_bus(const can_frame_t *f);

#ifdef __cplusplus
}
#endif
