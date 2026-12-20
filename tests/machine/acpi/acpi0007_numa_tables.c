/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0007: SRAT and SLIT describe the configured NUMA layout.
 *
 * ACPI 6.6 section 5.2.16 gives the SRAT revision 3, a first reserved field
 * of 1, a fixed length per structure type and reserved flag bits that must
 * be zero. Every processor started at boot must appear in it. Section 5.2.17
 * indexes the SLIT by proximity domain, normalizes the distance of a
 * locality to itself to 10 and reserves values 0 to 9. The sidecar boots
 * the nodes, sizes and distances that it lists in machine.numa and
 * machine.slit. Every boot processor must belong to its configured domain.
 * Enabled memory ranges must not overlap and must cover all RAM, and the RAM
 * of each domain must match its configured size within 4 MiB. A domain with
 * hotplug memory needs at least that much Hot Pluggable range. The SLIT must
 * index every domain that the SRAT uses and hold the configured distances.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/host.h"

#define MAX_NODES 8
#define MAX_DISTANCES 16
#define MAX_CPUS 64
#define MAX_MEMORY 64
#define MAX_RAM 64
#define MIB (UINT64_C(1) << 20)
#define TOLERANCE (4 * MIB)
#define SRAT_ENTRIES 48
#define SRAT_REVISION 3
#define SLIT_ENTRIES 44
#define SLIT_REVISION 1
#define LOCAL_DISTANCE 10
#define AFFINITY_ENABLED 0x1u
#define MEMORY_HOT_PLUGGABLE 0x2u
#define MEMORY_FLAGS_RESERVED 0xfffffff0u
#define MADT_LOCAL_APIC 0x0
#define MADT_LOCAL_X2APIC 0x9
#define MADT_GICC 0xb

struct node {
    uint32_t domain;
    unsigned cpu;
    uint64_t size, hotplug;
};

struct distance {
    uint32_t from, to;
    unsigned value;
};

/* A processor keyed by APIC ID, or by ACPI Processor UID for a GICC. */
struct processor {
    uint32_t key, domain;
    int gicc;
};

struct memory {
    uint64_t start, end;
    uint32_t domain, flags;
};

struct layout {
    struct node nodes[MAX_NODES];
    size_t node_count;
    struct distance distances[MAX_DISTANCES];
    size_t distance_count;
    struct processor boot[MAX_CPUS], affinity[MAX_CPUS];
    size_t boot_count, affinity_count;
    struct memory memory[MAX_MEMORY];
    size_t memory_count;
    uint32_t domains[MAX_MEMORY + MAX_CPUS];
    size_t domain_count;
};

