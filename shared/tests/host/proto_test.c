/*
 * proto_test.c -- host test of the data protocol (components/gen4proto).
 *
 * Every message type is encoded, decoded and compared; fragmentation and
 * reassembly are run at several fragment sizes; malformed input is rejected.
 * The encoded messages are the golden vectors in clients/js/test/vectors.txt,
 * which the JavaScript client is tested against:
 *   proto_test               compare with the vectors file
 *   proto_test --write       (re)write the vectors file
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gen4_proto.h"

static int g_checks, g_fails;
#define CHECK(cond, ...) do { g_checks++; if (!(cond)) { g_fails++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define NV 48
static struct { const char *name; gp_msg_t m; } V[NV];
static int nv;

static gp_msg_t *vec(const char *name, uint8_t type)
{
    if (nv >= NV) { printf("more than NV (%d) vectors: raise NV\n", NV); exit(1); }
    V[nv].name = name;
    memset(&V[nv].m, 0, sizeof(V[nv].m));
    V[nv].m.type = type;
    return &V[nv++].m;
}

static void build_vectors(void)
{
    gp_msg_t *m;
    m = vec("info", GP_INFO);
    m->u.info.version = 1; m->u.info.n_signals = 41; m->u.info.max_nodes = 8; m->u.info.max_signals = 32;
    m->u.info.flags = 1; m->u.info.uptime_ms = 123456;
    strcpy(m->u.info.fw, "gen4link 1.0"); strcpy(m->u.info.board, "LilyGO T-2Can");

    m = vec("signal", GP_SIGNAL);
    m->u.signal.sig = 12; m->u.signal.idx = 0x4600; m->u.signal.sub = 1; m->u.signal.flags = 1; m->u.signal.group = 1;
    m->u.signal.scale = 0.00390625f;
    strcpy(m->u.signal.key, "slip"); strcpy(m->u.signal.name, "Slip frequency");
    strcpy(m->u.signal.unit, "rad/s"); strcpy(m->u.signal.group_name, "motor");

    m = vec("node", GP_NODE);
    m->u.node.id = 1; m->u.node.flags = GP_N_SEEN | GP_N_ALIVE | GP_N_CONFIGURED | GP_N_ONLINE;
    m->u.node.id_state = GP_ID_GEN4; m->u.node.nmt = 5; m->u.node.heard = 5;
    m->u.node.vendor = 0x1E; m->u.node.product = 0x07055023; m->u.node.revision = 0x0001002C; m->u.node.ago_ms = 120;
    strcpy(m->u.node.sw, "0705.0014");

    m = vec("selection", GP_SELECTION);
    m->u.selection.node = 1; m->u.selection.resync_ms = 60000; m->u.selection.n = 3;
    m->u.selection.s[0] = (gp_sel_t){ 3, GP_S_OK, 20 };
    m->u.selection.s[1] = (gp_sel_t){ 0, GP_S_OK | GP_S_SUSPENDED, 200 };
    m->u.selection.s[2] = (gp_sel_t){ 31, GP_S_NA, 100 };
    m->u.selection.flags = GP_SEL_VIEW;

    m = vec("settings", GP_SETTINGS);
    m->u.settings.n = 3;
    m->u.settings.s[0] = (gp_setting_t){ GP_SET_CAN_KBIT, 250 };
    m->u.settings.s[1] = (gp_setting_t){ GP_SET_SDO_TIMEOUT_MS, 50 };
    m->u.settings.s[2] = (gp_setting_t){ GP_SET_BOOT_DELAY_S, 10 };

    m = vec("samples", GP_SAMPLES);
    m->u.samples.node = 2; m->u.samples.t_ms = 15251; m->u.samples.n = 3;
    m->u.samples.s[0] = (gp_sample_t){ 3, GP_S_OK, 1520.0f };
    m->u.samples.s[1] = (gp_sample_t){ 5, GP_S_OK, -12.5f };
    m->u.samples.s[2] = (gp_sample_t){ 31, GP_S_NA, 0.0f };

    m = vec("faults", GP_FAULTS);
    m->u.faults.node = 1; m->u.faults.n = 2; m->u.faults.id[0] = 0x5041; m->u.faults.id[1] = 0x4681;

    m = vec("emcy", GP_EMCY);
    m->u.emcy.node = 1; m->u.emcy.kind = 0; m->u.emcy.fault_id = 0x4602; m->u.emcy.error_code = 0x4200;
    m->u.emcy.error_reg = 1; m->u.emcy.data[0] = 0x7F; m->u.emcy.data[1] = 0; m->u.emcy.data[2] = 0xA5;

    m = vec("event", GP_EVENT);
    m->u.event.kind = GP_EV_ONLINE; m->u.event.node = 2;

    m = vec("result", GP_RESULT);
    m->u.result.req_id = 7; m->u.result.status = GP_E_RANGE; strcpy(m->u.result.text, "timeout: 10..60000");

    m = vec("req_info", GP_REQ_INFO);           m->u.req.req_id = 1;
    m = vec("req_catalog", GP_REQ_CATALOG);     m->u.req.req_id = 2;
    m = vec("req_nodes", GP_REQ_NODES);         m->u.req.req_id = 3;
    m = vec("req_selection", GP_REQ_SELECTION); m->u.req.req_id = 4; m->u.req.node = 0;
    m = vec("req_settings", GP_REQ_SETTINGS);   m->u.req.req_id = 5;
    m = vec("req_node_add", GP_REQ_NODE_ADD);   m->u.req.req_id = 6; m->u.req.node = 2;
    m = vec("req_node_del", GP_REQ_NODE_DEL);   m->u.req.req_id = 7; m->u.req.node = 2;
    m = vec("req_sig_set", GP_REQ_SIG_SET);     m->u.req.req_id = 8; m->u.req.node = 1; m->u.req.sig = 3; m->u.req.value = 20;
    m = vec("req_sig_del", GP_REQ_SIG_DEL);     m->u.req.req_id = 9; m->u.req.node = 1; m->u.req.sig = 3;
    m = vec("req_sig_clear", GP_REQ_SIG_CLEAR); m->u.req.req_id = 10; m->u.req.node = 1;
    m = vec("req_set", GP_REQ_SET);             m->u.req.req_id = 11; m->u.req.setting = GP_SET_PROBE_MS; m->u.req.value = 5000;
    m = vec("req_mon_reset", GP_REQ_MON_RESET); m->u.req.req_id = 12; m->u.req.node = 0;
    m = vec("req_faults", GP_REQ_FAULTS);       m->u.req.req_id = 13; m->u.req.node = 1;
    m = vec("req_resync", GP_REQ_RESYNC);       m->u.req.req_id = 14; m->u.req.node = 1; m->u.req.value = 60000;

    m = vec("bms", GP_BMS);
    m->u.bms.flags = GP_BMS_PRESENT | GP_BMS_BASE_AUTO; m->u.bms.have = 0xFF;
    m->u.bms.base = 0x00112230; m->u.bms.age_ms = 40;
    m->u.bms.voltage = 54.1f; m->u.bms.current = -22.75f; m->u.bms.power = -1230.775f;
    m->u.bms.soc = 78.5f; m->u.bms.soh = 100.0f; m->u.bms.remaining_ah = 250.0f; m->u.bms.nominal_ah = 300.0f;
    m->u.bms.cell_min_mv = 3400; m->u.bms.cell_max_mv = 3410; m->u.bms.cell_avg_mv = 3405;
    m->u.bms.cell_min_no = 7; m->u.bms.cell_max_no = 12;
    m->u.bms.temp_min = -5; m->u.bms.temp_max = 25; m->u.bms.temp_avg = 21; m->u.bms.temp_min_no = 3; m->u.bms.temp_max_no = 9;
    m->u.bms.bypass = 2; m->u.bms.ctrl[0] = 1; m->u.bms.ctrl[1] = 5; m->u.bms.ctrl[5] = 1;
    m->u.bms.hw_version = 400; m->u.bms.fw_version = 129; m->u.bms.serial = 0x12345678;
    m->u.bms.proto = 1; m->u.bms.have2 = 0xF8; m->u.bms.shunt_temp = 23; m->u.bms.ambient_temp = -3;
    m->u.bms.min_to_full = 90; m->u.bms.min_to_empty = 300; m->u.bms.crit_mon[0] = 0x02; m->u.bms.crit_mon[1] = 0x10;
    m->u.bms.warn[0] = 1; m->u.bms.warn[1] = 0x02; m->u.bms.warn[2] = 0x04; m->u.bms.supply_v = 13.5f;
    m->u.bms.chg_flags = GP_CHG_STATUS | GP_CHG_COMMAND; m->u.bms.chg_age_ms = 350;
    m->u.bms.chg_v = 55.2f; m->u.bms.chg_a = 38.5f; m->u.bms.chg_status = GP_CHG_S_OVERTEMP;
    m->u.bms.chg_max_v = 56.0f; m->u.bms.chg_max_a = 40.0f; m->u.bms.chg_control = 0;
    m->u.bms.ctl_bursts = 2; m->u.bms.wifi_flags = GP_WIFI_WANTED | GP_WIFI_ON | GP_WIFI_CONNECTED;
    m->u.bms.wifi_rssi = -61; m->u.bms.wifi_slot = 1;

    m = vec("req_bms", GP_REQ_BMS);             m->u.req.req_id = 15;
    m = vec("req_view", GP_REQ_VIEW);
    m->u.view.req_id = 16; m->u.view.node = 3; m->u.view.n = 2;
    m->u.view.s[0] = (gp_sel_t){ 3, 0, 100 }; m->u.view.s[1] = (gp_sel_t){ 0, 0, 250 };
    m = vec("req_view_end", GP_REQ_VIEW_END);   m->u.req.req_id = 17; m->u.req.node = 0;
    m = vec("req_ota_begin", GP_REQ_OTA_BEGIN); m->u.req.req_id = 18; m->u.req.value = 675408;
    static const uint8_t img[5] = { 0xE9, 0x05, 0x02, 0x20, 0xA5 };
    m = vec("req_ota_data", GP_REQ_OTA_DATA);
    m->u.ota.req_id = 19; m->u.ota.offset = 0x1C2; m->u.ota.n = 5; m->u.ota.data = img;
    m = vec("req_ota_end", GP_REQ_OTA_END);     m->u.req.req_id = 20;
    m = vec("req_ota_abort", GP_REQ_OTA_ABORT); m->u.req.req_id = 21;
    m = vec("req_chg_test", GP_REQ_CHG_TEST);   m->u.req.req_id = 22; m->u.req.value = 30;
    static const uint8_t lay[7] = { '{', '"', 'v', '"', ':', '1', '}' };
    m = vec("layout", GP_LAYOUT);
    m->u.layout.total = 7; m->u.layout.offset = 0; m->u.layout.n = 7; m->u.layout.data = lay;
    m = vec("req_layout_get", GP_REQ_LAYOUT_GET); m->u.req.req_id = 23;
    m = vec("req_layout_put", GP_REQ_LAYOUT_PUT);
    m->u.layout.req_id = 24; m->u.layout.total = 1000; m->u.layout.offset = 900; m->u.layout.n = 7; m->u.layout.data = lay;
    m = vec("req_name", GP_REQ_NAME);           m->u.name.req_id = 25; strcpy(m->u.name.name, "Panta Rhei");
    m = vec("wifi", GP_WIFI);
    m->u.wifi.flags = GP_WIFI_WANTED | GP_WIFI_ON | GP_WIFI_CONNECTED; m->u.wifi.rssi = -61; m->u.wifi.slot = 1;
    m->u.wifi.ip[0] = 192; m->u.wifi.ip[1] = 168; m->u.wifi.ip[2] = 4; m->u.wifi.ip[3] = 9;
    m->u.wifi.packets = 2963; m->u.wifi.decoded = 594; strcpy(m->u.wifi.status, "connected");
    m->u.wifi.n = 3;
    strcpy(m->u.wifi.net[0].ssid, "Batrium-SYS1234"); m->u.wifi.net[0].flags = GP_WIFI_NET_PASS;
    strcpy(m->u.wifi.net[1].ssid, "Boat router"); m->u.wifi.net[1].flags = GP_WIFI_NET_PASS;
    m = vec("req_wifi_get", GP_REQ_WIFI_GET);   m->u.req.req_id = 26;
    m = vec("req_wifi_set", GP_REQ_WIFI_SET);
    m->u.wifi_set.req_id = 27; m->u.wifi_set.slot = 2; strcpy(m->u.wifi_set.ssid, "Boat router"); strcpy(m->u.wifi_set.pass, "example-pass");
}

static void hex(const uint8_t *b, size_t n, char *out)
{
    static const char d[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) { out[2 * i] = d[b[i] >> 4]; out[2 * i + 1] = d[b[i] & 15]; }
    out[2 * n] = '\0';
}

/* fragmentation: collect fragments, reassemble */
static uint8_t frags[64][GP_MAX_MSG + 1];
static size_t  frag_len[64];
static int     nfrag;
static bool collect(void *u, const uint8_t *f, size_t n)
{
    (void)u;
    if (nfrag >= 64) return false;
    memcpy(frags[nfrag], f, n);
    frag_len[nfrag++] = n;
    return true;
}

