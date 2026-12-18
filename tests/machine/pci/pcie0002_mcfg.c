/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0002: MCFG allocations describe every enumerated bus.
 *
 * PCI Firmware 3.3 section 4.1.2 sets the MCFG revision to 1, requires an
 * allocation for every PCI segment group, bus ranges that do not overlap
 * within a segment and a range that is reserved rather than usable memory.
 * Section 4.1.4 makes the base the address of bus 0. PCIe Base 6.4 section
 * 7.2.2 aligns that base to 2^(n+20) bytes when the host bridge maps n bus
 * bits, so n covers the end bus.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/pci.h"

#define MAX_ALLOCATIONS 64

static uint64_t range_start(const struct acpi_mcfg_allocation *allocation)
{
    return allocation->base + allocation->start_bus * PCI_ECAM_BUS_SIZE;
}

static uint64_t range_end(const struct acpi_mcfg_allocation *allocation)
{
    return allocation->base + (allocation->end_bus + UINT64_C(1)) * PCI_ECAM_BUS_SIZE - 1;
}

static test_result_t mcfg(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    size_t size;
    uint8_t *table = machine_acpi_sysfs_table("MCFG", &size, error, sizeof(error));
    if (!table)
        TFAIL("%s", error);
    struct acpi_header header;
    memcpy(&header, table, sizeof(header));
    unsigned failures = 0;
    if (header.revision != 1)
        MACHINE_REPORT(failures, "MCFG revision: expected 1, actual %u", header.revision);
    uint8_t sum = machine_acpi_sum(table, size);
    if (sum)
        MACHINE_REPORT(failures, "MCFG checksum: expected sum 0, actual 0x%02x", sum);
    size_t count = size >= ACPI_MCFG_ALLOCATIONS ?
                   (size - ACPI_MCFG_ALLOCATIONS) / sizeof(struct acpi_mcfg_allocation) : 0;
    if (size < ACPI_MCFG_ALLOCATIONS ||
        (size - ACPI_MCFG_ALLOCATIONS) % sizeof(struct acpi_mcfg_allocation) || !count ||
        count > MAX_ALLOCATIONS) {
        free(table);
        TFAIL("MCFG length %zu does not hold 1 to %d whole allocations", size, MAX_ALLOCATIONS);
    }
    struct acpi_mcfg_allocation allocations[MAX_ALLOCATIONS];
    memcpy(allocations, table + ACPI_MCFG_ALLOCATIONS, count * sizeof(allocations[0]));
    free(table);
    for (size_t i = 0; i < count; ++i) {
        const struct acpi_mcfg_allocation *allocation = &allocations[i];
        if (allocation->start_bus > allocation->end_bus) {
            MACHINE_REPORT(failures, "allocation %zu: start bus %u exceeds end bus %u",
                           i, allocation->start_bus, allocation->end_bus);
            continue;
        }
        unsigned bits = 1;
        while (bits < 8 && allocation->end_bus > (1u << bits) - 1)
            ++bits;
        if (allocation->base % (UINT64_C(1) << (bits + 20)))
            MACHINE_REPORT(failures,
                           "allocation %zu: base 0x%" PRIx64 " is not aligned to 2^%u for end bus %u",
                           i, allocation->base, bits + 20, allocation->end_bus);
        int ram = machine_iomem_ram_overlap("/proc/iomem", range_start(allocation),
                                            range_end(allocation), error, sizeof(error));
        if (ram < 0)
            TINFRA("%s", error);
        if (ram)
            MACHINE_REPORT(failures, "allocation %zu: ECAM 0x%" PRIx64 "-0x%" PRIx64
                           " overlaps System RAM", i, range_start(allocation),
                           range_end(allocation));
        for (size_t j = 0; j < i; ++j) {
            const struct acpi_mcfg_allocation *other = &allocations[j];
            if (other->start_bus > other->end_bus)
                continue;
            if (other->segment == allocation->segment &&
                other->start_bus <= allocation->end_bus &&
                allocation->start_bus <= other->end_bus)
                MACHINE_REPORT(failures, "allocations %zu and %zu overlap on segment %u buses",
                               j, i, allocation->segment);
            if (range_start(other) <= range_end(allocation) &&
                range_start(allocation) <= range_end(other))
                MACHINE_REPORT(failures, "allocations %zu and %zu overlap in ECAM memory", j, i);
        }
    }
    struct machine_function *functions;
    size_t total;
    if (machine_pci_functions(&functions, &total, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    for (size_t i = 0; i < total; ++i) {
        const struct machine_function *function = &functions[i];
        if (i && functions[i - 1].domain == function->domain &&
            functions[i - 1].bus == function->bus)
            continue;
        size_t j;
        for (j = 0; j < count; ++j)
            if (allocations[j].segment == function->domain &&
                allocations[j].start_bus <= function->bus &&
                function->bus <= allocations[j].end_bus)
                break;
        if (j == count)
            MACHINE_REPORT(failures, "bus %04x:%02x of %s has no MCFG allocation",
                           function->domain, function->bus, machine_pci_name(function));
    }
    free(functions);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0002, mcfg, "MCFG allocations are aligned, disjoint and cover every bus",
                      MACHINE_PCI_FW_3_3, "4.1.2");