static uint32_t le32(const uint8_t *bytes)
{
    uint32_t value;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

static uint64_t le64(const uint8_t *bytes)
{
    uint64_t value;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

static int parse_layout(struct layout *layout, char *error, size_t size)
{
    char value[512];
    if (!machine_parameter("numa", value, sizeof(value))) {
        snprintf(error, size, "the sidecar passed no machine.numa layout");
        return -1;
    }
    for (char *entry = strtok(value, ","); entry; entry = strtok(NULL, ",")) {
        struct node node = {0};
        unsigned long long mib = 0, hotplug = 0;
        int fields = sscanf(entry, "%" SCNu32 ":%u:%llu:%llu", &node.domain, &node.cpu, &mib,
                            &hotplug);
        if (fields < 3 || layout->node_count == MAX_NODES) {
            snprintf(error, size, "malformed machine.numa node %s", entry);
            return -1;
        }
        node.size = mib * MIB;
        node.hotplug = fields == 4 ? hotplug * MIB : 0;
        layout->nodes[layout->node_count++] = node;
    }
    if (!machine_parameter("slit", value, sizeof(value)))
        return 0;
    for (char *entry = strtok(value, ","); entry; entry = strtok(NULL, ",")) {
        struct distance distance;
        if (sscanf(entry, "%" SCNu32 ".%" SCNu32 ".%u", &distance.from, &distance.to,
                   &distance.value) != 3 || layout->distance_count == MAX_DISTANCES) {
            snprintf(error, size, "malformed machine.slit distance %s", entry);
            return -1;
        }
        layout->distances[layout->distance_count++] = distance;
    }
    return 0;
}

static void use_domain(struct layout *layout, uint32_t domain)
{
    for (size_t i = 0; i < layout->domain_count; ++i)
        if (layout->domains[i] == domain)
            return;
    if (layout->domain_count < sizeof(layout->domains) / sizeof(layout->domains[0]))
        layout->domains[layout->domain_count++] = domain;
}

/* Enabled processors of the MADT in table order, which is the CPU numbering. */
static int boot_processors(struct layout *layout, char *error, size_t error_size)
{
    size_t size;
    uint8_t *madt = machine_acpi_sysfs_table("APIC", &size, error, error_size);
    if (!madt)
        return -1;
    for (size_t offset = ACPI_MADT_ENTRIES; offset + 2 <= size && madt[offset + 1] >= 2;
         offset += madt[offset + 1]) {
        const uint8_t *entry = madt + offset;
        struct processor processor = {0};
        uint32_t flags;
        if (entry[0] == MADT_LOCAL_APIC && entry[1] >= 8) {
            processor.key = entry[3];
            flags = le32(entry + 4);
        } else if (entry[0] == MADT_LOCAL_X2APIC && entry[1] >= 16) {
            processor.key = le32(entry + 4);
            flags = le32(entry + 8);
        } else if (entry[0] == MADT_GICC && entry[1] >= 16) {
            processor.key = le32(entry + 8);
            processor.gicc = 1;
            flags = le32(entry + 12);
        } else {
            continue;
        }
        if ((flags & AFFINITY_ENABLED) && layout->boot_count < MAX_CPUS)
            layout->boot[layout->boot_count++] = processor;
    }
    free(madt);
    return 0;
}

static const unsigned structure_length[] = {16, 40, 24, 18, 12, 32, 32, 20};

static void parse_srat(struct layout *layout, const uint8_t *srat, size_t size,
                       unsigned *failures)
{
    const struct acpi_header *header = (const void *)srat;
    if (header->revision != SRAT_REVISION)
        MACHINE_REPORT(*failures, "SRAT revision is %u, ACPI 6.6 defines %u", header->revision,
                       SRAT_REVISION);
    if (size < SRAT_ENTRIES || le32(srat + 36) != 1)
        MACHINE_REPORT(*failures, "the SRAT field at offset 36 reads %" PRIu32 " instead of 1",
                       size < SRAT_ENTRIES ? 0 : le32(srat + 36));
    for (size_t offset = SRAT_ENTRIES; offset < size;) {
        const uint8_t *entry = srat + offset;
        if (offset + 2 > size || entry[1] < 2 || offset + entry[1] > size) {
            MACHINE_REPORT(*failures, "SRAT structure at offset %zu overruns the table", offset);
            return;
        }
        unsigned type = entry[0], length = entry[1];
        offset += length;
        if (type < sizeof(structure_length) / sizeof(structure_length[0]) &&
            length != structure_length[type]) {
            MACHINE_REPORT(*failures, "SRAT structure type %u has length %u instead of %u",
                           type, length, structure_length[type]);
            continue;
        }
        struct processor processor = {0};
        uint32_t flags;
        switch (type) {
        case 0:
            processor.key = entry[3];
            processor.domain = entry[2] | (uint32_t)entry[9] << 8 | (uint32_t)entry[10] << 16 |
                               (uint32_t)entry[11] << 24;
            flags = le32(entry + 4);
            break;
        case 2:
            if (entry[2] || entry[3])
                MACHINE_REPORT(*failures, "x2APIC affinity of x2APIC ID %" PRIu32 " has nonzero"
                               " reserved bytes", le32(entry + 8));
            processor.domain = le32(entry + 4);
            processor.key = le32(entry + 8);
            flags = le32(entry + 12);
            break;
        case 3:
            processor.domain = le32(entry + 2);
            processor.key = le32(entry + 6);
            processor.gicc = 1;
            flags = le32(entry + 10);
            break;
        case 1: {
            struct memory memory = {.start = le64(entry + 8), .domain = le32(entry + 2),
                                    .flags = le32(entry + 28)};
            uint64_t length64 = le64(entry + 16);
            memory.end = memory.start + length64;
            if (memory.flags & MEMORY_FLAGS_RESERVED)
                MACHINE_REPORT(*failures, "memory affinity at 0x%" PRIx64 " has flags 0x%" PRIx32
                               " with reserved bits set", memory.start, memory.flags);
            if ((memory.flags & AFFINITY_ENABLED) && length64 && layout->memory_count < MAX_MEMORY) {
                layout->memory[layout->memory_count++] = memory;
                use_domain(layout, memory.domain);
            }
            continue;
        }
        case 5:
            if (le32(entry + 24) & AFFINITY_ENABLED)
                use_domain(layout, le32(entry + 4));
            continue;
        default:
            continue;
        }
        if (flags & ~AFFINITY_ENABLED)
            MACHINE_REPORT(*failures, "processor affinity of ID %" PRIu32 " has flags 0x%" PRIx32
                           " with reserved bits set", processor.key, flags);
        if ((flags & AFFINITY_ENABLED) && layout->affinity_count < MAX_CPUS) {
            layout->affinity[layout->affinity_count++] = processor;
            use_domain(layout, processor.domain);
        }
    }
}

static const struct processor *affinity_of(const struct layout *layout,
                                           const struct processor *processor)
{
    for (size_t i = 0; i < layout->affinity_count; ++i)
        if (layout->affinity[i].key == processor->key &&
            layout->affinity[i].gicc == processor->gicc)
            return &layout->affinity[i];
    return NULL;
}

static void check_processors(const struct layout *layout, unsigned *failures)
{
    for (size_t i = 0; i < layout->boot_count; ++i)
        if (!affinity_of(layout, &layout->boot[i]))
            MACHINE_REPORT(*failures, "boot processor %zu with %s %" PRIu32 " has no enabled SRAT"
                           " structure", i, layout->boot[i].gicc ? "UID" : "APIC ID",
                           layout->boot[i].key);
    for (size_t i = 0; i < layout->node_count; ++i) {
        const struct node *node = &layout->nodes[i];
        if (node->cpu >= layout->boot_count) {
            MACHINE_REPORT(*failures, "CPU %u of domain %" PRIu32 " is not an enabled MADT"
                           " processor", node->cpu, node->domain);
            continue;
        }
        const struct processor *affinity = affinity_of(layout, &layout->boot[node->cpu]);
        if (affinity && affinity->domain != node->domain)
            MACHINE_REPORT(*failures, "SRAT places CPU %u in domain %" PRIu32 " instead of %"
                           PRIu32, node->cpu, affinity->domain, node->domain);
    }
}

static uint64_t overlap(uint64_t start, uint64_t end, const struct memory *memory)
{
    uint64_t low = start > memory->start ? start : memory->start;
    uint64_t high = end < memory->end ? end : memory->end;
    return high > low ? high - low : 0;
}

static void check_memory(const struct layout *layout, const struct machine_range *ram,
                         size_t ram_count, unsigned *failures)
{
    for (size_t i = 0; i < layout->memory_count; ++i)
        for (size_t j = 0; j < i; ++j) {
            const struct memory *a = &layout->memory[i], *b = &layout->memory[j];
            if (overlap(a->start, a->end, b))
                MACHINE_REPORT(*failures, "memory affinity 0x%" PRIx64 "-0x%" PRIx64 " of domain %"
                               PRIu32 " overlaps 0x%" PRIx64 "-0x%" PRIx64 " of domain %" PRIu32,
                               a->start, a->end - 1, a->domain, b->start, b->end - 1, b->domain);
        }
    for (size_t i = 0; i < ram_count; ++i) {
        uint64_t start = ram[i].start, end = ram[i].end + 1, covered = 0;
        for (size_t j = 0; j < layout->memory_count; ++j)
            covered += overlap(start, end, &layout->memory[j]);
        if (covered < end - start)
            MACHINE_REPORT(*failures, "RAM 0x%" PRIx64 "-0x%" PRIx64 " lies partly outside every"
                           " enabled memory affinity", start, end - 1);
    }
    for (size_t i = 0; i < layout->node_count; ++i) {
        const struct node *node = &layout->nodes[i];
        uint64_t held = 0, hotplug = 0;
        for (size_t j = 0; j < layout->memory_count; ++j) {
            const struct memory *memory = &layout->memory[j];
            if (memory->domain != node->domain)
                continue;
            for (size_t k = 0; k < ram_count; ++k)
                held += overlap(ram[k].start, ram[k].end + 1, memory);
            if (memory->flags & MEMORY_HOT_PLUGGABLE)
                hotplug += memory->end - memory->start;
        }
        printf(RIG_TAG "-note domain %" PRIu32 " holds %" PRIu64 " KiB of RAM and %" PRIu64
               " MiB of Hot Pluggable ranges\n", node->domain, held >> 10, hotplug / MIB);
        if (held > node->size || held + TOLERANCE < node->size)
            MACHINE_REPORT(*failures, "domain %" PRIu32 " holds %" PRIu64 " KiB of RAM instead of"
                           " %" PRIu64 " MiB", node->domain, held >> 10, node->size / MIB);
        if (hotplug < node->hotplug)
            MACHINE_REPORT(*failures, "domain %" PRIu32 " has %" PRIu64 " MiB of Hot Pluggable"
                           " ranges instead of %" PRIu64, node->domain, hotplug / MIB,
                           node->hotplug / MIB);
    }
}

static void check_slit(const struct layout *layout, unsigned *failures)
{
    char error[MACHINE_ERROR_SIZE];
    size_t size;
    if (access("/sys/firmware/acpi/tables/SLIT", F_OK)) {
        MACHINE_REPORT(*failures, "no SLIT although the VMM was configured with distances");
        return;
    }
    uint8_t *slit = machine_acpi_sysfs_table("SLIT", &size, error, sizeof(error));
    if (!slit) {
        MACHINE_REPORT(*failures, "%s", error);
        return;
    }
    const struct acpi_header *header = (const void *)slit;
    uint64_t count = size >= SLIT_ENTRIES ? le64(slit + 36) : 0;
    if (header->revision != SLIT_REVISION)
        MACHINE_REPORT(*failures, "SLIT revision is %u, ACPI 6.6 defines %u", header->revision,
                       SLIT_REVISION);
    if (size < SLIT_ENTRIES || count > 256 || size < SLIT_ENTRIES + count * count) {
        MACHINE_REPORT(*failures, "SLIT of %zu bytes cannot hold %" PRIu64 " localities", size,
                       count);
        free(slit);
        return;
    }
    const uint8_t *entries = slit + SLIT_ENTRIES;
    for (size_t i = 0; i < layout->domain_count; ++i)
        if (layout->domains[i] >= count)
            MACHINE_REPORT(*failures, "SLIT has %" PRIu64 " localities, but SRAT uses proximity"
                           " domain %" PRIu32, count, layout->domains[i]);
    for (uint64_t i = 0; i < count; ++i)
        for (uint64_t j = 0; j < count; ++j) {
            unsigned value = entries[i * count + j];
            if (i == j ? value != LOCAL_DISTANCE : value < LOCAL_DISTANCE)
                MACHINE_REPORT(*failures, "SLIT entry %" PRIu64 ",%" PRIu64 " is %u", i, j,
                               value);
        }
    for (size_t i = 0; i < layout->distance_count; ++i) {
        const struct distance *distance = &layout->distances[i];
        if (distance->from >= count || distance->to >= count)
            continue;
        unsigned value = entries[distance->from * count + distance->to];
        if (value != distance->value)
            MACHINE_REPORT(*failures, "SLIT gives distance %u from domain %" PRIu32 " to %"
                           PRIu32 " instead of %u", value, distance->from, distance->to,
                           distance->value);
    }
    free(slit);
}

static test_result_t numa_tables(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    static struct layout layout;
    struct machine_range ram[MAX_RAM];
    size_t ram_count, size;
    int firmware;
    if (!machine_host_available())
        TSKIP("the sidecar cannot configure NUMA nodes on this VMM");
    if (parse_layout(&layout, error, sizeof(error)) < 0 ||
        boot_processors(&layout, error, sizeof(error)) < 0 ||
        machine_ram_ranges(ram, MAX_RAM, &ram_count, &firmware, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (access("/sys/firmware/acpi/tables/SRAT", F_OK))
        TFAIL("no SRAT although the VMM was configured with %zu NUMA nodes", layout.node_count);
    uint8_t *srat = machine_acpi_sysfs_table("SRAT", &size, error, sizeof(error));
    if (!srat)
        TINFRA("%s", error);
    unsigned failures = 0;
    parse_srat(&layout, srat, size, &failures);
    free(srat);
    check_processors(&layout, &failures);
    check_memory(&layout, ram, ram_count, &failures);
    if (layout.distance_count)
        check_slit(&layout, &failures);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0007, numa_tables, "SRAT and SLIT describe the configured NUMA layout",
                      MACHINE_ACPI_6_6, "5.2.16");