static void test_fragments(void)
{
    printf("fragments\n");
    uint8_t msg[700];
    for (size_t i = 0; i < sizeof(msg); i++) msg[i] = (uint8_t)(i * 7 + 3);
    static const size_t sizes[] = { 2, 20, 23, 182, 244, 512, 1025 };
    static gp_reasm_t r;
    gp_reasm_init(&r);
    uint8_t seq = 60;                                        /* wraps through 63 -> 0 */
    for (size_t k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        nfrag = 0;
        size_t len = sizes[k] == 2 ? 40 : sizeof(msg);
        CHECK(gp_fragment(msg, len, sizes[k], &seq, collect, NULL), "fragment %u", (unsigned)sizes[k]);
        size_t got = 0;
        for (int i = 0; i < nfrag; i++) {
            CHECK(frag_len[i] <= sizes[k], "fragment too long");
            size_t n = gp_reasm_feed(&r, frags[i], frag_len[i]);
            if (i < nfrag - 1) CHECK(n == 0, "completed early at %d", i);
            else got = n;
        }
        CHECK(got == len && memcmp(r.buf, msg, len) == 0, "size %u: reassembled %u of %u", (unsigned)sizes[k],
              (unsigned)got, (unsigned)len);
    }
    CHECK(r.dropped == 0, "dropped %u", (unsigned)r.dropped);

    /* a lost fragment drops that message only */
    nfrag = 0;
    gp_fragment(msg, 100, 20, &seq, collect, NULL);
    for (int i = 0; i < nfrag; i++) if (i != 2) (void)gp_reasm_feed(&r, frags[i], frag_len[i]);
    CHECK(r.dropped == 1, "gap detected: %u", (unsigned)r.dropped);
    nfrag = 0;
    gp_fragment(msg, 50, 20, &seq, collect, NULL);
    size_t got = 0;
    for (int i = 0; i < nfrag; i++) got = gp_reasm_feed(&r, frags[i], frag_len[i]);
    CHECK(got == 50, "next message fine: %u", (unsigned)got);

    /* empty message (type only is the minimum in practice, but 0 bytes must not break) */
    nfrag = 0;
    gp_fragment(msg, 1, 20, &seq, collect, NULL);
    CHECK(nfrag == 1 && frag_len[0] == 2 && (frags[0][0] & (GP_F_FIRST | GP_F_FINAL)) == (GP_F_FIRST | GP_F_FINAL),
          "single fragment");
}

