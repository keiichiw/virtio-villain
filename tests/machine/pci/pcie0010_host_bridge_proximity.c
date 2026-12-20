/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0010: Host bridges report their configured proximity domain.
 *
 * ACPI 6.6 section 6.2.15 makes _PXM name a proximity domain that the SRAT
 * defines, and children of a device belong to its domain unless they
 * override it. The sidecar boots a NUMA layout and lists the domain of host
 * bridges in machine.pxm by segment and the first bus that they decode.
 * Each listed bridge must return that domain from _PXM, and every _PXM of a
 * host bridge must name a domain of an enabled SRAT structure. Linux must
 * then place all functions below a bridge with _PXM in one node, and
 * bridges of different domains in different nodes.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/bridge.h"
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/pci.h"

#define MAX_DOMAINS 64
#define SRAT_ENTRIES 48
#define AFFINITY_ENABLED 0x1u
#define NO_NODE -2

struct proximity {
    int present;
    uint64_t domain;
    int expected;
    uint64_t expected_domain;
    unsigned first_bus;
    int node;
};

static uint32_t le32(const uint8_t *bytes)
{
    uint32_t value;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

/* Proximity domains of enabled SRAT structures. */
static size_t srat_domains(uint32_t *domains, size_t max)
{
    char error[MACHINE_ERROR_SIZE];
    size_t size, count = 0;
    if (access("/sys/firmware/acpi/tables/SRAT", F_OK))
        return 0;
    uint8_t *srat = machine_acpi_sysfs_table("SRAT", &size, error, sizeof(error));
    for (size_t offset = SRAT_ENTRIES; srat && offset + 2 <= size && srat[offset + 1] >= 2 &&
         offset + srat[offset + 1] <= size; offset += srat[offset + 1]) {
        const uint8_t *entry = srat + offset;
        uint32_t domain, flags;
        if (entry[0] == 0 && entry[1] >= 16) {
            domain = entry[2] | (uint32_t)entry[9] << 8 | (uint32_t)entry[10] << 16 |
                     (uint32_t)entry[11] << 24;
            flags = le32(entry + 4);
        } else if (entry[0] == 1 && entry[1] >= 32) {
            domain = le32(entry + 2);
            flags = le32(entry + 28);
        } else if (entry[0] == 2 && entry[1] >= 16) {
            domain = le32(entry + 4);
            flags = le32(entry + 12);
        } else if (entry[0] == 3 && entry[1] >= 14) {
            domain = le32(entry + 2);
            flags = le32(entry + 10);
        } else if ((entry[0] == 5 || entry[0] == 6) && entry[1] >= 28) {
            domain = le32(entry + 4);
            flags = le32(entry + 24);
        } else {
            continue;
        }
        if ((flags & AFFINITY_ENABLED) && count < max)
            domains[count++] = domain;
    }
    free(srat);
    return count;
}

static unsigned first_bus(const struct machine_host_bridge *bridge)
{
    unsigned bus = 256;
    for (int i = 0; i < bridge->resource_count; ++i) {
        const struct machine_resource *resource = &bridge->resources[i];
        if (resource->address_space && resource->kind == RESOURCE_BUS &&
            !(resource->flags & RESOURCE_CONSUMER) && resource->minimum < bus)
            bus = (unsigned)resource->minimum;
    }
    return bus;
}

static void expectations(struct proximity *proximity, const struct machine_host_bridge *bridges,
                         size_t count)
{
    char value[256];
    if (!machine_parameter("pxm", value, sizeof(value)))
        return;
    for (char *entry = strtok(value, ","); entry; entry = strtok(NULL, ",")) {
        unsigned segment, bus;
        unsigned long long domain;
        if (sscanf(entry, "%x:%x=%llu", &segment, &bus, &domain) != 3)
            continue;
        for (size_t i = 0; i < count; ++i)
            if (bridges[i].segment == segment && proximity[i].first_bus == bus) {
                proximity[i].expected = 1;
                proximity[i].expected_domain = domain;
            }
    }
}

static int read_node(const struct machine_function *function)
{
    char path[96];
    int node = NO_NODE;
    snprintf(path, sizeof(path), "%s/numa_node", function->path);
    FILE *stream = fopen(path, "re");
    if (stream && fscanf(stream, "%d", &node) != 1)
        node = NO_NODE;
    if (stream)
        fclose(stream);
    return node;
}

/* Record the node of the functions below the bridge and report any that differs. */
static void check_functions(const struct machine_host_bridge *bridge, struct proximity *proximity,
                            const struct machine_function *functions, size_t count,
                            unsigned *failures)
{
    proximity->node = NO_NODE;
    for (size_t i = 0; i < count; ++i) {
        const struct machine_function *function = &functions[i];
        if (function->domain != bridge->segment ||
            !machine_bridge_decodes_bus(bridge, function->bus))
            continue;
        int node = read_node(function);
        if (proximity->node == NO_NODE)
            proximity->node = node;
        if (node < 0 || node != proximity->node)
            MACHINE_REPORT(*failures, "%s below %s with _PXM %" PRIu64 " is in NUMA node %d,"
                           " %s", machine_pci_name(function), bridge->path, proximity->domain,
                           node, node < 0 ? "which is none" : "unlike the first function");
    }
}

static test_result_t host_bridge_proximity(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE], method[160];
    if (!machine_host_available())
        TSKIP("the sidecar cannot configure NUMA nodes on this VMM");
    uint32_t domains[MAX_DOMAINS];
    size_t domain_count = srat_domains(domains, MAX_DOMAINS), count, function_count;
    struct machine_acpidbg debugger;
    struct machine_host_bridge *bridges;
    struct machine_function *functions;
    if (machine_pci_functions(&functions, &function_count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_acpidbg_open(&debugger, error, sizeof(error)) < 0) {
        free(functions);
        TINFRA("%s", error);
    }
    int status = machine_host_bridges(&debugger, &bridges, &count, error, sizeof(error));
    struct proximity *proximity = status < 0 ? NULL : calloc(count ? count : 1,
                                                             sizeof(*proximity));
    if (status == 0 && !proximity) {
        snprintf(error, sizeof(error), "cannot allocate the _PXM list");
        status = -1;
    }
    for (size_t i = 0; status == 0 && i < count; ++i) {
        struct machine_acpi_value value;
        snprintf(method, sizeof(method), "%s._PXM", bridges[i].path);
        status = machine_acpidbg_evaluate(&debugger, method, NULL, &value, error, sizeof(error));
        if (status < 0)
            break;
        proximity[i].present = value.returned && value.integer_count;
        proximity[i].domain = value.integer_count ? value.integers[0] : 0;
        proximity[i].first_bus = first_bus(&bridges[i]);
        machine_acpi_value_release(&value);
        printf(RIG_TAG "-note %s segment %" PRIu64 " bus %02x _PXM %s%" PRIu64 "\n",
               bridges[i].path, bridges[i].segment, proximity[i].first_bus,
               proximity[i].present ? "" : "absent ", proximity[i].domain);
    }
    machine_acpidbg_close(&debugger);
    unsigned failures = 0;
    if (status == 0)
        expectations(proximity, bridges, count);
    for (size_t i = 0; status == 0 && i < count; ++i) {
        struct proximity *entry = &proximity[i];
        if (entry->expected && (!entry->present || entry->domain != entry->expected_domain))
            MACHINE_REPORT(failures, "%s returns %s%" PRIu64 " from _PXM instead of domain %"
                           PRIu64, bridges[i].path, entry->present ? "" : "no domain, not ",
                           entry->domain, entry->expected_domain);
        if (!entry->present)
            continue;
        int defined = 0;
        for (size_t j = 0; j < domain_count; ++j)
            defined |= domains[j] == entry->domain;
        if (!defined)
            MACHINE_REPORT(failures, "_PXM of %s names domain %" PRIu64 ", which no enabled SRAT"
                           " structure defines", bridges[i].path, entry->domain);
        check_functions(&bridges[i], entry, functions, function_count, &failures);
    }
    for (size_t i = 0; status == 0 && i < count; ++i)
        for (size_t j = 0; j < i; ++j) {
            const struct proximity *a = &proximity[i], *b = &proximity[j];
            if (!a->present || !b->present || a->node < 0 || b->node < 0)
                continue;
            if ((a->domain == b->domain) != (a->node == b->node))
                MACHINE_REPORT(failures, "%s in domain %" PRIu64 " and %s in domain %" PRIu64
                               " have functions in NUMA nodes %d and %d", bridges[i].path,
                               a->domain, bridges[j].path, b->domain, a->node, b->node);
        }
    free(proximity);
    free(bridges);
    free(functions);
    if (status < 0)
        TINFRA("%s", error);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0010, host_bridge_proximity,
                      "Host bridges report their configured proximity domain", MACHINE_ACPI_6_6,
                      "6.2.15");
