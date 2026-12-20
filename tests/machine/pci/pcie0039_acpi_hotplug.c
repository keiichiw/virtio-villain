/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0039: ACPI hotplug adds and removes a device on every segment.
 *
 * ACPI 6.6 section 5.6.6 has the platform notify OSPM when a device appears
 * or should be ejected. Section 6.3.3 lets OSPM eject a slot through _EJ0,
 * which returns only once the device is gone, and section 6.3.7 requires
 * _STA of a device on an enumerable bus to report it as present. Section
 * 6.1.11 requires _SUN to be unique among slots of one type, so no two PCI
 * slot objects below host bridges may share a value. The sidecar names one
 * empty slot per segment in machine.hotplug, as SSSS:BB:DD on a root bus or
 * as SSSS:BB:DD.F/DD below the bridge SSSS:BB:DD.F. For each slot it adds a
 * device and later removes it. The device must appear at the slot and
 * nowhere else within 10 s, bound to a slot object with _EJ0. After the
 * removal request it must leave the guest and stop answering Configuration
 * Requests within 10 s.
 */
#include <dirent.h>
#include <glob.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/pci.h"

#define TIMEOUT_MS 10000
#define MAX_SLOTS 8
#define MAX_REGIONS 16
#define MAX_NAMES 256
#define MAX_BRIDGES 16
#define MAX_SUNS 512
#define STA_PRESENT 0x1u
#define STA_ENABLED 0x2u
#define STA_RESERVED 0xffffffe0u
#define PCI_DEVICES "/sys/bus/pci/devices"
#define ACPI_DEVICES "/sys/bus/acpi/devices"

struct slot {
    unsigned segment, bus, device;
    char name[16];
};

struct names {
    char name[MAX_NAMES][16];
    size_t count;
};

struct watch {
    const struct slot *slot;
    const struct names *before;
    const struct machine_ecam *regions;
    size_t region_count;
    int found;
    char other[16];
};

static int read_line(const char *path, char *text, size_t size)
{
    FILE *stream = fopen(path, "re");
    if (!stream)
        return 0;
    int found = fgets(text, (int)size, stream) != NULL;
    fclose(stream);
    if (found)
        text[strcspn(text, "\n")] = '\0';
    return found;
}

static int read_number(const char *path, unsigned long *value)
{
    char text[32];
    if (!read_line(path, text, sizeof(text)))
        return 0;
    *value = strtoul(text, NULL, 0);
    return 1;
}

static int parse_slot(const char *text, struct slot *slot, char *error, size_t size)
{
    unsigned segment, bus, device, function, child;
    char extra;
    if (sscanf(text, "%x:%x:%x.%x/%x%c", &segment, &bus, &device, &function, &child,
               &extra) == 5) {
        char path[96];
        unsigned long secondary;
        snprintf(path, sizeof(path), PCI_DEVICES "/%04x:%02x:%02x.%x/secondary_bus_number",
                 segment & 0xffff, bus & 0xff, device & 0x1f, function & 7);
        if (!read_number(path, &secondary)) {
            snprintf(error, size, "cannot read the secondary bus of the bridge in %s", text);
            return -1;
        }
        bus = (unsigned)secondary;
        device = child;
    } else if (sscanf(text, "%x:%x:%x%c", &segment, &bus, &device, &extra) != 3) {
        snprintf(error, size, "malformed machine.hotplug slot %s", text);
        return -1;
    }
    if (segment > 0xffff || bus > 0xff || device > 31) {
        snprintf(error, size, "machine.hotplug slot %s is out of range", text);
        return -1;
    }
    slot->segment = segment;
    slot->bus = bus;
    slot->device = device;
    snprintf(slot->name, sizeof(slot->name), "%04x:%02x:%02x.0", segment, bus, device);
    return 0;
}

static int list_functions(struct names *names)
{
    DIR *dir = opendir(PCI_DEVICES);
    if (!dir)
        return -1;
    names->count = 0;
    for (struct dirent *entry; (entry = readdir(dir));)
        if (entry->d_name[0] != '.' && names->count < MAX_NAMES)
            snprintf(names->name[names->count++], sizeof(names->name[0]), "%.15s",
                     entry->d_name);
    closedir(dir);
    return 0;
}

static int listed(const struct names *names, const char *name)
{
    for (size_t i = 0; i < names->count; ++i)
        if (!strcmp(names->name[i], name))
            return 1;
    return 0;
}

