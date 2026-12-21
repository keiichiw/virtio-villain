/* SPDX-License-Identifier: Apache-2.0 */
#include <inttypes.h>
#include <stddef.h>
#include <string.h>

#define RIG_TAG "tlfs"
#include "tlfs/state.h"

#define HYPERCALL UINT32_C(0x40000001)
#define RECOMMENDATIONS UINT32_C(0x40000004)
#define VP_RUNTIME UINT32_C(0x40000010)
#define CLOCK UINT32_C(0x40000020)
#define TSC_PAGE UINT32_C(0x40000021)
#define EOI_MSR UINT32_C(0x40000070)
#define TPR_MSR UINT32_C(0x40000072)
#define SCONTROL UINT32_C(0x40000080)
#define SVERSION UINT32_C(0x40000081)
#define SIEFP UINT32_C(0x40000082)
#define SIMP UINT32_C(0x40000083)
#define EOM UINT32_C(0x40000084)
#define SINT0 UINT32_C(0x40000090)
#define STIMER0 UINT32_C(0x400000b0)
#define COUNT0 (STIMER0 + 1)
#define ENABLE UINT64_C(1)
#define LOCK UINT64_C(2)
#define PERIODIC UINT64_C(2)
#define AUTOENABLE UINT64_C(8)
#define DIRECT (UINT64_C(1) << 12)
#define MASKED (UINT64_C(1) << 16)
#define AUTO_EOI (UINT64_C(1) << 17)
#define TIMER_SINT (UINT64_C(1) << 16)
#define TIMER_INTERVAL UINT64_C(100000)
#define TIMER_TIMEOUT UINT64_C(5000000)
#define RUNTIME_TIMEOUT UINT64_C(20000000)
#define TIMER_MESSAGE UINT32_C(0x80000010)
#define LOCAL_FLUSH UINT32_C(2)
#define REMOTE_FLUSH UINT32_C(4)
#define NEVER_NOTIFY UINT32_C(0xffffffff)
#define CALL_FLUSH_SPACE UINT64_C(0x0002)
#define CALL_FLUSH_LIST UINT64_C(0x0003)
#define CALL_SPIN_WAIT UINT64_C(0x0008)
#define CALL_FAST (UINT64_C(1) << 16)
#define CALL_REPS(count) ((uint64_t)(count) << 32)
#define APIC_BASE UINT32_C(0xfee00000)
#define APIC_TPR UINT32_C(0x80)
#define APIC_EOI UINT32_C(0xb0)
#define APIC_SPURIOUS UINT32_C(0xf0)
#define APIC_ISR (UINT32_C(0x100) + 0x10 * (TLFS_STATE_VECTOR / 32))
#define IN_SERVICE (UINT32_C(1) << (TLFS_STATE_VECTOR % 32))
#define OS_ID UINT64_C(0x8100000000000001)
#define SCRATCH(page) ((uint64_t)TLFS_STATE_SCRATCH + (page) * TLFS_STATE_PAGE)
#define FLUSH_VA UINT64_C(0x200000)
#define MARKER(index) (UINT64_C(0x544c465300000000) + (index))
#define ADDRESS UINT64_C(0xfffffffffffff000)
#define FIELD(name) (TLFS_STATE_DATA + offsetof(struct tlfs_state, name))

enum {
    COMPLETE = 1, CHECK_FAILED, FEATURE_MISSING, NOT_RECOMMENDED, CLOCK_UNAVAILABLE,
    GP_EXPECTED, GP_MISSING,
};
enum { EAX, EBX, ECX, EDX };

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

/* Guest code runs with CR4.OSFXSR clear and must not use SSE. */
#pragma GCC push_options
#pragma GCC target("general-regs-only")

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

static inline __attribute__((always_inline)) void cpuid(uint32_t leaf, uint32_t *eax,
                                                        uint32_t *ebx, uint32_t *edx)
{
    uint32_t ecx = 0;
    __asm__ volatile ("cpuid" : "+a"(leaf), "=b"(*ebx), "+c"(ecx), "=d"(*edx));
    *eax = leaf;
}

