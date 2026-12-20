/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0005: Host bridge _CRS windows are valid and fit the address map.
 *
 * ACPI 6.6 Table 6.44 defines the valid combinations of _LEN, _MIF and _MAF
 * in an address space descriptor, and a fixed descriptor has _GRA 0 and a
 * _LEN of _MAX - _MIN + 1. The memory and I/O ranges that a host bridge
 * produces route addresses to its PCI hierarchy, so a memory window must
 * not cover RAM that the memory map reports as usable, windows of the same
 * type of different host bridges must not overlap and a memory window must
 * lie below the guest physical address width. PCI Firmware 3.3 section
 * 4.3.2.1 makes _CRS the resources assigned to the bridge, so every memory
 * and I/O BAR below a host bridge must lie inside one of its windows.
 */
#define _GNU_SOURCE
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/bridge.h"
#include "machine/guest.h"
#include "machine/pci.h"

#define MAX_RAM 256
#define IORESOURCE_IO 0x100
#define IORESOURCE_MEM 0x200

static int window(const struct machine_resource *resource, unsigned kind, uint64_t *low,
                  uint64_t *high)
{
    if (!resource->address_space || resource->kind != kind ||
        (resource->flags & RESOURCE_CONSUMER) || !resource->length)
        return 0;
    *low = resource->minimum + resource->translation;
    *high = resource->maximum + resource->translation;
    return 1;
}

static unsigned check_descriptors(const struct machine_host_bridge *bridge,
                                  const struct machine_range *ram, size_t ram_count,
                                  unsigned bits)
{
    unsigned failures = 0;
    for (int i = 0; i < bridge->resource_count; ++i) {
        const struct machine_resource *resource = &bridge->resources[i];
        const char *invalid = resource->address_space ? machine_resource_invalid(resource) : NULL;
        if (invalid)
            MACHINE_REPORT(failures, "%s _CRS descriptor %d: %s", bridge->path, i, invalid);
        uint64_t low, high;
        if (!window(resource, RESOURCE_MEMORY, &low, &high))
            continue;
        for (size_t r = 0; r < ram_count; ++r)
            if (low <= ram[r].end && ram[r].start <= high)
                MACHINE_REPORT(failures, "%s memory window 0x%" PRIx64 "-0x%" PRIx64 " covers"
                               " usable RAM 0x%" PRIx64 "-0x%" PRIx64, bridge->path, low, high,
                               ram[r].start, ram[r].end);
        if (bits && bits < 64 && high >> bits)
            MACHINE_REPORT(failures, "%s memory window 0x%" PRIx64 "-0x%" PRIx64 " ends above"
                           " the %u bit physical address width", bridge->path, low, high, bits);
    }
    return failures;
}

static unsigned check_overlaps(const struct machine_host_bridge *bridges, size_t count)
{
    unsigned failures = 0;
    for (size_t a = 0; a < count; ++a)
        for (size_t b = a + 1; b < count; ++b)
            for (int i = 0; i < bridges[a].resource_count; ++i)
                for (int j = 0; j < bridges[b].resource_count; ++j)
                    for (unsigned kind = RESOURCE_MEMORY; kind <= RESOURCE_IO; ++kind) {
                        uint64_t a_low, a_high, b_low, b_high;
                        if (window(&bridges[a].resources[i], kind, &a_low, &a_high) &&
                            window(&bridges[b].resources[j], kind, &b_low, &b_high) &&
                            a_low <= b_high && b_low <= a_high)
                            MACHINE_REPORT(failures, "%s and %s both produce %s 0x%" PRIx64
                                           "-0x%" PRIx64, bridges[a].path, bridges[b].path,
                                           kind == RESOURCE_IO ? "I/O" : "memory",
                                           a_low > b_low ? a_low : b_low,
                                           a_high < b_high ? a_high : b_high);
                    }
    return failures;
}

/* Check the assigned BARs of function against the windows of its host bridge. */
static unsigned check_bars(const struct machine_function *function,
                           const struct machine_host_bridge *bridge)
{
    unsigned failures = 0;
    char file[96];
    snprintf(file, sizeof(file), "%s/resource", function->path);
    FILE *stream = fopen(file, "re");
    char line[128];
    for (unsigned index = 0; stream && index < 6 && fgets(line, sizeof(line), stream); ++index) {
        unsigned long long start, end, flags;
        if (sscanf(line, "%llx %llx %llx", &start, &end, &flags) != 3 || !start)
            continue;
        unsigned kind = flags & IORESOURCE_IO ? RESOURCE_IO :
                        flags & IORESOURCE_MEM ? RESOURCE_MEMORY : RESOURCE_OTHER;
        if (kind == RESOURCE_OTHER)
            continue;
        int inside = 0;
        for (int i = 0; i < bridge->resource_count; ++i) {
            uint64_t low, high;
            inside |= window(&bridge->resources[i], kind, &low, &high) && low <= start &&
                      end <= high;
        }
        if (!inside)
            MACHINE_REPORT(failures, "%s BAR %u at 0x%llx-0x%llx lies outside every %s window of"
                           " %s", machine_pci_name(function), index, start, end,
                           kind == RESOURCE_IO ? "I/O" : "memory", bridge->path);
    }
    if (stream)
        fclose(stream);
    return failures;
}

static test_result_t host_bridge_windows(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    static struct machine_range ram[MAX_RAM];
    size_t ram_count, count = 0, function_count;
    int firmware;
    struct machine_acpidbg debugger;
    struct machine_host_bridge *bridges = NULL;
    struct machine_function *functions;
    if (machine_ram_ranges(ram, MAX_RAM, &ram_count, &firmware, error, sizeof(error)) < 0 ||
        machine_pci_functions(&functions, &function_count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int status = machine_acpidbg_open(&debugger, error, sizeof(error));
    if (status == 0) {
        status = machine_host_bridges(&debugger, &bridges, &count, error, sizeof(error));
        machine_acpidbg_close(&debugger);
    }
    if (status < 0) {
        free(functions);
        TINFRA("%s", error);
    }
    unsigned failures = 0, bits = machine_phys_bits();
    for (size_t b = 0; b < count; ++b) {
        if (bridges[b].resource_count < 0) {
            MACHINE_REPORT(failures, "%s _CRS returns %s", bridges[b].path,
                           bridges[b].crs_status);
            continue;
        }
        failures += check_descriptors(&bridges[b], ram, ram_count, bits);
        for (size_t f = 0; f < function_count; ++f)
            if (functions[f].domain == bridges[b].segment &&
                machine_bridge_decodes_bus(&bridges[b], functions[f].bus))
                failures += check_bars(&functions[f], &bridges[b]);
    }
    failures += check_overlaps(bridges, count);
    free(bridges);
    free(functions);
    if (!count)
        TSKIP("the ACPI namespace has no PNP0A08 or PNP0A03 host bridge");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0005, host_bridge_windows,
                      "Host bridge _CRS windows are valid and fit the address map",
                      MACHINE_ACPI_6_6, "6.4.3.5");
