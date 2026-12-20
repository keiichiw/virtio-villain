/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0036: Native hotplug reports insertion and removal and pciehp follows.
 *
 * PCIe Base 6.4 section 6.7.3.4 requires a hot-plug capable Downstream Port
 * to send an interrupt for an enabled hot-plug event. Section 6.7.3.3
 * requires such a port to support Data Link Layer State Changed events and
 * their notification, so section 7.5.3.10 makes Data Link Layer State
 * Changed Enable read write when the port reports Data Link Layer Link
 * Active. Linux pciehp sets that enable. The sidecar boots with an empty
 * hot-plug capable port that it names in machine.native, adds a device below
 * it and later removes the device. pciehp must own the port. Within 10 s of
 * the insertion the port must have raised an interrupt, Linux must have
 * enumerated the device and Presence Detect State and Data Link Layer Link
 * Active must read 1b. pciehp waits 5 s before it powers the slot off after
 * a removal request, so the device must leave within 20 s. Then the slot
 * must report no adapter, the Link must be down and the secondary bus must
 * not answer Configuration Requests.
 */
#include <ctype.h>
#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/port.h"

#define ADD_TIMEOUT_MS 10000
#define REMOVE_TIMEOUT_MS 20000
#define STATUS_TIMEOUT_MS 10000
#define HOTPLUG_SERVICE "pcie004"
#define MAX_REGIONS 16

struct watch {
    const struct machine_port *port;
    const char *name;
    struct machine_ecam *regions;
    size_t region_count;
};

/* Return 1 when Linux lists a function on the secondary bus of the port. */
static int child_present(void *pointer)
{
    const struct watch *watch = pointer;
    char path[96], prefix[16];
    snprintf(path, sizeof(path), "/sys/bus/pci/devices/%s", watch->name);
    snprintf(prefix, sizeof(prefix), "%04x:%02x:", watch->port->function.domain,
             watch->port->secondary);
    DIR *dir = opendir(path);
    int found = 0;
    for (struct dirent *entry; dir && !found && (entry = readdir(dir));)
        found = !strncmp(entry->d_name, prefix, strlen(prefix));
    if (dir)
        closedir(dir);
    return found;
}

static int child_absent(void *pointer)
{
    return !child_present(pointer);
}

static uint32_t read_register(const struct watch *watch, unsigned offset, size_t size)
{
    char error[MACHINE_ERROR_SIZE];
    uint32_t value = 0;
    if (machine_cfg_read(watch->port->fd, watch->port->express + offset, size, &value, error,
                         sizeof(error)) < 0)
        return UINT32_MAX;
    return value;
}

static int slot_empty(void *pointer)
{
    return !(read_register(pointer, PCI_EXP_SLTSTA, 2) & PCI_EXP_SLTSTA_PDS);
}

/* Interrupts that the vectors of the port received on all CPUs. */
static uint64_t interrupts(const char *name)
{
    char path[96], line[4096];
    unsigned irqs[32];
    size_t count = 0;
    snprintf(path, sizeof(path), "/sys/bus/pci/devices/%s/msi_irqs", name);
    DIR *dir = opendir(path);
    for (struct dirent *entry; dir && count < 32 && (entry = readdir(dir));)
        if (isdigit((unsigned char)entry->d_name[0]))
            irqs[count++] = (unsigned)strtoul(entry->d_name, NULL, 10);
    if (dir)
        closedir(dir);
    if (!count) {
        snprintf(path, sizeof(path), "/sys/bus/pci/devices/%s/irq", name);
        FILE *stream = fopen(path, "re");
        if (stream && fscanf(stream, "%u", &irqs[0]) == 1)
            count = 1;
        if (stream)
            fclose(stream);
    }
    uint64_t total = 0;
    FILE *stream = fopen("/proc/interrupts", "re");
    while (stream && fgets(line, sizeof(line), stream)) {
        char *cursor;
        unsigned long irq = strtoul(line, &cursor, 10);
        if (cursor == line || *cursor != ':')
            continue;
        int listed = 0;
        for (size_t i = 0; i < count; ++i)
            listed |= irqs[i] == irq;
        if (!listed)
            continue;
        for (char *field = cursor + 1;;) {
            char *end;
            unsigned long long value = strtoull(field, &end, 10);
            if (end == field)
                break;
            total += value;
            field = end;
        }
    }
    if (stream)
        fclose(stream);
    return total;
}

static uint32_t child_id(const struct watch *watch)
{
    for (size_t i = 0; i < watch->region_count; ++i) {
        if (watch->regions[i].segment != watch->port->function.domain)
            continue;
        volatile uint8_t *config = machine_ecam_config(&watch->regions[i],
                                                       watch->port->secondary, 0, 0);
        if (config)
            return rig_mmio_read32(config + PCI_VENDOR_ID);
    }
    return UINT32_MAX;
}

