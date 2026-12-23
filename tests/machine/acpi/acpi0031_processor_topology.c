/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0031: The PPTT describes every processor and the configured topology.
 *
 * ACPI 6.6 section 5.2.31 builds trees of processor hierarchy nodes. Parent
 * and resource references name the start of a structure of the right type,
 * trees have no loop, and exactly one leaf with a valid ACPI Processor ID
 * exists for each processor of the MADT. The leaf flag is set exactly for
 * nodes without a child, the thread flag only for leaves, and every
 * processor belongs to exactly one physical package. Section 5.2.31.2 links
 * private caches through Next Level of Cache. A cache with valid size, sets,
 * ways and line size holds their product. The sidecar configures packages,
 * cores and threads, and the tree must have those numbers.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/host.h"

#define PPTT_STRUCTURES 36
#define TYPE_PROCESSOR 0
#define TYPE_CACHE 1
#define FLAG_PACKAGE 0x01u
#define FLAG_ID_VALID 0x02u
#define FLAG_THREAD 0x04u
#define FLAG_LEAF 0x08u
#define FLAG_RESERVED 0xffffffe0u
#define MAX_NODES 512

struct table {
    uint8_t *data;
    size_t size;
    size_t nodes[MAX_NODES], caches[MAX_NODES];
    size_t node_count, cache_count;
    unsigned failures;
};

static uint32_t field(const struct table *table, size_t offset, size_t size)
{
    uint32_t value = 0;
    memcpy(&value, table->data + offset, size);
    return value;
}

static int listed(const size_t *offsets, size_t count, size_t offset)
{
    for (size_t i = 0; i < count; ++i)
        if (offsets[i] == offset)
            return 1;
    return 0;
}

static void read_structures(struct table *table)
{
    size_t at = PPTT_STRUCTURES;
    while (at + 4 <= table->size) {
        unsigned type = table->data[at], length = table->data[at + 1];
        if (length < 4 || length > table->size - at)
            break;
        if (type == TYPE_PROCESSOR && length >= 20 && table->node_count < MAX_NODES &&
            length == 20 + 4 * field(table, at + 16, 4))
            table->nodes[table->node_count++] = at;
        else if (type == TYPE_CACHE && (length == 24 || length == 28) &&
                 table->cache_count < MAX_NODES)
            table->caches[table->cache_count++] = at;
        else if (type <= TYPE_CACHE)
            MACHINE_REPORT(table->failures, "structure type %u at offset %zu has a length of %u",
                           type, at, length);
        at += length;
    }
    if (at != table->size)
        MACHINE_REPORT(table->failures, "the structures end at offset %zu of %zu", at,
                       table->size);
}

static void check_caches(struct table *table)
{
    for (size_t i = 0; i < table->cache_count; ++i) {
        size_t at = table->caches[i];
        uint32_t flags = field(table, at + 4, 4), next = field(table, at + 8, 4);
        uint64_t product = (uint64_t)field(table, at + 16, 4) * table->data[at + 20] *
                           field(table, at + 22, 2);
        if (next && !listed(table->caches, table->cache_count, next))
            MACHINE_REPORT(table->failures, "the cache at offset %zu names %" PRIu32 " as next"
                           " level, which is no cache", at, next);
        /* Bits 0 to 2 and 6 tell that size, sets, ways and line size are valid. */
        if ((flags & 0x47) == 0x47 && product != field(table, at + 12, 4))
            MACHINE_REPORT(table->failures, "the cache at offset %zu has %" PRIu32 " bytes, but"
                           " its sets, ways and lines hold %" PRIu64, at, field(table, at + 12, 4),
                           product);
        size_t step = at, steps = 0;
        while ((step = field(table, step + 8, 4)) &&
               listed(table->caches, table->cache_count, step) && steps <= table->cache_count)
            ++steps;
        if (steps > table->cache_count)
            MACHINE_REPORT(table->failures, "the list of the cache at offset %zu has a loop", at);
    }
}

/* Return the number of physical packages on the way from node to its root, or -1 in a loop. */
static int packages(const struct table *table, size_t node)
{
    int found = 0;
    for (size_t steps = 0; node && listed(table->nodes, table->node_count, node); ++steps) {
        if (steps > table->node_count)
            return -1;
        found += (field(table, node + 4, 4) & FLAG_PACKAGE) != 0;
        node = field(table, node + 8, 4);
    }
    return found;
}

