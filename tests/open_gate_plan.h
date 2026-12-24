/* SPDX-License-Identifier: GPL-2.0-only */
/* Record layouts of the stock request 161 replays. */
#ifndef OPEN_GATE_PLAN_H
#define OPEN_GATE_PLAN_H
#include <stdint.h>

/* Type 25 has two banks. Type 28 is contiguous. These are descriptions
 * of private allocations, never pointers to writable stock tables. */
enum {
    PRO_GATE_RAW_COUNT = 8, PRO_GATE_OUTPUT_MAX = 22,
    PRO_GATE_PITCH = 7936, PRO_GATE_ROWS = 3072,
    PRO_GATE_RAW_SIZE = PRO_GATE_PITCH * PRO_GATE_ROWS,
    PRO_GATE_OFFSET = PRO_GATE_PITCH * 66 + 128,
    PRO_GATE_SCRATCH = 0x92938, PRO_GATE_WORK_ROWS = 2996,
    PRO_GATE_VERSION = 1
};

typedef struct {
    uint32_t version, pool, selection, active_field;
    uint32_t request, width, height, output_count;
    uint32_t geometry[72];
    uint32_t raw[PRO_GATE_RAW_COUNT][12];
    uint32_t output[PRO_GATE_OUTPUT_MAX][12];
} ProGatePlan;

/* Metadata copied at producer completion. The job owner supplies the
 * actual published addresses and frame notices, never an "enable" flag. */
typedef struct {
    uint32_t mode;
    uint32_t geometry[72];
    uint32_t slots[PRO_GATE_RAW_COUNT][12];
    uint32_t published[PRO_GATE_RAW_COUNT][4];
    uint32_t frame[PRO_GATE_RAW_COUNT][7];
} ProGateDelivery;

/* Copy the output allocation before the resize code changes the payload
 * length in its private working descriptor. */
typedef struct {
    uint32_t pool, selection, active_field, count;
    uint32_t slots[PRO_GATE_OUTPUT_MAX][12];
} ProGateOutput;

/* The recorder row lookup and the sensor/ISP consume different IDs. */
typedef struct {
    uint32_t request, row_request, geometry_id, coordinate_selector;
} ProGateSource;

#endif
