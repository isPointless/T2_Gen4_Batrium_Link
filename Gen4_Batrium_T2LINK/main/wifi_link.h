/*
 * wifi_link.h -- WiFi for the Batrium's data: the WatchMon broadcasts its telemetry over
 * WiFi (UDP port 18542, batrium.h), so the T2 link can read it while the Batrium's CAN
 * port runs its Elcon (TC) charger profile.
 *
 * LAN only, receive only, the WatchMon only: a station (client) on up to three saved
 * networks, the strongest in range first. One UDP socket bound to port 18542, never sent
 * from; packets taken only from its own subnet, and once a WatchMon packet decoded, only
 * from that device (until the next connection, or 30 s without a packet from it). No TCP, no web server, no DNS or time
 * requests, no ping replies (ICMP off), no IPv6 (sdkconfig.defaults): nothing is sent but
 * what joining the network takes (DHCP, ARP). Nothing from the internet can reach it, and it
 * never reaches out. The WiFi data only shows the battery: it never drives the charger
 * control (chgctl.c takes CAN data only).
 *
 * Runs only when wanted (wifi_link_want: the setting wifi, and thruster traffic, the charger
 * or an app connected; not on a charger check that hears nothing). Networks: console "wifi" (USB), saved in NVS, apart from
 * the configuration text (which goes to BLE clients): passwords never leave the device.
 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WIFI_NETS      3
#define WIFI_SSID_MAX  32
#define WIFI_PASS_MAX  64

void wifi_link_init(void);
/* on or off (any task; the WiFi task acts on it) */
void wifi_link_want(bool on);
/* test (console "wifi drop"): break the connection as a lost access point would */
void wifi_link_drop(void);
/* before deep sleep: off at once */
void wifi_link_stop_now(void);

/* saved networks, slot 0..WIFI_NETS-1. get: false when the slot is empty. */
bool wifi_link_net_get(int slot, char ssid[WIFI_SSID_MAX + 1], bool *has_pass);
bool wifi_link_net_set(int slot, const char *ssid, const char *pass);   /* pass "" = open network */
bool wifi_link_net_del(int slot);
int  wifi_link_net_count(void);

typedef struct {
    bool     wanted, running, connected;
    char     ssid[WIFI_SSID_MAX + 1];
    int8_t   rssi;
    uint8_t  slot;              /* the network joined (last), 1..WIFI_NETS */
    uint32_t ip, netmask, src;  /* network byte order; src: the WatchMon, 0 not heard yet */
    uint32_t packets, decoded, foreign, other;   /* UDP: received, decoded, from outside the subnet, not the WatchMon's */
    uint32_t connects, t_connected_ms;
    const char *why;            /* why not connected, when not */
} wifi_link_state_t;
void wifi_link_state(wifi_link_state_t *out);

/* WatchMon message types heard (bms-style table, console "wifi pkts") */
#define WIFI_TYPES_MAX 32
#define WIFI_TYPE_KEEP 192
typedef struct {
    uint16_t type, len;
    uint32_t count, t_first_ms, t_last_ms;
    uint8_t  data[WIFI_TYPE_KEEP];     /* the last packet's first bytes */
} wifi_type_t;
size_t wifi_link_types(wifi_type_t *out, size_t max);
void wifi_link_types_reset(void);