/* INFO since 1.3: the signing-key digest and firmware hash appended; older INFO still decodes */
static void test_info_ids(void)
{
    printf("INFO with key digest and firmware hash\n");
    gp_msg_t m, d;
    uint8_t b[GP_MAX_MSG];
    memset(&m, 0, sizeof(m));
    m.type = GP_INFO;
    strcpy(m.u.info.fw, "t2link 1.3.1");
    strcpy(m.u.info.board, "T-2Can");
    size_t n0 = gp_encode(&m, b, sizeof(b));
    CHECK(n0 && gp_decode(b, n0, &d) && !d.u.info.has_ids, "without: decodes, no ids");
    m.u.info.has_ids = true;
    for (int i = 0; i < 32; i++) { m.u.info.key_digest[i] = (uint8_t)(i + 1); m.u.info.fw_sha256[i] = (uint8_t)(0xA0 + i); }
    size_t n = gp_encode(&m, b, sizeof(b));
    CHECK(n == n0 + 64, "64 bytes appended: %u", (unsigned)(n - n0));
    CHECK(gp_decode(b, n, &d) && d.u.info.has_ids && memcmp(d.u.info.key_digest, m.u.info.key_digest, 32) == 0 &&
          memcmp(d.u.info.fw_sha256, m.u.info.fw_sha256, 32) == 0 && strcmp(d.u.info.fw, "t2link 1.3.1") == 0, "round trip");
    CHECK(gp_decode(b, n - 10, &d) && !d.u.info.has_ids, "cut short: ids ignored");
}

