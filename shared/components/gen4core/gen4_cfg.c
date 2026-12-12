/*
 * gen4_cfg.c -- the persistent configuration as text. See gen4_cfg.h.
 */
#include <errno.h>
#include "gen4_cfg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HEADER "gen4link 1"

void gen4_cfg_defaults(gen4_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->kbit = 250;
    c->sdo_timeout_ms = GEN4_SDO_TIMEOUT_DEFAULT;
    c->alive_ms = GEN4_ALIVE_DEFAULT;
    c->sleep_on = true;
    c->sleep_idle_s = 60;
    c->boot_delay_s = 10;
    c->ble_passkey = 654321;          /* default pairing PIN: in README.md */
    c->bms_kbit = 500;
    c->bms_base = 0;
    c->quiet = true;
    c->use_pdo = 1;
    c->bms_wake_s = 120;
    c->chg_check_min = 5;
    c->chg_listen_s = 5;
    c->sleep_conn = false;
    c->chg_spoof_a_da = 10;
    c->chg_on_values = 0x05;          /* values 0 and 2 */
    c->chg_spoof_n = 3;
    c->chg_spoof_pause_s = 60;
    c->chg_spoof_tries = 5;
    c->wifi_on = true;
    c->probe_ms = GEN4_PROBE_DEFAULT;
    c->ident_tries = GEN4_IDENT_TRIES_DEFAULT;
    c->max_fails = MONITOR_MAX_FAILS_DEFAULT;
    c->retry_ms = MONITOR_RETRY_MS_DEFAULT;
    c->fault_list_auto = true;
}

static gen4_cfg_node_t *cfg_node(gen4_cfg_t *c, uint32_t id, bool create)
{
    for (uint8_t i = 0; i < c->n_nodes; i++) if (c->node[i].id == id) return &c->node[i];
    if (!create || id < 1 || id > 127 || c->n_nodes >= GEN4_MAX_NODES) return NULL;
    gen4_cfg_node_t *n = &c->node[c->n_nodes++];
    memset(n, 0, sizeof(*n));
    n->id = (uint8_t)id;
    return n;
}

static int sig_index(const char *key)
{
    const gen4_signal_t *s = gen4_signal_find(key);
    return s ? (int)(s - gen4_signals) : -1;
}

size_t gen4_cfg_to_text(const gen4_cfg_t *c, char *buf, size_t cap)
{
    size_t n = 0;
#define PUT(...) do { int put_n_ = snprintf(buf + n, cap - n, __VA_ARGS__); \
                      if (put_n_ < 0 || (size_t)put_n_ >= cap - n) { return 0; } else { n += (size_t)put_n_; } } while (0)
    if (!buf || cap == 0) return 0;
    PUT("%s\n", HEADER);
    PUT("can %lu\n", (unsigned long)c->kbit);
    PUT("timeout %lu\n", (unsigned long)c->sdo_timeout_ms);
    PUT("alive %lu\n", (unsigned long)c->alive_ms);
    PUT("sleep %d %lu\n", c->sleep_on ? 1 : 0, (unsigned long)c->sleep_idle_s);
    PUT("bootdelay %lu\n", (unsigned long)c->boot_delay_s);
    PUT("bms %lu 0x%08lX\n", (unsigned long)c->bms_kbit, (unsigned long)c->bms_base);
    PUT("quiet %d\n", c->quiet ? 1 : 0);
    PUT("pdo %d\n", c->use_pdo);
    PUT("bmswake %lu %lu\n", (unsigned long)c->bms_wake_s, (unsigned long)c->chg_check_min);
    PUT("chglisten %lu\n", (unsigned long)c->chg_listen_s);
    PUT("sleepconn %d\n", c->sleep_conn ? 1 : 0);
    {
        bool any = false;
        for (int i = 0; i < 16; i++) any |= c->vic_key[i] != 0;
        if (any) {
            char hx[33];
            for (int i = 0; i < 16; i++) snprintf(hx + 2 * i, 3, "%02x", c->vic_key[i]);
            PUT("victron %s\n", hx);
        }
    }
    PUT("chgctl %u %u %u %u %u %u %u %u %u\n", c->chg_bus, c->chg_v_dv, c->chg_a_da, c->chg_low_a_da, c->chg_low_mv,
        c->chg_spoof ? 1u : 0u, c->chg_spoof_v_dv, c->chg_spoof_a_da, c->chg_on_values);
    PUT("spoofburst %u %u %u\n", c->chg_spoof_n, c->chg_spoof_pause_s, c->chg_spoof_tries);
    PUT("wifi %d\n", c->wifi_on ? 1 : 0);
    PUT("blepin %06ld\n", (long)c->ble_passkey);
    if (c->ble_lock) PUT("blelock 1\n");
    PUT("probe %lu\n", (unsigned long)c->probe_ms);
    PUT("ident %lu\n", (unsigned long)c->ident_tries);
    PUT("fails %lu\n", (unsigned long)c->max_fails);
    PUT("retry %lu\n", (unsigned long)c->retry_ms);
    PUT("faultlist %d\n", c->fault_list_auto ? 1 : 0);
    for (uint8_t i = 0; i < c->n_nodes; i++) {
        const gen4_cfg_node_t *nd = &c->node[i];
        PUT("node %u\n", nd->id);
        if (nd->resync_ms) PUT("resync %u %lu\n", nd->id, (unsigned long)nd->resync_ms);
        for (uint8_t k = 0; k < nd->n; k++)
            PUT("sig %u %s %lu\n", nd->id, gen4_signals[nd->s[k].sig].key, (unsigned long)nd->s[k].period_ms);
    }