/* The hypervisor emulates only plain MOV forms for local APIC registers. */
static inline __attribute__((always_inline)) void apic_write(uint32_t reg, uint32_t value)
{
    __asm__ volatile ("movl %0, (%1)" :: "r"(value), "r"((uintptr_t)APIC_BASE + reg) : "memory");
}

static inline __attribute__((always_inline)) uint64_t hypercall(uint64_t control, uint64_t input)
{
    register uint64_t output __asm__("r8") = 0;
    uint64_t result;
    /* The call pushes below RSP. Step over the red zone of the caller. */
    __asm__ volatile ("lea -128(%%rsp), %%rsp\n\t"
                      "call *%[page]\n\t"
                      "lea 128(%%rsp), %%rsp"
                      : "=a"(result), "+c"(control), "+d"(input), "+r"(output)
                      : [page] "r"(SCRATCH(0))
                      : "r9", "r10", "r11", "memory", "cc");
    return result;
}

static inline __attribute__((always_inline)) void wait_interrupt(uint64_t deadline)
{
    /* Interrupt frames are pushed below RSP. Step over the red zone of the caller. */
    __asm__ volatile ("lea -128(%%rsp), %%rsp\n\t"
                      "sti\n"
                      "1:\n\t"
                      "cmpl $0, %c[count]\n\t"
                      "jne 2f\n\t"
                      "pause\n\t"
                      "mov %[clock], %%ecx\n\t"
                      "rdmsr\n\t"
                      "shl $32, %%rdx\n\t"
                      "or %%rdx, %%rax\n\t"
                      "cmp %[deadline], %%rax\n\t"
                      "jb 1b\n"
                      "2:\n\t"
                      "cli\n\t"
                      "lea 128(%%rsp), %%rsp"
                      :: [count] "i"(FIELD(interrupts)), [clock] "i"(CLOCK),
                         [deadline] "r"(deadline)
                      : "rax", "rcx", "rdx", "memory", "cc");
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

#define MISSING(result, leaf, reg, want, have) do {           \
    state->missing_leaf = (leaf);                            \
    state->missing_register = (reg);                         \
    state->expected = (want);                                \
    state->actual = (have);                                  \
    state->status = (result);                                \
    goto done;                                               \
} while (0)

/* Reached only when the access that should raise #GP completed. */
#define GP_MISSED(value) do {                                 \
    ++state->step;                                           \
    state->actual = (value);                                 \
    state->status = GP_MISSING;                              \
    goto done;                                               \
} while (0)

#define ENABLE_HYPERCALLS() do {                              \
    wrmsr(TLFS_HV_MSR_GUEST_OS_ID, OS_ID);                    \
    wrmsr(HYPERCALL, SCRATCH(0) | ENABLE);                    \
    CHECK(rdmsr(HYPERCALL) & ENABLE, ENABLE, ==);             \
} while (0)

extern const uint8_t __start_tlfs_state_code[], __stop_tlfs_state_code[];
extern const uint8_t __start_tlfs_state_gp[], __stop_tlfs_state_gp[];
extern const uint8_t __start_tlfs_state_irq[], __stop_tlfs_state_irq[];
extern const uint8_t __start_tlfs_state_code32[], __stop_tlfs_state_code32[];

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

__attribute__((used, naked, no_stack_protector, section("tlfs_state_irq")))
static void guest_irq(void)
{
    /* AutoEOI leaves the vector out of service. End the interrupt only when it is in service. */
    __asm__ volatile ("push %%rax\n\t"
                      "push %%rcx\n\t"
                      "push %%rdx\n\t"
                      "mov %[clock], %%ecx\n\t"
                      "rdmsr\n\t"
                      "shl $32, %%rdx\n\t"
                      "or %%rdx, %%rax\n\t"
                      "mov %%rax, %c[time]\n\t"
                      "mov %[isr], %%eax\n\t"
                      "mov (%%rax), %%edx\n\t"
                      "mov %%edx, %c[service]\n\t"
                      "incl %c[count]\n\t"
                      "test %[bit], %%edx\n\t"
                      "jz 1f\n\t"
                      "mov %[eoi], %%eax\n\t"
                      "movl $0, (%%rax)\n"
                      "1:\n\t"
                      "pop %%rdx\n\t"
                      "pop %%rcx\n\t"
                      "pop %%rax\n\t"
                      "iretq"
                      :: [clock] "i"(CLOCK), [time] "i"(FIELD(interrupt_time)),
                         [isr] "i"(APIC_BASE + APIC_ISR), [service] "i"(FIELD(in_service)),
                         [count] "i"(FIELD(interrupts)), [bit] "i"(IN_SERVICE),
                         [eoi] "i"(APIC_BASE + APIC_EOI));
}

