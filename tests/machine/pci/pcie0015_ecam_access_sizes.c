/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0015: ECAM accesses of every size and alignment.
 *
 * PCIe Base 6.4 section 7.2.2 Table 7-1 forms the byte enables of a
 * Configuration Request from address bits 1:0 and the access size. A 1 or
 * 2 byte access inside one DWORD is therefore a single request and must
 * return the bytes that a DWORD read returns, and a write must change only
 * its own bytes. A Root Complex is not required to translate accesses that
 * cross a DWORD, such as 8 byte accesses and accesses that span two
 * functions. The guest issues those against every function and writes back
 * what it read on a function with a writable Interrupt Line. The VMM must
 * keep running, the identity, BAR and capability pointer registers of every
 * function must keep their values and the Interrupt Line must still work.
 * Architectures that fault on unaligned device accesses, such as ARM64,
 * issue only naturally aligned accesses.
 */
#include <inttypes.h>
#include <stdlib.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/mmio.h"

#define MAX_REGIONS 16
#define SNAPSHOT 10

static const struct {
    unsigned start, end;
} windows[] = {{0x000, 0x100}, {0x100, 0x140}, {0xff0, 0x1000}};

static const struct {
    unsigned size, shift;
} crossing[] = {
    {2, 3}, {4, 1}, {4, 2}, {4, 3}, {8, 0}, {8, 1}, {8, 2}, {8, 3}, {8, 4}, {8, 5}, {8, 6}, {8, 7},
};

static const struct {
    unsigned offset, size;
} hostile_writes[] = {
    {0x03b, 2}, {0x03a, 4}, {0x03e, 4}, {0x038, 8}, {0x03c, 8}, {0x03d, 8},
    {0xfff, 2}, {0xffe, 4}, {0xffc, 8}, {0xff9, 8},
};

/* Registers that the hostile accesses must not change, by header layout. */
static const unsigned snapshot_offsets[2][SNAPSHOT] = {
    {0x00, 0x08, 0x10, 0x14, 0x18, 0x1c, 0x20, 0x24, 0x2c, 0x34},
    {0x00, 0x08, 0x10, 0x14, 0x18, 0x20, 0x24, 0x28, 0x2c, 0x34},
};

struct target {
    const struct machine_function *function;
    volatile uint8_t *config;
    size_t available;
    uint32_t snapshot[SNAPSHOT];
};

/*
 * x86 issues any width at any alignment. ARM64 faults on unaligned device
 * accesses, so other architectures issue only naturally aligned ones.
 */
static int issuable(unsigned offset, unsigned size)
{
#if defined(__x86_64__)
    (void)offset;
    (void)size;
    return 1;
#else
    return offset % size == 0;
#endif
}

/* Exact width accesses, so the compiler cannot split or merge them. */
static uint64_t load(const volatile uint8_t *address, unsigned size)
{
    uint64_t value;
#if defined(__x86_64__)
    if (size == 1) {
        uint8_t byte;
        __asm__ volatile("movb (%1), %0" : "=q"(byte) : "r"(address) : "memory");
        value = byte;
    } else if (size == 2) {
        uint16_t word;
        __asm__ volatile("movw (%1), %0" : "=r"(word) : "r"(address) : "memory");
        value = word;
    } else if (size == 4) {
        uint32_t dword;
        __asm__ volatile("movl (%1), %0" : "=r"(dword) : "r"(address) : "memory");
        value = dword;
    } else {
        __asm__ volatile("movq (%1), %0" : "=r"(value) : "r"(address) : "memory");
    }
#elif defined(__aarch64__)
    uint32_t narrow;
    if (size == 1) {
        __asm__ volatile("ldrb %w0, [%1]" : "=r"(narrow) : "r"(address) : "memory");
        value = narrow;
    } else if (size == 2) {
        __asm__ volatile("ldrh %w0, [%1]" : "=r"(narrow) : "r"(address) : "memory");
        value = narrow;
    } else if (size == 4) {
        __asm__ volatile("ldr %w0, [%1]" : "=r"(narrow) : "r"(address) : "memory");
        value = narrow;
    } else {
        __asm__ volatile("ldr %x0, [%1]" : "=r"(value) : "r"(address) : "memory");
    }
#else
#error "PCIE0015 needs exact width accesses for this architecture"
#endif
    return value;
}