/* BMS with the 12 V charger block (since 1.3.2); without it still decodes */
static void test_bms_victron(void)
{
    printf("BMS with the 12 V charger block\n");
    gp_msg_t m, d;
    uint8_t b[GP_MAX_MSG];
    memset(&m, 0, sizeof(m));
    m.type = GP_BMS;
    m.u.bms.vic_flags = 1; m.u.bms.vic_age_ms = 1234; m.u.bms.vic_state = 5; m.u.bms.vic_error = 0;
    m.u.bms.vic_v = 13.49f; m.u.bms.vic_a = 7.5f; m.u.bms.vic_temp = -3;
    size_t n = gp_encode(&m, b, sizeof(b));
    CHECK(n && gp_decode(b, n, &d) && d.u.bms.vic_flags == 1 && d.u.bms.vic_age_ms == 1234 && d.u.bms.vic_state == 5 &&
          d.u.bms.vic_v == 13.49f && d.u.bms.vic_a == 7.5f && d.u.bms.vic_temp == -3, "round trip");
    CHECK(gp_decode(b, n - GP_BMS_CTL_BLOCK - GP_BMS_VIC_BLOCK, &d) && d.u.bms.vic_flags == 0, "older message: no block");
}

/* BMS with the charger control block (since 1.3.4) */
static void test_bms_ctl(void)
{
    printf("BMS with the charger control block\n");
    gp_msg_t m, d;
    uint8_t b[GP_MAX_MSG];
    memset(&m, 0, sizeof(m));
    m.type = GP_BMS;
    m.u.bms.ctl_flags = GP_CTL_BUS_B | GP_CTL_ON | GP_CTL_LOW; m.u.bms.ctl_why = GP_CTL_WHY_NONE;
    m.u.bms.ctl_charge_flags = 2; m.u.bms.ctl_v = 57.6f; m.u.bms.ctl_a = 3.0f;
    size_t n = gp_encode(&m, b, sizeof(b));
    CHECK(n && gp_decode(b, n, &d) && d.u.bms.ctl_flags == (GP_CTL_BUS_B | GP_CTL_ON | GP_CTL_LOW) && d.u.bms.ctl_charge_flags == 2 &&
          d.u.bms.ctl_v == 57.6f && d.u.bms.ctl_a == 3.0f, "round trip");
    CHECK(gp_decode(b, n - GP_BMS_CTL_BLOCK, &d) && d.u.bms.ctl_flags == 0 && d.u.bms.ctl_v == 0, "older message: no block");
    CHECK(gp_decode(b, n - GP_BMS_WIFI_BLOCK - 3, &d) && d.u.bms.ctl_flags == 0, "partial block ignored");
}

