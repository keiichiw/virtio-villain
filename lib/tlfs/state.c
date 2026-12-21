/* SPDX-License-Identifier: Apache-2.0 */
#include <inttypes.h>
#include <stddef.h>
#include <string.h>

#define RIG_TAG "tlfs"
#include "tlfs/state.h"

#define HYPERCALL UINT32_C(0x40000001)
#define CLOCK UINT32_C(0x40000020)
#define TSC_PAGE UINT32_C(0x40000021)
#define SCONTROL UINT32_C(0x40000080)
#define SIMP UINT32_C(0x40000083)
#define EOM UINT32_C(0x40000084)
#define SINT0 UINT32_C(0x40000090)
#define STIMER0 UINT32_C(0x400000b0)
#define COUNT0 (STIMER0 + 1)
#define ENABLE UINT64_C(1)
#define LOCK UINT64_C(2)
#define PERIODIC UINT64_C(2)
#define AUTOENABLE UINT64_C(8)
#define MASKED (UINT64_C(1) << 16)
#define TIMER_SINT (UINT64_C(1) << 16)
#define APIC_BASE UINT32_C(0xfee00000)
#define APIC_SPURIOUS UINT32_C(0xf0)
#define TIMER_MESSAGE UINT32_C(0x80000010)
#define OS_ID UINT64_C(0x8100000000000001)
#define PAGE_A ((uint64_t)TLFS_STATE_DATA + TLFS_STATE_PAGE)
#define PAGE_B (PAGE_A + TLFS_STATE_PAGE)
#define FIELD(name) (TLFS_STATE_DATA + offsetof(struct tlfs_state, name))

enum { COMPLETE = 1, CHECK_FAILED, FEATURE_MISSING, CLOCK_UNAVAILABLE, GP_EXPECTED, GP_MISSING };

struct timer_message {
    volatile uint32_t type;
    uint8_t reserved[12];
    volatile uint32_t timer;
    uint32_t reserved2;
    volatile uint64_t expiration;
    volatile uint64_t delivery;
};

struct reference_page {
    volatile uint32_t sequence;
    uint32_t reserved;
    volatile uint64_t scale;
    volatile int64_t offset;
};

static inline __attribute__((always_inline)) uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr) : "memory");
    return ((uint64_t)hi << 32) | lo;
}

static inline __attribute__((always_inline)) void wrmsr(uint32_t msr, uint64_t value)
{
    __asm__ volatile ("wrmsr" :: "c"(msr), "a"((uint32_t)value),
                      "d"((uint32_t)(value >> 32)) : "memory");
}

static inline __attribute__((always_inline)) void advertised(uint32_t *access, uint32_t *features)
{
    uint32_t eax = TLFS_HV_CPUID_FEATURES, ebx, ecx = 0, edx;
    __asm__ volatile ("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
    *access = eax;
    *features = edx;
}

static uint32_t required(enum tlfs_state_case scenario)
{
    if (scenario <= TLFS_OS_ID_SHARED ||
        (scenario >= TLFS_HYPERCALL_SHARED && scenario <= TLFS_HYPERCALL_LOCK))
        return TLFS_HV_ACCESS_HYPERCALL;
    if (scenario == TLFS_CLOCK_PROGRESS || scenario == TLFS_CLOCK_READ_ONLY)
        return TLFS_ACCESS_CLOCK;
    if (scenario == TLFS_SINT_DEFAULT || scenario == TLFS_SYNIC_DEFAULT ||
        scenario == TLFS_SINT_LOCAL)
        return TLFS_ACCESS_SYNIC;
    if (scenario == TLFS_REFERENCE_TSC)
        return TLFS_ACCESS_CLOCK | TLFS_ACCESS_TSC_PAGE;
    return TLFS_ACCESS_TIMER | TLFS_ACCESS_SYNIC |
           (scenario == TLFS_TIMER_ONESHOT || scenario == TLFS_TIMER_PERIODIC ?
            TLFS_ACCESS_CLOCK : 0);
}

#define CHECK(got, want, relation) do {                       \
    uint64_t actual = (got), expected = (want);               \
    ++state->step;                                           \
    if (!(actual relation expected)) {                       \
        state->actual = actual;                              \
        state->expected = expected;                          \
        state->status = CHECK_FAILED;                        \
        goto done;                                           \
    }                                                        \
} while (0)

