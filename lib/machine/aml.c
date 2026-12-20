/* SPDX-License-Identifier: Apache-2.0 */
/*
 * A reader for the few AML constructs that machine tests need: OperationRegions
 * with constant offset and length, the named units of Field lists and \_Sx
 * packages, using the grammar of ACPI 6.6 section 20.2. Definitions are found
 * by scanning for their opcodes and are accepted only when they parse.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__x86_64__)
#include <sys/io.h>
#endif
#include "machine/acpi.h"
#include "machine/aml.h"
#include "rig/mmio.h"

#define AML_EXT_PREFIX 0x5b
#define AML_OPREGION 0x80
#define AML_FIELD 0x81
#define AML_NAME 0x08
#define AML_PACKAGE 0x12

struct cursor {
    const uint8_t *data;
    size_t size, at;
};

static int lead_char(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') || c == '_';
}

static int name_char(uint8_t c)
{
    return lead_char(c) || (c >= '0' && c <= '9');
}

static int name_seg(struct cursor *cursor, char segment[5])
{
    if (cursor->size - cursor->at < 4 || !lead_char(cursor->data[cursor->at]))
        return -1;
    for (unsigned i = 0; i < 4; ++i) {
        uint8_t c = cursor->data[cursor->at + i];
        if (!name_char(c))
            return -1;
        segment[i] = (char)c;
    }
    segment[4] = '\0';
    cursor->at += 4;
    return 0;
}

/* Parse a NameString and keep its last NameSeg. */
static int name_string(struct cursor *cursor, char last[5])
{
    if (cursor->at < cursor->size && cursor->data[cursor->at] == '\\')
        ++cursor->at;
    else
        while (cursor->at < cursor->size && cursor->data[cursor->at] == '^')
            ++cursor->at;
    if (cursor->at >= cursor->size)
        return -1;
    unsigned segments = 1;
    uint8_t prefix = cursor->data[cursor->at];
    if (prefix == 0x2e) {
        segments = 2;
        ++cursor->at;
    } else if (prefix == 0x2f) {
        if (cursor->size - cursor->at < 2)
            return -1;
        segments = cursor->data[cursor->at + 1];
        cursor->at += 2;
    } else if (prefix == 0x00) {
        return -1;
    }
    if (!segments)
        return -1;
    for (unsigned i = 0; i < segments; ++i)
        if (name_seg(cursor, last) < 0)
            return -1;
    return 0;
}

static int package_length(struct cursor *cursor, size_t *length)
{
    if (cursor->at >= cursor->size)
        return -1;
    uint8_t lead = cursor->data[cursor->at++];
    unsigned follow = lead >> 6;
    if (!follow) {
        *length = lead & 0x3f;
        return 0;
    }
    if (cursor->size - cursor->at < follow)
        return -1;
    size_t value = lead & 0x0f;
    for (unsigned i = 0; i < follow; ++i)
        value |= (size_t)cursor->data[cursor->at++] << (4 + 8 * i);
    *length = value;
    return 0;
}

/* Parse a constant integer: ConstObj or a ByteConst to QWordConst. */
static int integer(struct cursor *cursor, uint64_t *value)
{
    if (cursor->at >= cursor->size)
        return -1;
    uint8_t op = cursor->data[cursor->at++];
    unsigned bytes;
    switch (op) {
    case 0x00:
        *value = 0;
        return 0;
    case 0x01:
        *value = 1;
        return 0;
    case 0xff:
        *value = UINT64_MAX;
        return 0;
    case 0x0a:
        bytes = 1;
        break;
    case 0x0b:
        bytes = 2;
        break;
    case 0x0c:
        bytes = 4;
        break;
    case 0x0e:
        bytes = 8;
        break;
    default:
        return -1;
    }
    if (cursor->size - cursor->at < bytes)
        return -1;
    *value = 0;
    for (unsigned i = 0; i < bytes; ++i)
        *value |= (uint64_t)cursor->data[cursor->at++] << (8 * i);
    return 0;
}

