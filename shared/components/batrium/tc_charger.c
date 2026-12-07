/*
 * tc_charger.c -- TC HK-M charger messages. See tc_charger.h.
 */
#include "tc_charger.h"

#include <string.h>

static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

void tc_init(tc_charger_t *c) { memset(c, 0, sizeof(*c)); }

bool tc_on_frame(tc_charger_t *c, const can_frame_t *f, uint32_t now_ms)
{
    if (!f->ext || f->rtr || f->dlc < 5) return false;
    if (f->id == TC_ID_STATUS) {
        c->out_v = (float)be16(f->data) * 0.1f;
        uint16_t a = be16(f->data + 2);
        c->out_a = (float)(a & 0x7FFF) * 0.1f * ((a & 0x8000) ? -1.0f : 1.0f);
        c->status = f->data[4];
        c->status_frames++;
        c->t_status_ms = now_ms;
        return true;
    }
    if (f->id == TC_ID_COMMAND) {
        c->max_v = (float)be16(f->data) * 0.1f;
        c->max_a = (float)be16(f->data + 2) * 0.1f;
        c->control = f->data[4];
        c->cmd_frames++;
        c->t_cmd_ms = now_ms;
        return true;
    }
    return false;
}

bool tc_status_alive(const tc_charger_t *c, uint32_t now_ms, uint32_t max_age_ms)
{
    return c->status_frames && now_ms - c->t_status_ms < max_age_ms;
}

bool tc_command_alive(const tc_charger_t *c, uint32_t now_ms, uint32_t max_age_ms)
{
    return c->cmd_frames && now_ms - c->t_cmd_ms < max_age_ms;
}

bool tc_charging(const tc_charger_t *c, uint32_t now_ms, uint32_t max_age_ms)
{
    return tc_status_alive(c, now_ms, max_age_ms) && !(c->status & 0x1Fu) && c->out_a > 0.2f;
}

/* 0.1 units, clamped to what fits */
static uint16_t tenths(float x, uint16_t max)
{
    if (!(x > 0.0f)) return 0;
    float t = x * 10.0f + 0.5f;
    return t >= (float)max ? max : (uint16_t)t;
}

static void frame(can_frame_t *f, uint32_t id)
{
    memset(f, 0, sizeof(*f));
    f->id = id;
    f->ext = true;
    f->dlc = 8;
}

void tc_encode_command(can_frame_t *f, float max_v, float max_a, uint8_t control)
{
    frame(f, TC_ID_COMMAND);
    uint16_t v = tenths(max_v, 0xFFFF), a = tenths(max_a, 0xFFFF);
    f->data[0] = (uint8_t)(v >> 8); f->data[1] = (uint8_t)v;
    f->data[2] = (uint8_t)(a >> 8); f->data[3] = (uint8_t)a;
    f->data[4] = control ? 1 : 0;
}

void tc_encode_status(can_frame_t *f, float out_v, float out_a, uint8_t status)
{
    frame(f, TC_ID_STATUS);
    uint16_t v = tenths(out_v, 0xFFFF);
    uint16_t a = out_a < 0.0f ? (uint16_t)(0x8000u | tenths(-out_a, 0x7FFF)) : tenths(out_a, 0x7FFF);
    f->data[0] = (uint8_t)(v >> 8); f->data[1] = (uint8_t)v;
    f->data[2] = (uint8_t)(a >> 8); f->data[3] = (uint8_t)a;
    f->data[4] = status;
}

static bool exact(const can_frame_t *f, uint32_t id)
{
    return f && f->ext && !f->rtr && f->dlc == 8 && f->id == id;
}

bool tc_tx_ok_battery_bus(const can_frame_t *f) { return exact(f, TC_ID_STATUS); }
bool tc_tx_ok_charger_bus(const can_frame_t *f) { return exact(f, TC_ID_COMMAND); }