#undef PUT
    return n;
}

/* a number 0..0xFFFFFFFF: no sign, nothing after it, nothing that wraps */
static bool parse_u(const char *s, uint32_t *v)
{
    char *end;
    if (!s || !*s || *s == '-' || *s == '+') return false;
    errno = 0;
    unsigned long long x = strtoull(s, &end, 0);
    if (*end || errno || x > 0xFFFFFFFFull) return false;
    *v = (uint32_t)x;
    return true;
}

static bool parse_line(gen4_cfg_t *c, char *line)
{
    char *tok[12];
    int nt = 0;
    for (char *p = strtok(line, " \t\r"); p && nt < 12; p = strtok(NULL, " \t\r")) tok[nt++] = p;
    if (nt == 0 || tok[0][0] == '#') return true;                 /* empty line, comment */

    uint32_t a = 0, b = 0;
    if (strcmp(tok[0], "can") == 0 && nt == 2 && parse_u(tok[1], &a)) { c->kbit = a; return true; }
    if (strcmp(tok[0], "timeout") == 0 && nt == 2 && parse_u(tok[1], &a) && a >= 10 && a <= 60000) {
        c->sdo_timeout_ms = a; return true;
    }
    if (strcmp(tok[0], "alive") == 0 && nt == 2 && parse_u(tok[1], &a) && a >= 200 && a <= 60000) {
        c->alive_ms = a; return true;
    }
    if (strcmp(tok[0], "sleep") == 0 && nt == 3 && parse_u(tok[1], &a) && parse_u(tok[2], &b) && b >= 5) {
        c->sleep_on = a != 0; c->sleep_idle_s = b; return true;
    }
    if (strcmp(tok[0], "bootdelay") == 0 && nt == 2 && parse_u(tok[1], &a) && a <= 600) {
        c->boot_delay_s = a > GEN4_BOOT_DELAY_MAX_S ? GEN4_BOOT_DELAY_MAX_S : a; return true;   /* older: up to 600 */
    }
    if (strcmp(tok[0], "bms") == 0 && nt == 3 && parse_u(tok[1], &a) && parse_u(tok[2], &b) &&
        a >= 20 && a <= 1000 && b <= 0x1FFFFFF8u) {
        c->bms_kbit = a; c->bms_base = b; return true;
    }
    if (strcmp(tok[0], "quiet") == 0 && nt == 2 && parse_u(tok[1], &a)) { c->quiet = a != 0; return true; }
    if (strcmp(tok[0], "pdo") == 0 && nt == 2 && parse_u(tok[1], &a) && a <= 2) { c->use_pdo = a != 0; return true; }
    if (strcmp(tok[0], "chglisten") == 0 && nt == 2 && parse_u(tok[1], &a) && a >= 2 && a <= 120) {
        c->chg_listen_s = a; return true;
    }
    if (strcmp(tok[0], "sleepconn") == 0 && nt == 2 && parse_u(tok[1], &a)) { c->sleep_conn = a != 0; return true; }
    if (strcmp(tok[0], "victron") == 0 && nt == 2 && strlen(tok[1]) == 32) {
        uint8_t k[16];
        for (int i = 0; i < 16; i++) {
            char h[3] = { tok[1][2 * i], tok[1][2 * i + 1], 0 }, *end;
            unsigned long v = strtoul(h, &end, 16);
            if (*end) return false;
            k[i] = (uint8_t)v;
        }
        memcpy(c->vic_key, k, 16);
        return true;
    }
    if (strcmp(tok[0], "bmswake") == 0 && nt == 3 && parse_u(tok[1], &a) && parse_u(tok[2], &b) &&
        a <= 3600 && b <= 1440) {
        c->bms_wake_s = a; c->chg_check_min = b; return true;
    }
    if (strcmp(tok[0], "chgctl") == 0 && nt == 10) {
        uint32_t v[9];
        for (int i = 0; i < 9; i++) if (!parse_u(tok[i + 1], &v[i])) return false;
        if (v[0] > 1 || v[1] > 10000 || v[2] > 3000 || v[3] > 3000 || v[4] > 5000 || v[5] > 1 || v[6] > 10000 ||
            v[7] > 3000 || v[8] > 255) return false;
        c->chg_bus = (uint8_t)v[0]; c->chg_v_dv = (uint16_t)v[1]; c->chg_a_da = (uint16_t)v[2];
        c->chg_low_a_da = (uint16_t)v[3]; c->chg_low_mv = (uint16_t)v[4]; c->chg_spoof = v[5] != 0;
        c->chg_spoof_v_dv = (uint16_t)v[6]; c->chg_spoof_a_da = (uint16_t)v[7]; c->chg_on_values = (uint8_t)v[8];
        return true;
    }
    if (strcmp(tok[0], "blepin") == 0 && nt == 2) {
        /* "off" (older versions) is skipped: the default PIN applies */
        /* decimal, leading zeros allowed (not octal) */
        char *end;
        unsigned long v = strtoul(tok[1], &end, 10);
        if (*end || strlen(tok[1]) != 6 || v > 999999) return false;
        c->ble_passkey = (int32_t)v;
        return true;
    }
    if (strcmp(tok[0], "spoofburst") == 0 && nt == 4) {
        uint32_t v[3];
        for (int i = 0; i < 3; i++) if (!parse_u(tok[i + 1], &v[i])) return false;
        if (v[0] < 1 || v[0] > 5 || v[1] < 10 || v[1] > 3600 || v[2] < 1 || v[2] > 20) return false;
        c->chg_spoof_n = (uint8_t)v[0]; c->chg_spoof_pause_s = (uint16_t)v[1]; c->chg_spoof_tries = (uint8_t)v[2];
        return true;
    }
    if (strcmp(tok[0], "wifi") == 0 && nt == 2 && parse_u(tok[1], &a) && a <= 1) { c->wifi_on = a != 0; return true; }
    if (strcmp(tok[0], "blelock") == 0 && nt == 2 && parse_u(tok[1], &a) && a <= 1) {
        c->ble_lock = a != 0; return true;
    }
    if (strcmp(tok[0], "probe") == 0 && nt == 2 && parse_u(tok[1], &a) && (a == 0 || (a >= 100 && a <= 600000))) {
        c->probe_ms = a; return true;
    }
    if (strcmp(tok[0], "ident") == 0 && nt == 2 && parse_u(tok[1], &a) && a >= 1 && a <= 255) {
        c->ident_tries = a; return true;
    }
    if (strcmp(tok[0], "fails") == 0 && nt == 2 && parse_u(tok[1], &a) && a >= 1 && a <= 100) {
        c->max_fails = a; return true;
    }
    if (strcmp(tok[0], "retry") == 0 && nt == 2 && parse_u(tok[1], &a) && a >= 1000 && a <= 3600000) {
        c->retry_ms = a; return true;
    }
    if (strcmp(tok[0], "faultlist") == 0 && nt == 2 && parse_u(tok[1], &a)) { c->fault_list_auto = a != 0; return true; }
    if (strcmp(tok[0], "resync") == 0 && nt == 3 && parse_u(tok[1], &a) && parse_u(tok[2], &b) &&
        (b == 0 || b >= 1000)) {
        gen4_cfg_node_t *nd = cfg_node(c, a, true);
        if (!nd) return false;
        nd->resync_ms = b;
        return true;
    }
    if (strcmp(tok[0], "node") == 0 && nt == 2 && parse_u(tok[1], &a)) return cfg_node(c, a, true) != NULL;
    if (strcmp(tok[0], "sig") == 0 && nt == 4 && parse_u(tok[1], &a) && parse_u(tok[3], &b) && b >= 5) {
        gen4_cfg_node_t *nd = cfg_node(c, a, true);
        int si = sig_index(tok[2]);
        if (!nd || si < 0) return false;
        for (uint8_t k = 0; k < nd->n; k++)
            if (nd->s[k].sig == si) { nd->s[k].period_ms = b; return true; }
        if (nd->n >= MONITOR_MAX_SIGNALS) return false;
        nd->s[nd->n].sig = (uint8_t)si;
        nd->s[nd->n].period_ms = b;
        nd->n++;
        return true;
    }
    return false;
}

