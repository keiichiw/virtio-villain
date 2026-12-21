/* SPDX-License-Identifier: Apache-2.0 */
#ifndef TLFS_STATE_H
#define TLFS_STATE_H

#include "tlfs/guest.h"

enum tlfs_state_case {
    TLFS_HYPERCALL_LIFECYCLE, TLFS_OS_ID_SHARED, TLFS_CLOCK_PROGRESS,
    TLFS_SINT_DEFAULT, TLFS_TIMER_DEFAULT, TLFS_CLOCK_READ_ONLY,
    TLFS_HYPERCALL_SHARED, TLFS_HYPERCALL_LOCK, TLFS_SYNIC_DEFAULT,
    TLFS_SINT_LOCAL, TLFS_TIMER_AUTOENABLE, TLFS_TIMER_STOP,
    TLFS_TIMER_ONESHOT, TLFS_TIMER_PERIODIC, TLFS_REFERENCE_TSC,
};

enum {
    TLFS_STATE_PAGE = 4096,
    TLFS_STATE_BASE = 0x10000,
    TLFS_STATE_CODE = TLFS_STATE_BASE + 3 * TLFS_STATE_PAGE,
    TLFS_STATE_IDT = TLFS_STATE_BASE + 4 * TLFS_STATE_PAGE,
    TLFS_STATE_IDT_LIMIT = 32 * 16 - 1,
    TLFS_STATE_GDT = TLFS_STATE_IDT + TLFS_STATE_PAGE / 2,
    TLFS_STATE_STACK = TLFS_STATE_BASE + 6 * TLFS_STATE_PAGE,
    TLFS_STATE_DATA = TLFS_STATE_STACK,
    TLFS_STATE_SIZE = 10 * TLFS_STATE_PAGE,
    TLFS_STATE_GP_PORT = TLFS_EXIT_PORT + 1,
    TLFS_STATE_FAULT_PORT = TLFS_EXIT_PORT + 2,
};

#define TLFS_ACCESS_CLOCK (1U << 1)
#define TLFS_ACCESS_SYNIC (1U << 2)
#define TLFS_ACCESS_TIMER (1U << 3)
#define TLFS_ACCESS_TSC_PAGE (1U << 9)
#define TLFS_ACCESS_HYPERCALL_LOCK (1U << 18)

struct tlfs_state {
    volatile enum tlfs_state_case scenario;
    uint32_t features;
    unsigned vp;
    unsigned status;
    unsigned step;
    uint64_t actual;
    uint64_t expected;
    uint64_t gp_resume;
};

test_result_t tlfs_run_state(enum tlfs_state_case scenario);
test_result_t tlfs_execute_state(enum tlfs_state_case scenario, uint32_t features, unsigned vps);
test_result_t tlfs_prepare_state(void *memory, enum tlfs_state_case scenario, uint32_t features);
test_result_t tlfs_finish_state(void *memory, unsigned port, uint8_t value);

#endif
