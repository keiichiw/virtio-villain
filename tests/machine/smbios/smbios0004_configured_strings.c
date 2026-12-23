/* SPDX-License-Identifier: Apache-2.0 */
/*
 * SMBIOS0004: SMBIOS shows the identity that the host configured.
 *
 * SMBIOS 3.10.0 section 7.2 holds the manufacturer, product name, version,
 * serial number, SKU number and family of the system in Type 1, and section
 * 7.12 a list of OEM strings in Type 11 with their count. Section 6.1.3 sets
 * no limit for the length of a string. The UUID keeps its first three fields
 * in little endian order, section 7.2.1. The sidecar configures strings with
 * unusual characters, one of them longer than 64 characters, and passes the
 * expected values as hexadecimal kernel parameters. Each string must appear
 * unchanged.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/smbios.h"

#define SYSTEM 1
#define OEM_STRINGS 11
#define UUID_OFFSET 8
#define MAX_TEXT 512

/* Decode the parameter machine.name. Return the length, or -1 when absent. */
static int expected(const char *name, uint8_t *bytes, size_t size)
{
    char text[2 * MAX_TEXT + 2];
    int length = 0;
    if (!machine_parameter(name, text, sizeof(text)))
        return -1;
    for (const char *at = text; at[0] && at[1] && (size_t)length + 1 < size; at += 2) {
        unsigned value;
        if (sscanf(at, "%2x", &value) != 1)
            break;
        bytes[length++] = (uint8_t)value;
    }
    bytes[length] = 0;
    return length;
}

static unsigned check_string(const struct machine_smbios_structure *structure, unsigned number,
                             const char *name, const char *text)
{
    unsigned failures = 0;
    const char *actual = number ? machine_smbios_string(structure, number) : NULL;
    if (!actual || strcmp(actual, text))
        MACHINE_REPORT(failures, "%s is \"%.120s\", the host configured \"%.120s\"", name,
                       actual ? actual : "(missing)", text);
    return failures;
}

static unsigned check_system(const struct machine_smbios_structure *structure, unsigned *checked)
{
    static const struct {
        const char *name;
        unsigned offset;
    } fields[] = {{"manufacturer", 0x04}, {"product", 0x05}, {"version", 0x06},
                  {"serial", 0x07}, {"sku", 0x19}, {"family", 0x1a}};
    unsigned failures = 0;
    uint8_t value[MAX_TEXT];
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        if (expected(fields[i].name, value, sizeof(value)) < 0)
            continue;
        ++*checked;
        failures += check_string(structure,
                                 (unsigned)machine_smbios_field(structure, fields[i].offset, 1),
                                 fields[i].name, (const char *)value);
    }
    if (expected("uuid", value, sizeof(value)) != 16)
        return failures;
    ++*checked;
    if (structure->length < UUID_OFFSET + 16 ||
        memcmp(structure->data + UUID_OFFSET, value, 16)) {
        char actual[33] = "";
        for (unsigned i = 0; i < 16 && UUID_OFFSET + i < structure->length; ++i)
            snprintf(actual + 2 * i, 3, "%02x", structure->data[UUID_OFFSET + i]);
        char wanted[33];
        for (unsigned i = 0; i < 16; ++i)
            snprintf(wanted + 2 * i, 3, "%02x", value[i]);
        MACHINE_REPORT(failures, "the UUID holds the bytes %s, expected %s", actual, wanted);
    }
    return failures;
}

static unsigned check_oem(const struct machine_smbios_structure *structure, unsigned *checked)
{
    unsigned failures = 0, count = 0;
    char name[8];
    uint8_t value[MAX_TEXT];
    for (; count < 9; ++count) {
        snprintf(name, sizeof(name), "oem%u", count + 1);
        if (expected(name, value, sizeof(value)) < 0)
            break;
        ++*checked;
        if (structure)
            failures += check_string(structure, count + 1, name, (const char *)value);
    }
    if (count && !structure)
        MACHINE_REPORT(failures, "no Type 11 structure holds the %u configured OEM strings",
                       count);
    if (structure && count && machine_smbios_field(structure, 4, 1) != count)
        MACHINE_REPORT(failures, "Type 11 counts %u strings, the host configured %u",
                       (unsigned)machine_smbios_field(structure, 4, 1), count);
    return failures;
}

static test_result_t configured_strings(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_smbios_entry entries[4];
    size_t count;
    if (!machine_host_available())
        TSKIP("the sidecar cannot configure SMBIOS strings on this VMM");
    if (machine_smbios_entries(entries, 4, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    const struct machine_smbios_entry *entry = machine_smbios_best(entries, count);
    if (!entry)
        TFAIL("no valid SMBIOS entry point exists although the host configured an identity");
    uint8_t *table = machine_smbios_table(entry, error, sizeof(error));
    if (!table)
        TINFRA("%s", error);
    struct machine_smbios_structure structure, system = {0}, oem = {0};
    int found_system = 0, found_oem = 0, status;
    size_t offset = 0;
    while ((status = machine_smbios_next(table, entry->size, &offset, &structure, error,
                                         sizeof(error))) == 1) {
        if (structure.type == SYSTEM && !found_system++)
            system = structure;
        if (structure.type == OEM_STRINGS && !found_oem++)
            oem = structure;
    }
    unsigned failures = 0, checked = 0;
    if (status < 0)
        MACHINE_REPORT(failures, "%s", error);
    if (found_system)
        failures += check_system(&system, &checked);
    else
        MACHINE_REPORT(failures, "no Type 1 structure exists");
    failures += check_oem(found_oem ? &oem : NULL, &checked);
    free(table);
    printf(RIG_TAG "-note %u configured values compared\n", checked);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(SMBIOS0004, configured_strings,
                      "SMBIOS shows the identity that the host configured",
                      MACHINE_SMBIOS_3_10, "7.2");