/* Reached only when the access that should raise #GP completed. */
#define GP_MISSED(value) do {                                 \
    ++state->step;                                           \
    state->actual = (value);                                 \
    state->status = GP_MISSING;                              \
    goto done;                                               \
} while (0)

extern const uint8_t __start_tlfs_state_code[], __stop_tlfs_state_code[];
extern const uint8_t __start_tlfs_state_gp[], __stop_tlfs_state_gp[];

__attribute__((used, naked, no_stack_protector, section("tlfs_state_gp")))
static void guest_gp(void)
{
    /* A nonzero continuation is armed only for the locked MSR write. */
    __asm__ volatile ("push %%rax\n\t"
                      "mov %c0, %%rax\n\t"
                      "test %%rax, %%rax\n\t"
                      "jz 1f\n\t"
                      "mov %%rax, 16(%%rsp)\n\t"
                      "pop %%rax\n\t"
                      "add $8, %%rsp\n\t"
                      "iretq\n"
                      "1: outb %%al, %1\n\t"
                      "hlt"
                      :: "i"(FIELD(gp_resume)), "i"(TLFS_STATE_GP_PORT));
}

/* Copied into guest RAM. Keep all code and data references local or guest relative. */
__attribute__((used, noinline, no_stack_protector, section("tlfs_state_code")))
static void guest_state(void)
{
    struct tlfs_state *state = (void *)(uintptr_t)TLFS_STATE_DATA;
    uint32_t available, optional;
    advertised(&available, &optional);
    uint32_t features = state->features;
    if ((available & features) != features) {
        state->actual = available;
        state->expected = features;
        state->status = FEATURE_MISSING;
        goto done;
    }

    if (state->scenario == TLFS_HYPERCALL_LIFECYCLE) {
        wrmsr(HYPERCALL, PAGE_A | ENABLE);
        CHECK(rdmsr(HYPERCALL) & ENABLE, 0, ==);
        wrmsr(TLFS_HV_MSR_GUEST_OS_ID, OS_ID);
        wrmsr(HYPERCALL, PAGE_A | ENABLE);
        CHECK(rdmsr(HYPERCALL) & ENABLE, ENABLE, ==);
        wrmsr(TLFS_HV_MSR_GUEST_OS_ID, 0);
        CHECK(rdmsr(HYPERCALL) & ENABLE, 0, ==);
    } else if (state->scenario == TLFS_OS_ID_SHARED) {
        if (state->vp == 0) {
            wrmsr(TLFS_HV_MSR_GUEST_OS_ID, OS_ID);
            CHECK(rdmsr(TLFS_HV_MSR_GUEST_OS_ID), OS_ID, ==);
        } else {
            CHECK(rdmsr(TLFS_HV_MSR_GUEST_OS_ID), OS_ID, ==);
        }
    } else if (state->scenario == TLFS_CLOCK_PROGRESS) {
        uint64_t first = rdmsr(CLOCK), current = first;
        for (unsigned i = 0; i < 8192; ++i) {
            uint64_t next = rdmsr(CLOCK);
            CHECK(next, current, >=);
            current = next;
        }
        CHECK(current, first, >);
    } else if (state->scenario == TLFS_SINT_DEFAULT) {
        for (unsigned i = 0; i < 16; ++i)
            CHECK(rdmsr(SINT0 + i), MASKED, ==);
    } else if (state->scenario == TLFS_TIMER_DEFAULT) {
        for (unsigned i = 0; i < 4; ++i)
            CHECK(rdmsr(STIMER0 + 2 * i), 0, ==);
    } else if (state->scenario == TLFS_CLOCK_READ_ONLY) {
        uint64_t value = rdmsr(CLOCK);
        state->status = GP_EXPECTED;
        wrmsr(CLOCK, value);
        GP_MISSED(value);
    } else if (state->scenario == TLFS_HYPERCALL_SHARED) {
        if (state->vp == 0) {
            wrmsr(TLFS_HV_MSR_GUEST_OS_ID, OS_ID);
            wrmsr(HYPERCALL, PAGE_A | ENABLE);
        }
        CHECK(rdmsr(HYPERCALL) & (UINT64_C(0xfffffffffffff000) | ENABLE), PAGE_A | ENABLE, ==);
    } else if (state->scenario == TLFS_HYPERCALL_LOCK) {
        if (!(optional & TLFS_ACCESS_HYPERCALL_LOCK)) {
            state->actual = optional;
            state->expected = TLFS_ACCESS_HYPERCALL_LOCK;
            state->status = FEATURE_MISSING;
            goto done;
        }
        wrmsr(TLFS_HV_MSR_GUEST_OS_ID, OS_ID);
        wrmsr(HYPERCALL, PAGE_A | ENABLE | LOCK);
        CHECK(rdmsr(HYPERCALL) & LOCK, LOCK, ==);
        /*
         * The locked value must survive whether the write is ignored or faults.
         * A fault pushes its frame below RSP. Step over the red zone first.
         */
        __asm__ volatile ("lea -128(%%rsp), %%rsp\n\t"
                          "lea 1f(%%rip), %%rsi\n\t"
                          "mov %%rsi, %c[resume]\n\t"
                          "wrmsr\n"
                          "1: movq $0, %c[resume]\n\t"
                          "lea 128(%%rsp), %%rsp"
                          :: [resume] "i"(FIELD(gp_resume)), "c"(HYPERCALL),
                             "a"((uint32_t)(PAGE_B | ENABLE)), "d"(0)
                          : "rsi", "memory");
        CHECK(rdmsr(HYPERCALL) & (UINT64_C(0xfffffffffffff000) | ENABLE | LOCK),
              PAGE_A | ENABLE | LOCK, ==);
    } else if (state->scenario == TLFS_SYNIC_DEFAULT) {
        CHECK(rdmsr(SCONTROL), 0, ==);
    } else if (state->scenario == TLFS_SINT_LOCAL) {
        if (state->vp == 0)
            wrmsr(SINT0 + 1, MASKED | 0x40);
        CHECK(rdmsr(SINT0 + 1), MASKED | (state->vp == 0 ? 0x40 : 0), ==);
    } else if (state->scenario == TLFS_TIMER_AUTOENABLE || state->scenario == TLFS_TIMER_STOP) {
        wrmsr(STIMER0, TIMER_SINT | PERIODIC | AUTOENABLE);
        wrmsr(COUNT0, UINT64_C(100000000));
        CHECK(rdmsr(STIMER0) & ENABLE, ENABLE, ==);
        wrmsr(COUNT0, 0);
        if (state->scenario == TLFS_TIMER_STOP) {
            CHECK(rdmsr(STIMER0) & ENABLE, 0, ==);
        } else {
            wrmsr(STIMER0, TIMER_SINT | PERIODIC);
            wrmsr(COUNT0, UINT64_C(100000000));
            CHECK(rdmsr(STIMER0) & ENABLE, 0, ==);
        }
    } else if (state->scenario == TLFS_TIMER_ONESHOT || state->scenario == TLFS_TIMER_PERIODIC) {
        struct timer_message *message = (void *)(uintptr_t)(PAGE_A + 256);
        unsigned periodic = state->scenario == TLFS_TIMER_PERIODIC;
        /* Enable the local APIC but keep IF clear to observe messages in RAM. */
        *(volatile uint32_t *)(uintptr_t)(APIC_BASE + APIC_SPURIOUS) = 0x1ff;
        wrmsr(SIMP, PAGE_A | ENABLE);
        wrmsr(SINT0 + 1, 0x40);
        wrmsr(SCONTROL, ENABLE);
        uint64_t start = rdmsr(CLOCK), interval = 100000;
        wrmsr(COUNT0, periodic ? interval : start + interval);
        wrmsr(STIMER0, TIMER_SINT | ENABLE | (periodic ? PERIODIC : 0));
        uint64_t previous = start;
        for (unsigned n = 0; n < 1 + periodic; ++n) {
            for (unsigned i = 0; i < 1000000 && !message->type; ++i) {
                if (rdmsr(CLOCK) - start >= 5000000)
                    break;
                __asm__ volatile ("pause" ::: "memory");
            }
            CHECK(message->type, TIMER_MESSAGE, ==);
            CHECK(message->timer, 0, ==);
            CHECK(message->expiration, previous, >);
            if (!periodic)
                CHECK(message->expiration, start + interval, ==);
            CHECK(message->delivery, message->expiration, >=);
            previous = message->expiration;
            message->type = 0;
            wrmsr(EOM, 0);
        }
        CHECK(rdmsr(STIMER0) & ENABLE, periodic ? ENABLE : 0, ==);
        wrmsr(COUNT0, 0);
    } else if (state->scenario == TLFS_REFERENCE_TSC) {
        struct reference_page *page = (void *)(uintptr_t)PAGE_A;
        wrmsr(TSC_PAGE, PAGE_A | ENABLE);
        unsigned stable = 0;
        for (unsigned i = 0; i < 256; ++i) {
            uint64_t before = rdmsr(CLOCK);
            uint32_t sequence = page->sequence;
            if (!sequence) {
                state->status = CLOCK_UNAVAILABLE;
                goto done;
            }
            uint64_t scale = page->scale;
            int64_t offset = page->offset;
            uint32_t lo, hi;
            __asm__ volatile ("lfence; rdtsc; lfence" : "=a"(lo), "=d"(hi) :: "memory");
            uint64_t tsc = ((uint64_t)hi << 32) | lo;
            uint64_t after = rdmsr(CLOCK);
            if (sequence != page->sequence)
                continue;
            uint64_t reference = (uint64_t)(((__uint128_t)tsc * scale) >> 64) + offset;
            CHECK(reference, before, >=);
            CHECK(reference, after, <=);
            stable = 1;
            break;
        }
        CHECK(stable, 1, ==);
    }
    state->status = COMPLETE;
done:
    __asm__ volatile ("outb %%al, %0; hlt" :: "i"(TLFS_EXIT_PORT) : "memory");
}