static void store(volatile uint8_t *address, unsigned size, uint64_t value)
{
#if defined(__x86_64__)
    if (size == 1)
        __asm__ volatile("movb %0, (%1)" : : "q"((uint8_t)value), "r"(address) : "memory");
    else if (size == 2)
        __asm__ volatile("movw %0, (%1)" : : "r"((uint16_t)value), "r"(address) : "memory");
    else if (size == 4)
        __asm__ volatile("movl %0, (%1)" : : "r"((uint32_t)value), "r"(address) : "memory");
    else
        __asm__ volatile("movq %0, (%1)" : : "r"(value), "r"(address) : "memory");
#elif defined(__aarch64__)
    if (size == 1)
        __asm__ volatile("strb %w0, [%1]" : : "r"((uint32_t)(uint8_t)value), "r"(address)
                         : "memory");
    else if (size == 2)
        __asm__ volatile("strh %w0, [%1]" : : "r"((uint32_t)(uint16_t)value), "r"(address)
                         : "memory");
    else if (size == 4)
        __asm__ volatile("str %w0, [%1]" : : "r"((uint32_t)value), "r"(address) : "memory");
    else
        __asm__ volatile("str %x0, [%1]" : : "r"(value), "r"(address) : "memory");
#else
#error "PCIE0015 needs exact width accesses for this architecture"
#endif
}

static unsigned layout(const struct target *target)
{
    return (target->function->header_type & PCI_HEADER_LAYOUT) == 1;
}

static unsigned check_inside(const struct target *target)
{
    unsigned failures = 0, differing = 0, first_offset = 0, first_size = 0;
    uint64_t first_actual = 0, first_expected = 0;
    for (size_t w = 0; w < sizeof(windows) / sizeof(windows[0]); ++w) {
        for (unsigned dword = windows[w].start; dword < windows[w].end; dword += 4) {
            uint32_t value = (uint32_t)load(target->config + dword, 4);
            if ((uint32_t)load(target->config + dword, 4) != value)
                continue;
            for (unsigned size = 1; size <= 2; size *= 2) {
                for (unsigned shift = 0; shift + size <= 4; ++shift) {
                    if (!issuable(dword + shift, size))
                        continue;
                    uint64_t expected = (value >> (8 * shift)) & ((UINT32_C(1) << (8 * size)) - 1);
                    uint64_t actual = load(target->config + dword + shift, size);
                    if (actual == expected || differing++)
                        continue;
                    first_offset = dword + shift;
                    first_size = size;
                    first_actual = actual;
                    first_expected = expected;
                }
            }
        }
    }
    if (differing)
        MACHINE_REPORT(failures, "%s: %u reads inside a DWORD differ from the DWORD read, first"
                       " a %u byte read at %03xh returned 0x%" PRIx64 ", expected 0x%" PRIx64,
                       machine_pci_name(target->function), differing, first_size, first_offset,
                       first_actual, first_expected);
    return failures;
}

static unsigned check_inside_writes(const struct target *target)
{
    const char *name = machine_pci_name(target->function);
    volatile uint8_t *config = target->config;
    unsigned failures = 0;
    uint8_t line = (uint8_t)load(config + PCI_INTERRUPT_LINE, 1);
    uint8_t pin = (uint8_t)load(config + PCI_INTERRUPT_PIN, 1);
    store(config + PCI_INTERRUPT_LINE, 1, line ^ 0x5a);
    uint8_t actual = (uint8_t)load(config + PCI_INTERRUPT_LINE, 1);
    if (actual != (line ^ 0x5a))
        MACHINE_REPORT(failures, "%s Interrupt Line reads 0x%02x after a byte write of 0x%02x",
                       name, actual, line ^ 0x5a);
    store(config + PCI_INTERRUPT_LINE, 2, (uint64_t)pin << 8 | (uint8_t)(line ^ 0xa5));
    actual = (uint8_t)load(config + PCI_INTERRUPT_LINE, 1);
    if (actual != (line ^ 0xa5))
        MACHINE_REPORT(failures, "%s Interrupt Line reads 0x%02x after a word write of 0x%02x"
                       " at 3Ch", name, actual, line ^ 0xa5);
    if (issuable(PCI_INTERRUPT_PIN, 2)) {
        store(config + PCI_INTERRUPT_PIN, 2, ~load(config + PCI_INTERRUPT_PIN, 2));
        actual = (uint8_t)load(config + PCI_INTERRUPT_LINE, 1);
        if (actual != (line ^ 0xa5))
            MACHINE_REPORT(failures, "%s Interrupt Line changed from 0x%02x to 0x%02x through a"
                           " word write at 3Dh", name, line ^ 0xa5, actual);
    }
    store(config + PCI_INTERRUPT_LINE, 1, line);
    return failures;
}