/* Entered in flat 32 bit protected mode without paging. */
__attribute__((used, naked, no_stack_protector, section("tlfs_state_code32")))
static void guest_protected(void)
{
    /* Write the TPR MSR and read the APIC register, then write the register and read the MSR. */
    __asm__ volatile (".code32\n\t"
                      "mov %[leaf], %%eax\n\t"
                      "xor %%ecx, %%ecx\n\t"
                      "cpuid\n\t"
                      "mov %c[privileges], %%ecx\n\t"
                      "mov %%eax, %%edx\n\t"
                      "and %%ecx, %%edx\n\t"
                      "cmp %%ecx, %%edx\n\t"
                      "je 1f\n\t"
                      "mov %%eax, %c[actual]\n\t"
                      "mov %%ecx, %c[expected]\n\t"
                      "movl %[leaf], %c[missing_leaf]\n\t"
                      "movl %[missing], %c[status]\n\t"
                      "jmp 3f\n"
                      "1:\n\t"
                      "mov %[msr], %%ecx\n\t"
                      "mov $0x50, %%eax\n\t"
                      "xor %%edx, %%edx\n\t"
                      "wrmsr\n\t"
                      "mov %c[apic], %%eax\n\t"
                      "incl %c[step]\n\t"
                      "mov $0x50, %%edx\n\t"
                      "cmp %%edx, %%eax\n\t"
                      "jne 2f\n\t"
                      "movl $0x30, %c[apic]\n\t"
                      "rdmsr\n\t"
                      "incl %c[step]\n\t"
                      "mov %%edx, %c[actual_high]\n\t"
                      "test %%edx, %%edx\n\t"
                      "mov $0x30, %%edx\n\t"
                      "jne 2f\n\t"
                      "cmp %%edx, %%eax\n\t"
                      "jne 2f\n\t"
                      "movl %[complete], %c[status]\n\t"
                      "jmp 3f\n"
                      "2:\n\t"
                      "mov %%eax, %c[actual]\n\t"
                      "mov %%edx, %c[expected]\n\t"
                      "movl %[failed], %c[status]\n"
                      "3:\n\t"
                      "out %%al, %[port]\n\t"
                      "hlt\n\t"
                      ".code64"
                      :: [leaf] "i"(TLFS_HV_CPUID_FEATURES), [privileges] "i"(FIELD(privileges)),
                         [actual] "i"(FIELD(actual)), [actual_high] "i"(FIELD(actual) + 4),
                         [expected] "i"(FIELD(expected)), [missing_leaf] "i"(FIELD(missing_leaf)),
                         [status] "i"(FIELD(status)), [step] "i"(FIELD(step)),
                         [missing] "i"(FEATURE_MISSING), [complete] "i"(COMPLETE),
                         [failed] "i"(CHECK_FAILED), [msr] "i"(TPR_MSR),
                         [apic] "i"(APIC_BASE + APIC_TPR), [port] "i"(TLFS_EXIT_PORT));
}

