/*
 * gen4_proto.c -- Gen4 link data protocol. See gen4_proto.h and clients/PROTOCOL.md.
 */
#include "gen4_proto.h"
#include <string.h>

/* ---------------------------------------------------------------- writer */

void gp_w_init(gp_writer_t *w, uint8_t *buf, size_t cap)
{
    w->buf = buf; w->cap = cap; w->len = 0; w->overflow = false;
}

static void w_bytes(gp_writer_t *w, const void *p, size_t n)
{
    if (w->overflow || w->len + n > w->cap) { w->overflow = true; return; }
    memcpy(w->buf + w->len, p, n);
    w->len += n;
}

void gp_w_u8(gp_writer_t *w, uint8_t v) { w_bytes(w, &v, 1); }
void gp_w_u16(gp_writer_t *w, uint16_t v) { uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) }; w_bytes(w, b, 2); }
void gp_w_u32(gp_writer_t *w, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    w_bytes(w, b, 4);
}
void gp_w_f32(gp_writer_t *w, float v) { uint32_t u; memcpy(&u, &v, 4); gp_w_u32(w, u); }
void gp_w_str(gp_writer_t *w, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n > 255) n = 255;
    gp_w_u8(w, (uint8_t)n);
    w_bytes(w, s, n);
}
size_t gp_w_done(const gp_writer_t *w) { return w->overflow ? 0 : w->len; }

/* ---------------------------------------------------------------- reader */

typedef struct { const uint8_t *p; size_t len, off; bool bad; } rd_t;

static bool r_has(rd_t *r, size_t n) { if (r->bad || r->off + n > r->len) { r->bad = true; return false; } return true; }
static uint8_t r_u8(rd_t *r) { return r_has(r, 1) ? r->p[r->off++] : 0; }
static uint16_t r_u16(rd_t *r)
{
    if (!r_has(r, 2)) return 0;
    uint16_t v = (uint16_t)(r->p[r->off] | (r->p[r->off + 1] << 8));
    r->off += 2;
    return v;
}
static uint32_t r_u32(rd_t *r)
{
    if (!r_has(r, 4)) return 0;
    const uint8_t *b = r->p + r->off;
    r->off += 4;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}
/* fields appended in a later version: 0 when absent (the message ends before them) */
static bool r_more(rd_t *r, size_t n) { return !r->bad && r->off + n <= r->len; }
static uint8_t r_opt_u8(rd_t *r) { return r_more(r, 1) ? r->p[r->off++] : 0; }
static float r_f32(rd_t *r) { uint32_t u = r_u32(r); float f; memcpy(&f, &u, 4); return f; }
static void r_str(rd_t *r, char *dst)
{
    size_t n = r_u8(r);
    dst[0] = '\0';
    if (!r_has(r, n)) return;
    size_t k = n < GP_STR_MAX - 1 ? n : GP_STR_MAX - 1;
    memcpy(dst, r->p + r->off, k);
    dst[k] = '\0';
    r->off += n;
}
/* a string of at most max bytes into dst (max + 1): false when longer (nothing cut) */
static bool r_str_max(rd_t *r, char *dst, size_t max)
{
    size_t n = r_u8(r);
    dst[0] = '\0';
    if (n > max || !r_has(r, n)) return false;
    memcpy(dst, r->p + r->off, n);
    dst[n] = '\0';
    r->off += n;
    return true;
}
/* list count, limited to what fits */
static uint8_t r_count(rd_t *r)
{
    uint8_t n = r_u8(r);
    if (n > GP_MAX_ITEMS) r->bad = true;
    return n;
}

/* ---------------------------------------------------------------- encode */