static void hotplug(struct watch *watch, uint32_t link_capabilities, unsigned *failures)
{
    const char *name = watch->name;
    int reporting = !!(link_capabilities & PCI_EXP_LNKCAP_DLLLA);
    uint32_t control = read_register(watch, PCI_EXP_SLTCTL, 2);
    if (reporting && !(control & PCI_EXP_SLTCTL_DLLSCE))
        MACHINE_REPORT(*failures, "Slot Control of %s reads 0x%04" PRIx32 " after pciehp set"
                       " Data Link Layer State Changed Enable, although the port reports Data"
                       " Link Layer Link Active", name, control);
    uint64_t before = interrupts(name);
    machine_host_request("native-add");
    if (!machine_wait(child_present, watch, ADD_TIMEOUT_MS)) {
        MACHINE_REPORT(*failures, "no function appeared below %s within 10 s of the host adding"
                       " a device", name);
        machine_host_request("native-remove");
        return;
    }
    uint64_t after = interrupts(name);
    uint32_t status = read_register(watch, PCI_EXP_SLTSTA, 2);
    uint32_t link = read_register(watch, PCI_EXP_LNKSTA, 2);
    printf(RIG_TAG "-note %s received %" PRIu64 " interrupts for the insertion\n", name,
           after - before);
    if (after == before)
        MACHINE_REPORT(*failures, "%s raised no interrupt for the insertion", name);
    if (!(status & PCI_EXP_SLTSTA_PDS))
        MACHINE_REPORT(*failures, "Slot Status of %s reads 0x%04" PRIx32 " with an adapter"
                       " present", name, status);
    if (reporting && !(link & PCI_EXP_LNKSTA_DLLLA))
        MACHINE_REPORT(*failures, "Link Status of %s reads 0x%04" PRIx32 " with an adapter"
                       " present", name, link);
    machine_host_request("native-remove");
    if (!machine_wait(child_absent, watch, REMOVE_TIMEOUT_MS)) {
        MACHINE_REPORT(*failures, "the device below %s is still present 20 s after the host"
                       " requested its removal", name);
        return;
    }
    if (!machine_wait(slot_empty, watch, STATUS_TIMEOUT_MS))
        MACHINE_REPORT(*failures, "Slot Status of %s reads 0x%04x 10 s after pciehp removed"
                       " the device", name, read_register(watch, PCI_EXP_SLTSTA, 2));
    link = read_register(watch, PCI_EXP_LNKSTA, 2);
    if (reporting && (link & PCI_EXP_LNKSTA_DLLLA))
        MACHINE_REPORT(*failures, "Link Status of %s reads 0x%04" PRIx32 " with the slot empty",
                       name, link);
    uint32_t id = child_id(watch);
    if ((id & 0xffff) != 0xffff)
        MACHINE_REPORT(*failures, "the secondary bus of %s answers with ID 0x%08" PRIx32
                       " after the removal", name, id);
}

static test_result_t native_hotplug(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE], name[32], path[96];
    if (!machine_host_available())
        TSKIP("the sidecar cannot add PCI devices on this VMM");
    if (!machine_parameter("native", name, sizeof(name)))
        TINFRA("the sidecar passed no machine.native port");
    struct machine_port *ports;
    size_t count;
    if (machine_ports(&ports, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    struct machine_port *port = NULL;
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(machine_pci_name(&ports[i].function), name))
            port = &ports[i];
    struct watch watch = {.port = port, .name = name};
    uint32_t slot_capabilities = 0, link_capabilities = 0;
    const char *problem = NULL;
    snprintf(path, sizeof(path), "/sys/bus/pci_express/devices/%s:" HOTPLUG_SERVICE, name);
    if (!port || !port->express)
        problem = "is not a PCI Express port that Linux enumerated";
    else if (machine_cfg_read(port->fd, port->express + PCI_EXP_SLTCAP, 4, &slot_capabilities,
                              error, sizeof(error)) < 0 ||
             machine_cfg_read(port->fd, port->express + PCI_EXP_LNKCAP, 4, &link_capabilities,
                              error, sizeof(error)) < 0)
        problem = error;
    else if (!(port->flags & PCI_EXP_FLAGS_SLOT) || !(slot_capabilities & PCI_EXP_SLTCAP_HPC))
        problem = "is not a hot-plug capable slot";
    else if (access(path, F_OK))
        problem = "is not driven by Linux pciehp";
    else if (child_present(&watch) || !slot_empty(&watch))
        problem = "holds an adapter before the host adds one";
    struct machine_ecam regions[MAX_REGIONS];
    if (!problem && machine_ecam_regions(regions, MAX_REGIONS, &watch.region_count, error,
                                         sizeof(error)) < 0)
        problem = error;
    watch.regions = regions;
    for (size_t i = 0; !problem && i < watch.region_count; ++i)
        if (machine_ecam_map(&regions[i], error, sizeof(error)) < 0)
            problem = error;
    unsigned failures = 0;
    if (!problem)
        hotplug(&watch, link_capabilities, &failures);
    for (size_t i = 0; i < watch.region_count; ++i)
        machine_ecam_unmap(&regions[i]);
    machine_ports_release(ports, count);
    if (problem)
        TINFRA("%s %s", name, problem);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0036, native_hotplug,
                      "Native hotplug reports insertion and removal and pciehp follows",
                      MACHINE_PCIE_6_4, "6.7.3");