/* Copied into guest RAM. Keep all code and data references local or guest relative. */
__attribute__((used, noinline, no_stack_protector, section("tlfs_state_code")))
static void guest_state(void)
{
    struct tlfs_state *state = (void *)(uintptr_t)TLFS_STATE_DATA;
    uint32_t eax, ebx, edx;
    cpuid(TLFS_HV_CPUID_FEATURES, &eax, &ebx, &edx);
    if ((eax & state->privileges) != state->privileges)
        MISSING(FEATURE_MISSING, TLFS_HV_CPUID_FEATURES, EAX, state->privileges, eax);
    if ((edx & state->features) != state->features)
        MISSING(FEATURE_MISSING, TLFS_HV_CPUID_FEATURES, EDX, state->features, edx);
    if (state->hypercalls) {
        cpuid(RECOMMENDATIONS, &eax, &ebx, &edx);
        if ((state->hypercalls & TLFS_CALL_FLUSH) && !(eax & (LOCAL_FLUSH | REMOTE_FLUSH)))
            MISSING(NOT_RECOMMENDED, RECOMMENDATIONS, EAX, LOCAL_FLUSH | REMOTE_FLUSH, eax);
        if ((state->hypercalls & TLFS_CALL_SPIN_WAIT) && ebx == NEVER_NOTIFY)
            MISSING(NOT_RECOMMENDED, RECOMMENDATIONS, EBX, NEVER_NOTIFY, ebx);
    }

    if (state->scenario == TLFS_HYPERCALL_LIFECYCLE) {
        wrmsr(HYPERCALL, SCRATCH(0) | ENABLE);
        CHECK(rdmsr(HYPERCALL) & ENABLE, 0, ==);
        wrmsr(TLFS_HV_MSR_GUEST_OS_ID, OS_ID);
        wrmsr(HYPERCALL, SCRATCH(0) | ENABLE);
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
            wrmsr(HYPERCALL, SCRATCH(0) | ENABLE);
        }
        CHECK(rdmsr(HYPERCALL) & (ADDRESS | ENABLE), SCRATCH(0) | ENABLE, ==);
    } else if (state->scenario == TLFS_HYPERCALL_LOCK) {
        wrmsr(TLFS_HV_MSR_GUEST_OS_ID, OS_ID);
        wrmsr(HYPERCALL, SCRATCH(0) | ENABLE | LOCK);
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
                             "a"((uint32_t)(SCRATCH(1) | ENABLE)), "d"(0)
                          : "rsi", "memory");
        CHECK(rdmsr(HYPERCALL) & (ADDRESS | ENABLE | LOCK), SCRATCH(0) | ENABLE | LOCK, ==);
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
        struct timer_message *message = (void *)(uintptr_t)(SCRATCH(0) + 256);
        unsigned periodic = state->scenario == TLFS_TIMER_PERIODIC;
        /* Enable the local APIC but keep IF clear to observe messages in RAM. */
        apic_write(APIC_SPURIOUS, 0x1ff);
        wrmsr(SIMP, SCRATCH(0) | ENABLE);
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
        struct reference_page *page = (void *)(uintptr_t)SCRATCH(0);
        wrmsr(TSC_PAGE, SCRATCH(0) | ENABLE);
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
    } else if (state->scenario == TLFS_SPIN_WAIT) {
        ENABLE_HYPERCALLS();
        CHECK(hypercall(CALL_SPIN_WAIT | CALL_FAST, 1) & 0xffff, 0, ==);
    } else if (state->scenario == TLFS_FLUSH_SPACE || state->scenario == TLFS_FLUSH_LIST) {
        volatile uint64_t *pte = (void *)(uintptr_t)TLFS_STATE_PT;
        volatile uint64_t *input = (void *)(uintptr_t)SCRATCH(1);
        unsigned list = state->scenario == TLFS_FLUSH_LIST;
        ENABLE_HYPERCALLS();
        for (unsigned i = 0; i < 4; ++i)
            *(volatile uint64_t *)(uintptr_t)SCRATCH(2 + i) = MARKER(i);
        for (unsigned i = 0; i < 2; ++i) {
            pte[i] = SCRATCH(2 + i) | 3;
            CHECK(*(volatile uint64_t *)(uintptr_t)(FLUSH_VA + i * TLFS_STATE_PAGE), MARKER(i), ==);
        }
        /* The old translations may stay cached until the flush returns. */
        for (unsigned i = 0; i < 2; ++i)
            pte[i] = SCRATCH(4 + i) | 3;
        /* Address space, flags and the processor mask of VP0 precede the GVA list. */
        input[0] = TLFS_STATE_BASE;
        input[1] = 0;
        input[2] = 1;
        input[3] = FLUSH_VA;
        input[4] = FLUSH_VA + TLFS_STATE_PAGE;
        uint64_t result = hypercall(list ? CALL_FLUSH_LIST | CALL_REPS(2) : CALL_FLUSH_SPACE,
                                    SCRATCH(1));
        CHECK(result & 0xffff, 0, ==);
        if (list)
            CHECK((result >> 32) & 0xfff, 2, ==);
        for (unsigned i = 0; i < 2; ++i)
            CHECK(*(volatile uint64_t *)(uintptr_t)(FLUSH_VA + i * TLFS_STATE_PAGE),
                  MARKER(2 + i), ==);
    } else if (state->scenario == TLFS_SYNIC_VERSION) {
        CHECK(rdmsr(SVERSION) & UINT32_MAX, 1, ==);
    } else if (state->scenario == TLFS_SYNIC_VERSION_READ_ONLY) {
        uint64_t version = rdmsr(SVERSION);
        state->status = GP_EXPECTED;
        wrmsr(SVERSION, version);
        GP_MISSED(version);
    } else if (state->scenario == TLFS_SYNIC_PAGE_DEFAULT) {
        CHECK(rdmsr(SIEFP), 0, ==);
        CHECK(rdmsr(SIMP), 0, ==);
    } else if (state->scenario == TLFS_SYNIC_PAGE_LOCAL) {
        if (state->vp == 0) {
            wrmsr(SIEFP, SCRATCH(0) | ENABLE);
            wrmsr(SIMP, SCRATCH(1) | ENABLE);
        }
        CHECK(rdmsr(SIEFP), state->vp == 0 ? SCRATCH(0) | ENABLE : 0, ==);
        CHECK(rdmsr(SIMP), state->vp == 0 ? SCRATCH(1) | ENABLE : 0, ==);
    } else if (state->scenario == TLFS_EOM_READ) {
        CHECK(rdmsr(EOM), 0, ==);
        wrmsr(EOM, 0);
        CHECK(rdmsr(EOM), 0, ==);
    } else if (state->scenario == TLFS_TIMER_DIRECT) {
        apic_write(APIC_SPURIOUS, 0x1ff);
        wrmsr(SIMP, SCRATCH(0) | ENABLE);
        wrmsr(SCONTROL, ENABLE);
        uint64_t deadline = rdmsr(CLOCK) + TIMER_INTERVAL;
        wrmsr(COUNT0, deadline);
        wrmsr(STIMER0, DIRECT | ((uint64_t)TLFS_STATE_VECTOR << 4) | ENABLE);
        wait_interrupt(deadline + TIMER_TIMEOUT);
        CHECK(state->interrupts, 1, ==);
        CHECK(state->interrupt_time, deadline, >=);
        for (unsigned i = 0; i < 16; ++i)
            CHECK(*(volatile uint32_t *)(uintptr_t)(SCRATCH(0) + 256 * i), 0, ==);
    } else if (state->scenario == TLFS_SINT_AUTO_EOI) {
        struct timer_message *message = (void *)(uintptr_t)(SCRATCH(0) + 256);
        apic_write(APIC_SPURIOUS, 0x1ff);
        wrmsr(SIMP, SCRATCH(0) | ENABLE);
        wrmsr(SCONTROL, ENABLE);
        /* The first delivery without AutoEOI shows that the vector enters service. */
        for (unsigned automatic = 0; automatic < 2; ++automatic) {
            wrmsr(SINT0 + 1, TLFS_STATE_VECTOR | (automatic ? AUTO_EOI : 0));
            state->interrupts = 0;
            uint64_t deadline = rdmsr(CLOCK) + TIMER_INTERVAL;
            wrmsr(COUNT0, deadline);
            wrmsr(STIMER0, TIMER_SINT | ENABLE);
            wait_interrupt(deadline + TIMER_TIMEOUT);
            CHECK(state->interrupts, 1, ==);
            CHECK(message->type, TIMER_MESSAGE, ==);
            CHECK(state->in_service & IN_SERVICE, automatic ? 0 : IN_SERVICE, ==);
            message->type = 0;
            wrmsr(EOM, 0);
        }
    } else if (state->scenario == TLFS_EOI_WRITE_ONLY) {
        /* A working TPR alias shows that the APIC MSRs are reachable. */
        wrmsr(TPR_MSR, 0x20);
        CHECK(rdmsr(TPR_MSR), 0x20, ==);
        wrmsr(TPR_MSR, 0);
        state->status = GP_EXPECTED;
        uint64_t value = rdmsr(EOI_MSR);
        GP_MISSED(value);
    } else if (state->scenario == TLFS_VP_RUNTIME) {
        uint64_t deadline = rdmsr(CLOCK) + RUNTIME_TIMEOUT;
        uint64_t first = rdmsr(VP_RUNTIME), current = first;
        for (unsigned samples = 0; samples < 1024 || current == first; ++samples) {
            uint64_t next = rdmsr(VP_RUNTIME);
            CHECK(next, current, >=);
            current = next;
            if (rdmsr(CLOCK) >= deadline)
                break;
        }
        CHECK(current, first, >);
    } else if (state->scenario == TLFS_TSC_PAGE_CONTROL) {
        CHECK(rdmsr(TSC_PAGE), 0, ==);
        wrmsr(TSC_PAGE, SCRATCH(0) | ENABLE);
        CHECK(rdmsr(TSC_PAGE), SCRATCH(0) | ENABLE, ==);
        wrmsr(TSC_PAGE, SCRATCH(0));
        CHECK(rdmsr(TSC_PAGE), SCRATCH(0), ==);
    } else {
        goto done;
    }
    state->status = COMPLETE;
