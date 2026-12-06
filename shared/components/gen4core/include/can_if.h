/*
 * can_if.h -- what the Gen4 core needs from the platform.
 *
 * The core (sdo, gen4, monitor, emcy, gen4_link) is plain C99 with no ESP-IDF or
 * FreeRTOS includes, so it can also be built on a PC against a simulated bus.
 *
 * Threading model: one "CAN task" owns the bus. It feeds every received frame to
 * gen4_link_on_frame() and calls gen4_link_tick() every few milliseconds. Nothing in
 * the core ever waits. Other tasks may submit requests; lock/unlock protect the
 * request queue and the monitor selection for that case. Completion callbacks run
 * in the CAN task, without the lock held.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t id;        /* 11-bit (or 29-bit when ext) identifier */
    bool     ext;       /* 29-bit frame */
    bool     rtr;       /* remote frame */
    uint8_t  dlc;       /* 0..8 */
    uint8_t  data[8];
} can_frame_t;

#define CAN_IF_OK       0
#define CAN_IF_BUSY     1    /* transmit queue full: try again on the next tick */
#define CAN_IF_TIMEOUT  2    /* platform receive: nothing arrived in time */
#define CAN_IF_ERROR   -1    /* controller stopped / bus-off */

typedef struct can_if {
    /* Queue one frame for transmission without waiting. */
    int      (*send)(void *ctx, const can_frame_t *f);
    /* Monotonic milliseconds. */
    uint32_t (*now_ms)(void *ctx);
    /* Optional (may be NULL when everything runs in one task). */
    void     (*lock)(void *ctx);
    void     (*unlock)(void *ctx);
    void     *ctx;
} can_if_t;

#ifdef __cplusplus
}
#endif