size_t gp_encode(const gp_msg_t *m, uint8_t *buf, size_t cap)
{
    gp_writer_t w;
    gp_w_init(&w, buf, cap);
    gp_w_u8(&w, m->type);
    switch (m->type) {
    case GP_INFO:
        gp_w_u8(&w, m->u.info.version); gp_w_u8(&w, m->u.info.n_signals);
        gp_w_u8(&w, m->u.info.max_nodes); gp_w_u8(&w, m->u.info.max_signals);
        gp_w_u8(&w, m->u.info.flags); gp_w_u32(&w, m->u.info.uptime_ms);
        gp_w_str(&w, m->u.info.fw); gp_w_str(&w, m->u.info.board);
        if (m->u.info.has_ids) {
            for (int i = 0; i < 32; i++) gp_w_u8(&w, m->u.info.key_digest[i]);
            for (int i = 0; i < 32; i++) gp_w_u8(&w, m->u.info.fw_sha256[i]);
        }
        break;
    case GP_SIGNAL:
        gp_w_u8(&w, m->u.signal.sig); gp_w_u16(&w, m->u.signal.idx); gp_w_u8(&w, m->u.signal.sub);
        gp_w_u8(&w, m->u.signal.flags); gp_w_u8(&w, m->u.signal.group); gp_w_f32(&w, m->u.signal.scale);
        gp_w_str(&w, m->u.signal.key); gp_w_str(&w, m->u.signal.name);
        gp_w_str(&w, m->u.signal.unit); gp_w_str(&w, m->u.signal.group_name);
        break;
    case GP_NODE:
        gp_w_u8(&w, m->u.node.id); gp_w_u8(&w, m->u.node.flags); gp_w_u8(&w, m->u.node.id_state);
        gp_w_u8(&w, m->u.node.nmt); gp_w_u8(&w, m->u.node.heard);
        gp_w_u32(&w, m->u.node.vendor); gp_w_u32(&w, m->u.node.product);
        gp_w_u32(&w, m->u.node.revision); gp_w_u32(&w, m->u.node.ago_ms);
        gp_w_str(&w, m->u.node.sw);
        break;
    case GP_SELECTION:
        if (m->u.selection.n > GP_MAX_ITEMS) return 0;
        gp_w_u8(&w, m->u.selection.node); gp_w_u32(&w, m->u.selection.resync_ms);
        gp_w_u8(&w, m->u.selection.n);
        for (uint8_t i = 0; i < m->u.selection.n; i++) {
            gp_w_u8(&w, m->u.selection.s[i].sig); gp_w_u8(&w, m->u.selection.s[i].state);
            gp_w_u32(&w, m->u.selection.s[i].period_ms);
        }
        gp_w_u8(&w, m->u.selection.flags);
        break;
    case GP_BMS:
        gp_w_u8(&w, m->u.bms.flags); gp_w_u8(&w, m->u.bms.have);
        gp_w_u32(&w, m->u.bms.base); gp_w_u32(&w, m->u.bms.age_ms);
        gp_w_f32(&w, m->u.bms.voltage); gp_w_f32(&w, m->u.bms.current); gp_w_f32(&w, m->u.bms.power);
        gp_w_f32(&w, m->u.bms.soc); gp_w_f32(&w, m->u.bms.soh);
        gp_w_f32(&w, m->u.bms.remaining_ah); gp_w_f32(&w, m->u.bms.nominal_ah);
        gp_w_u16(&w, m->u.bms.cell_min_mv); gp_w_u16(&w, m->u.bms.cell_max_mv); gp_w_u16(&w, m->u.bms.cell_avg_mv);
        gp_w_u8(&w, m->u.bms.cell_min_no); gp_w_u8(&w, m->u.bms.cell_max_no);
        gp_w_u8(&w, (uint8_t)m->u.bms.temp_min); gp_w_u8(&w, (uint8_t)m->u.bms.temp_max);
        gp_w_u8(&w, (uint8_t)m->u.bms.temp_avg);
        gp_w_u8(&w, m->u.bms.temp_min_no); gp_w_u8(&w, m->u.bms.temp_max_no);
        gp_w_u8(&w, m->u.bms.bypass);
        for (int i = 0; i < 6; i++) gp_w_u8(&w, m->u.bms.ctrl[i]);
        gp_w_u16(&w, m->u.bms.hw_version); gp_w_u16(&w, m->u.bms.fw_version); gp_w_u32(&w, m->u.bms.serial);
        gp_w_u8(&w, m->u.bms.proto); gp_w_u8(&w, m->u.bms.have2);
        gp_w_u8(&w, (uint8_t)m->u.bms.shunt_temp); gp_w_u8(&w, (uint8_t)m->u.bms.ambient_temp);
        gp_w_u16(&w, m->u.bms.min_to_full); gp_w_u16(&w, m->u.bms.min_to_empty);
        gp_w_u8(&w, m->u.bms.crit_mon[0]); gp_w_u8(&w, m->u.bms.crit_mon[1]);
        for (int i = 0; i < 3; i++) gp_w_u8(&w, m->u.bms.warn[i]);
        gp_w_f32(&w, m->u.bms.supply_v);
        gp_w_u8(&w, m->u.bms.chg_flags); gp_w_u32(&w, m->u.bms.chg_age_ms);
        gp_w_f32(&w, m->u.bms.chg_v); gp_w_f32(&w, m->u.bms.chg_a); gp_w_u8(&w, m->u.bms.chg_status);
        gp_w_f32(&w, m->u.bms.chg_max_v); gp_w_f32(&w, m->u.bms.chg_max_a); gp_w_u8(&w, m->u.bms.chg_control);
        gp_w_u8(&w, m->u.bms.vic_flags); gp_w_u32(&w, m->u.bms.vic_age_ms);
        gp_w_u8(&w, m->u.bms.vic_state); gp_w_u8(&w, m->u.bms.vic_error);
        gp_w_f32(&w, m->u.bms.vic_v); gp_w_f32(&w, m->u.bms.vic_a); gp_w_u8(&w, (uint8_t)m->u.bms.vic_temp);
        gp_w_u8(&w, m->u.bms.ctl_flags); gp_w_u8(&w, m->u.bms.ctl_why); gp_w_u8(&w, m->u.bms.ctl_charge_flags);
        gp_w_f32(&w, m->u.bms.ctl_v); gp_w_f32(&w, m->u.bms.ctl_a);
        gp_w_u8(&w, m->u.bms.ctl_bursts); gp_w_u8(&w, m->u.bms.wifi_flags); gp_w_u8(&w, (uint8_t)m->u.bms.wifi_rssi);
        gp_w_u8(&w, m->u.bms.wifi_slot);
        break;
    case GP_WIFI:
        if (m->u.wifi.n > GP_WIFI_NETS) return 0;
        gp_w_u8(&w, m->u.wifi.flags); gp_w_u8(&w, (uint8_t)m->u.wifi.rssi); gp_w_u8(&w, m->u.wifi.slot);
        for (int i = 0; i < 4; i++) gp_w_u8(&w, m->u.wifi.ip[i]);
        gp_w_u32(&w, m->u.wifi.packets); gp_w_u32(&w, m->u.wifi.decoded); gp_w_str(&w, m->u.wifi.status);
        gp_w_u8(&w, m->u.wifi.n);
        for (uint8_t i = 0; i < m->u.wifi.n; i++) { gp_w_str(&w, m->u.wifi.net[i].ssid); gp_w_u8(&w, m->u.wifi.net[i].flags); }
        break;
    case GP_REQ_WIFI_GET:
        gp_w_u8(&w, m->u.req.req_id);
        break;
    case GP_REQ_WIFI_SET:
        gp_w_u8(&w, m->u.wifi_set.req_id); gp_w_u8(&w, m->u.wifi_set.slot);
        gp_w_str(&w, m->u.wifi_set.ssid); gp_w_str(&w, m->u.wifi_set.pass);
        break;
    case GP_SETTINGS:
        if (m->u.settings.n > GP_MAX_ITEMS) return 0;
        gp_w_u8(&w, m->u.settings.n);
        for (uint8_t i = 0; i < m->u.settings.n; i++) {
            gp_w_u8(&w, m->u.settings.s[i].id); gp_w_u32(&w, m->u.settings.s[i].value);
        }
        break;
    case GP_SAMPLES:
        if (m->u.samples.n > GP_MAX_ITEMS) return 0;
        gp_w_u8(&w, m->u.samples.node); gp_w_u32(&w, m->u.samples.t_ms); gp_w_u8(&w, m->u.samples.n);
        for (uint8_t i = 0; i < m->u.samples.n; i++) {
            gp_w_u8(&w, m->u.samples.s[i].sig); gp_w_u8(&w, m->u.samples.s[i].status);
            gp_w_f32(&w, m->u.samples.s[i].value);
        }
        break;
    case GP_FAULTS:
        if (m->u.faults.n > GP_MAX_ITEMS) return 0;
        gp_w_u8(&w, m->u.faults.node); gp_w_u8(&w, m->u.faults.n);
        for (uint8_t i = 0; i < m->u.faults.n; i++) gp_w_u16(&w, m->u.faults.id[i]);
        break;
    case GP_EMCY:
        gp_w_u8(&w, m->u.emcy.node); gp_w_u8(&w, m->u.emcy.kind); gp_w_u16(&w, m->u.emcy.fault_id);
        gp_w_u16(&w, m->u.emcy.error_code); gp_w_u8(&w, m->u.emcy.error_reg);
        for (int i = 0; i < 3; i++) gp_w_u8(&w, m->u.emcy.data[i]);
        break;
    case GP_EVENT:
        gp_w_u8(&w, m->u.event.kind); gp_w_u8(&w, m->u.event.node);
        break;
    case GP_RESULT:
        gp_w_u8(&w, m->u.result.req_id); gp_w_u8(&w, m->u.result.status); gp_w_str(&w, m->u.result.text);
        break;
    case GP_LAYOUT: case GP_REQ_LAYOUT_PUT:
        if (m->u.layout.n > GP_LAYOUT_CHUNK || (m->u.layout.n && !m->u.layout.data)) return 0;
        if (m->type == GP_REQ_LAYOUT_PUT) gp_w_u8(&w, m->u.layout.req_id);
        gp_w_u16(&w, m->u.layout.total); gp_w_u16(&w, m->u.layout.offset); gp_w_u16(&w, m->u.layout.n);
        for (uint16_t i = 0; i < m->u.layout.n; i++) gp_w_u8(&w, m->u.layout.data[i]);
        break;
    case GP_REQ_LAYOUT_GET:
        gp_w_u8(&w, m->u.req.req_id);
        break;
    case GP_REQ_NAME:
        gp_w_u8(&w, m->u.name.req_id); gp_w_str(&w, m->u.name.name);
        break;

    case GP_REQ_INFO: case GP_REQ_CATALOG: case GP_REQ_NODES: case GP_REQ_SETTINGS:
        gp_w_u8(&w, m->u.req.req_id);
        break;
    case GP_REQ_SELECTION: case GP_REQ_NODE_ADD: case GP_REQ_NODE_DEL: case GP_REQ_SIG_CLEAR:
    case GP_REQ_MON_RESET: case GP_REQ_FAULTS:
        gp_w_u8(&w, m->u.req.req_id); gp_w_u8(&w, m->u.req.node);
        break;
    case GP_REQ_SIG_SET:
        gp_w_u8(&w, m->u.req.req_id); gp_w_u8(&w, m->u.req.node); gp_w_u8(&w, m->u.req.sig);
        gp_w_u32(&w, m->u.req.value);
        break;
    case GP_REQ_SIG_DEL:
        gp_w_u8(&w, m->u.req.req_id); gp_w_u8(&w, m->u.req.node); gp_w_u8(&w, m->u.req.sig);
        break;
    case GP_REQ_SET:
        gp_w_u8(&w, m->u.req.req_id); gp_w_u8(&w, m->u.req.setting); gp_w_u32(&w, m->u.req.value);
        break;
    case GP_REQ_RESYNC:
        gp_w_u8(&w, m->u.req.req_id); gp_w_u8(&w, m->u.req.node); gp_w_u32(&w, m->u.req.value);
        break;
    case GP_REQ_SUBSCRIBE:
        gp_w_u8(&w, m->u.req.req_id); gp_w_u8(&w, m->u.req.mask);
        break;
    case GP_REQ_BMS:
        gp_w_u8(&w, m->u.req.req_id);
        break;
    case GP_REQ_VIEW_END:
        gp_w_u8(&w, m->u.req.req_id); gp_w_u8(&w, m->u.req.node);
        break;
    case GP_REQ_OTA_BEGIN: case GP_REQ_CHG_TEST:
        gp_w_u8(&w, m->u.req.req_id); gp_w_u32(&w, m->u.req.value);
        break;
    case GP_REQ_OTA_DATA:
        if (m->u.ota.n > GP_OTA_CHUNK_MAX || (m->u.ota.n && !m->u.ota.data)) return 0;
        gp_w_u8(&w, m->u.ota.req_id); gp_w_u32(&w, m->u.ota.offset); gp_w_u16(&w, m->u.ota.n);
        for (uint16_t i = 0; i < m->u.ota.n; i++) gp_w_u8(&w, m->u.ota.data[i]);
        break;
    case GP_REQ_OTA_END: case GP_REQ_OTA_ABORT:
        gp_w_u8(&w, m->u.req.req_id);
        break;
    case GP_REQ_VIEW:
        if (m->u.view.n > GP_MAX_ITEMS) return 0;
        gp_w_u8(&w, m->u.view.req_id); gp_w_u8(&w, m->u.view.node); gp_w_u8(&w, m->u.view.n);
        for (uint8_t i = 0; i < m->u.view.n; i++) {
            gp_w_u8(&w, m->u.view.s[i].sig); gp_w_u32(&w, m->u.view.s[i].period_ms);
        }
        break;
    default:
        return 0;
    }
    return gp_w_done(&w);
}