int gen4_cfg_from_text(gen4_cfg_t *c, const char *text)
{
    gen4_cfg_defaults(c);
    if (!text || strncmp(text, HEADER, strlen(HEADER)) != 0) return -1;
    int skipped = 0;
    const char *p = strchr(text, '\n');
    while (p && *p) {
        p++;
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[96];
        if (len >= sizeof(line)) {
            skipped++;
        } else if (len > 0) {
            memcpy(line, p, len);
            line[len] = '\0';
            if (!parse_line(c, line)) skipped++;
        }
        p = e;
    }
    return skipped;
}

void gen4_cfg_from_bus(gen4_cfg_t *c, gen4_bus_t *b)
{
    c->sdo_timeout_ms = b->sdo_timeout_ms;
    c->alive_ms = b->alive_ms;
    c->probe_ms = b->probe_ms;
    c->ident_tries = b->ident_tries;
    c->max_fails = b->max_fails;
    c->retry_ms = b->retry_ms;
    c->fault_list_auto = b->fault_list_auto;
    c->use_pdo = b->use_pdo;
    c->n_nodes = 0;
    if (b->can->lock) b->can->lock(b->can->ctx);
    for (int i = 0; i < GEN4_MAX_NODES; i++) {
        gen4_node_t *n = &b->nodes[i];
        if (!n->used || n->remove_req) continue;
        gen4_cfg_node_t *nd = cfg_node(c, n->id, true);
        if (!nd) break;
        nd->resync_ms = n->fault_resync_ms;
        for (size_t k = 0; k < MONITOR_MAX_SIGNALS && nd->n < MONITOR_MAX_SIGNALS; k++) {
            const monitor_item_t *p = &n->mon.it[k];
            if (!p->used || !p->period_ms) continue;            /* stored selection only, not a view */
            nd->s[nd->n].sig = (uint8_t)(p->sig - gen4_signals);
            nd->s[nd->n].period_ms = p->period_ms;
            nd->n++;
        }
    }
    if (b->can->unlock) b->can->unlock(b->can->ctx);
}

