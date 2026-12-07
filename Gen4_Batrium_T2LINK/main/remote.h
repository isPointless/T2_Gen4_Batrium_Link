/*
 * remote.h -- the data protocol service: answers client requests and pushes bus
 * events to subscribed clients (over BLE, see ble_link.h).
 */
#pragma once
#include <stdbool.h>
#include "gen4_link.h"
#include "gen4_proto.h"

/* Start BLE and the request / event tasks. passkey: 0..999999 (pairing always required). */
void remote_init(const char *name, uint32_t passkey);

/* CAN task: a bus event. Never blocks; dropped when clients can't keep up. */
void remote_bus_event(const gen4_event_t *ev);

/* Any task: tell clients about something (GP_EV_*), e.g. going to sleep. */
void remote_notify_event(uint8_t kind, uint8_t node);

/* Any task: send a message to the clients subscribed to class cls (GP_SUB_*). */
void remote_push(uint8_t cls, const gp_msg_t *m);
