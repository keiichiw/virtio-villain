/* SPDX-License-Identifier: Apache-2.0 */
#ifndef TLFS_STATE_H
#define TLFS_STATE_H

#include <stdbool.h>
#include "tlfs/guest.h"

enum tlfs_state_case {
    TLFS_HYPERCALL_LIFECYCLE, TLFS_OS_ID_SHARED, TLFS_CLOCK_PROGRESS,
    TLFS_SINT_DEFAULT, TLFS_TIMER_DEFAULT, TLFS_CLOCK_READ_ONLY,
    TLFS_HYPERCALL_SHARED, TLFS_HYPERCALL_LOCK, TLFS_SYNIC_DEFAULT,
    TLFS_SINT_LOCAL, TLFS_TIMER_AUTOENABLE, TLFS_TIMER_STOP,
    TLFS_TIMER_ONESHOT, TLFS_TIMER_PERIODIC, TLFS_REFERENCE_TSC,
    TLFS_SPIN_WAIT, TLFS_FLUSH_SPACE, TLFS_FLUSH_LIST,
    TLFS_SYNIC_VERSION, TLFS_SYNIC_VERSION_READ_ONLY, TLFS_SYNIC_PAGE_DEFAULT,
    TLFS_SYNIC_PAGE_LOCAL, TLFS_EOM_READ, TLFS_TIMER_DIRECT,
    TLFS_SINT_AUTO_EOI, TLFS_TPR_ALIAS, TLFS_EOI_WRITE_ONLY,
    TLFS_VP_RUNTIME, TLFS_TSC_PAGE_CONTROL,
};

/* Guest RAM. The first 2 MiB are identity mapped for long mode scenarios. */
enum {
    TLFS_STATE_PAGE = 4096,
    TLFS_STATE_BASE = 0x10000,
    TLFS_STATE_PT = TLFS_STATE_BASE + 3 * TLFS_STATE_PAGE,
    TLFS_STATE_IDT = TLFS_STATE_BASE + 5 * TLFS_STATE_PAGE,
    TLFS_STATE_GDT = TLFS_STATE_BASE + 6 * TLFS_STATE_PAGE,
    TLFS_STATE_IDT32 = TLFS_STATE_GDT + TLFS_STATE_PAGE / 2,
    TLFS_STATE_STACK = TLFS_STATE_BASE + 8 * TLFS_STATE_PAGE,
    TLFS_STATE_DATA = TLFS_STATE_STACK,
    TLFS_STATE_SCRATCH = TLFS_STATE_DATA + TLFS_STATE_PAGE,
    TLFS_STATE_SCRATCH_PAGES = 6,
    TLFS_STATE_CODE = TLFS_STATE_SCRATCH + TLFS_STATE_SCRATCH_PAGES * TLFS_STATE_PAGE,
    TLFS_STATE_CODE_SIZE = 4 * TLFS_STATE_PAGE,
    TLFS_STATE_SIZE = TLFS_STATE_CODE + TLFS_STATE_CODE_SIZE - TLFS_STATE_BASE,
    TLFS_STATE_GP_PORT = TLFS_EXIT_PORT + 1,
    TLFS_STATE_FAULT_PORT = TLFS_EXIT_PORT + 2,
    TLFS_STATE_VECTOR = 0x40,
};

/* CPUID 0x40000003 EAX privileges. */
#define TLFS_ACCESS_VP_RUNTIME (1U << 0)
#define TLFS_ACCESS_CLOCK (1U << 1)
#define TLFS_ACCESS_SYNIC (1U << 2)
#define TLFS_ACCESS_TIMER (1U << 3)
#define TLFS_ACCESS_APIC (1U << 4)
#define TLFS_ACCESS_TSC_PAGE (1U << 9)
/* CPUID 0x40000003 EDX features. */
#define TLFS_FEATURE_HYPERCALL_LOCK (1U << 18)
#define TLFS_FEATURE_DIRECT_TIMERS (1U << 19)
/* Hypercalls that require a CPUID 0x40000004 recommendation. */
#define TLFS_CALL_FLUSH (1U << 0)
#define TLFS_CALL_SPIN_WAIT (1U << 1)

struct tlfs_state_setup {
    enum tlfs_state_case scenario;
    uint32_t privileges;
    uint32_t features;
    uint32_t hypercalls;
    unsigned vps;
    bool protected_mode;
};

/* Initial VP state. Protected mode entries run flat 32 bit code without paging. */
struct tlfs_state_entry {
    uint64_t rip, rsp, cr0, cr3, cr4, efer, gdt, idt;
    uint16_t gdt_limit, idt_limit, code, data;
    bool long_mode;
};

struct tlfs_state {
    volatile enum tlfs_state_case scenario;
    uint32_t privileges;
    uint32_t features;
    uint32_t hypercalls;
    uint32_t vp;
    uint32_t status;
    uint32_t step;
    uint32_t missing_leaf;
    uint32_t missing_register;
    uint64_t actual;
    uint64_t expected;
    uint64_t gp_resume;
    uint64_t interrupt_time;
    volatile uint32_t interrupts;
    volatile uint32_t in_service;
};

test_result_t tlfs_run_state(enum tlfs_state_case scenario);
/* Provider hook. Runs the prepared guest on each VP in index order. */
test_result_t tlfs_execute_state(const struct tlfs_state_setup *setup);
test_result_t tlfs_prepare_state(void *memory, const struct tlfs_state_setup *setup,
                                 struct tlfs_state_entry *entry);
test_result_t tlfs_finish_state(void *memory, unsigned port, uint8_t value);

#endif
