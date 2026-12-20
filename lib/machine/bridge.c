/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "machine/bridge.h"

static int read_path(const char *file, char *path, size_t size)
{
    FILE *stream = fopen(file, "re");
    if (!stream)
        return -1;
    int status = fgets(path, (int)size, stream) ? 0 : -1;
    fclose(stream);
    path[strcspn(path, "\n")] = '\0';
    return status;
}

static int describe(struct machine_acpidbg *debugger, struct machine_host_bridge *bridge,
                    char *error, size_t error_size)
{
    char method[160];
    struct machine_acpi_value value;
    snprintf(method, sizeof(method), "%s._SEG", bridge->path);
    if (machine_acpidbg_evaluate(debugger, method, NULL, &value, error, error_size) < 0)
        return -1;
    bridge->segment = value.returned && value.integer_count ? value.integers[0] : 0;
    machine_acpi_value_release(&value);
    snprintf(method, sizeof(method), "%s._CRS", bridge->path);
    if (machine_acpidbg_evaluate(debugger, method, NULL, &value, error, error_size) < 0)
        return -1;
    bridge->resource_count = -1;
    if (!value.returned || !value.buffer) {
        snprintf(bridge->crs_status, sizeof(bridge->crs_status), "%s",
                 value.returned ? "a result other than a Buffer" : value.status);
    } else {
        bridge->resource_count = machine_resources_parse(value.buffer, value.length,
                                                         bridge->resources,
                                                         MACHINE_BRIDGE_RESOURCES, error,
                                                         error_size);
        if (bridge->resource_count < 0)
            snprintf(bridge->crs_status, sizeof(bridge->crs_status), "an invalid template");
        else if (bridge->resource_count > MACHINE_BRIDGE_RESOURCES)
            bridge->resource_count = MACHINE_BRIDGE_RESOURCES;
    }
    machine_acpi_value_release(&value);
    return 0;
}

int machine_host_bridges(struct machine_acpidbg *debugger, struct machine_host_bridge **bridges,
                         size_t *count, char *error, size_t error_size)
{
    glob_t found;
    *bridges = NULL;
    *count = 0;
    int result = glob("/sys/bus/acpi/devices/PNP0A0[38]:*/path", 0, NULL, &found);
    if (result == GLOB_NOMATCH)
        return 0;
    if (result) {
        snprintf(error, error_size, "cannot list the ACPI host bridges");
        return -1;
    }
    struct machine_host_bridge *list = calloc(found.gl_pathc, sizeof(*list));
    int status = list ? 0 : -1;
    if (!list)
        snprintf(error, error_size, "cannot allocate the host bridge list");
    for (size_t i = 0; status == 0 && i < found.gl_pathc; ++i) {
        struct machine_host_bridge *bridge = &list[i];
        const char *name = strstr(found.gl_pathv[i], "/devices/") + strlen("/devices/");
        snprintf(bridge->hid, sizeof(bridge->hid), "%.*s", (int)strcspn(name, ":"), name);
        if (read_path(found.gl_pathv[i], bridge->path, sizeof(bridge->path)) < 0) {
            snprintf(error, error_size, "cannot read %s", found.gl_pathv[i]);
            status = -1;
        } else {
            status = describe(debugger, bridge, error, error_size);
        }
    }
    if (status == 0) {
        *bridges = list;
        *count = found.gl_pathc;
    } else {
        free(list);
    }
    globfree(&found);
    return status;
}

int machine_bridge_decodes_bus(const struct machine_host_bridge *bridge, unsigned bus)
{
    for (int i = 0; i < bridge->resource_count; ++i) {
        const struct machine_resource *resource = &bridge->resources[i];
        if (resource->address_space && resource->kind == RESOURCE_BUS &&
            !(resource->flags & RESOURCE_CONSUMER) && resource->minimum <= bus &&
            bus <= resource->maximum)
            return 1;
    }
    return 0;
}
