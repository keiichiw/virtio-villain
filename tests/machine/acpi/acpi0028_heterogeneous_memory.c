/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0028: The HMAT describes the configured latency and bandwidth.
 *
 * ACPI 6.6 section 5.2.29 describes memory performance between proximity
 * domains. The structures fill the table without a gap, have the lengths of
 * Tables 5.179 to 5.181 and keep reserved fields at zero. Each initiator is a
 * processor or generic initiator domain of the SRAT and each target a memory
 * domain. Section 5.2.29.4 multiplies each matrix entry with a nonzero Entry
 * Base Unit to picoseconds or MB/s. The sidecar configures two nodes with
 * known values, and the entries of memory without side cache must return
 * exactly those. A Memory Side Cache structure must hold the configured
 * size.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/host.h"

#define HMAT_REVISION 2
#define HMAT_STRUCTURES 40
#define SRAT_ENTRIES 48
#define DOMAINS 64
#define UNREACHABLE 0xffff
#define MAX_VALUES 32

struct domains {
    uint32_t values[DOMAINS];
    size_t count;
};

struct expected {
    unsigned initiator, target, type;
    unsigned long long value;
    int found;
};

static uint64_t field(const uint8_t *data, size_t offset, size_t size)
{
    uint64_t value = 0;
    memcpy(&value, data + offset, size);
    return value;
}

static int contains(const struct domains *domains, uint32_t value)
{
    for (size_t i = 0; i < domains->count; ++i)
        if (domains->values[i] == value)
            return 1;
    return 0;
}

static void add(struct domains *domains, uint32_t value)
{
    if (!contains(domains, value) && domains->count < DOMAINS)
        domains->values[domains->count++] = value;
}

/* Collect the enabled initiator and memory domains of the SRAT. */
static int read_srat(struct domains *initiators, struct domains *memory, char *error,
                     size_t error_size)
{
    size_t size;
    uint8_t *srat = machine_acpi_sysfs_table("SRAT", &size, error, error_size);
    if (!srat)
        return -1;
    for (size_t at = SRAT_ENTRIES; at + 2 <= size && srat[at + 1] >= 2 &&
         srat[at + 1] <= size - at; at += srat[at + 1]) {
        const uint8_t *entry = srat + at;
        if (entry[0] == 0 && entry[1] >= 16 && (entry[4] & 1))
            add(initiators, entry[2] | (uint32_t)field(entry, 9, 3) << 8);
        else if (entry[0] == 1 && entry[1] >= 40 && (entry[28] & 1))
            add(memory, (uint32_t)field(entry, 2, 4));
        else if (entry[0] == 2 && entry[1] >= 24 && (entry[12] & 1))
            add(initiators, (uint32_t)field(entry, 4, 4));
        else if (entry[0] == 3 && entry[1] >= 18 && (entry[10] & 1))
            add(initiators, (uint32_t)field(entry, 2, 4));
        else if (entry[0] == 5 && entry[1] >= 32 && (entry[24] & 1))
            add(initiators, (uint32_t)field(entry, 4, 4));
    }
    free(srat);
    return 0;
}

static unsigned check_attributes(const uint8_t *data, size_t length,
                                 const struct domains *initiators, const struct domains *memory)
{
    unsigned failures = 0;
    if (length != 40) {
        MACHINE_REPORT(failures, "a Memory Proximity Domain Attributes structure has %zu bytes,"
                       " expected 40", length);
        return failures;
    }
    uint32_t initiator = (uint32_t)field(data, 12, 4), target = (uint32_t)field(data, 16, 4);
    if ((data[8] & 1) && !contains(initiators, initiator))
        MACHINE_REPORT(failures, "memory domain %" PRIu32 " is attached to initiator %" PRIu32
                       ", which the SRAT does not have", target, initiator);
    if (!contains(memory, target))
        MACHINE_REPORT(failures, "the SRAT has no memory domain %" PRIu32, target);
    return failures;
}

static unsigned check_localities(const uint8_t *data, size_t length,
                                 const struct domains *initiators, const struct domains *memory,
                                 struct expected *expected, size_t expected_count)
{
    unsigned failures = 0, flags = data[8], type = data[9];
    uint64_t rows = field(data, 12, 4), columns = field(data, 16, 4), unit = field(data, 24, 8);
    if (length < 32 || rows > DOMAINS || columns > DOMAINS ||
        length < 32 + 4 * rows + 4 * columns + 2 * rows * columns) {
        MACHINE_REPORT(failures, "a locality structure of %zu bytes cannot hold %" PRIu64
                       " initiators and %" PRIu64 " targets", length, rows, columns);
        return failures;
    }
    if (flags & 0xc0 || (flags & 0xf) > 3 || type > 5 || data[11] || field(data, 20, 4) || !unit)
        MACHINE_REPORT(failures, "a locality structure has flags 0x%02x, data type %u and Entry"
                       " Base Unit %" PRIu64 " with a reserved value", flags, type, unit);
    size_t targets = 32 + 4 * rows, matrix = targets + 4 * columns;
    for (uint64_t i = 0; i < rows; ++i)
        if (!contains(initiators, (uint32_t)field(data, 32 + 4 * i, 4)))
            MACHINE_REPORT(failures, "initiator %" PRIu64 " is no processor domain of the SRAT",
                           field(data, 32 + 4 * i, 4));
    for (uint64_t j = 0; j < columns; ++j)
        if (!contains(memory, (uint32_t)field(data, targets + 4 * j, 4)))
            MACHINE_REPORT(failures, "target %" PRIu64 " is no memory domain of the SRAT",
                           field(data, targets + 4 * j, 4));
    if (flags & 0xf)
        return failures;
    for (uint64_t i = 0; i < rows; ++i)
        for (uint64_t j = 0; j < columns; ++j)
            for (size_t e = 0; e < expected_count; ++e) {
                uint64_t entry = field(data, matrix + 2 * (i * columns + j), 2);
                if (expected[e].type != type ||
                    expected[e].initiator != field(data, 32 + 4 * i, 4) ||
                    expected[e].target != field(data, targets + 4 * j, 4))
                    continue;
                ++expected[e].found;
                if (entry == UNREACHABLE || entry * unit != expected[e].value)
                    MACHINE_REPORT(failures, "data type %u from %u to %u is %" PRIu64 " times %"
                                   PRIu64 ", the host configured %llu", type,
                                   expected[e].initiator, expected[e].target, entry, unit,
                                   expected[e].value);
            }
    return failures;
}