static int parse_region(const uint8_t *data, size_t size, size_t at,
                        struct machine_aml_region *region)
{
    struct cursor cursor = {data, size, at + 2};
    if (name_string(&cursor, region->name) < 0 || cursor.at >= size)
        return -1;
    region->space = data[cursor.at++];
    return integer(&cursor, &region->offset) < 0 || integer(&cursor, &region->length) < 0 ?
           -1 : 0;
}

/* Find name in the Field at at. Return 1 when found, 0 when absent and -1 when invalid. */
static int parse_field(const uint8_t *data, size_t size, size_t at, const char *name,
                       struct machine_aml_field *field)
{
    struct cursor cursor = {data, size, at + 2};
    size_t length;
    if (package_length(&cursor, &length) < 0 || length > size - (at + 2))
        return -1;
    size_t end = at + 2 + length;
    cursor.size = end;
    char region[5];
    if (name_string(&cursor, region) < 0 || cursor.at >= end)
        return -1;
    ++cursor.at;
    uint32_t offset = 0;
    while (cursor.at < end) {
        uint8_t op = data[cursor.at];
        size_t bits;
        if (op == 0x00) {
            ++cursor.at;
            if (package_length(&cursor, &bits) < 0)
                return -1;
            offset += (uint32_t)bits;
        } else if (op == 0x01) {
            cursor.at += 3;
        } else if (op == 0x03) {
            cursor.at += 4;
        } else {
            char segment[5];
            if (name_seg(&cursor, segment) < 0 || package_length(&cursor, &bits) < 0)
                return -1;
            if (!strcmp(segment, name)) {
                memcpy(field->name, segment, sizeof(field->name));
                memcpy(field->region.name, region, sizeof(region));
                field->bit_offset = offset;
                field->bit_width = (uint32_t)bits;
                return 1;
            }
            offset += (uint32_t)bits;
        }
    }
    return cursor.at == end ? 0 : -1;
}

int machine_aml_load(struct machine_aml *aml, char *error, size_t error_size)
{
    memset(aml, 0, sizeof(*aml));
    aml->tables[0] = machine_acpi_sysfs_table("DSDT", &aml->sizes[0], error, error_size);
    if (!aml->tables[0])
        return -1;
    aml->count = 1;
    char ignored[256];
    size_t size;
    uint8_t *table = machine_acpi_sysfs_table("SSDT", &size, ignored, sizeof(ignored));
    if (table) {
        aml->tables[aml->count] = table;
        aml->sizes[aml->count++] = size;
    }
    for (unsigned i = 1; aml->count < sizeof(aml->tables) / sizeof(aml->tables[0]); ++i) {
        char signature[16];
        snprintf(signature, sizeof(signature), "SSDT%u", i);
        table = machine_acpi_sysfs_table(signature, &size, ignored, sizeof(ignored));
        if (!table)
            break;
        aml->tables[aml->count] = table;
        aml->sizes[aml->count++] = size;
    }
    return 0;
}

void machine_aml_release(struct machine_aml *aml)
{
    for (size_t i = 0; i < aml->count; ++i)
        free(aml->tables[i]);
    aml->count = 0;
}

int machine_aml_region(const struct machine_aml *aml, const char *name,
                       struct machine_aml_region *region)
{
    for (size_t t = 0; t < aml->count; ++t) {
        const uint8_t *data = aml->tables[t];
        for (size_t at = sizeof(struct acpi_header); at + 2 < aml->sizes[t]; ++at) {
            struct machine_aml_region candidate;
            if (data[at] != AML_EXT_PREFIX || data[at + 1] != AML_OPREGION ||
                parse_region(data, aml->sizes[t], at, &candidate) < 0 ||
                strcmp(candidate.name, name))
                continue;
            *region = candidate;
            return 1;
        }
    }
    return 0;
}

int machine_aml_field(const struct machine_aml *aml, const char *name,
                      struct machine_aml_field *field)
{
    for (size_t t = 0; t < aml->count; ++t) {
        const uint8_t *data = aml->tables[t];
        for (size_t at = sizeof(struct acpi_header); at + 2 < aml->sizes[t]; ++at)
            if (data[at] == AML_EXT_PREFIX && data[at + 1] == AML_FIELD &&
                parse_field(data, aml->sizes[t], at, name, field) == 1)
                return machine_aml_region(aml, field->region.name, &field->region);
    }
    return 0;
}