done:
    __asm__ volatile ("outb %%al, %0; hlt" :: "i"(TLFS_EXIT_PORT) : "memory");
}

#pragma GCC pop_options

static void gate64(uint64_t *idt, unsigned vector, uint64_t handler)
{
    idt[2 * vector] = (handler & 0xffff) | (UINT64_C(0x08) << 16) | (UINT64_C(0x8e) << 40) |
                      ((handler >> 16 & 0xffff) << 48);
    idt[2 * vector + 1] = handler >> 32;
}

test_result_t tlfs_prepare_state(void *memory, const struct tlfs_state_setup *setup,
                                 struct tlfs_state_entry *entry)
{
    enum { STATE, GP, IRQ, PROTECTED, SECTIONS };
    const uint8_t *start[] = {__start_tlfs_state_code, __start_tlfs_state_gp,
                              __start_tlfs_state_irq, __start_tlfs_state_code32};
    const uint8_t *stop[] = {__stop_tlfs_state_code, __stop_tlfs_state_gp,
                             __stop_tlfs_state_irq, __stop_tlfs_state_code32};
    uint64_t address[SECTIONS], next = TLFS_STATE_CODE;
    for (unsigned i = 0; i < SECTIONS; ++i) {
        address[i] = next;
        next = (next + (uint64_t)(stop[i] - start[i]) + 15) & ~UINT64_C(15);
    }
    /* Exception stubs report their vector. The spurious interrupt stub only returns. */
    uint64_t stubs = next, spurious = stubs + 32 * 8;
    if (spurious + 8 > TLFS_STATE_CODE + TLFS_STATE_CODE_SIZE) {
        fprintf(stderr, "TLFS state guest code is too large: %" PRIu64 " bytes\n",
                spurious + 8 - TLFS_STATE_CODE);
        return TEST_INFRA;
    }
    uint8_t *base = memory;
    for (unsigned i = 0; i < SECTIONS; ++i)
        memcpy(base + address[i] - TLFS_STATE_BASE, start[i], (size_t)(stop[i] - start[i]));
    for (unsigned vector = 0; vector < 32; ++vector) {
        const uint8_t fault[] = {0xb0, (uint8_t)vector, 0xe6, TLFS_STATE_FAULT_PORT, 0xf4};
        const uint8_t gp[] = {0xe6, TLFS_STATE_GP_PORT, 0xf4};
        uint8_t *stub = base + stubs + 8 * vector - TLFS_STATE_BASE;
        if (vector == 13)
            memcpy(stub, gp, sizeof(gp));
        else
            memcpy(stub, fault, sizeof(fault));
    }
    const uint8_t iretq[] = {0x48, 0xcf};
    memcpy(base + spurious - TLFS_STATE_BASE, iretq, sizeof(iretq));