static void gate64(uint64_t *idt, unsigned vector, uint64_t handler)
{
    idt[2 * vector] = (handler & 0xffff) | (UINT64_C(0x08) << 16) | (UINT64_C(0x8e) << 40) |
                      ((handler >> 16 & 0xffff) << 48);
    idt[2 * vector + 1] = handler >> 32;
}

test_result_t tlfs_prepare_state(void *memory, enum tlfs_state_case scenario, uint32_t features)
{
    enum { STATE, GP, SECTIONS };
    const uint8_t *start[] = {__start_tlfs_state_code, __start_tlfs_state_gp};
    const uint8_t *stop[] = {__stop_tlfs_state_code, __stop_tlfs_state_gp};
    uint64_t address[SECTIONS], next = TLFS_STATE_CODE;
    for (unsigned i = 0; i < SECTIONS; ++i) {
        address[i] = next;
        next = (next + (uint64_t)(stop[i] - start[i]) + 15) & ~UINT64_C(15);
    }
    /* Exception stubs report their vector. */
    uint64_t stubs = next;
    if (stubs + 32 * 8 > TLFS_STATE_CODE + TLFS_STATE_PAGE) {
        fprintf(stderr, "TLFS state guest code is too large: %" PRIu64 " bytes\n",
                stubs + 32 * 8 - TLFS_STATE_CODE);
        return TEST_INFRA;
    }
    uint8_t *base = memory;
    for (unsigned i = 0; i < SECTIONS; ++i)
        memcpy(base + address[i] - TLFS_STATE_BASE, start[i], (size_t)(stop[i] - start[i]));
    for (unsigned vector = 0; vector < 32; ++vector) {
        const uint8_t fault[] = {0xb0, (uint8_t)vector, 0xe6, TLFS_STATE_FAULT_PORT, 0xf4};
        memcpy(base + stubs + 8 * vector - TLFS_STATE_BASE, fault, sizeof(fault));
    }
    uint64_t *idt = (void *)(base + TLFS_STATE_IDT - TLFS_STATE_BASE);
    for (unsigned vector = 0; vector < 32; ++vector)
        gate64(idt, vector, vector == 13 ? address[GP] : stubs + 8 * vector);
    uint64_t *gdt = (void *)(base + TLFS_STATE_GDT - TLFS_STATE_BASE);
    gdt[1] = UINT64_C(0x00af9b000000ffff);
    gdt[2] = UINT64_C(0x00cf93000000ffff);
    uint64_t *tables = memory;
    tables[0] = (TLFS_STATE_BASE + TLFS_STATE_PAGE) | 3;
    tables[512] = (TLFS_STATE_BASE + 2 * TLFS_STATE_PAGE) | 3;
    tables[1024] = 0x83;
    tables[512 + (APIC_BASE >> 30)] = (TLFS_STATE_BASE + 9 * TLFS_STATE_PAGE) | 3;
    uint64_t *apic_table = (void *)(base + 9 * TLFS_STATE_PAGE);
    apic_table[(APIC_BASE >> 21) & 511] = APIC_BASE | 0x9b;
    struct tlfs_state *state = (void *)(base + TLFS_STATE_DATA - TLFS_STATE_BASE);
    state->scenario = scenario;
    state->features = features;
    return TEST_PASS;
}