/* ---------------------------------------------------------------- decode */

bool gp_decode(const uint8_t *msg, size_t len, gp_msg_t *m)
{
    rd_t r = { msg, len, 0, false };
    memset(m, 0, sizeof(*m));
    if (len == 0) return false;
    m->type = r_u8(&r);
    switch (m->type) {
    case GP_INFO:
        m->u.info.version = r_u8(&r); m->u.info.n_signals = r_u8(&r);
        m->u.info.max_nodes = r_u8(&r); m->u.info.max_signals = r_u8(&r);
        m->u.info.flags = r_u8(&r); m->u.info.uptime_ms = r_u32(&r);
        r_str(&r, m->u.info.fw); r_str(&r, m->u.info.board);
        if (!r.bad && r.len - r.off >= 64) {               /* older devices: not sent */
            m->u.info.has_ids = true;
            for (int i = 0; i < 32; i++) m->u.info.key_digest[i] = r_u8(&r);
            for (int i = 0; i < 32; i++) m->u.info.fw_sha256[i] = r_u8(&r);
        }
        break;
    case GP_SIGNAL:
        m->u.signal.sig = r_u8(&r); m->u.signal.idx = r_u16(&r); m->u.signal.sub = r_u8(&r);
        m->u.signal.flags = r_u8(&r); m->u.signal.group = r_u8(&r); m->u.signal.scale = r_f32(&r);
        r_str(&r, m->u.signal.key); r_str(&r, m->u.signal.name);
        r_str(&r, m->u.signal.unit); r_str(&r, m->u.signal.group_name);
        break;
    case GP_NODE:
        m->u.node.id = r_u8(&r); m->u.node.flags = r_u8(&r); m->u.node.id_state = r_u8(&r);
        m->u.node.nmt = r_u8(&r); m->u.node.heard = r_u8(&r);
        m->u.node.vendor = r_u32(&r); m->u.node.product = r_u32(&r);
        m->u.node.revision = r_u32(&r); m->u.node.ago_ms = r_u32(&r);
        r_str(&r, m->u.node.sw);
        break;
    case GP_SELECTION:
        m->u.selection.node = r_u8(&r); m->u.selection.resync_ms = r_u32(&r);
        m->u.selection.n = r_count(&r);
        for (uint8_t i = 0; i < m->u.selection.n && !r.bad; i++) {
            m->u.selection.s[i].sig = r_u8(&r); m->u.selection.s[i].state = r_u8(&r);
            m->u.selection.s[i].period_ms = r_u32(&r);
        }
        m->u.selection.flags = r_opt_u8(&r);
        break;
    case GP_BMS:
        m->u.bms.flags = r_u8(&r); m->u.bms.have = r_u8(&r);
        m->u.bms.base = r_u32(&r); m->u.bms.age_ms = r_u32(&r);
        m->u.bms.voltage = r_f32(&r); m->u.bms.current = r_f32(&r); m->u.bms.power = r_f32(&r);
        m->u.bms.soc = r_f32(&r); m->u.bms.soh = r_f32(&r);
        m->u.bms.remaining_ah = r_f32(&r); m->u.bms.nominal_ah = r_f32(&r);
        m->u.bms.cell_min_mv = r_u16(&r); m->u.bms.cell_max_mv = r_u16(&r); m->u.bms.cell_avg_mv = r_u16(&r);
        m->u.bms.cell_min_no = r_u8(&r); m->u.bms.cell_max_no = r_u8(&r);
        m->u.bms.temp_min = (int8_t)r_u8(&r); m->u.bms.temp_max = (int8_t)r_u8(&r); m->u.bms.temp_avg = (int8_t)r_u8(&r);
        m->u.bms.temp_min_no = r_u8(&r); m->u.bms.temp_max_no = r_u8(&r);
        m->u.bms.bypass = r_u8(&r);
        for (int i = 0; i < 6; i++) m->u.bms.ctrl[i] = r_u8(&r);
        m->u.bms.hw_version = r_u16(&r); m->u.bms.fw_version = r_u16(&r); m->u.bms.serial = r_u32(&r);
        if (r_more(&r, GP_BMS_V14_BLOCK)) {                 /* appended block (v1.4 fields), all or nothing */
            m->u.bms.proto = r_u8(&r); m->u.bms.have2 = r_u8(&r);
            m->u.bms.shunt_temp = (int8_t)r_u8(&r); m->u.bms.ambient_temp = (int8_t)r_u8(&r);
            m->u.bms.min_to_full = r_u16(&r); m->u.bms.min_to_empty = r_u16(&r);
            m->u.bms.crit_mon[0] = r_u8(&r); m->u.bms.crit_mon[1] = r_u8(&r);
            for (int i = 0; i < 3; i++) m->u.bms.warn[i] = r_u8(&r);
            m->u.bms.supply_v = r_f32(&r);
            if (r_more(&r, GP_BMS_CHG_BLOCK)) {             /* charger block, all or nothing */
                m->u.bms.chg_flags = r_u8(&r); m->u.bms.chg_age_ms = r_u32(&r);
                m->u.bms.chg_v = r_f32(&r); m->u.bms.chg_a = r_f32(&r); m->u.bms.chg_status = r_u8(&r);
                m->u.bms.chg_max_v = r_f32(&r); m->u.bms.chg_max_a = r_f32(&r); m->u.bms.chg_control = r_u8(&r);
            }
            if (r_more(&r, GP_BMS_VIC_BLOCK)) {             /* 12 V charger block */
                m->u.bms.vic_flags = r_u8(&r); m->u.bms.vic_age_ms = r_u32(&r);
                m->u.bms.vic_state = r_u8(&r); m->u.bms.vic_error = r_u8(&r);
                m->u.bms.vic_v = r_f32(&r); m->u.bms.vic_a = r_f32(&r); m->u.bms.vic_temp = (int8_t)r_u8(&r);
                if (r_more(&r, GP_BMS_CTL_BLOCK)) {         /* charger control block */
                    m->u.bms.ctl_flags = r_u8(&r); m->u.bms.ctl_why = r_u8(&r); m->u.bms.ctl_charge_flags = r_u8(&r);
                    m->u.bms.ctl_v = r_f32(&r); m->u.bms.ctl_a = r_f32(&r);
                    if (r_more(&r, GP_BMS_WIFI_BLOCK)) {    /* spoof bursts and WiFi */
                        m->u.bms.ctl_bursts = r_u8(&r); m->u.bms.wifi_flags = r_u8(&r);
                        m->u.bms.wifi_rssi = (int8_t)r_u8(&r); m->u.bms.wifi_slot = r_u8(&r);
                    }
                }
            }
        }
        break;
    case GP_SETTINGS:
        m->u.settings.n = r_count(&r);
        for (uint8_t i = 0; i < m->u.settings.n && !r.bad; i++) {
            m->u.settings.s[i].id = r_u8(&r); m->u.settings.s[i].value = r_u32(&r);
        }
        break;
    case GP_SAMPLES:
        m->u.samples.node = r_u8(&r); m->u.samples.t_ms = r_u32(&r); m->u.samples.n = r_count(&r);
        for (uint8_t i = 0; i < m->u.samples.n && !r.bad; i++) {
            m->u.samples.s[i].sig = r_u8(&r); m->u.samples.s[i].status = r_u8(&r);
            m->u.samples.s[i].value = r_f32(&r);
        }
        break;
    case GP_FAULTS:
        m->u.faults.node = r_u8(&r); m->u.faults.n = r_count(&r);
        for (uint8_t i = 0; i < m->u.faults.n && !r.bad; i++) m->u.faults.id[i] = r_u16(&r);
        break;
    case GP_EMCY:
        m->u.emcy.node = r_u8(&r); m->u.emcy.kind = r_u8(&r); m->u.emcy.fault_id = r_u16(&r);
        m->u.emcy.error_code = r_u16(&r); m->u.emcy.error_reg = r_u8(&r);
        for (int i = 0; i < 3; i++) m->u.emcy.data[i] = r_u8(&r);
        break;
    case GP_EVENT:
        m->u.event.kind = r_u8(&r); m->u.event.node = r_u8(&r);
        break;
    case GP_RESULT:
        m->u.result.req_id = r_u8(&r); m->u.result.status = r_u8(&r); r_str(&r, m->u.result.text);
        break;
    case GP_LAYOUT: case GP_REQ_LAYOUT_PUT:
        if (m->type == GP_REQ_LAYOUT_PUT) m->u.layout.req_id = r_u8(&r);
        m->u.layout.total = r_u16(&r); m->u.layout.offset = r_u16(&r); m->u.layout.n = r_u16(&r);
        if (m->u.layout.n > GP_LAYOUT_CHUNK || !r_more(&r, m->u.layout.n)) return false;
        m->u.layout.data = r.p + r.off;
        r.off += m->u.layout.n;
        break;
    case GP_REQ_LAYOUT_GET:
        m->u.req.req_id = r_u8(&r);
        break;
    case GP_REQ_NAME:
        m->u.name.req_id = r_u8(&r); r_str(&r, m->u.name.name);
        break;
    case GP_WIFI:
        m->u.wifi.flags = r_u8(&r); m->u.wifi.rssi = (int8_t)r_u8(&r); m->u.wifi.slot = r_u8(&r);
        for (int i = 0; i < 4; i++) m->u.wifi.ip[i] = r_u8(&r);
        m->u.wifi.packets = r_u32(&r); m->u.wifi.decoded = r_u32(&r); r_str(&r, m->u.wifi.status);
        m->u.wifi.n = r_u8(&r);
        if (m->u.wifi.n > GP_WIFI_NETS) return false;
        for (uint8_t i = 0; i < m->u.wifi.n && !r.bad; i++) {
            if (!r_str_max(&r, m->u.wifi.net[i].ssid, GP_WIFI_SSID_MAX)) return false;
            m->u.wifi.net[i].flags = r_u8(&r);
        }
        break;
    case GP_REQ_WIFI_GET:
        m->u.req.req_id = r_u8(&r);
        break;
    case GP_REQ_WIFI_SET:
        m->u.wifi_set.req_id = r_u8(&r); m->u.wifi_set.slot = r_u8(&r);
        /* whole or refused: a cut password would be a wrong one */
        if (!r_str_max(&r, m->u.wifi_set.ssid, GP_WIFI_SSID_MAX) || !r_str_max(&r, m->u.wifi_set.pass, GP_WIFI_PASS_MAX)) return false;
        break;

    case GP_REQ_INFO: case GP_REQ_CATALOG: case GP_REQ_NODES: case GP_REQ_SETTINGS:
        m->u.req.req_id = r_u8(&r);
        break;
    case GP_REQ_SELECTION: case GP_REQ_NODE_ADD: case GP_REQ_NODE_DEL: case GP_REQ_SIG_CLEAR:
    case GP_REQ_MON_RESET: case GP_REQ_FAULTS:
        m->u.req.req_id = r_u8(&r); m->u.req.node = r_u8(&r);
        break;
    case GP_REQ_SIG_SET:
        m->u.req.req_id = r_u8(&r); m->u.req.node = r_u8(&r); m->u.req.sig = r_u8(&r);
        m->u.req.value = r_u32(&r);
        break;
    case GP_REQ_SIG_DEL:
        m->u.req.req_id = r_u8(&r); m->u.req.node = r_u8(&r); m->u.req.sig = r_u8(&r);
        break;
    case GP_REQ_SET:
        m->u.req.req_id = r_u8(&r); m->u.req.setting = r_u8(&r); m->u.req.value = r_u32(&r);
        break;
    case GP_REQ_RESYNC:
        m->u.req.req_id = r_u8(&r); m->u.req.node = r_u8(&r); m->u.req.value = r_u32(&r);
        break;
    case GP_REQ_SUBSCRIBE:
        m->u.req.req_id = r_u8(&r); m->u.req.mask = r_u8(&r);
        break;
    case GP_REQ_BMS:
        m->u.req.req_id = r_u8(&r);
        break;
    case GP_REQ_VIEW_END:
        m->u.req.req_id = r_u8(&r); m->u.req.node = r_u8(&r);
        break;
    case GP_REQ_OTA_BEGIN: case GP_REQ_CHG_TEST:
        m->u.req.req_id = r_u8(&r); m->u.req.value = r_u32(&r);
        break;
    case GP_REQ_OTA_DATA:
        m->u.ota.req_id = r_u8(&r); m->u.ota.offset = r_u32(&r); m->u.ota.n = r_u16(&r);
        if (m->u.ota.n > GP_OTA_CHUNK_MAX || !r_more(&r, m->u.ota.n)) return false;
        m->u.ota.data = r.p + r.off;
        r.off += m->u.ota.n;
        break;
    case GP_REQ_OTA_END: case GP_REQ_OTA_ABORT:
        m->u.req.req_id = r_u8(&r);
        break;
    case GP_REQ_VIEW:
        m->u.view.req_id = r_u8(&r); m->u.view.node = r_u8(&r); m->u.view.n = r_count(&r);
        for (uint8_t i = 0; i < m->u.view.n && !r.bad; i++) {
            m->u.view.s[i].sig = r_u8(&r); m->u.view.s[i].period_ms = r_u32(&r);
        }
        break;
    default:
        return false;
    }
    return !r.bad;     /* trailing bytes are allowed: newer versions may append fields */
}

