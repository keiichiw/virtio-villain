/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0008: Every hot-plug capable slot has a hot-plug owner.
 *
 * PCI Firmware 3.3 section 4.5.1 hands PCI Express Native Hot Plug control
 * to the OS through _OSC, and without that grant hot plug stays with
 * firmware, which ACPI 6.6 section 6.3 implements with _EJ0 and Notify on
 * the device objects of the slot. A slot whose Slot Capabilities report
 * Hot-Plug Capable must therefore either be handled natively, which Linux
 * shows with the hot plug service of the PCI Express port driver, or carry
 * an _EJ0 method below the ACPI object of its port.
 */
#define _GNU_SOURCE
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/acpidbg.h"
#include "machine/guest.h"
#include "machine/port.h"

/* Bit 2 of the Linux port service mask is native hot plug, named pcie004. */
#define HOTPLUG_SERVICE "pcie004"

/* Drop the trailing underscores that pad each NameSeg. */
static void normalize(const char *path, char *out, size_t size)
{
    size_t used = 0;
    const char *at = path;
    if (*at == '\\' && size > 1)
        out[used++] = *at++;
    while (*at && used + 1 < size) {
        size_t length = strcspn(at, "."), keep = length;
        while (keep > 1 && at[keep - 1] == '_')
            --keep;
        for (size_t i = 0; i < keep && used + 1 < size; ++i)
            out[used++] = at[i];
        at += length;
        if (*at == '.' && used + 1 < size) {
            out[used++] = '.';
            ++at;
        }
    }
    out[used] = '\0';
}

static int companion(const struct machine_port *port, char *path, size_t size)
{
    char file[128], text[160];
    snprintf(file, sizeof(file), "%s/firmware_node/path", port->function.path);
    FILE *stream = fopen(file, "re");
    if (!stream)
        return 0;
    int found = fgets(text, sizeof(text), stream) != NULL;
    fclose(stream);
    text[strcspn(text, "\n")] = '\0';
    normalize(text, path, size);
    return found;
}

static int native(const struct machine_port *port)
{
    char file[160];
    snprintf(file, sizeof(file), "/sys/bus/pci_express/devices/%s:" HOTPLUG_SERVICE,
             machine_pci_name(&port->function));
    return access(file, F_OK) == 0;
}

static test_result_t hotplug_owner(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_port *ports;
    size_t port_count, eject_count = 0, slots = 0;
    char **ejects = NULL;
    struct machine_acpidbg debugger;
    if (machine_ports(&ports, &port_count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int opened = machine_acpidbg_open(&debugger, error, sizeof(error)) == 0;
    int status = opened ? machine_acpidbg_find(&debugger, "_EJ0", &ejects, &eject_count, error,
                                               sizeof(error)) : -1;
    if (opened)
        machine_acpidbg_close(&debugger);
    unsigned failures = 0;
    for (size_t p = 0; status == 0 && p < port_count; ++p) {
        uint32_t capabilities;
        if (!machine_port_downstream(&ports[p]) || !(ports[p].flags & PCI_EXP_FLAGS_SLOT))
            continue;
        if (machine_cfg_read(ports[p].fd, ports[p].express + PCI_EXP_SLTCAP, 4, &capabilities,
                             error, sizeof(error)) < 0) {
            status = -1;
            break;
        }
        if (!(capabilities & PCI_EXP_SLTCAP_HPC))
            continue;
        ++slots;
        const char *name = machine_pci_name(&ports[p].function);
        char path[160] = "", eject[256];
        int acpi = 0, has_path = companion(&ports[p], path, sizeof(path));
        size_t length = strlen(path);
        for (size_t e = 0; has_path && e < eject_count; ++e) {
            normalize(ejects[e], eject, sizeof(eject));
            acpi |= !strncmp(eject, path, length) && eject[length] == '.';
        }
        int os = native(&ports[p]);
        printf(RIG_TAG "-note %s at %s: native hot plug %s, ACPI _EJ0 %s\n", name,
               has_path ? path : "no ACPI object", os ? "yes" : "no", acpi ? "yes" : "no");
        if (!os && !acpi)
            MACHINE_REPORT(failures, "%s is hot-plug capable, but neither native hot plug nor"
                           " an ACPI _EJ0 handles its slot", name);
    }
    machine_acpidbg_paths_release(ejects, eject_count);
    machine_ports_release(ports, port_count);
    if (status < 0)
        TINFRA("%s", error);
    if (!slots)
        TSKIP("no Downstream Port has a hot-plug capable slot");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0008, hotplug_owner, "Every hot-plug capable slot has a hot-plug owner",
                      MACHINE_PCI_FW_3_3, "4.5.1");
