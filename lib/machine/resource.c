/* SPDX-License-Identifier: Apache-2.0 */
/* Resource templates as ACPI 6.6 section 6.4 encodes them. */
#include <stdio.h>
#include <string.h>
#include "machine/resource.h"

#define TAG_IO 0x47
#define TAG_FIXED_IO 0x4b
#define TAG_END 0x79
#define TAG_MEMORY32 0x85
#define TAG_FIXED_MEMORY32 0x86
#define TAG_DWORD 0x87
#define TAG_WORD 0x88
#define TAG_QWORD 0x8a
#define TAG_EXTENDED 0x8b

static uint64_t field(const uint8_t *data, size_t offset, size_t width)
{
    uint64_t value = 0;
    for (size_t i = 0; i < width; ++i)
        value |= (uint64_t)data[offset + i] << (8 * i);
    return value;
}

/* Decode an address space descriptor whose fields are width bytes wide from first. */
static void address(struct machine_resource *resource, const uint8_t *data, size_t first,
                    size_t width)
{
    resource->address_space = 1;
    resource->kind = data[3] <= RESOURCE_BUS ? data[3] : RESOURCE_OTHER;
    resource->flags = data[4];
    resource->granularity = field(data, first, width);
    resource->minimum = field(data, first + width, width);
    resource->maximum = field(data, first + 2 * width, width);
    resource->translation = field(data, first + 3 * width, width);
    resource->length = field(data, first + 4 * width, width);
}

int machine_resources_parse(const uint8_t *template, size_t size,
                            struct machine_resource *resources, size_t max,
                            char *error, size_t error_size)
{
    size_t count = 0;
    for (size_t at = 0; at < size;) {
        uint8_t tag = template[at];
        size_t header = tag & 0x80 ? 3 : 1;
        if (header > size - at) {
            snprintf(error, error_size, "resource descriptor 0x%02x at offset %zu exceeds the"
                     " %zu byte template", tag, at, size);
            return -1;
        }
        size_t length = tag & 0x80 ? (size_t)field(template, at + 1, 2) : (size_t)(tag & 0x07);
        if (length > size - at - header) {
            snprintf(error, error_size, "resource descriptor 0x%02x at offset %zu exceeds the"
                     " %zu byte template", tag, at, size);
            return -1;
        }
        uint8_t name = tag & 0x80 ? tag : (uint8_t)(tag & 0x78);
        if (name == (TAG_END & 0x78))
            return (int)count;
        struct machine_resource resource = {.kind = RESOURCE_OTHER, .tag = name};
        const uint8_t *data = template + at;
        size_t needed = name == TAG_QWORD ? 46 : name == TAG_DWORD ? 26 : name == TAG_WORD ? 16 :
                        name == TAG_EXTENDED ? 56 : name == (TAG_IO & 0x78) ? 8 :
                        name == (TAG_FIXED_IO & 0x78) ? 4 :
                        name == TAG_MEMORY32 ? 20 : name == TAG_FIXED_MEMORY32 ? 12 : 0;
        if (needed > header + length) {
            snprintf(error, error_size, "resource descriptor 0x%02x at offset %zu holds %zu"
                     " bytes, expected %zu", name, at, header + length, needed);
            return -1;
        }
        if (name == TAG_QWORD) {
            address(&resource, data, 6, 8);
        } else if (name == TAG_DWORD) {
            address(&resource, data, 6, 4);
        } else if (name == TAG_WORD) {
            address(&resource, data, 6, 2);
        } else if (name == TAG_EXTENDED) {
            address(&resource, data, 8, 8);
        } else if (name == (TAG_IO & 0x78)) {
            resource.kind = RESOURCE_IO_PORT;
            resource.minimum = field(data, 2, 2);
            resource.maximum = field(data, 4, 2);
            resource.length = data[7];
        } else if (name == (TAG_FIXED_IO & 0x78)) {
            resource.kind = RESOURCE_IO_PORT;
            resource.minimum = resource.maximum = field(data, 1, 2);
            resource.length = data[3];
        } else if (name == TAG_MEMORY32) {
            resource.kind = RESOURCE_MEMORY32;
            resource.minimum = field(data, 4, 4);
            resource.maximum = field(data, 8, 4);
            resource.length = field(data, 16, 4);
        } else if (name == TAG_FIXED_MEMORY32) {
            resource.kind = RESOURCE_MEMORY32;
            resource.minimum = field(data, 4, 4);
            resource.length = field(data, 8, 4);
            resource.maximum = resource.minimum + resource.length - 1;
        }
        if (count < max)
            resources[count] = resource;
        ++count;
        at += header + length;
    }
    snprintf(error, error_size, "resource template of %zu bytes has no End Tag", size);
    return -1;
}

const char *machine_resource_invalid(const struct machine_resource *resource)
{
    int minimum_fixed = !!(resource->flags & RESOURCE_MIF);
    int maximum_fixed = !!(resource->flags & RESOURCE_MAF);
    if (!resource->length)
        return minimum_fixed && maximum_fixed ?
               "_LEN is 0 with both _MIF and _MAF set, an invalid combination" : NULL;
    if (minimum_fixed != maximum_fixed)
        return "_LEN is not 0 with only one of _MIF and _MAF set, an invalid combination";
    if (!minimum_fixed)
        return NULL;
    if (resource->granularity)
        return "a fixed descriptor has a _GRA other than 0";
    if (resource->maximum < resource->minimum ||
        resource->maximum - resource->minimum + 1 != resource->length)
        return "a fixed descriptor has a _LEN other than _MAX - _MIN + 1";
    return NULL;
}