static void check_nodes(struct table *table)
{
    for (size_t i = 0; i < table->node_count; ++i) {
        size_t at = table->nodes[i];
        uint32_t flags = field(table, at + 4, 4), parent = field(table, at + 8, 4);
        int children = 0;
        for (size_t j = 0; j < table->node_count; ++j)
            children += field(table, table->nodes[j] + 8, 4) == at;
        if (field(table, at + 2, 2) || (flags & FLAG_RESERVED))
            MACHINE_REPORT(table->failures, "the node at offset %zu has flags 0x%08" PRIx32
                           " or a reserved field with reserved bits", at, flags);
        if (parent && !listed(table->nodes, table->node_count, parent))
            MACHINE_REPORT(table->failures, "the node at offset %zu names %" PRIu32 " as parent,"
                           " which is no node", at, parent);
        for (uint32_t r = 0; r < field(table, at + 16, 4); ++r) {
            uint32_t resource = field(table, at + 20 + 4 * r, 4);
            if (listed(table->nodes, table->node_count, resource) || resource < PPTT_STRUCTURES ||
                resource >= table->size)
                MACHINE_REPORT(table->failures, "the node at offset %zu names %" PRIu32 " as a"
                               " private resource", at, resource);
        }
        if (table->data[8] >= 2 && !children != !!(flags & FLAG_LEAF))
            MACHINE_REPORT(table->failures, "the node at offset %zu has %d children and flags 0x%"
                           PRIx32, at, children, flags);
        if (children && (flags & FLAG_THREAD))
            MACHINE_REPORT(table->failures, "the node at offset %zu has children and is a thread",
                           at);
        if (children)
            continue;
        int count = packages(table, at);
        if (!(flags & FLAG_ID_VALID) || count != 1)
            MACHINE_REPORT(table->failures, "the processor at offset %zu has flags 0x%" PRIx32
                           " and belongs to %d packages", at, flags, count);
    }
}

/* Match the leaves with the processors of the MADT. Return their number or -1. */
static int check_processors(struct table *table, char *error, size_t error_size)
{
    size_t size;
    int processors = 0;
    uint8_t *madt = machine_acpi_sysfs_table("APIC", &size, error, error_size);
    if (!madt)
        return -1;
    for (size_t at = ACPI_MADT_ENTRIES; at + 2 <= size && madt[at + 1] >= 2 &&
         madt[at + 1] <= size - at; at += madt[at + 1]) {
        uint32_t uid = 0;
        if (madt[at] == 0 && madt[at + 1] >= 8)
            uid = madt[at + 2];
        else if (madt[at] == 9 && madt[at + 1] >= 16)
            memcpy(&uid, madt + at + 12, 4);
        else if (madt[at] == 11 && madt[at + 1] >= 76)
            memcpy(&uid, madt + at + 8, 4);
        else
            continue;
        ++processors;
        int leaves = 0;
        for (size_t i = 0; i < table->node_count; ++i) {
            size_t node = table->nodes[i];
            int children = 0;
            for (size_t j = 0; j < table->node_count; ++j)
                children += field(table, table->nodes[j] + 8, 4) == node;
            leaves += !children && field(table, node + 12, 4) == uid;
        }
        if (leaves != 1)
            MACHINE_REPORT(table->failures, "processor UID %" PRIu32 " of the MADT has %d leaves",
                           uid, leaves);
    }
    free(madt);
    return processors;
}

static void check_topology(struct table *table)
{
    char text[64];
    unsigned sockets, cores, threads, package_count = 0, thread_count = 0, core_count = 0;
    for (size_t i = 0; i < table->node_count; ++i) {
        uint32_t flags = field(table, table->nodes[i] + 4, 4);
        int children = 0, leaves = 0;
        for (size_t j = 0; j < table->node_count; ++j) {
            if (field(table, table->nodes[j] + 8, 4) != table->nodes[i])
                continue;
            ++children;
            leaves += (field(table, table->nodes[j] + 4, 4) & FLAG_THREAD) != 0;
        }
        package_count += (flags & FLAG_PACKAGE) != 0;
        thread_count += (flags & FLAG_THREAD) != 0;
        /* A core is a leaf that is no thread, or the parent of threads. */
        core_count += (!children && !(flags & FLAG_THREAD)) || leaves;
    }
    printf(RIG_TAG "-note %u packages, %u cores, %u threads, %zu caches\n", package_count,
           core_count, thread_count, table->cache_count);
    if (!machine_parameter("topology", text, sizeof(text)) ||
        sscanf(text, "%u.%u.%u", &sockets, &cores, &threads) != 3)
        return;
    unsigned expected = threads > 1 ? sockets * cores * threads : 0;
    if (package_count != sockets || core_count != sockets * cores || thread_count != expected)
        MACHINE_REPORT(table->failures, "the PPTT has %u packages, %u cores and %u threads, the"
                       " host configured %u, %u and %u", package_count, core_count, thread_count,
                       sockets, sockets * cores, expected);
}

static test_result_t processor_topology(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    static struct table table;
    table.data = machine_acpi_sysfs_table("PPTT", &table.size, error, sizeof(error));
    if (!table.data)
        TSKIP("the VM has no PPTT");
    read_structures(&table);
    check_caches(&table);
    check_nodes(&table);
    int processors = check_processors(&table, error, sizeof(error));
    if (processors >= 0)
        check_topology(&table);
    free(table.data);
    if (processors < 0)
        TINFRA("%s", error);
    return table.failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0031, processor_topology,
                      "The PPTT describes every processor and the configured topology",
                      MACHINE_ACPI_6_6, "5.2.31");
