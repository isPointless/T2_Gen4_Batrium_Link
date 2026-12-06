/*
 * gen4_faults.h -- Gen4 fault descriptions, looked up by the 16-bit fault ID that the
 * controller sends in its EMCY messages (bytes 3-4) and lists in 0x5300.
 *
 * The table (gen4_faults_table.c) is generated from the Gen4 fault list
 * (Fault_codes.xml) by tools/gen_fault_table.py. IDs not in the table can be named by the controller
 * itself through 0x5610 (see gen4_fault_name_read in gen4.h).
 */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GEN4_FAULT_PROD_LV 1u
#define GEN4_FAULT_PROD_HV 2u
#define GEN4_FAULT_PROD_DC 4u

typedef struct {
    uint16_t    id;        /* fault ID, e.g. 0x5041                    */
    uint8_t     level;     /* severity 1 (warning) .. 5 (severe)        */
    uint8_t     products;  /* GEN4_FAULT_PROD_* mask, 0 = not specific  */
    const char *display;   /* display code, e.g. F41001 */
    const char *message;
    const char *cause;
    const char *action;
} gen4_fault_info_t;

extern const gen4_fault_info_t gen4_fault_table[];
extern const size_t            gen4_fault_table_len;

/* NULL when the ID is not in the table. */
const gen4_fault_info_t *gen4_fault_find(uint16_t id);

/* Message text, or "Unknown fault" when not in the table. */
const char *gen4_fault_message(uint16_t id);

#ifdef __cplusplus
}
#endif
