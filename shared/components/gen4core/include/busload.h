/*
 * busload.h -- CAN bus load, measured from the frames seen, split by kind of traffic.
 *
 * Every received frame and every frame this device sends is counted with its
 * estimated length on the wire. Load = bits per second / bit rate. A frame's bits:
 * 47 (standard) or 67 (extended) + 8 per data byte, plus stuff bits, estimated at
 * one per 5 bits of the stuffable part (real stuffing depends on the data: 0 .. ~20 %).
 *
 * Categories, by the CANopen predefined connection set (custom COB-IDs fall where
 * their number puts them):
 *   NMT/SYNC/EMCY 0x000-0x0FF, PDO 0x180-0x57F, SDO 0x580-0x6FF (0x680-0x6FF: a node's own
 *   extra SDO servers, as the T2 link uses them), heartbeat 0x700-0x77F,
 *   other (the rest and all extended frames). Frames this device sends are also
 *   counted separately ("own").
 *
 * Feed and tick from one task (the CAN task); read with busload_get from any task
 * (a copy; a torn read only affects one display).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "can_if.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { BL_NMT = 0, BL_PDO, BL_SDO, BL_HEARTBEAT, BL_OTHER, BL_CATS };
#define BL_WINDOWS 10              /* 1 s windows kept for the 10 s average */

typedef struct {
    uint32_t frames, bits;
} busload_count_t;

typedef struct {
    busload_count_t cat[BL_CATS];  /* all frames, per category */
    busload_count_t own;           /* frames this device sent */
} busload_window_t;

typedef struct {
    uint32_t         bitrate;      /* bit/s */
    uint32_t         t_window;     /* start of the current window */
    busload_window_t cur;          /* being counted */
    busload_window_t last;         /* the last complete second */
    busload_window_t hist[BL_WINDOWS];
    uint8_t          hist_n, hist_next;
    uint16_t         peak_permille; /* highest 1 s load since start / reset */
    uint32_t         seconds;      /* complete windows since start */
} busload_t;

void     busload_init(busload_t *b, uint32_t bitrate_bps, uint32_t now_ms);
/* A frame on the bus; own = sent by this device. */
void     busload_frame(busload_t *b, const can_frame_t *f, bool own, uint32_t now_ms);
/* Close windows that have ended (call at least every few hundred ms). */
void     busload_tick(busload_t *b, uint32_t now_ms);
uint32_t busload_frame_bits(const can_frame_t *f);
uint8_t  busload_category(const can_frame_t *f);
const char *busload_category_name(uint8_t cat);

/* Loads in 1/1000 of the bit rate. */
uint16_t busload_last_permille(const busload_t *b);             /* the last second */
uint16_t busload_avg_permille(const busload_t *b);              /* the last 10 s */
uint16_t busload_cat_permille(const busload_t *b, uint8_t cat); /* category, last 10 s */
uint16_t busload_own_permille(const busload_t *b);              /* own frames, last 10 s */
void     busload_reset_peak(busload_t *b);

#ifdef __cplusplus
}
#endif