    uint64_t *idt = (void *)(base + TLFS_STATE_IDT - TLFS_STATE_BASE);
    uint64_t *idt32 = (void *)(base + TLFS_STATE_IDT32 - TLFS_STATE_BASE);
    for (unsigned vector = 0; vector < 32; ++vector) {
        uint64_t handler = stubs + 8 * vector;
        gate64(idt, vector, vector == 13 ? address[GP] : handler);
        idt32[vector] = (handler & 0xffff) | (UINT64_C(0x20) << 16) | (UINT64_C(0x8e) << 40) |
                        ((handler >> 16 & 0xffff) << 48);
    }
    gate64(idt, TLFS_STATE_VECTOR, address[IRQ]);
    gate64(idt, 0xff, spurious);
    uint64_t *gdt = (void *)(base + TLFS_STATE_GDT - TLFS_STATE_BASE);
    gdt[1] = UINT64_C(0x00af9b000000ffff);
    gdt[2] = UINT64_C(0x00cf93000000ffff);
    gdt[4] = UINT64_C(0x00cf9b000000ffff);

    uint64_t *pml4 = memory, *pdpt = pml4 + 512, *pd = pdpt + 512;
    uint64_t *apic = (void *)(base + 4 * TLFS_STATE_PAGE);
    pml4[0] = (TLFS_STATE_BASE + TLFS_STATE_PAGE) | 3;
    pdpt[0] = (TLFS_STATE_BASE + 2 * TLFS_STATE_PAGE) | 3;
    pdpt[APIC_BASE >> 30] = (TLFS_STATE_BASE + 4 * TLFS_STATE_PAGE) | 3;
    pd[0] = 0x83;
    pd[FLUSH_VA >> 21] = TLFS_STATE_PT | 3;
    apic[(APIC_BASE >> 21) & 511] = APIC_BASE | 0x9b;