/* -------------------------------------------------------- request helpers */

static size_t req(uint8_t *buf, size_t cap, uint8_t type, uint8_t req_id, uint8_t node, uint8_t sig,
                  uint8_t setting, uint8_t mask, uint32_t value)
{
    gp_msg_t m;
    memset(&m, 0, sizeof(m));
    m.type = type;
    m.u.req.req_id = req_id; m.u.req.node = node; m.u.req.sig = sig;
    m.u.req.setting = setting; m.u.req.mask = mask; m.u.req.value = value;
    return gp_encode(&m, buf, cap);
}

size_t gp_req(uint8_t *buf, size_t cap, uint8_t type, uint8_t req_id)
{ return req(buf, cap, type, req_id, 0, 0, 0, 0, 0); }
size_t gp_req_node(uint8_t *buf, size_t cap, uint8_t type, uint8_t req_id, uint8_t node)
{ return req(buf, cap, type, req_id, node, 0, 0, 0, 0); }
size_t gp_req_sig_set(uint8_t *buf, size_t cap, uint8_t req_id, uint8_t node, uint8_t sig, uint32_t period_ms)
{ return req(buf, cap, GP_REQ_SIG_SET, req_id, node, sig, 0, 0, period_ms); }
size_t gp_req_sig_del(uint8_t *buf, size_t cap, uint8_t req_id, uint8_t node, uint8_t sig)
{ return req(buf, cap, GP_REQ_SIG_DEL, req_id, node, sig, 0, 0, 0); }
size_t gp_req_set(uint8_t *buf, size_t cap, uint8_t req_id, uint8_t setting, uint32_t value)
{ return req(buf, cap, GP_REQ_SET, req_id, 0, 0, setting, 0, value); }
size_t gp_req_resync(uint8_t *buf, size_t cap, uint8_t req_id, uint8_t node, uint32_t ms)
{ return req(buf, cap, GP_REQ_RESYNC, req_id, node, 0, 0, 0, ms); }
size_t gp_req_subscribe(uint8_t *buf, size_t cap, uint8_t req_id, uint8_t mask)
{ return req(buf, cap, GP_REQ_SUBSCRIBE, req_id, 0, 0, 0, mask, 0); }

