/*
 * power.h -- deep sleep and what wakes it.
 *
 * Wake-up sources (all optional except the thruster bus):
 *   CAN B  the TWAI transceiver's RX line goes low (a dominant bit): any thruster traffic
 *   CAN A  the SPI CAN controller's INT line goes low: it was put to sleep with its
 *          bus-activity wake-up on (spican_sleep(true))
 *   timer  after a set time (e.g. to look at a charging battery now and then)
 * Only the ESP32 sleeps: the board's 5 V and both isolated transceivers stay powered.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { POWER_WAKE_COLD = 0, POWER_WAKE_CAN_B, POWER_WAKE_CAN_A, POWER_WAKE_TIMER } power_wake_t;

/* At start: release the TX pin held through sleep; why we are running. */
power_wake_t power_boot(int tx_gpio, int rx_gpio, int bms_int_gpio);
const char  *power_wake_name(power_wake_t w);
/* A computer is connected to the USB port (USB Serial/JTAG sees its frames). */
bool power_usb_connected(void);
/* Deep sleep. bms_int_gpio < 0: CAN A doesn't wake it; timer_s 0: no timer.
 * Returns only if sleep couldn't be set up. */
void power_deep_sleep(int tx_gpio, int rx_gpio, int bms_int_gpio, uint32_t timer_s);