test_result_t tlfs_finish_state(void *memory, unsigned port, uint8_t value)
{
    struct tlfs_state *state = (void *)((uint8_t *)memory + TLFS_STATE_DATA - TLFS_STATE_BASE);
    if (port == TLFS_STATE_GP_PORT && state->status == GP_EXPECTED)
        return TEST_PASS;
    if (port == TLFS_STATE_GP_PORT)
        TFAIL("unexpected TLFS guest #GP after check %u", state->step);
    if (port == TLFS_STATE_FAULT_PORT)
        TFAIL("unexpected TLFS guest exception %u after check %u", value, state->step);
    if (port != TLFS_EXIT_PORT)
        TINFRA("unexpected TLFS guest I/O port 0x%x", port);
    switch (state->status) {
    case COMPLETE:
        return TEST_PASS;
    case FEATURE_MISSING:
        TSKIP("required CPUID mask 0x%" PRIx64 ", advertised 0x%" PRIx64,
              state->expected, state->actual);
    case CLOCK_UNAVAILABLE:
        TSKIP("reference TSC sequence is zero, use the reference counter MSR");
    case GP_MISSING:
        TFAIL("VP%u check %u: expected #GP, the access completed with 0x%" PRIx64,
              state->vp, state->step, state->actual);
    case CHECK_FAILED:
        TFAIL("VP%u check %u: actual=0x%" PRIx64 " expected=0x%" PRIx64,
              state->vp, state->step, state->actual, state->expected);
    default:
        TINFRA("TLFS guest exited without a result: status=%u", state->status);
    }
}

test_result_t tlfs_run_state(enum tlfs_state_case scenario)
{
    unsigned vps = scenario == TLFS_OS_ID_SHARED || scenario == TLFS_HYPERCALL_SHARED ||
                   scenario == TLFS_SINT_LOCAL ? 2 : 1;
    return tlfs_execute_state(scenario, required(scenario), vps);
}