/* Return 1 when the function name lies in the slot, whatever its function number. */
static int in_slot(const char *name, const struct slot *slot)
{
    return !strncmp(name, slot->name, strlen(slot->name) - 1);
}

static int appeared(void *pointer)
{
    static struct names now;
    struct watch *watch = pointer;
    if (list_functions(&now) < 0)
        return 0;
    for (size_t i = 0; i < now.count; ++i) {
        if (listed(watch->before, now.name[i]))
            continue;
        if (in_slot(now.name[i], watch->slot))
            watch->found = 1;
        else if (!watch->other[0])
            snprintf(watch->other, sizeof(watch->other), "%s", now.name[i]);
    }
    return watch->found || watch->other[0];
}

static int gone(void *pointer)
{
    const struct watch *watch = pointer;
    char path[64];
    snprintf(path, sizeof(path), PCI_DEVICES "/%s", watch->slot->name);
    return access(path, F_OK) != 0;
}

/* Vendor and Device ID through ECAM, or all ones when no MCFG allocation covers the slot. */
static uint32_t ecam_id(const struct watch *watch)
{
    for (size_t i = 0; i < watch->region_count; ++i) {
        if (watch->regions[i].segment != watch->slot->segment)
            continue;
        volatile uint8_t *config = machine_ecam_config(&watch->regions[i], watch->slot->bus,
                                                       watch->slot->device, 0);
        if (config)
            return rig_mmio_read32(config + PCI_VENDOR_ID);
    }
    return UINT32_MAX;
}

static int silent(void *pointer)
{
    return (ecam_id(pointer) & 0xffff) == 0xffff;
}

static int companion(const struct slot *slot, char *node, char *path, size_t size)
{
    char link[96];
    snprintf(link, sizeof(link), PCI_DEVICES "/%s/firmware_node", slot->name);
    if (!realpath(link, node))
        return 0;
    char file[PATH_MAX + 8];
    snprintf(file, sizeof(file), "%s/path", node);
    if (!read_line(file, path, size))
        snprintf(path, size, "%s", node);
    return 1;
}

static int slot_status(const char *node, unsigned long *status)
{
    char file[PATH_MAX + 8];
    snprintf(file, sizeof(file), "%s/status", node);
    return read_number(file, status);
}

static void check_slot(const struct slot *slot, unsigned index, const struct machine_ecam *regions,
                       size_t region_count, unsigned *failures)
{
    static struct names before;
    struct watch watch = {.slot = slot, .before = &before, .regions = regions,
                          .region_count = region_count};
    char action[32], node[PATH_MAX] = "", path[128] = "";
    unsigned long status = 0;
    int has_status = 0;
    list_functions(&before);
    snprintf(action, sizeof(action), "pci-add %u", index);
    machine_host_request(action);
    machine_wait(appeared, &watch, TIMEOUT_MS);
    if (watch.other[0])
        MACHINE_REPORT(*failures, "%s appeared after the host added a device at %s",
                       watch.other, slot->name);
    if (!watch.found)
        MACHINE_REPORT(*failures, "no function appeared at %s within 10 s of the host adding"
                       " a device there", slot->name);
    else if (!companion(slot, node, path, sizeof(path)))
        MACHINE_REPORT(*failures, "%s has no ACPI slot object, so OSPM cannot eject it",
                       slot->name);
    if (node[0]) {
        char file[PATH_MAX + 8];
        snprintf(file, sizeof(file), "%s/eject", node);
        if (access(file, F_OK))
            MACHINE_REPORT(*failures, "slot object %s of %s has no _EJ0", path, slot->name);
        has_status = slot_status(node, &status);
        if (has_status && (!(status & STA_PRESENT) || (status & STA_RESERVED)))
            MACHINE_REPORT(*failures, "_STA of %s returns 0x%lx for the present %s", path,
                           status, slot->name);
    }
    snprintf(action, sizeof(action), "pci-remove %u", index);
    machine_host_request(action);
    if (!watch.found)
        return;
    if (!machine_wait(gone, &watch, TIMEOUT_MS)) {
        MACHINE_REPORT(*failures, "%s is still present 10 s after the host requested its"
                       " removal", slot->name);
        return;
    }
    if (!machine_wait(silent, &watch, TIMEOUT_MS))
        MACHINE_REPORT(*failures, "%s still answers with ID 0x%08" PRIx32 " 10 s after OSPM"
                       " ejected it", slot->name, ecam_id(&watch));
    if (has_status && slot_status(node, &status) && (status & (STA_PRESENT | STA_ENABLED)))
        MACHINE_REPORT(*failures, "_STA of %s returns 0x%lx after %s was ejected", path, status,
                       slot->name);
}

