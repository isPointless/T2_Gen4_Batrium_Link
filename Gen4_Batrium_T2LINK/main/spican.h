/*
 * spican.h -- the T-2Can's second CAN controller (connector CAN A, on SPI), receive
 * side. Used for the Batrium WatchMon bus.
 *
 * Detects the chip at start:
 *   T-2Can     MCP2515   (16 MHz crystal)
 *   T-2Can FD  MCP2518FD (40 MHz crystal), run as a classic CAN 2.0 controller
 * Pins (LilyGO pin_config.h): CS 10, SCK 12, MOSI 11, MISO 13, INT 8 (MCP2515 RST 9).
 *
 * The controller runs in normal mode so it acknowledges frames (needed when it is
 * the only other node on the bus). It sends only through spican_send(), which only the
 * charger control uses (bms.c checks every frame with tc_tx_ok_battery_bus() first).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "can_if.h"

typedef enum { SPICAN_NONE, SPICAN_MCP2515, SPICAN_MCP251XFD } spican_chip_t;

#define SPICAN_INT_GPIO 8      /* the controller's INT (active low, pull-up on the board) */

/* 125, 250, 500 or 1000 kbit/s */
esp_err_t     spican_start(uint32_t kbit);
/* Next received frame, waiting up to timeout_ms. CAN_IF_OK / CAN_IF_TIMEOUT. */
int           spican_receive(can_frame_t *f, uint32_t timeout_ms);
/* Queue a frame for sending (a few attempts, not forever). CAN_IF_OK, CAN_IF_BUSY (the
 * transmit buffer is still full) or CAN_IF_ERROR (no controller). */
int           spican_send(const can_frame_t *f);
/* Frames handed to the controller for sending since start. */
uint32_t      spican_sent(void);
/* Low-power sleep mode (before deep sleep). wake: its INT goes low on bus activity
 * (a wake-up source for the ESP32); receive interrupts are switched off first.
 * Returns false if the controller isn't running (nothing to wake on). */
bool          spican_sleep(bool wake);
/* Receive overflows / receive error counter. */
uint32_t      spican_overflows(void);
uint8_t       spican_rx_errors(void);
spican_chip_t spican_chip(void);
const char   *spican_chip_name(void);
