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