/* BMS block 5 (since 1.5.0), WIFI_SET's limits */
static void test_wifi(void)
{
    printf("WiFi: BMS block 5, WIFI_SET limits\n");
    gp_msg_t m, d;
    uint8_t b[GP_MAX_MSG];
    memset(&m, 0, sizeof(m));
    m.type = GP_BMS;
    m.u.bms.ctl_flags = GP_CTL_PAUSE; m.u.bms.ctl_bursts = 3; m.u.bms.wifi_flags = GP_WIFI_ON; m.u.bms.wifi_rssi = -70; m.u.bms.wifi_slot = 2;
    size_t n = gp_encode(&m, b, sizeof(b));
    CHECK(n && gp_decode(b, n, &d) && d.u.bms.ctl_flags == GP_CTL_PAUSE && d.u.bms.ctl_bursts == 3 && d.u.bms.wifi_rssi == -70 &&
          d.u.bms.wifi_slot == 2, "block 5 round trip");
    CHECK(gp_decode(b, n - GP_BMS_WIFI_BLOCK, &d) && d.u.bms.ctl_flags == GP_CTL_PAUSE && d.u.bms.ctl_bursts == 0 &&
          d.u.bms.wifi_flags == 0, "older message: no block 5");
    CHECK(gp_decode(b, n - 1, &d) && d.u.bms.wifi_slot == 0 && d.u.bms.ctl_bursts == 0, "partial block 5 ignored");
    /* WIFI_SET: a password of 64 is taken, 65 refused (not cut) */
    uint8_t q[200] = { GP_REQ_WIFI_SET, 1, 1, 4, 'b', 'o', 'a', 't', 64 };
    memset(q + 9, 'p', 65);
    CHECK(gp_decode(q, 9 + 64, &d) && strlen(d.u.wifi_set.pass) == 64 && strcmp(d.u.wifi_set.ssid, "boat") == 0, "64-byte password");
    q[8] = 65;
    CHECK(!gp_decode(q, 9 + 65, &d), "65-byte password taken");
    q[3] = 33;
    CHECK(!gp_decode(q, 4 + 33 + 1, &d), "33-byte SSID taken");
}

