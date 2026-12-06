/*
 * gen4_signals.c -- monitoring signal table, Gen4 firmware 0705.0014 object dictionary.
 *
 * Scalings and units are copied from the OD. 0x606C (velocity) is 32-bit in this OD
 * version and 16-bit in older ones; the size is taken from the SDO response, so both work.
 */
#include "gen4_signals.h"
#include <string.h>

#define S(key, name, idx, sub, sgn, scale, unit, grp) \
    { key, name, idx, sub, sgn, scale, unit, SIG_GRP_##grp }

const gen4_signal_t gen4_signals[] = {
    /* power stage */
    S("vbat",        "Battery voltage",                 0x5100,  1, false, 0.0625f,          "V",     POWER),
    S("vcap",        "Capacitor voltage",               0x5100,  3, false, 0.0625f,          "V",     POWER),
    S("ibat",        "Battery current",                 0x5100,  2, true,  0.0625f,          "A",     POWER),

    /* motor */
    S("rpm",         "Velocity",                        0x606C,  0, true,  1.0f,             "rpm",   MOTOR),
    S("trq_dem",     "Torque demand value",             0x4602, 11, true,  0.0625f,          "Nm",    MOTOR),
    S("trq_act",     "Torque actual value",             0x4602, 12, true,  0.0625f,          "Nm",    MOTOR),
    S("trq_tgt_pct", "Target torque",                   0x6071,  0, true,  0.1f,             "%pk",   MOTOR),
    S("trq_dem_pct", "Torque demand",                   0x6074,  0, true,  0.1f,             "%pk",   MOTOR),
    S("trq_act_pct", "Torque",                          0x6077,  0, true,  0.1f,             "%pk",   MOTOR),
    S("i_ac",        "Current (RMS)",                   0x6078,  0, true,  1.0f,             "A",     MOTOR),
    S("v_ac",        "Actual AC motor voltage",         0x4600, 13, true,  0.0625f,          "V",     MOTOR),
    S("f_elec",      "Electrical output frequency",     0x4600, 15, true,  0.0625f,          "rad/s", MOTOR),
    S("slip",        "Slip frequency",                  0x4600,  1, true,  0.00390625f,      "rad/s", MOTOR),

    /* current / voltage control (FOC) */
    S("id",          "Id",                              0x4600,  7, true,  0.0625f,          "A",     FOC),
    S("iq",          "Iq",                              0x4600,  8, true,  0.0625f,          "A",     FOC),
    S("id_ref",      "Target Id",                       0x4600,  5, true,  0.0625f,          "A",     FOC),
    S("iq_ref",      "Target Iq",                       0x4600,  6, true,  0.0625f,          "A",     FOC),
    S("ud",          "Ud",                              0x4600,  9, true,  0.0625f,          "V",     FOC),
    S("uq",          "Uq",                              0x4600, 10, true,  0.0625f,          "V",     FOC),
    S("mod",         "Voltage modulation",              0x4600, 11, true,  0.390625f,        "%",     FOC),
    S("id_pred",     "Id ref from PMAC predictive scheme", 0x4602, 42, true, 0.0625f,        "A",     FOC),
    S("i_vlim",      "Voltage limit circle magnitude",  0x4602, 31, true,  1.0f,             "A",     FOC),
    S("id_flux_max", "Maximum fluxing current",         0x4602, 32, true,  1.0f,             "A",     FOC),
    S("iq_max",      "Maximum iq allowed",              0x4602, 33, true,  1.0f,             "A",     FOC),

    /* temperatures */
    S("t_motor",     "Motor temperature 1 (measured)",  0x4600,  3, true,  1.0f,             "degC",  TEMP),
    S("t_motor_est", "Motor temperature estimate",      0x4602,  8, true,  1.0f,             "degC",  TEMP),
    S("t_hs",        "Heatsink temperature",            0x5100,  4, true,  1.0f,             "degC",  TEMP),

    /* limits and cutbacks */
    S("trq_max",     "Maximum torque",                  0x4602, 13, true,  0.0625f,          "Nm",    LIMIT),
    S("trq_plim",    "Maximum power limit torque",      0x4602, 14, true,  0.0625f,          "Nm",    LIMIT),
    S("cb_temp",     "Motor temperature/torque cutback",0x4602,  1, false, 0.00390625f,      "",      LIMIT),
    S("cb_volt",     "Drive torque voltage cutback",    0x4602, 16, false, 3.0517578125e-5f, "",      LIMIT),
    S("cb_ibat_mot", "Battery current motoring cutback",0x4602, 40, false, 1.52587890625e-5f,"",      LIMIT),
    S("cb_ibat_reg", "Battery current regen cutback",   0x4602, 41, false, 1.52587890625e-5f,"",      LIMIT),

    /* status */
    S("status",      "Statusword",                      0x6041,  0, false, 1.0f,             "",      STATUS),
    S("drive_state", "Traction drive state",            0x2720,  2, false, 1.0f,             "",      STATUS),
    S("fault",       "Highest priority active fault",   0x5320,  0, false, 1.0f,             "",      STATUS),
    S("n_faults",    "Number of active faults",         0x5300,  1, false, 1.0f,             "",      STATUS),
    S("nmt",         "NMT state",                       0x5110,  0, false, 1.0f,             "",      STATUS),
    S("vspeed",      "Vehicle speed",                   0x2721,  0, true,  0.0625f,          "km/h",  STATUS),
    S("throttle_v",  "Throttle input voltage",          0x2220,  0, true,  0.00390625f,      "V",     STATUS),
    S("level",       "Access level",                    0x5000,  1, false, 1.0f,             "",      STATUS),
};

const size_t gen4_signal_count = sizeof(gen4_signals) / sizeof(gen4_signals[0]);

const gen4_signal_t *gen4_signal_find(const char *key)
{
    for (size_t i = 0; i < gen4_signal_count; i++) {
        if (strcmp(gen4_signals[i].key, key) == 0) return &gen4_signals[i];
    }
    return NULL;
}

const char *gen4_signal_group_name(gen4_sig_group_t g)
{
    switch (g) {
    case SIG_GRP_POWER:  return "power";
    case SIG_GRP_MOTOR:  return "motor";
    case SIG_GRP_FOC:    return "foc";
    case SIG_GRP_TEMP:   return "temp";
    case SIG_GRP_LIMIT:  return "limit";
    case SIG_GRP_STATUS: return "status";
    default:             return "?";
    }
}

float gen4_signal_scale(const gen4_signal_t *s, uint32_t od_revision)
{
    uint16_t rev = (uint16_t)(od_revision & 0xFFFFu);
    /* slip: 2*pi/256 rad/s per bit in the EDS files of OD revisions 0x01..0x1E,
     * 1/256 from 0x21 on (0x1F/0x20 not seen; treated as the older scale) */
    if (s->idx == 0x4600 && s->sub == 1 && rev != 0 && rev < 0x21) return 0.0245436926f;
    return s->scale;
}

int gen4_signal_decode(const gen4_signal_t *s, const sdo_result_t *res, int64_t *raw, float *value)
{
    if (res->err != SDO_OK) return res->err;
    int64_t v = 0;
    int r = sdo_result_int(res, s->is_signed, &v);
    if (r != SDO_OK) return r;
    if (raw) *raw = v;
    if (value) *value = (float)v * s->scale;
    return SDO_OK;
}
