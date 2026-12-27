/* SPDX-License-Identifier: Apache-2.0 */
/*
 * SMBIOS0003: The required SMBIOS structures exist and describe this machine.
 *
 * SMBIOS 3.10.0 section 6.2 requires the structures of Table 4 since version
 * 2.3, and Annex A lists the checks. Types 0, 1 and 32 exist once, and types
 * 3, 4, 16, 17 and 19 at least once. Named strings are present, the system
 * UUID is neither all zeros nor all ones, and the listed enumerations are
 * not Unknown. Each Memory Device and each mapped range refers to a Physical
 * Memory Array, whose device count matches. Where the structures exist they
 * have to fit the VM. The threads of the populated central processors add up
 * to the online CPUs, and the mapped ranges cover all usable RAM without an
 * overlap.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/smbios.h"

#define MAX_STRUCTURES 1024
#define UNKNOWN 0x02

static struct machine_smbios_structure structures[MAX_STRUCTURES];
static size_t structure_count;
static unsigned failures;

static uint64_t field(const struct machine_smbios_structure *s, unsigned offset, unsigned size)
{
    return machine_smbios_field(s, offset, size);
}

static void check_string(const struct machine_smbios_structure *s, unsigned offset,
                         const char *name)
{
    const char *text = machine_smbios_string(s, (unsigned)field(s, offset, 1));
    if (!text || !*text)
        MACHINE_REPORT(failures, "type %u handle 0x%04x has no %s string", s->type, s->handle,
                       name);
}

static void check_known(const struct machine_smbios_structure *s, unsigned value,
                        const char *name)
{
    if (value == 0 || value == UNKNOWN)
        MACHINE_REPORT(failures, "type %u handle 0x%04x %s is %u, which is reserved or Unknown",
                       s->type, s->handle, name, value);
}

static void check_length(const struct machine_smbios_structure *s, unsigned minimum)
{
    if (s->length < minimum)
        MACHINE_REPORT(failures, "type %u handle 0x%04x has length 0x%02x, expected at least"
                       " 0x%02x", s->type, s->handle, s->length, minimum);
}

static size_t count_type(unsigned type)
{
    size_t count = 0;
    for (size_t i = 0; i < structure_count; ++i)
        count += structures[i].type == type;
    return count;
}

static int is_array(uint64_t handle)
{
    for (size_t i = 0; i < structure_count; ++i)
        if (structures[i].type == 16 && structures[i].handle == handle)
            return 1;
    return 0;
}

static void check_presence(void)
{
    static const struct {
        uint8_t type, single;
        const char *name;
    } required[] = {
        {0, 1, "Platform Firmware Information"}, {1, 1, "System Information"},
        {3, 0, "System Enclosure"}, {4, 0, "Processor Information"},
        {16, 0, "Physical Memory Array"}, {17, 0, "Memory Device"},
        {19, 0, "Memory Array Mapped Address"}, {32, 1, "System Boot Information"},
    };
    for (size_t i = 0; i < sizeof(required) / sizeof(required[0]); ++i) {
        size_t count = count_type(required[i].type);
        if (!count)
            MACHINE_REPORT(failures, "the required type %u %s is missing", required[i].type,
                           required[i].name);
        else if (required[i].single && count > 1)
            MACHINE_REPORT(failures, "%zu structures of type %u %s exist instead of one", count,
                           required[i].type, required[i].name);
    }
}

static void check_firmware(const struct machine_smbios_structure *s)
{
    check_length(s, 0x18);
    check_string(s, 0x05, "Firmware Version");
    check_string(s, 0x08, "Firmware Release Date");
    const char *date = machine_smbios_string(s, (unsigned)field(s, 0x08, 1));
    if (date && (strlen(date) != 10 || date[2] != '/' || date[5] != '/'))
        MACHINE_REPORT(failures, "Firmware Release Date \"%s\" is not mm/dd/yyyy", date);
    uint32_t characteristics = (uint32_t)field(s, 0x0a, 8);
    if ((characteristics & 0xf) || !(characteristics & ~UINT32_C(0xf)))
        MACHINE_REPORT(failures, "Firmware Characteristics 0x%08" PRIx32 " set reserved bits 3:0"
                       " or name nothing in bits 31:4", characteristics);
}

static void check_system(const struct machine_smbios_structure *s)
{
    check_length(s, 0x1b);
    check_string(s, 0x04, "Manufacturer");
    check_string(s, 0x05, "Product Name");
    unsigned zeros = 0, ones = 0;
    for (unsigned i = 0; i < 16; ++i) {
        zeros += field(s, 0x08 + i, 1) == 0;
        ones += field(s, 0x08 + i, 1) == 0xff;
    }
    if (zeros == 16 || ones == 16)
        MACHINE_REPORT(failures, "the system UUID is all %s", zeros == 16 ? "zeros" : "ones");
    check_known(s, (unsigned)field(s, 0x18, 1), "Wake-up Type");
}

static void check_processor(const struct machine_smbios_structure *s, uint64_t *threads)
{
    unsigned type = (unsigned)field(s, 0x05, 1), status = (unsigned)field(s, 0x18, 1);
    check_length(s, 0x20);
    check_string(s, 0x04, "Socket Designation");
    check_known(s, type, "Processor Type");
    check_known(s, (unsigned)field(s, 0x19, 1), "Processor Upgrade");
    if (!field(s, 0x14, 2))
        MACHINE_REPORT(failures, "type 4 handle 0x%04x Max Speed is Unknown", s->handle);
    if (!(status & 0x40))
        return;
    check_string(s, 0x07, "Processor Manufacturer");
    check_known(s, (unsigned)field(s, 0x06, 1), "Processor Family");
    if (!(status & 7))
        MACHINE_REPORT(failures, "type 4 handle 0x%04x CPU Status is Unknown", s->handle);
    if (type != 3)
        return;
    uint64_t count = field(s, 0x25, 1);
    *threads += count == 0xff && s->length >= 0x30 ? field(s, 0x2e, 2) : count;
}

static void check_array(const struct machine_smbios_structure *s)
{
    check_length(s, 0x0f);
    check_known(s, (unsigned)field(s, 0x04, 1), "Location");
    check_known(s, (unsigned)field(s, 0x05, 1), "Use");
    check_known(s, (unsigned)field(s, 0x06, 1), "Memory Error Correction");
    uint64_t capacity = field(s, 0x07, 4);
    if (!capacity || (capacity == 0x80000000 && !field(s, 0x0f, 8)))
        MACHINE_REPORT(failures, "type 16 handle 0x%04x has no known capacity", s->handle);
    uint64_t devices = field(s, 0x0d, 2), found = 0;
    for (size_t i = 0; i < structure_count; ++i)
        found += structures[i].type == 17 && field(&structures[i], 0x04, 2) == s->handle;
    if (!devices || devices != found)
        MACHINE_REPORT(failures, "type 16 handle 0x%04x announces %" PRIu64 " Memory Devices but"
                       " %" PRIu64 " refer to it", s->handle, devices, found);
}

static void check_device(const struct machine_smbios_structure *s)
{
    check_length(s, 0x15);
    check_string(s, 0x10, "Device Locator");
    check_known(s, (unsigned)field(s, 0x0e, 1), "Form Factor");
    uint64_t size = field(s, 0x0c, 2);
    if (!is_array(field(s, 0x04, 2)))
        MACHINE_REPORT(failures, "type 17 handle 0x%04x refers to no Physical Memory Array",
                       s->handle);
    if (size && field(s, 0x08, 2) == 0xffff)
        MACHINE_REPORT(failures, "type 17 handle 0x%04x Total Width is Unknown", s->handle);
    if (field(s, 0x0a, 2) == 0xffff)
        MACHINE_REPORT(failures, "type 17 handle 0x%04x Data Width is Unknown", s->handle);
    if (size == 0xffff && field(s, 0x12, 1) != 0x1f)
        MACHINE_REPORT(failures, "type 17 handle 0x%04x Size is Unknown", s->handle);
    if (field(s, 0x0f, 1) == 0xff)
        MACHINE_REPORT(failures, "type 17 handle 0x%04x Device Set is Unknown", s->handle);
}

static struct machine_range mapped_range(const struct machine_smbios_structure *s)
{
    if (field(s, 0x04, 4) == UINT32_MAX)
        return (struct machine_range){field(s, 0x0f, 8), field(s, 0x17, 8)};
    return (struct machine_range){field(s, 0x04, 4) << 10, (field(s, 0x08, 4) << 10) + 1023};
}

static void check_mapped(const struct machine_smbios_structure *s)
{
    check_length(s, 0x0f);
    struct machine_range range = mapped_range(s);
    if (range.end <= range.start)
        MACHINE_REPORT(failures, "type 19 handle 0x%04x maps 0x%" PRIx64 " to 0x%" PRIx64,
                       s->handle, range.start, range.end);
    if (!is_array(field(s, 0x0c, 2)))
        MACHINE_REPORT(failures, "type 19 handle 0x%04x refers to no Physical Memory Array",
                       s->handle);
    if (!field(s, 0x0e, 1))
        MACHINE_REPORT(failures, "type 19 handle 0x%04x Partition Width is 0", s->handle);
    for (const struct machine_smbios_structure *o = s + 1; o < structures + structure_count; ++o) {
        if (o->type != 19)
            continue;
        struct machine_range other = mapped_range(o);
        if (range.start <= other.end && other.start <= range.end)
            MACHINE_REPORT(failures, "type 19 handles 0x%04x and 0x%04x map overlapping ranges",
                           s->handle, o->handle);
    }
}

/* Every byte of usable RAM lies in a mapped range. */
static int check_ram(char *error, size_t error_size)
{
    struct machine_range ranges[64];
    size_t count = 0;
    int firmware;
    if (machine_ram_ranges(ranges, 64, &count, &firmware, error, error_size) < 0)
        return -1;
    for (size_t i = 0; i < count; ++i) {
        uint64_t at = ranges[i].start;
        for (int moved = 1; moved && at <= ranges[i].end;) {
            moved = 0;
            for (size_t j = 0; j < structure_count; ++j) {
                struct machine_range range = mapped_range(&structures[j]);
                if (structures[j].type == 19 && range.start <= at && range.end >= at) {
                    at = range.end + 1;
                    moved = 1;
                }
            }
        }
        if (at <= ranges[i].end)
            MACHINE_REPORT(failures, "usable RAM at 0x%" PRIx64 " lies in no mapped range", at);
    }
    return 0;
}

