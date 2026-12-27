/* SPDX-License-Identifier: Apache-2.0 */
/*
 * SMBIOS0002: Every SMBIOS structure is well formed and the table ends.
 *
 * SMBIOS 3.10.0 section 6.1.2 starts each structure with a header of 4 bytes,
 * a Length of at least 4 and a unique Handle, where FF00h and above are
 * reserved. The formatted area is followed by strings that each end with a
 * null byte and one more null byte, section 6.1.3. A string field holds 0
 * or the number of an existing string, and strings are UTF-8 without a byte
 * order mark. The conformance list of Annex A requires an End-of-Table
 * structure at the end, a table within the size of the entry point and for a
 * 32 bit entry point the exact structure count and maximum structure size.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/guest.h"
#include "machine/smbios.h"

#define MAX_STRUCTURES 1024

struct string_fields {
    uint8_t type, offsets[8];
};

/* String fields of the structures in Table 4 and of the baseboard */
static const struct string_fields string_fields[] = {
    {0, {0x04, 0x05, 0x08}},
    {1, {0x04, 0x05, 0x06, 0x07, 0x19, 0x1a}},
    {2, {0x04, 0x05, 0x06, 0x07, 0x08, 0x0a}},
    {3, {0x04, 0x06, 0x07, 0x08}},
    {4, {0x04, 0x07, 0x10, 0x20, 0x21, 0x22}},
    {7, {0x04}},
    {9, {0x04}},
    {17, {0x10, 0x11, 0x17, 0x18, 0x19, 0x1a}},
};

static int valid_utf8(const char *text)
{
    const uint8_t *at = (const uint8_t *)text;
    if (at[0] == 0xef && at[1] == 0xbb && at[2] == 0xbf)
        return 0;
    while (*at) {
        unsigned extra = *at < 0x80 ? 0 : (*at & 0xe0) == 0xc0 ? 1 : (*at & 0xf0) == 0xe0 ? 2 :
                         (*at & 0xf8) == 0xf0 ? 3 : 4;
        if (extra == 4)
            return 0;
        for (++at; extra; --extra, ++at)
            if ((*at & 0xc0) != 0x80)
                return 0;
    }
    return 1;
}

static void check_strings(const struct machine_smbios_structure *structure, unsigned *failures)
{
    for (size_t i = 0; i < sizeof(string_fields) / sizeof(string_fields[0]); ++i) {
        if (string_fields[i].type != structure->type)
            continue;
        for (unsigned f = 0; f < 8 && string_fields[i].offsets[f]; ++f) {
            unsigned offset = string_fields[i].offsets[f];
            unsigned number = (unsigned)machine_smbios_field(structure, offset, 1);
            if (number > structure->strings)
                MACHINE_REPORT(*failures, "type %u handle 0x%04x refers to string %u at offset"
                               " 0x%02x but has %u strings", structure->type, structure->handle,
                               number, offset, structure->strings);
        }
    }
    for (unsigned number = 1; number <= structure->strings; ++number)
        if (!valid_utf8(machine_smbios_string(structure, number)))
            MACHINE_REPORT(*failures, "type %u handle 0x%04x string %u is not plain UTF-8",
                           structure->type, structure->handle, number);
}

static unsigned check_table(const struct machine_smbios_entry *entry, const uint8_t *table)
{
    char error[MACHINE_ERROR_SIZE];
    static uint16_t handles[MAX_STRUCTURES];
    struct machine_smbios_structure structure = {0};
    size_t offset = 0, largest = 0;
    unsigned failures = 0, count = 0;
    int found, ended = 0;
    while (!ended && (found = machine_smbios_next(table, entry->size, &offset, &structure, error,
                                                  sizeof(error))) > 0) {
        printf(RIG_TAG "-note type %u handle 0x%04x length %u with %u strings\n", structure.type,
               structure.handle, structure.length, structure.strings);
        if (structure.handle >= 0xff00)
            MACHINE_REPORT(failures, "type %u uses the reserved handle 0x%04x", structure.type,
                           structure.handle);
        for (unsigned i = 0; i < count && i < MAX_STRUCTURES; ++i)
            if (handles[i] == structure.handle) {
                MACHINE_REPORT(failures, "handle 0x%04x of type %u is used twice",
                               structure.handle, structure.type);
                break;
            }
        if (count < MAX_STRUCTURES)
            handles[count] = structure.handle;
        ++count;
        if (structure.size > largest)
            largest = structure.size;
        check_strings(&structure, &failures);
        ended = structure.type == SMBIOS_END_OF_TABLE;
    }
    if (!ended && found < 0) {
        MACHINE_REPORT(failures, "%s", error);
        return failures;
    }
    if (!ended)
        MACHINE_REPORT(failures, "the last structure is type %u instead of End-of-Table",
                       structure.type);
    if (ended && structure.length != SMBIOS_HEADER_SIZE)
        MACHINE_REPORT(failures, "the End-of-Table structure has length %u instead of 4",
                       structure.length);
    if (entry->wide)
        return failures;
    unsigned announced = entry->bytes[0x1c] | entry->bytes[0x1d] << 8;
    unsigned maximum = entry->bytes[0x08] | entry->bytes[0x09] << 8;
    if (announced != count)
        MACHINE_REPORT(failures, "the entry point announces %u structures but the table has %u",
                       announced, count);
    if (largest > maximum)
        MACHINE_REPORT(failures, "a structure of %zu bytes exceeds the Maximum Structure Size"
                       " %u", largest, maximum);
    return failures;
}

static test_result_t structure_table(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_smbios_entry entries[SMBIOS_ENTRIES];
    size_t count;
    if (machine_smbios_entries(entries, SMBIOS_ENTRIES, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0, checked = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!entries[i].valid)
            continue;
        uint8_t *table = machine_smbios_table(&entries[i], error, sizeof(error));
        if (!table)
            TINFRA("%s", error);
        ++checked;
        failures += check_table(&entries[i], table);
        free(table);
    }
    if (!checked)
        TSKIP("no valid SMBIOS entry point exists");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(SMBIOS0002, structure_table,
                      "Every SMBIOS structure is well formed and the table ends",
                      MACHINE_SMBIOS_3_10, "6.1");