/* ------------------------------------------------------------- fragments */

bool gp_fragment(const uint8_t *msg, size_t len, size_t frag_max, uint8_t *seq,
                 gp_emit_fn emit, void *user)
{
    if (frag_max < 2 || frag_max > GP_MAX_MSG + 1) frag_max = frag_max < 2 ? 2 : GP_MAX_MSG + 1;
    uint8_t f[GP_MAX_MSG + 1];
    size_t off = 0;
    do {
        size_t n = len - off < frag_max - 1 ? len - off : frag_max - 1;
        f[0] = (uint8_t)((*seq & GP_F_SEQ) | (off == 0 ? GP_F_FIRST : 0u) | (off + n == len ? GP_F_FINAL : 0u));
        *seq = (uint8_t)((*seq + 1u) & GP_F_SEQ);
        memcpy(&f[1], msg + off, n);
        if (!emit(user, f, n + 1)) return false;
        off += n;
    } while (off < len);
    return true;
}

void gp_reasm_init(gp_reasm_t *r)
{
    memset(r, 0, sizeof(*r));
}

size_t gp_reasm_feed(gp_reasm_t *r, const uint8_t *frag, size_t len)
{
    if (len < 1) return 0;
    uint8_t h = frag[0];
    uint8_t seq = h & GP_F_SEQ;
    if (r->seq_known && seq != r->next_seq && r->active) {     /* a fragment went missing */
        r->active = false;
        r->dropped++;
    }
    r->next_seq = (uint8_t)((seq + 1u) & GP_F_SEQ);
    r->seq_known = true;

    if (h & GP_F_FIRST) {
        if (r->active) r->dropped++;                           /* previous message incomplete */
        r->active = true;
        r->len = 0;
    } else if (!r->active) {
        return 0;                                              /* middle of a message we missed */
    }
    if (r->len + len - 1 > GP_MAX_MSG) { r->active = false; r->dropped++; return 0; }
    memcpy(r->buf + r->len, frag + 1, len - 1);
    r->len += len - 1;
    if (h & GP_F_FINAL) {
        r->active = false;
        return r->len;
    }
    return 0;
}

const char *gp_status_text(uint8_t s)
{
    switch (s) {
    case GP_OK:            return "ok";
    case GP_E_BAD_REQUEST: return "bad request";
    case GP_E_NODE:        return "unknown node";
    case GP_E_SIGNAL:      return "unknown signal";
    case GP_E_FULL:        return "no room";
    case GP_E_RANGE:       return "value out of range";
    case GP_E_BUSY:        return "busy";
    case GP_E_STORAGE:     return "storing failed";
    case GP_E_SETTING:     return "unknown setting";
    case GP_OK_RESTARTING: return "ok, restarting";
    case GP_E_UPDATE:      return "update failed";
    default:               return "?";
    }
}