int machine_aml_sleep_type(const struct machine_aml *aml, const char *name, uint8_t *type)
{
    for (size_t t = 0; t < aml->count; ++t) {
        const uint8_t *data = aml->tables[t];
        size_t size = aml->sizes[t];
        for (size_t at = sizeof(struct acpi_header); at + 6 < size; ++at) {
            size_t seg = at + 1 + (data[at + 1] == '\\');
            if (data[at] != AML_NAME || seg + 5 > size || memcmp(data + seg, name, 4) ||
                data[seg + 4] != AML_PACKAGE)
                continue;
            struct cursor cursor = {data, size, seg + 5};
            size_t length;
            uint64_t value;
            if (package_length(&cursor, &length) < 0 || cursor.at >= size)
                continue;
            ++cursor.at;
            if (integer(&cursor, &value) < 0)
                continue;
            *type = (uint8_t)value;
            return 1;
        }
    }
    return 0;
}

static int space_access(uint8_t space, uint64_t address, unsigned size, uint32_t *value,
                        int write, char *error, size_t error_size)
{
    if (size != 1 && size != 2 && size != 4) {
        snprintf(error, error_size, "unsupported access size %u", size);
        return -1;
    }
    if (space == ACPI_SPACE_MEMORY) {
        struct rig_phys_mapping mapping;
        if (rig_phys_map(&mapping, address, size) < 0) {
            snprintf(error, error_size, "cannot map 0x%" PRIx64 ": %s", address,
                     strerror(errno));
            return -1;
        }
        if (write && size == 1)
            rig_mmio_write8(mapping.base, (uint8_t)*value);
        else if (write && size == 2)
            rig_mmio_write16(mapping.base, (uint16_t)*value);
        else if (write)
            rig_mmio_write32(mapping.base, *value);
        else if (size == 1)
            *value = rig_mmio_read8(mapping.base);
        else if (size == 2)
            *value = rig_mmio_read16(mapping.base);
        else
            *value = rig_mmio_read32(mapping.base);
        rig_phys_unmap(&mapping);
        return 0;
    }
#if defined(__x86_64__)
    if (space == ACPI_SPACE_IO && address + size <= 0x10000) {
        unsigned short port = (unsigned short)address;
        if (ioperm(port, size, 1) < 0) {
            snprintf(error, error_size, "cannot access port 0x%x: %s", port, strerror(errno));
            return -1;
        }
        if (write && size == 1)
            outb((uint8_t)*value, port);
        else if (write && size == 2)
            outw((uint16_t)*value, port);
        else if (write)
            outl(*value, port);
        else if (size == 1)
            *value = inb(port);
        else if (size == 2)
            *value = inw(port);
        else
            *value = inl(port);
        return 0;
    }
#endif
    snprintf(error, error_size, "address space %u at 0x%" PRIx64 " is not accessible", space,
             address);
    return -1;
}

int machine_space_read(uint8_t space, uint64_t address, unsigned size, uint32_t *value,
                       char *error, size_t error_size)
{
    return space_access(space, address, size, value, 0, error, error_size);
}

int machine_space_write(uint8_t space, uint64_t address, unsigned size, uint32_t value,
                        char *error, size_t error_size)
{
    return space_access(space, address, size, &value, 1, error, error_size);
}

int machine_field_read(const struct machine_aml_field *field, unsigned size, uint32_t *value,
                       char *error, size_t error_size)
{
    return machine_space_read(field->region.space, field->region.offset + field->bit_offset / 8,
                              size, value, error, error_size);
}

int machine_field_write(const struct machine_aml_field *field, unsigned size, uint32_t value,
                        char *error, size_t error_size)
{
    return machine_space_write(field->region.space,
                               field->region.offset + field->bit_offset / 8, size, value, error,
                               error_size);
}
