/* SPDX-License-Identifier: Apache-2.0 */
/* Devices of the ACPI namespace with their identity, status and resources. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "machine/device.h"

void machine_eisa_id(uint32_t value, char text[8])
{
    uint8_t bytes[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16),
                        (uint8_t)(value >> 24)};
    snprintf(text, 8, "%c%c%c%02X%02X", 0x40 + ((bytes[0] >> 2) & 0x1f),
             0x40 + ((bytes[0] & 3) << 3 | bytes[1] >> 5), 0x40 + (bytes[1] & 0x1f), bytes[2],
             bytes[3]);
}

int machine_acpi_device_is(const struct machine_acpi_device *device, const char *id)
{
    for (size_t i = 0; i < device->id_count; ++i)
        if (!strcmp(device->ids[i], id))
            return 1;
    return 0;
}

static int evaluate(struct machine_acpidbg *debugger, const char *path, const char *object,
                    struct machine_acpi_value *value, char *error, size_t error_size)
{
    char name[160];
    snprintf(name, sizeof(name), "%s.%s", path, object);
    return machine_acpidbg_evaluate(debugger, name, NULL, value, error, error_size);
}

static void add_ids(struct machine_acpi_device *device, const struct machine_acpi_value *value)
{
    if (value->string[0] && device->id_count < MACHINE_DEVICE_IDS)
        snprintf(device->ids[device->id_count++], sizeof(device->ids[0]), "%.15s",
                 value->string);
    for (size_t i = 0; i < value->integer_count && device->id_count < MACHINE_DEVICE_IDS; ++i)
        machine_eisa_id((uint32_t)value->integers[i], device->ids[device->id_count++]);
}

static int describe(struct machine_acpidbg *debugger, struct machine_acpi_device *device,
                    char *error, size_t error_size)
{
    static const char *objects[] = {"_HID", "_CID", "_UID", "_ADR", "_STA", "_CRS"};
    device->status = ACPI_STA_DEFAULT;
    device->resource_count = -1;
    for (size_t i = 0; i < sizeof(objects) / sizeof(objects[0]); ++i) {
        struct machine_acpi_value value;
        char ignored[128];
        if (evaluate(debugger, device->path, objects[i], &value, error, error_size) < 0)
            return -1;
        if (value.returned && i < 2) {
            add_ids(device, &value);
        } else if (value.returned && i == 2) {
            device->has_uid = 1;
            device->uid = value.integer_count ? value.integers[0] : 0;
            snprintf(device->uid_text, sizeof(device->uid_text), "%s", value.string);
        } else if (value.returned && i == 3) {
            device->has_address = 1;
        } else if (value.returned && i == 4 && value.integer_count) {
            device->status = value.integers[0];
        } else if (value.returned && i == 5 && value.buffer) {
            device->resource_count = machine_resources_parse(
                value.buffer, value.length, device->resources, MACHINE_DEVICE_RESOURCES,
                ignored, sizeof(ignored));
            if (device->resource_count > MACHINE_DEVICE_RESOURCES)
                device->resource_count = MACHINE_DEVICE_RESOURCES;
        }
        machine_acpi_value_release(&value);
    }
    return 0;
}

int machine_acpi_devices(struct machine_acpidbg *debugger, struct machine_acpi_device **devices,
                         size_t *count, char *error, size_t error_size)
{
    char **paths;
    size_t total;
    if (machine_acpidbg_find(debugger, "_HID", &paths, &total, error, error_size) < 0)
        return -1;
    struct machine_acpi_device *list = calloc(total ? total : 1, sizeof(*list));
    int status = list ? 0 : -1;
    if (!list)
        snprintf(error, error_size, "cannot allocate the device list");
    for (size_t i = 0; status == 0 && i < total; ++i) {
        size_t length = strlen(paths[i]);
        if (length < 5 || length - 5 >= sizeof(list[i].path)) {
            snprintf(error, error_size, "unexpected namespace path %.64s", paths[i]);
            status = -1;
            break;
        }
        snprintf(list[i].path, sizeof(list[i].path), "%.*s", (int)length - 5, paths[i]);
        status = describe(debugger, &list[i], error, error_size);
    }
    machine_acpidbg_paths_release(paths, total);
    if (status < 0) {
        free(list);
        return -1;
    }
    *devices = list;
    *count = total;
    return 0;
}