    struct tlfs_state *state = (void *)(base + TLFS_STATE_DATA - TLFS_STATE_BASE);
    memset(state, 0, sizeof(*state));
    state->scenario = setup->scenario;
    state->privileges = setup->privileges;
    state->features = setup->features;
    state->hypercalls = setup->hypercalls;

    bool protected_mode = setup->protected_mode;
    *entry = (struct tlfs_state_entry){
        .rip = address[protected_mode ? PROTECTED : STATE],
        .rsp = TLFS_STATE_STACK - 8,
        .cr0 = protected_mode ? 0x33 : 0x80010033,
        .cr3 = protected_mode ? 0 : TLFS_STATE_BASE,
        .cr4 = protected_mode ? 0 : 0x20,
        .efer = protected_mode ? 0 : 0x500,
        .gdt = TLFS_STATE_GDT,
        .idt = protected_mode ? TLFS_STATE_IDT32 : TLFS_STATE_IDT,
        .gdt_limit = 5 * 8 - 1,
        .idt_limit = protected_mode ? 32 * 8 - 1 : 256 * 16 - 1,
        .code = protected_mode ? 0x20 : 0x08,
        .data = 0x10,
        .long_mode = !protected_mode,
    };
    return TEST_PASS;
}

test_result_t tlfs_finish_state(void *memory, unsigned port, uint8_t value)
{
    static const char *const registers[] = {"EAX", "EBX", "ECX", "EDX"};
    struct tlfs_state *state = (void *)((uint8_t *)memory + TLFS_STATE_DATA - TLFS_STATE_BASE);
    if (port == TLFS_STATE_GP_PORT && state->status == GP_EXPECTED)
        return TEST_PASS;
    if (port == TLFS_STATE_GP_PORT)
        TFAIL("unexpected TLFS guest #GP after check %u", state->step);
    if (port == TLFS_STATE_FAULT_PORT)
        TFAIL("unexpected TLFS guest exception %u after check %u", value, state->step);
    if (port != TLFS_EXIT_PORT)
        TINFRA("unexpected TLFS guest I/O port 0x%x", port);
    const char *reg = registers[state->missing_register & 3];
    switch (state->status) {
    case COMPLETE:
        return TEST_PASS;
    case FEATURE_MISSING:
        TSKIP("CPUID 0x%x %s=0x%" PRIx64 " lacks 0x%" PRIx64,
              state->missing_leaf, reg, state->actual, state->expected);
    case NOT_RECOMMENDED:
        TSKIP("CPUID 0x%x %s=0x%" PRIx64 " does not recommend the hypercall",
              state->missing_leaf, reg, state->actual);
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
    struct tlfs_state_setup setup = {.scenario = scenario, .vps = 1};
    switch (scenario) {
    case TLFS_OS_ID_SHARED:
    case TLFS_HYPERCALL_SHARED:
        setup.vps = 2;
        __attribute__((fallthrough));
    case TLFS_HYPERCALL_LIFECYCLE:
        setup.privileges = TLFS_HV_ACCESS_HYPERCALL;
        break;
    case TLFS_HYPERCALL_LOCK:
        setup.privileges = TLFS_HV_ACCESS_HYPERCALL;
        setup.features = TLFS_FEATURE_HYPERCALL_LOCK;
        break;
    case TLFS_SPIN_WAIT:
        setup.privileges = TLFS_HV_ACCESS_HYPERCALL;
        setup.hypercalls = TLFS_CALL_SPIN_WAIT;
        break;
    case TLFS_FLUSH_SPACE:
    case TLFS_FLUSH_LIST:
        setup.privileges = TLFS_HV_ACCESS_HYPERCALL;
        setup.hypercalls = TLFS_CALL_FLUSH;
        break;
    case TLFS_CLOCK_PROGRESS:
    case TLFS_CLOCK_READ_ONLY:
        setup.privileges = TLFS_ACCESS_CLOCK;
        break;
    case TLFS_SINT_LOCAL:
    case TLFS_SYNIC_PAGE_LOCAL:
        setup.vps = 2;
        __attribute__((fallthrough));
    case TLFS_SINT_DEFAULT:
    case TLFS_SYNIC_DEFAULT:
    case TLFS_SYNIC_VERSION:
    case TLFS_SYNIC_VERSION_READ_ONLY:
    case TLFS_SYNIC_PAGE_DEFAULT:
    case TLFS_EOM_READ:
        setup.privileges = TLFS_ACCESS_SYNIC;
        break;
    case TLFS_TIMER_DEFAULT:
    case TLFS_TIMER_AUTOENABLE:
    case TLFS_TIMER_STOP:
        setup.privileges = TLFS_ACCESS_TIMER | TLFS_ACCESS_SYNIC;
        break;
    case TLFS_TIMER_DIRECT:
        setup.features = TLFS_FEATURE_DIRECT_TIMERS;
        __attribute__((fallthrough));
    case TLFS_TIMER_ONESHOT:
    case TLFS_TIMER_PERIODIC:
    case TLFS_SINT_AUTO_EOI:
        setup.privileges = TLFS_ACCESS_TIMER | TLFS_ACCESS_SYNIC | TLFS_ACCESS_CLOCK;
        break;
    case TLFS_TPR_ALIAS:
        setup.protected_mode = true;
        __attribute__((fallthrough));
    case TLFS_EOI_WRITE_ONLY:
        setup.privileges = TLFS_ACCESS_APIC;
        break;
    case TLFS_VP_RUNTIME:
        setup.privileges = TLFS_ACCESS_VP_RUNTIME | TLFS_ACCESS_CLOCK;
        break;
    case TLFS_REFERENCE_TSC:
    case TLFS_TSC_PAGE_CONTROL:
        setup.privileges = TLFS_ACCESS_CLOCK | TLFS_ACCESS_TSC_PAGE;
        break;
    }
    return tlfs_execute_state(&setup);
}
