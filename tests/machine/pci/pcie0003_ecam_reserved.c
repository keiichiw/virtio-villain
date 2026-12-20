/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0003: A motherboard resource reserves the ECAM ranges of MCFG.
 *
 * PCI Firmware 3.3 section 4.1.2 requires the address range that MCFG
 * reports to be reserved by a motherboard resource, a device with the ID
 * PNP0C02, and adds that the root bus _CRS should not claim it. Every 1 MiB
 * bus range of every MCFG allocation must therefore lie in a memory
 * resource of a PNP0C02 device _CRS. A host bridge window over ECAM only
 * produces a note, since the second rule is a recommendation.
 */
#define _GNU_SOURCE
#include <glob.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/bridge.h"
#include "machine/guest.h"
#include "machine/pci.h"

#define MAX_REGIONS 16
#define MAX_RANGES 128

struct ranges {
    uint64_t start[MAX_RANGES], end[MAX_RANGES];
    size_t count;
};

static void add_memory(struct ranges *ranges, const struct machine_resource *resource)
{
    int memory = resource->address_space ? resource->kind == RESOURCE_MEMORY :
                 resource->kind == RESOURCE_MEMORY32;
    if (!memory || !resource->length || ranges->count >= MAX_RANGES)
        return;
    ranges->start[ranges->count] = resource->minimum + resource->translation;
    ranges->end[ranges->count++] = resource->minimum + resource->translation +
                                   resource->length - 1;
}

static int read_line(const char *file, char *text, size_t size)
{
    FILE *stream = fopen(file, "re");
    if (!stream)
        return -1;
    int status = fgets(text, (int)size, stream) ? 0 : -1;
    fclose(stream);
    text[strcspn(text, "\n")] = '\0';
    return status;
}

/* Collect the memory resources of every device with the ID PNP0C02. */
static int motherboard(struct machine_acpidbg *debugger, struct ranges *ranges, size_t *devices,
                       char *error, size_t error_size)
{
    glob_t found;
    *devices = 0;
    if (glob("/sys/bus/acpi/devices/*/modalias", 0, NULL, &found))
        return 0;
    int status = 0;
    for (size_t i = 0; status == 0 && i < found.gl_pathc; ++i) {
        char modalias[256], path[160], file[320];
        if (read_line(found.gl_pathv[i], modalias, sizeof(modalias)) < 0 ||
            !strstr(modalias, ":PNP0C02:"))
            continue;
        snprintf(file, sizeof(file), "%.*s/path",
                 (int)(strrchr(found.gl_pathv[i], '/') - found.gl_pathv[i]), found.gl_pathv[i]);
        if (read_line(file, path, sizeof(path)) < 0)
            continue;
        char method[176];
        struct machine_acpi_value value;
        struct machine_resource resources[32];
        snprintf(method, sizeof(method), "%s._CRS", path);
        status = machine_acpidbg_evaluate(debugger, method, NULL, &value, error, error_size);
        if (status == 0 && value.buffer) {
            int count = machine_resources_parse(value.buffer, value.length, resources, 32,
                                                error, error_size);
            for (int r = 0; r < count && r < 32; ++r)
                add_memory(ranges, &resources[r]);
            ++*devices;
        }
        if (status == 0)
            machine_acpi_value_release(&value);
    }
    globfree(&found);
    return status;
}

static int covered(const struct ranges *ranges, uint64_t start, uint64_t end)
{
    for (size_t i = 0; i < ranges->count; ++i)
        if (ranges->start[i] <= start && end <= ranges->end[i])
            return 1;
    return 0;
}

static test_result_t ecam_reserved(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_ecam regions[MAX_REGIONS];
    size_t region_count, devices = 0, count = 0;
    struct machine_acpidbg debugger;
    static struct ranges reserved;
    struct machine_host_bridge *bridges = NULL;
    if (machine_ecam_regions(regions, MAX_REGIONS, &region_count, error, sizeof(error)) < 0 ||
        machine_acpidbg_open(&debugger, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int status = motherboard(&debugger, &reserved, &devices, error, sizeof(error));
    if (status == 0)
        status = machine_host_bridges(&debugger, &bridges, &count, error, sizeof(error));
    machine_acpidbg_close(&debugger);
    if (status < 0)
        TINFRA("%s", error);
    printf(RIG_TAG "-note %zu PNP0C02 devices with %zu memory resources\n", devices,
           reserved.count);
    unsigned failures = 0;
    for (size_t r = 0; r < region_count; ++r) {
        for (unsigned bus = regions[r].start_bus; bus <= regions[r].end_bus; ++bus) {
            uint64_t start = regions[r].base + bus * PCI_ECAM_BUS_SIZE;
            uint64_t end = start + PCI_ECAM_BUS_SIZE - 1;
            if (!covered(&reserved, start, end)) {
                MACHINE_REPORT(failures, "ECAM of segment %u bus %02x at 0x%" PRIx64 " is not"
                               " in a PNP0C02 memory resource", regions[r].segment, bus, start);
                break;
            }
        }
        for (size_t b = 0; b < count; ++b)
            for (int i = 0; i < bridges[b].resource_count; ++i) {
                const struct machine_resource *window = &bridges[b].resources[i];
                uint64_t start = regions[r].base + regions[r].start_bus * PCI_ECAM_BUS_SIZE;
                uint64_t end = regions[r].base + (regions[r].end_bus + 1u) * PCI_ECAM_BUS_SIZE - 1;
                uint64_t low = window->minimum + window->translation;
                uint64_t high = window->maximum + window->translation;
                if (window->address_space && window->kind == RESOURCE_MEMORY &&
                    !(window->flags & RESOURCE_CONSUMER) && low <= end && start <= high)
                    printf(RIG_TAG "-note %s claims 0x%" PRIx64 "-0x%" PRIx64 ", which overlaps"
                           " ECAM, although section 4.1.2 recommends against it\n",
                           bridges[b].path, low, high);
            }
    }
    free(bridges);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0003, ecam_reserved,
                      "A PNP0C02 motherboard resource reserves the ECAM ranges of MCFG",
                      MACHINE_PCI_FW_3_3, "4.1.2");