void gen4_cfg_apply(const gen4_cfg_t *c, gen4_bus_t *b)
{
    gen4_bus_set_sdo_timeout(b, c->sdo_timeout_ms);
    b->alive_ms = c->alive_ms;
    b->probe_ms = c->probe_ms;
    b->ident_tries = (uint8_t)c->ident_tries;
    b->node_boot_ms = c->boot_delay_s * 1000u;
    b->max_fails = (uint8_t)c->max_fails;
    b->retry_ms = c->retry_ms;
    b->fault_list_auto = c->fault_list_auto;
    b->use_pdo = c->use_pdo;
    for (int i = 0; i < GEN4_MAX_NODES; i++) {                   /* drop nodes no longer configured */
        gen4_node_t *n = &b->nodes[i];
        if (!n->used || n->remove_req) continue;
        bool keep = false;
        for (uint8_t k = 0; k < c->n_nodes; k++) keep = keep || c->node[k].id == n->id;
        if (!keep) gen4_bus_remove_node(b, n->id);
    }
    for (uint8_t i = 0; i < c->n_nodes; i++) {
        const gen4_cfg_node_t *nd = &c->node[i];
        gen4_node_t *n = gen4_bus_add_node(b, nd->id);
        if (!n) continue;
        n->fault_resync_ms = nd->resync_ms;
        monitor_clear(&n->mon);
        for (uint8_t k = 0; k < nd->n; k++)
            (void)monitor_add(&n->mon, &gen4_signals[nd->s[k].sig], nd->s[k].period_ms);
    }
}