static void test_malformed(void)
{
    printf("malformed input\n");
    gp_msg_t m;
    uint8_t b[GP_MAX_MSG];
    CHECK(!gp_decode(b, 0, &m), "empty");
    b[0] = 0x55;
    CHECK(!gp_decode(b, 1, &m), "unknown type");
    for (int i = 0; i < nv; i++) {                          /* every truncation is rejected */
        size_t n = gp_encode(&V[i].m, b, sizeof(b));
        bool all = true;
        /* SELECTION's last byte (flags) was appended later: without it, it's an older device's message */
        size_t last = V[i].m.type == GP_SELECTION ? n - 1 : V[i].m.type == GP_BMS ? n - GP_BMS_V14_BLOCK - GP_BMS_CHG_BLOCK - GP_BMS_VIC_BLOCK - GP_BMS_CTL_BLOCK - GP_BMS_WIFI_BLOCK : n;   /* appended blocks */
        for (size_t k = 1; k < last; k++) if (gp_decode(b, k, &m)) all = false;
        CHECK(all, "%s: a truncated message decoded", V[i].name);
        b[n] = 0xEE;                                        /* trailing bytes: newer version */
        CHECK(gp_decode(b, n + 1, &m), "%s: trailing byte rejected", V[i].name);
    }
    uint8_t s[] = { GP_SAMPLES, 1, 0, 0, 0, 0, 200 };       /* count beyond GP_MAX_ITEMS */
    CHECK(!gp_decode(s, sizeof(s), &m), "too many items");
    CHECK(gp_encode(&V[0].m, b, 5) == 0, "small buffer");
    uint8_t q[8];
    CHECK(gp_req_sig_set(q, sizeof(q), 8, 1, 3, 20) == 8, "request helper length");
    size_t n = gp_encode(&V[3].m, b, sizeof(b));            /* selection without the flags byte */
    CHECK(gp_decode(b, n - 1, &m) && m.u.selection.flags == 0 && m.u.selection.n == 3, "older SELECTION accepted");
    n = gp_encode(&V[24].m, b, sizeof(b));                  /* BMS without the appended blocks */
    size_t blocks = GP_BMS_V14_BLOCK + GP_BMS_CHG_BLOCK + GP_BMS_VIC_BLOCK + GP_BMS_CTL_BLOCK;
    CHECK(V[24].m.type == GP_BMS && gp_decode(b, n - blocks, &m) && m.u.bms.proto == 0 && m.u.bms.serial == 0x12345678,
          "older BMS accepted");
    CHECK(gp_decode(b, n - blocks + 10, &m) && m.u.bms.proto == 0 && m.u.bms.min_to_full == 0, "partial v1.4 block ignored");
    size_t c = GP_BMS_CTL_BLOCK;
    CHECK(gp_decode(b, n - c - GP_BMS_VIC_BLOCK - GP_BMS_CHG_BLOCK, &m) && m.u.bms.proto == 1 && m.u.bms.chg_flags == 0, "BMS without the charger block");
    CHECK(gp_decode(b, n - c - GP_BMS_VIC_BLOCK - 5, &m) && m.u.bms.proto == 1 && m.u.bms.chg_v == 0, "partial charger block ignored");
    CHECK(gp_decode(b, n - c - 5, &m) && m.u.bms.chg_status == GP_CHG_S_OVERTEMP && m.u.bms.vic_flags == 0, "partial 12 V charger block ignored");
    CHECK(gp_decode(b, n, &m) && m.u.bms.chg_status == GP_CHG_S_OVERTEMP && m.u.bms.chg_max_a == 40.0f, "charger block");
    uint8_t big[] = { GP_REQ_OTA_DATA, 1, 0, 0, 0, 0, 0xFF, 0x0F };   /* n = 4095 > GP_OTA_CHUNK_MAX */
    CHECK(!gp_decode(big, sizeof(big), &m), "OTA chunk too large");
}

