/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/smbios.h"

#define SEGMENT_START 0xf0000u
#define SEGMENT_SIZE 0x10000u
#define PARAGRAPH 16
/* Upper bound for one table copy */
#define TABLE_LIMIT (4u << 20)

static uint64_t field(const uint8_t *bytes, unsigned size)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < size; ++i)
        value |= (uint64_t)bytes[i] << (8 * i);
    return value;
}

static int decode(struct machine_smbios_entry *entry)
{
    const uint8_t *b = entry->bytes;
    if (!memcmp(b, "_SM3_", 5)) {
        entry->wide = 1;
        entry->valid = b[6] >= SMBIOS_ENTRY64_SIZE && b[6] <= sizeof(entry->bytes) &&
                       !machine_acpi_sum(b, b[6]);
        entry->major = b[7];
        entry->minor = b[8];
        entry->size = (uint32_t)field(b + 0x0c, 4);
        entry->table = field(b + 0x10, 8);
        return 1;
    }
    if (memcmp(b, "_SM_", 4))
        return 0;
    entry->wide = 0;
    entry->valid = b[5] >= SMBIOS_ENTRY32_SIZE - 1 && b[5] <= SMBIOS_ENTRY32_SIZE &&
                   !machine_acpi_sum(b, b[5]);
    entry->major = b[6];
    entry->minor = b[7];
    entry->size = (uint32_t)field(b + 0x16, 2);
    entry->table = field(b + 0x18, 4);
    return 1;
}

static int efi_entries(struct machine_smbios_entry *entries, size_t max, size_t *count,
                       char *error, size_t error_size)
{
    FILE *stream = fopen("/sys/firmware/efi/systab", "re");
    char line[128];
    int status = 0;
    if (!stream)
        return 0;
    while (status == 0 && *count < max && fgets(line, sizeof(line), stream)) {
        const char *value = !strncmp(line, "SMBIOS3=", 8) ? line + 8 :
                            !strncmp(line, "SMBIOS=", 7) ? line + 7 : NULL;
        if (!value)
            continue;
        struct machine_smbios_entry *entry = &entries[*count];
        memset(entry, 0, sizeof(*entry));
        entry->address = strtoull(value, NULL, 16);
        status = machine_phys_read(entry->address, entry->bytes, sizeof(entry->bytes), error,
                                   error_size);
        if (status == 0 && decode(entry))
            ++*count;
    }
    fclose(stream);
    return status < 0 ? -1 : 1;
}

int machine_smbios_entries(struct machine_smbios_entry *entries, size_t max, size_t *count,
                           char *error, size_t error_size)
{
    *count = 0;
    int efi = efi_entries(entries, max, count, error, error_size);
    if (efi)
        return efi < 0 ? -1 : 0;
#if defined(__x86_64__)
    uint8_t *segment = malloc(SEGMENT_SIZE);
    if (!segment) {
        snprintf(error, error_size, "cannot allocate the BIOS segment copy");
        return -1;
    }
    if (machine_phys_read(SEGMENT_START, segment, SEGMENT_SIZE, error, error_size) < 0) {
        free(segment);
        return -1;
    }
    for (size_t offset = 0; *count < max && offset + PARAGRAPH <= SEGMENT_SIZE;
         offset += PARAGRAPH) {
        struct machine_smbios_entry *entry = &entries[*count];
        size_t size = SEGMENT_SIZE - offset;
        memset(entry, 0, sizeof(*entry));
        entry->address = SEGMENT_START + offset;
        memcpy(entry->bytes, segment + offset,
               size < sizeof(entry->bytes) ? size : sizeof(entry->bytes));
        *count += (size_t)decode(entry);
    }
    free(segment);
#endif
    return 0;
}

const struct machine_smbios_entry *machine_smbios_best(const struct machine_smbios_entry *entries,
                                                       size_t count)
{
    const struct machine_smbios_entry *best = NULL;
    for (size_t i = 0; i < count; ++i)
        if (entries[i].valid && (!best || (entries[i].wide && !best->wide)))
            best = &entries[i];
    return best;
}

uint8_t *machine_smbios_table(const struct machine_smbios_entry *entry, char *error,
                              size_t error_size)
{
    if (!entry->size || entry->size > TABLE_LIMIT) {
        snprintf(error, error_size, "the SMBIOS table of %" PRIu32 " bytes is empty or exceeds"
                 " %u bytes", entry->size, TABLE_LIMIT);
        return NULL;
    }
    uint8_t *table = malloc(entry->size);
    if (!table) {
        snprintf(error, error_size, "cannot allocate %" PRIu32 " bytes", entry->size);
        return NULL;
    }
    if (machine_phys_read(entry->table, table, entry->size, error, error_size) < 0) {
        free(table);
        return NULL;
    }
    return table;
}

int machine_smbios_next(const uint8_t *table, size_t size, size_t *offset,
                        struct machine_smbios_structure *structure, char *error,
                        size_t error_size)
{
    size_t start = *offset;
    if (start == size)
        return 0;
    if (size - start < SMBIOS_HEADER_SIZE || table[start + 1] < SMBIOS_HEADER_SIZE ||
        table[start + 1] > size - start) {
        snprintf(error, error_size, "the structure at offset 0x%zx has no valid header in a"
                 " table of 0x%zx bytes", start, size);
        return -1;
    }
    memset(structure, 0, sizeof(*structure));
    structure->data = table + start;
    structure->offset = start;
    structure->type = table[start];
    structure->length = table[start + 1];
    structure->handle = (uint16_t)field(table + start + 2, 2);
    size_t at = start + structure->length;
    /* Two null bytes end a structure without strings, one more null byte ends a set. */
    if (at + 1 < size && !table[at] && !table[at + 1]) {
        at += 2;
    } else {
        while (at < size && table[at]) {
            const uint8_t *end = memchr(table + at, 0, size - at);
            if (!end) {
                at = size;
                break;
            }
            ++structure->strings;
            at = (size_t)(end - table) + 1;
        }
        if (at >= size) {
            snprintf(error, error_size, "the string set of the type %u structure at offset"
                     " 0x%zx does not end inside the table", structure->type, start);
            return -1;
        }
        ++at;
    }
    structure->size = at - start;
    *offset = at;
    return 1;
}

const char *machine_smbios_string(const struct machine_smbios_structure *structure,
                                  unsigned number)
{
    if (!number || number > structure->strings)
        return NULL;
    const char *string = (const char *)structure->data + structure->length;
    while (--number)
        string += strlen(string) + 1;
    return string;
}

uint64_t machine_smbios_field(const struct machine_smbios_structure *structure, unsigned offset,
                              unsigned size)
{
    return offset + size <= structure->length ? field(structure->data + offset, size) : 0;
}