static test_result_t required_structures(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_smbios_entry entries[SMBIOS_ENTRIES];
    size_t count, offset = 0;
    if (machine_smbios_entries(entries, SMBIOS_ENTRIES, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    const struct machine_smbios_entry *entry = machine_smbios_best(entries, count);
    if (!entry)
        TSKIP("no valid SMBIOS entry point exists");
    uint8_t *table = machine_smbios_table(entry, error, sizeof(error));
    if (!table)
        TINFRA("%s", error);
    while (structure_count < MAX_STRUCTURES &&
           machine_smbios_next(table, entry->size, &offset, &structures[structure_count], error,
                               sizeof(error)) > 0)
        if (structures[structure_count++].type == SMBIOS_END_OF_TABLE)
            break;
    uint64_t threads = 0;
    check_presence();
    for (size_t i = 0; i < structure_count; ++i) {
        const struct machine_smbios_structure *s = &structures[i];
        switch (s->type) {
        case 0: check_firmware(s); break;
        case 1: check_system(s); break;
        case 3:
            check_length(s, 0x0d);
            check_string(s, 0x04, "Manufacturer");
            check_known(s, (unsigned)field(s, 0x05, 1) & 0x7f, "Type");
            break;
        case 4: check_processor(s, &threads); break;
        case 16: check_array(s); break;
        case 17: check_device(s); break;
        case 19: check_mapped(s); break;
        case 32: check_length(s, 0x0b); break;
        default: break;
        }
    }
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (threads && cpus > 0 && threads != (uint64_t)cpus)
        MACHINE_REPORT(failures, "the processors have %" PRIu64 " threads but %ld CPUs are"
                       " online", threads, cpus);
    int status = count_type(19) ? check_ram(error, sizeof(error)) : 0;
    free(table);
    if (status < 0)
        TINFRA("%s", error);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(SMBIOS0003, required_structures,
                      "The required SMBIOS structures exist and describe this machine",
                      MACHINE_SMBIOS_3_10, "6.2");