int main(int argc, char **argv)
{
    const char *path = "clients/js/test/vectors.txt";
    bool write = argc > 1 && strcmp(argv[1], "--write") == 0;
    build_vectors();

    printf("round trip\n");
    static char lines[NV][2 * GP_MAX_MSG + 64];
    for (int i = 0; i < nv; i++) {
        uint8_t b[GP_MAX_MSG];
        size_t n = gp_encode(&V[i].m, b, sizeof(b));
        CHECK(n > 0, "%s: encode", V[i].name);
        gp_msg_t d;
        bool ok = gp_decode(b, n, &d);
        if (ok && d.type == GP_REQ_OTA_DATA)                /* data points into b */
            ok = d.u.ota.req_id == V[i].m.u.ota.req_id && d.u.ota.offset == V[i].m.u.ota.offset &&
                 d.u.ota.n == V[i].m.u.ota.n && memcmp(d.u.ota.data, V[i].m.u.ota.data, d.u.ota.n) == 0;
        else if (ok && (d.type == GP_LAYOUT || d.type == GP_REQ_LAYOUT_PUT))
            ok = d.u.layout.req_id == V[i].m.u.layout.req_id && d.u.layout.total == V[i].m.u.layout.total &&
                 d.u.layout.offset == V[i].m.u.layout.offset && d.u.layout.n == V[i].m.u.layout.n &&
                 memcmp(d.u.layout.data, V[i].m.u.layout.data, d.u.layout.n) == 0;
        else if (ok) ok = memcmp(&d, &V[i].m, sizeof(d)) == 0;
        CHECK(ok, "%s: decode differs", V[i].name);
        char h[2 * GP_MAX_MSG + 1];
        hex(b, n, h);
        snprintf(lines[i], sizeof(lines[i]), "%s %s", V[i].name, h);
    }

    if (write) {
        FILE *f = fopen(path, "w");
        if (!f) { printf("can't write %s\n", path); return 1; }
        fprintf(f, "# Golden vectors: written by tests/host/proto_test --write, checked by both tests.\n");
        for (int i = 0; i < nv; i++) fprintf(f, "%s\n", lines[i]);
        fclose(f);
        printf("wrote %s\n", path);
    } else {
        FILE *f = fopen(path, "r");
        CHECK(f != NULL, "missing %s (run from the project root)", path);
        if (f) {
            char line[2 * GP_MAX_MSG + 64];
            int k = 0;
            while (fgets(line, sizeof(line), f)) {
                if (line[0] == '#') continue;
                line[strcspn(line, "\r\n")] = '\0';
                CHECK(k < nv && strcmp(line, lines[k]) == 0, "vector %d differs from the file", k);
                k++;
            }
            CHECK(k == nv, "%d vectors in the file, %d expected", k, nv);
            fclose(f);
        }
    }

    test_fragments();
    test_info_ids();
    test_bms_victron();
    test_bms_ctl();
    test_wifi();
    test_malformed();
    printf("\n%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
