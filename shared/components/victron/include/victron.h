/*
 * victron.h -- Victron "Instant Readout" over Bluetooth LE: the advertisements a Victron
 * Blue Smart charger sends while Instant Readout is on (VictronConnect: product info ->
 * Instant readout via Bluetooth). Receive only: no connection, no pairing.
 *
 * Manufacturer data, company 0x02E1, after the company id:
 *   [0..1]  record prefix 0x0010     [2..3] model id (little endian)
 *   [4]     record type (0x08: AC charger)
 *   [5..6]  counter / IV (little endian)
 *   [7]     the first byte of the device's encryption key (to find your device)
 *   [8..]   payload, AES-128-CTR with the 16-byte key, counter block = IV as a 128-bit
 *           little-endian number
 * AC charger payload, bit fields from the lowest bit: state (8), error (8), then per
 * output voltage (13, 0.01 V) and current (11, 0.1 A) x 3, temperature (7, degC + 40),
 * AC current (9, 0.1 A). All ones = not available.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VICTRON_COMPANY_ID 0x02E1u
#define VICTRON_AC_CHARGER 0x08u

typedef struct {
    uint16_t model;
    uint8_t  state;           /* 0 off, 3 bulk, 4 absorption, 5 float, 6 storage, ...; 0xFF n/a */
    uint8_t  error;           /* 0 = none; 0xFF n/a */
    float    v[3], a[3];      /* outputs; NAN when not available */
    float    temp_c;          /* NAN when not available */
    float    ac_a;            /* NAN when not available */
} victron_ac_t;

/* AES-128 encryption of one block (for the CTR keystream). */
void victron_aes128_encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]);

/* Decode an AC charger advertisement (manufacturer data after the company id).
 * false: not an AC charger record, not this key, or too short. */
bool victron_parse_ac(const uint8_t *data, size_t len, const uint8_t key[16], victron_ac_t *out);

/* Name of a charge state ("bulk", "float", ...). */
const char *victron_state_name(uint8_t state);

#ifdef __cplusplus
}
#endif