struct sun {
    unsigned long value;
    char path[128];
};

static void check_suns(unsigned *failures)
{
    static char bridges[MAX_BRIDGES][128];
    static struct sun suns[MAX_SUNS];
    size_t bridge_count = 0, count = 0;
    glob_t found;
    if (glob(ACPI_DEVICES "/PNP0A0[38]:*", 0, NULL, &found) == 0) {
        for (size_t i = 0; i < found.gl_pathc && bridge_count < MAX_BRIDGES; ++i) {
            char file[PATH_MAX];
            snprintf(file, sizeof(file), "%s/path", found.gl_pathv[i]);
            if (read_line(file, bridges[bridge_count], sizeof(bridges[0])))
                ++bridge_count;
        }
        globfree(&found);
    }
    DIR *dir = opendir(ACPI_DEVICES);
    for (struct dirent *entry; dir && (entry = readdir(dir)) && count < MAX_SUNS;) {
        char file[PATH_MAX];
        struct sun *sun = &suns[count];
        snprintf(file, sizeof(file), ACPI_DEVICES "/%s/sun", entry->d_name);
        if (entry->d_name[0] == '.' || !read_number(file, &sun->value))
            continue;
        snprintf(file, sizeof(file), ACPI_DEVICES "/%s/path", entry->d_name);
        if (!read_line(file, sun->path, sizeof(sun->path)))
            continue;
        for (size_t i = 0; i < bridge_count; ++i) {
            size_t length = strlen(bridges[i]);
            if (!strncmp(sun->path, bridges[i], length) && sun->path[length] == '.') {
                ++count;
                break;
            }
        }
    }
    if (dir)
        closedir(dir);
    printf(RIG_TAG "-note %zu PCI slot objects with _SUN below %zu host bridges\n", count,
           bridge_count);
    for (size_t i = 1; i < count; ++i)
        for (size_t j = 0; j < i; ++j)
            if (suns[i].value == suns[j].value) {
                MACHINE_REPORT(*failures, "_SUN %lu of %s repeats that of %s", suns[i].value,
                               suns[i].path, suns[j].path);
                break;
            }
}

static test_result_t acpi_hotplug(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE], value[256];
    unsigned failures = 0;
    check_suns(&failures);
    if (!machine_host_available()) {
        if (failures)
            return TEST_FAIL;
        TSKIP("the sidecar cannot add PCI devices on this VMM");
    }
    if (!machine_parameter("hotplug", value, sizeof(value)))
        TINFRA("the sidecar passed no machine.hotplug slots");
    struct slot slots[MAX_SLOTS];
    size_t slot_count = 0;
    for (char *entry = strtok(value, ","); entry; entry = strtok(NULL, ",")) {
        if (slot_count == MAX_SLOTS)
            TINFRA("machine.hotplug names more than %d slots", MAX_SLOTS);
        if (parse_slot(entry, &slots[slot_count++], error, sizeof(error)) < 0)
            TINFRA("%s", error);
    }
    struct machine_ecam regions[MAX_REGIONS];
    size_t region_count;
    if (machine_ecam_regions(regions, MAX_REGIONS, &region_count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int status = 0;
    for (size_t i = 0; status == 0 && i < region_count; ++i)
        status = machine_ecam_map(&regions[i], error, sizeof(error));
    for (size_t i = 0; status == 0 && i < slot_count; ++i) {
        struct watch watch = {.slot = &slots[i], .regions = regions,
                              .region_count = region_count};
        if (!silent(&watch)) {
            snprintf(error, sizeof(error), "slot %s is occupied before the host adds a device",
                     slots[i].name);
            status = -1;
        }
    }
    for (size_t i = 0; status == 0 && i < slot_count; ++i)
        check_slot(&slots[i], (unsigned)i, regions, region_count, &failures);
    for (size_t i = 0; i < region_count; ++i)
        machine_ecam_unmap(&regions[i]);
    if (status < 0)
        TINFRA("%s", error);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0039, acpi_hotplug, "ACPI hotplug adds and removes a device on every segment",
                      MACHINE_ACPI_6_6, "6.3.3");
