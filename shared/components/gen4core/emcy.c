/*
 * emcy.c -- EMCY decoding and the active-fault set. See emcy.h.
 */
#include "emcy.h"
#include <string.h>

bool gen4_emcy_decode(const can_frame_t *f, gen4_emcy_t *out)
{
    if (f->ext || f->rtr || f->id < 0x81u || f->id > 0xFFu || f->dlc < 5) return false;
    uint8_t d[8] = { 0 };
    memcpy(d, f->data, f->dlc > 8 ? 8 : f->dlc);

    memset(out, 0, sizeof(*out));
    out->node       = (uint8_t)(f->id - 0x80u);
    out->error_code = (uint16_t)(d[0] | (d[1] << 8));
    out->error_reg  = d[2];
    out->fault_id   = (uint16_t)(d[3] | (d[4] << 8));
    out->data[0] = d[5]; out->data[1] = d[6]; out->data[2] = d[7];

    if (out->error_code != 0)      out->kind = EMCY_FAULT_SET;
    else if (out->fault_id != 0)   out->kind = EMCY_FAULT_CLEARED;
    else                           out->kind = EMCY_ALL_CLEARED;
    return true;
}

/* CiA 301 table 21 (emergency error code classes) */
const char *canopen_error_class(uint16_t c)
{
    switch (c) {
    case 0x8110: return "CAN overrun (objects lost)";
    case 0x8120: return "CAN in error passive mode";
    case 0x8130: return "Life guard or heartbeat error";
    case 0x8140: return "Recovered from bus off";
    case 0x8150: return "CAN-ID collision";
    case 0x8210: return "PDO not processed due to length error";
    case 0x8220: return "PDO length exceeded";
    default: break;
    }
    switch (c >> 8) {
    case 0x00: return "Error reset or no error";
    case 0x10: return "Generic error";
    case 0x20: return "Current";
    case 0x21: return "Current, device input side";
    case 0x22: return "Current inside the device";
    case 0x23: return "Current, device output side";
    case 0x30: return "Voltage";
    case 0x31: return "Mains voltage";
    case 0x32: return "Voltage inside the device";
    case 0x33: return "Output voltage";
    case 0x40: return "Temperature";
    case 0x41: return "Ambient temperature";
    case 0x42: return "Device temperature";
    case 0x50: return "Device hardware";
    case 0x60: return "Device software";
    case 0x61: return "Internal software";
    case 0x62: return "User software";
    case 0x63: return "Data set";
    case 0x70: return "Additional modules";
    case 0x80: return "Monitoring";
    case 0x81: return "Communication";
    case 0x82: return "Protocol error";
    case 0x90: return "External error";
    case 0xF0: return "Additional functions";
    case 0xFF: return "Device specific";
    default:   return "Unknown error class";
    }
}

void gen4_fault_set_clear(gen4_fault_set_t *s)
{
    s->n = 0;
    s->overflow = false;
}

bool gen4_fault_set_add(gen4_fault_set_t *s, uint16_t id)
{
    for (uint8_t i = 0; i < s->n; i++) if (s->id[i] == id) return false;
    if (s->n >= GEN4_MAX_ACTIVE_FAULTS) { s->overflow = true; return false; }
    s->id[s->n++] = id;
    return true;
}

bool gen4_fault_set_remove(gen4_fault_set_t *s, uint16_t id)
{
    for (uint8_t i = 0; i < s->n; i++) {
        if (s->id[i] == id) {
            memmove(&s->id[i], &s->id[i + 1], (size_t)(s->n - i - 1) * sizeof(s->id[0]));
            s->n--;
            return true;
        }
    }
    return false;
}

bool gen4_fault_set_apply(gen4_fault_set_t *s, const gen4_emcy_t *m)
{
    switch (m->kind) {
    case EMCY_FAULT_SET:     return gen4_fault_set_add(s, m->fault_id);
    case EMCY_FAULT_CLEARED: return gen4_fault_set_remove(s, m->fault_id);
    case EMCY_ALL_CLEARED: {
        bool changed = s->n > 0;
        gen4_fault_set_clear(s);
        return changed;
    }
    default: return false;
    }
}
