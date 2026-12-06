/*
 * tc_charger.h -- TC (Tiecheng) HK-M series charger (sold as Elcon / TC chargers) on
 * the battery CAN bus: decoding of its standard protocol "1000" (TC HK-M series
 * document, section 7). Receive only.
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

#ifdef __cplusplus
}
#endif