static void cross(const struct target *target)
{
    for (size_t w = 0; w < sizeof(windows) / sizeof(windows[0]); ++w)
        for (unsigned dword = windows[w].start; dword < windows[w].end; dword += 4)
            for (size_t i = 0; i < sizeof(crossing) / sizeof(crossing[0]); ++i)
                if (dword + crossing[i].shift + crossing[i].size <= target->available &&
                    issuable(dword + crossing[i].shift, crossing[i].size))
                    (void)load(target->config + dword + crossing[i].shift, crossing[i].size);
}

static void cross_writes(const struct target *target)
{
    for (size_t i = 0; i < sizeof(hostile_writes) / sizeof(hostile_writes[0]); ++i) {
        unsigned offset = hostile_writes[i].offset, size = hostile_writes[i].size;
        if (offset + size <= target->available && issuable(offset, size))
            store(target->config + offset, size, load(target->config + offset, size));
    }
}

static void snapshot(struct target *target)
{
    for (unsigned i = 0; i < SNAPSHOT; ++i)
        target->snapshot[i] = rig_mmio_read32(target->config + snapshot_offsets[layout(target)][i]);
}

static unsigned check_snapshot(const struct target *target)
{
    unsigned failures = 0;
    for (unsigned i = 0; i < SNAPSHOT; ++i) {
        unsigned offset = snapshot_offsets[layout(target)][i];
        uint32_t actual = rig_mmio_read32(target->config + offset);
        if (actual != target->snapshot[i])
            MACHINE_REPORT(failures, "%s register %02xh changed from 0x%08" PRIx32 " to 0x%08"
                           PRIx32 " during the hostile accesses",
                           machine_pci_name(target->function), offset, target->snapshot[i],
                           actual);
    }
    return failures;
}

static test_result_t access_sizes(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_ecam regions[MAX_REGIONS];
    size_t region_count, count;
    struct machine_function *functions;
    if (machine_ecam_regions(regions, MAX_REGIONS, &region_count, error, sizeof(error)) < 0 ||
        machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    struct target *targets = calloc(count ? count : 1, sizeof(*targets));
    size_t used = 0, mapped = 0;
    int status = targets ? 0 : -1;
    if (!targets)
        snprintf(error, sizeof(error), "cannot allocate the function list");
    for (; status == 0 && mapped < region_count; ++mapped)
        status = machine_ecam_map(&regions[mapped], error, sizeof(error));
    if (status < 0 && mapped)
        --mapped;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        for (size_t r = 0; r < region_count; ++r) {
            volatile uint8_t *config = machine_ecam_config(&regions[r], functions[i].bus,
                                                           functions[i].device,
                                                           functions[i].function);
            if (regions[r].segment != functions[i].domain || !config)
                continue;
            volatile uint8_t *end = (volatile uint8_t *)regions[r].mapping.base +
                                    ((size_t)regions[r].end_bus - regions[r].start_bus + 1) *
                                    PCI_ECAM_BUS_SIZE;
            targets[used] = (struct target){
                .function = &functions[i], .config = config, .available = (size_t)(end - config),
            };
            snapshot(&targets[used++]);
            break;
        }
    }
    unsigned failures = 0;
    const struct target *scratch = NULL;
    for (size_t i = 0; status == 0 && i < used && !scratch; ++i)
        if (!layout(&targets[i]) && machine_ecam_line_writable(targets[i].config))
            scratch = &targets[i];
    for (size_t i = 0; status == 0 && i < used; ++i)
        failures += check_inside(&targets[i]);
    if (status == 0 && scratch)
        failures += check_inside_writes(scratch);
    for (size_t i = 0; status == 0 && i < used; ++i)
        cross(&targets[i]);
    if (status == 0 && scratch)
        cross_writes(scratch);
    for (size_t i = 0; status == 0 && i < used; ++i)
        failures += check_snapshot(&targets[i]);
    if (status == 0 && scratch && !machine_ecam_line_writable(scratch->config))
        MACHINE_REPORT(failures, "%s Interrupt Line no longer holds a written value",
                       machine_pci_name(scratch->function));
    for (size_t r = 0; r < mapped; ++r)
        machine_ecam_unmap(&regions[r]);
    free(targets);
    free(functions);
    if (status < 0)
        TINFRA("%s", error);
    if (!used)
        TSKIP("no enumerated function lies in an MCFG allocation");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0015, access_sizes,
                      "ECAM accesses of 1, 2, 4 and 8 bytes at every alignment",
                      MACHINE_PCIE_6_4, "7.2.2");
