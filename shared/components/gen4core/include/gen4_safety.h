/*
 * gen4_safety.h -- what the T2 link may send to a controller. Hard-coded on purpose:
 * no setting, console command or BLE request can widen it.
 *
 * Writes (SDO downloads) are allowed to these objects only, both selectors of a
 * read-only list (they change nothing in how the controller runs):
 *   0x5300,2  fault list: index of the entry to read next
 *   0x5610,1  event information: fault id whose name to read next
 * Everything else is refused: parameters, the password object (no login), the SDO
 * server set-up, NMT, ... The DevKit's PC tools are separate programs and not bound by
 * this; the T2 link firmware is.
 *
 * Two independent checks:
 *   gen4_write_allowed()  in sdo_write(): a write that isn't listed is never queued
 *   gen4_tx_allowed()     on every frame the SDO engine and the CAN driver send: only
 *                         standard, non-RTR frames on 0x600..0x6FF (SDO requests);
 *                         an initiate-download must name a listed object, and segmented
 *                         and block downloads are refused (listed writes are expedited).
 *                         So no NMT, SYNC, TIME, EMCY, PDO or heartbeat, whatever code
 *                         produced the frame.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "can_if.h"

#ifdef __cplusplus
extern "C" {
#endif

bool gen4_write_allowed(uint16_t idx, uint8_t sub);
bool gen4_tx_allowed(const can_frame_t *f);

#ifdef __cplusplus
}
#endif