static unsigned check_cache(const uint8_t *data, size_t length, const struct domains *memory,
                            unsigned long long size, unsigned *found)
{
    unsigned failures = 0;
    if (length < 32) {
        MACHINE_REPORT(failures, "a Memory Side Cache structure has %zu bytes, expected at least"
                       " 32", length);
        return failures;
    }
    ++*found;
    if (!contains(memory, (uint32_t)field(data, 8, 4)))
        MACHINE_REPORT(failures, "the SRAT has no memory domain %" PRIu64 " with a side cache",
                       field(data, 8, 4));
    if (size && field(data, 16, 8) != size)
        MACHINE_REPORT(failures, "a memory side cache has %" PRIu64 " bytes, the host configured"
                       " %llu", field(data, 16, 8), size);
    return failures;
}

/* Parse machine.hmat=INITIATOR.TARGET.TYPE.VALUE,... */
static size_t parse_expected(struct expected *expected)
{
    char text[512];
    size_t count = 0;
    if (!machine_parameter("hmat", text, sizeof(text)))
        return 0;
    for (char *save = NULL, *entry = strtok_r(text, ",", &save); entry && count < MAX_VALUES;
         entry = strtok_r(NULL, ",", &save)) {
        struct expected *value = &expected[count];
        *value = (struct expected){0};
        count += sscanf(entry, "%u.%u.%u.%llu", &value->initiator, &value->target, &value->type,
                        &value->value) == 4;
    }
    return count;
}

static test_result_t heterogeneous_memory(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE], text[32];
    struct domains initiators = {.count = 0}, memory = {.count = 0};
    struct expected expected[MAX_VALUES];
    unsigned long long cache = 0;
    unsigned failures = 0, caches = 0;
    size_t size, count = parse_expected(expected);
    uint8_t *hmat = machine_acpi_sysfs_table("HMAT", &size, error, sizeof(error));
    if (!hmat && count)
        TFAIL("no HMAT exists although the host configured memory performance");
    if (!hmat)
        TSKIP("the VM has no HMAT");
    if (machine_parameter("hmat_cache", text, sizeof(text)))
        cache = strtoull(text, NULL, 10);
    if (read_srat(&initiators, &memory, error, sizeof(error)) < 0) {
        free(hmat);
        TFAIL("the HMAT refers to proximity domains, but there is no SRAT: %s", error);
    }
    if (size < HMAT_STRUCTURES || ((struct acpi_header *)hmat)->revision != HMAT_REVISION ||
        field(hmat, 36, 4))
        MACHINE_REPORT(failures, "the HMAT has %zu bytes, revision %u and a reserved field of 0x%"
                       PRIx64 ", expected revision %u and 0", size,
                       ((struct acpi_header *)hmat)->revision,
                       size < HMAT_STRUCTURES ? 0 : field(hmat, 36, 4), HMAT_REVISION);
    size_t at = HMAT_STRUCTURES;
    while (at + 8 <= size) {
        size_t length = (size_t)field(hmat, at + 4, 4);
        unsigned type = (unsigned)field(hmat, at, 2);
        if (length < 8 || length > size - at)
            break;
        if (type == 0)
            failures += check_attributes(hmat + at, length, &initiators, &memory);
        else if (type == 1)
            failures += check_localities(hmat + at, length, &initiators, &memory, expected,
                                         count);
        else if (type == 2)
            failures += check_cache(hmat + at, length, &memory, cache, &caches);
        else
            MACHINE_REPORT(failures, "structure type %u at offset %zu is reserved", type, at);
        at += length;
    }
    if (at != size)
        MACHINE_REPORT(failures, "the structures end at offset %zu of %zu", at, size);
    for (size_t e = 0; e < count; ++e)
        if (expected[e].found != 1)
            MACHINE_REPORT(failures, "data type %u from %u to %u appears %d times, expected once",
                           expected[e].type, expected[e].initiator, expected[e].target,
                           expected[e].found);
    if (cache && !caches)
        MACHINE_REPORT(failures, "no Memory Side Cache structure exists");
    free(hmat);
    printf(RIG_TAG "-note %zu configured values compared\n", count);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0028, heterogeneous_memory,
                      "The HMAT describes the configured latency and bandwidth",
                      MACHINE_ACPI_6_6, "5.2.29");
