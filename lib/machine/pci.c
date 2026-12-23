/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <cpuid.h>
#include <sys/io.h>
#endif
#include "machine/acpi.h"
#include "machine/pci.h"
#include "rig/pci.h"

static int compare_functions(const void *a, const void *b)
{
    const struct machine_function *left = a, *right = b;
    const unsigned keys[][2] = {
        {left->domain, right->domain}, {left->bus, right->bus},
        {left->device, right->device}, {left->function, right->function},
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i)
        if (keys[i][0] != keys[i][1])
            return keys[i][0] < keys[i][1] ? -1 : 1;
    return 0;
}

int machine_pci_functions(struct machine_function **functions, size_t *count,
                          char *error, size_t error_size)
{
    DIR *directory = opendir("/sys/bus/pci/devices");
    if (!directory) {
        snprintf(error, error_size, "cannot open /sys/bus/pci/devices: %s", strerror(errno));
        return -1;
    }
    struct machine_function *list = NULL;
    size_t used = 0, capacity = 0;
    int status = 0;
    struct dirent *entry;
    while (status == 0 && (entry = readdir(directory))) {
        struct machine_function function = {0};
        char tail;
        if (sscanf(entry->d_name, "%x:%x:%x.%x%c", &function.domain, &function.bus,
                   &function.device, &function.function, &tail) != 4)
            continue;
        snprintf(function.path, sizeof(function.path), "/sys/bus/pci/devices/%.32s",
                 entry->d_name);
        uint8_t header[64];
        int fd = pci_cfg_open(function.path);
        if (fd < 0) {
            snprintf(error, error_size, "cannot open %s/config: %s", function.path,
                     strerror(errno));
            status = -1;
            break;
        }
        status = pci_cfg_read_checked(fd, 0, header, sizeof(header), error, error_size);
        close(fd);
        if (status < 0)
            break;
        function.header_type = header[PCI_HEADER_TYPE];
        function.class_code = header[PCI_CLASS_PROG] | header[PCI_CLASS_PROG + 1] << 8 |
                              (uint32_t)header[PCI_CLASS_PROG + 2] << 16;
        char driver[sizeof(function.path) + 8];
        snprintf(driver, sizeof(driver), "%s/driver", function.path);
        function.has_driver = access(driver, F_OK) == 0;
        if (used == capacity) {
            size_t grown_capacity = capacity ? capacity * 2 : 32;
            struct machine_function *grown = realloc(list, grown_capacity * sizeof(*list));
            if (!grown) {
                snprintf(error, error_size, "cannot allocate the PCI function list");
                status = -1;
                break;
            }
            list = grown;
            capacity = grown_capacity;
        }
        list[used++] = function;
    }
    closedir(directory);
    if (status < 0) {
        free(list);
        return -1;
    }
    if (used)
        qsort(list, used, sizeof(*list), compare_functions);
    *functions = list;
    *count = used;
    return 0;
}

const char *machine_pci_name(const struct machine_function *function)
{
    const char *slash = strrchr(function->path, '/');
    return slash ? slash + 1 : function->path;
}

unsigned machine_bar_count(uint8_t header_type)
{
    switch (header_type & PCI_HEADER_LAYOUT) {
    case 0:
        return 6;
    case 1:
        return 2;
    default:
        return 0;
    }
}

int machine_ecam_regions(struct machine_ecam *regions, size_t max, size_t *count,
                         char *error, size_t error_size)
{
    size_t size;
    uint8_t *mcfg = machine_acpi_sysfs_table("MCFG", &size, error, error_size);
    if (!mcfg)
        return -1;
    size_t entries = size >= ACPI_MCFG_ALLOCATIONS ?
                     (size - ACPI_MCFG_ALLOCATIONS) / sizeof(struct acpi_mcfg_allocation) : 0;
    int status = 0;
    if (size < ACPI_MCFG_ALLOCATIONS ||
        (size - ACPI_MCFG_ALLOCATIONS) % sizeof(struct acpi_mcfg_allocation) || !entries) {
        snprintf(error, error_size, "MCFG holds %zu bytes, not a header and whole allocations",
                 size);
        status = -1;
    } else if (entries > max) {
        snprintf(error, error_size, "MCFG has %zu allocations, more than %zu", entries, max);
        status = -1;
    }
    for (size_t i = 0; status == 0 && i < entries; ++i) {
        struct acpi_mcfg_allocation allocation;
        memcpy(&allocation, mcfg + ACPI_MCFG_ALLOCATIONS + i * sizeof(allocation),
               sizeof(allocation));
        uint64_t span = ((uint64_t)allocation.end_bus + 1) * PCI_ECAM_BUS_SIZE;
        if (allocation.start_bus > allocation.end_bus || allocation.base > UINT64_MAX - span) {
            snprintf(error, error_size,
                     "MCFG allocation %zu has base 0x%" PRIx64 " and buses %u to %u",
                     i, allocation.base, allocation.start_bus, allocation.end_bus);
            status = -1;
            break;
        }
        regions[i] = (struct machine_ecam){
            .base = allocation.base, .segment = allocation.segment,
            .start_bus = allocation.start_bus, .end_bus = allocation.end_bus,
        };
    }
    free(mcfg);
    if (status == 0)
        *count = entries;
    return status;
}

int machine_ecam_map(struct machine_ecam *region, char *error, size_t error_size)
{
    uint64_t start = region->base + region->start_bus * PCI_ECAM_BUS_SIZE;
    uint64_t length = ((uint64_t)region->end_bus - region->start_bus + 1) * PCI_ECAM_BUS_SIZE;
    if (rig_phys_map(&region->mapping, start, (size_t)length) < 0) {
        snprintf(error, error_size, "cannot map ECAM for segment %u at 0x%" PRIx64 ": %s",
                 region->segment, start, strerror(errno));
        return -1;
    }
    return 0;
}

void machine_ecam_unmap(struct machine_ecam *region)
{
    if (region->mapping.mapping)
        rig_phys_unmap(&region->mapping);
}

volatile uint8_t *machine_ecam_config(const struct machine_ecam *region, unsigned bus,
                                      unsigned device, unsigned function)
{
    if (!region->mapping.base || bus < region->start_bus || bus > region->end_bus ||
        device > 31 || function > 7)
        return NULL;
    uint64_t offset = (bus - region->start_bus) * PCI_ECAM_BUS_SIZE +
                      ((uint64_t)device << 15) + ((uint64_t)function << 12);
    return (volatile uint8_t *)region->mapping.base + offset;
}

int machine_ecam_function(const struct machine_function *function,
                          struct rig_phys_mapping *mapping, char *error, size_t error_size)
{
    struct machine_ecam regions[16];
    size_t count;
    if (machine_ecam_regions(regions, sizeof(regions) / sizeof(regions[0]), &count,
                             error, error_size) < 0)
        return -1;
    for (size_t i = 0; i < count; ++i) {
        if (regions[i].segment != function->domain || function->bus < regions[i].start_bus ||
            function->bus > regions[i].end_bus)
            continue;
        uint64_t address = regions[i].base + function->bus * PCI_ECAM_BUS_SIZE +
                           ((uint64_t)function->device << 15) +
                           ((uint64_t)function->function << 12);
        if (rig_phys_map(mapping, address, PCI_ECAM_FUNCTION_SIZE) < 0) {
            snprintf(error, error_size, "cannot map ECAM of %s at 0x%" PRIx64 ": %s",
                     machine_pci_name(function), address, strerror(errno));
            return -1;
        }
        return 0;
    }
    snprintf(error, error_size, "no MCFG allocation covers %s", machine_pci_name(function));
    return -1;
}

int machine_ecam_line_writable(volatile uint8_t *config)
{
    uint8_t saved = rig_mmio_read8(config + PCI_INTERRUPT_LINE);
    uint8_t probe = saved ^ 0x5a;
    rig_mmio_write8(config + PCI_INTERRUPT_LINE, probe);
    uint8_t actual = rig_mmio_read8(config + PCI_INTERRUPT_LINE);
    rig_mmio_write8(config + PCI_INTERRUPT_LINE, saved);
    return actual == probe;
}

int machine_pci_capability(int fd, uint8_t id, uint8_t *offset, char *error, size_t error_size)
{
    struct pci_cap_iterator iterator = {0};
    uint8_t found;
    int position;
    while ((position = pci_cap_next(fd, &iterator, &found, error, error_size)) > 0) {
        if (found == id) {
            *offset = (uint8_t)position;
            return 1;
        }
    }
    return position < 0 ? -1 : 0;
}

uint32_t machine_conf1_address(unsigned bus, unsigned device, unsigned function,
                               unsigned offset)
{
    return PCI_CONF1_ENABLE | (bus & 0xff) << 16 | (device & 0x1f) << 11 |
           (function & 7) << 8 | (offset & 0xfc);
}

int machine_conf1_open(char *error, size_t error_size)
{
#if defined(__x86_64__)
    if (ioperm(PCI_CONF1_ADDRESS_PORT, 8, 1) < 0) {
        snprintf(error, error_size, "cannot access ports CF8h to CFFh: %s", strerror(errno));
        return -1;
    }
    outl(PCI_CONF1_ENABLE, PCI_CONF1_ADDRESS_PORT);
    return inl(PCI_CONF1_ADDRESS_PORT) == PCI_CONF1_ENABLE;
#else
    (void)error;
    (void)error_size;
    return 0;
#endif
}

uint32_t machine_conf1_read32(uint32_t address)
{
#if defined(__x86_64__)
    outl(address, PCI_CONF1_ADDRESS_PORT);
    return inl(PCI_CONF1_DATA_PORT);
#else
    (void)address;
    return UINT32_MAX;
#endif
}

void machine_conf1_write32(uint32_t address, uint32_t value)
{
#if defined(__x86_64__)
    outl(address, PCI_CONF1_ADDRESS_PORT);
    outl(value, PCI_CONF1_DATA_PORT);
#else
    (void)address;
    (void)value;
#endif
}

int machine_pin_cpu(unsigned cpu, char *error, size_t error_size)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set) < 0) {
        snprintf(error, error_size, "cannot pin a thread to CPU %u: %s", cpu, strerror(errno));
        return -1;
    }
    return 0;
}

int machine_bar_read(int fd, unsigned index, struct machine_bar *bar,
                     char *error, size_t error_size)
{
    uint32_t low;
    if (index > 5 ||
        pci_cfg_read_checked(fd, PCI_BASE_ADDRESS_0 + 4 * index, &low, sizeof(low),
                             error, error_size) < 0) {
        if (index > 5)
            snprintf(error, error_size, "BAR index %u is out of range", index);
        return -1;
    }
    memset(bar, 0, sizeof(*bar));
    bar->index = index;
    if (low & 1) {
        bar->io = 1;
        bar->flags = low & 3;
        bar->address = low & ~UINT32_C(3);
        return 0;
    }
    bar->flags = low & 0xf;
    bar->address = low & ~UINT32_C(0xf);
    if (((low >> 1) & 3) != 2)
        return 0;
    uint32_t high;
    if (index == 5) {
        snprintf(error, error_size, "64 bit BAR %u has no upper register", index);
        return -1;
    }
    if (pci_cfg_read_checked(fd, PCI_BASE_ADDRESS_0 + 4 * (index + 1), &high, sizeof(high),
                             error, error_size) < 0)
        return -1;
    bar->is64 = 1;
    bar->address |= (uint64_t)high << 32;
    return 0;
}

int machine_bar_write(int fd, const struct machine_bar *bar, uint64_t address,
                      char *error, size_t error_size)
{
    uint32_t low = (uint32_t)address | bar->flags;
    if (pci_cfg_write_checked(fd, PCI_BASE_ADDRESS_0 + 4 * bar->index, &low, sizeof(low),
                              error, error_size) < 0)
        return -1;
    if (!bar->is64)
        return 0;
    uint32_t high = (uint32_t)(address >> 32);
    return pci_cfg_write_checked(fd, PCI_BASE_ADDRESS_0 + 4 * (bar->index + 1), &high,
                                 sizeof(high), error, error_size);
}

int machine_command_update(int fd, uint16_t clear, uint16_t set, uint16_t *previous,
                           char *error, size_t error_size)
{
    uint16_t command;
    if (pci_cfg_read_checked(fd, PCI_COMMAND, &command, sizeof(command), error, error_size) < 0)
        return -1;
    if (previous)
        *previous = command;
    command = (uint16_t)((command & ~clear) | set);
    return pci_cfg_write_checked(fd, PCI_COMMAND, &command, sizeof(command), error, error_size);
}

int machine_bar_move(int fd, struct machine_bar *bar, uint64_t address,
                     char *error, size_t error_size)
{
    uint16_t command;
    uint16_t decode = bar->io ? PCI_COMMAND_IO : PCI_COMMAND_MEMORY;
    if (machine_command_update(fd, decode, 0, &command, error, error_size) < 0)
        return -1;
    int status = machine_bar_write(fd, bar, address, error, error_size);
    char restore[128];
    if (pci_cfg_write_checked(fd, PCI_COMMAND, &command, sizeof(command),
                              restore, sizeof(restore)) < 0 && status == 0) {
        snprintf(error, error_size, "%s", restore);
        status = -1;
    }
    return status;
}

void machine_ecam_bar_move(volatile uint8_t *config, const struct machine_bar *bar,
                           uint64_t address)
{
    uint16_t command = rig_mmio_read16(config + PCI_COMMAND);
    uint16_t decode = bar->io ? PCI_COMMAND_IO : PCI_COMMAND_MEMORY;
    rig_mmio_write16(config + PCI_COMMAND, (uint16_t)(command & ~decode));
    rig_mmio_write32(config + PCI_BASE_ADDRESS_0 + 4 * bar->index,
                     (uint32_t)address | bar->flags);
    if (bar->is64)
        rig_mmio_write32(config + PCI_BASE_ADDRESS_0 + 4 * (bar->index + 1),
                         (uint32_t)(address >> 32));
    rig_mmio_write16(config + PCI_COMMAND, command);
}

int machine_bar_size(int fd, const struct machine_bar *bar, uint32_t readback[2],
                     uint64_t *size, char *error, size_t error_size)
{
    uint16_t command;
    if (machine_command_update(fd, PCI_COMMAND_IO | PCI_COMMAND_MEMORY, 0, &command,
                               error, error_size) < 0)
        return -1;
    unsigned registers = bar->is64 ? 2 : 1;
    uint32_t original[2] = {0, 0}, ones = UINT32_MAX;
    readback[0] = readback[1] = 0;
    int status = 0;
    for (unsigned i = 0; status == 0 && i < registers; ++i)
        status = pci_cfg_read_checked(fd, PCI_BASE_ADDRESS_0 + 4 * (bar->index + i),
                                      &original[i], sizeof(original[i]), error, error_size);
    for (unsigned i = 0; status == 0 && i < registers; ++i)
        status = pci_cfg_write_checked(fd, PCI_BASE_ADDRESS_0 + 4 * (bar->index + i),
                                       &ones, sizeof(ones), error, error_size);
    for (unsigned i = 0; status == 0 && i < registers; ++i)
        status = pci_cfg_read_checked(fd, PCI_BASE_ADDRESS_0 + 4 * (bar->index + i),
                                      &readback[i], sizeof(readback[i]), error, error_size);
    char restore[128];
    for (unsigned i = 0; i < registers; ++i)
        if (pci_cfg_write_checked(fd, PCI_BASE_ADDRESS_0 + 4 * (bar->index + i), &original[i],
                                  sizeof(original[i]), restore, sizeof(restore)) < 0 &&
            status == 0) {
            snprintf(error, error_size, "%s", restore);
            status = -1;
        }
    if (pci_cfg_write_checked(fd, PCI_COMMAND, &command, sizeof(command),
                              restore, sizeof(restore)) < 0 && status == 0) {
        snprintf(error, error_size, "%s", restore);
        status = -1;
    }
    if (status < 0)
        return -1;
    uint64_t mask;
    if (bar->io) {
        mask = readback[0] & ~UINT32_C(3);
        if (mask && !(mask & UINT32_C(0xffff0000)))
            mask |= UINT32_C(0xffff0000);
        mask |= UINT64_C(0xffffffff00000000);
    } else if (bar->is64) {
        mask = (uint64_t)readback[1] << 32 | (readback[0] & ~UINT32_C(0xf));
    } else {
        mask = readback[0] & ~UINT32_C(0xf);
        if (mask)
            mask |= UINT64_C(0xffffffff00000000);
    }
    *size = mask ? ~mask + 1 : 0;
    return 0;
}

int machine_msix_table(int fd, unsigned *bar, uint64_t *offset, char *error, size_t error_size)
{
    struct pci_cap_iterator iterator = {0};
    uint8_t id;
    int position;
    while ((position = pci_cap_next(fd, &iterator, &id, error, error_size)) > 0) {
        if (id != PCI_CAP_ID_MSIX)
            continue;
        uint32_t table;
        if (pci_cfg_read_checked(fd, (uint32_t)position + 4, &table, sizeof(table),
                                 error, error_size) < 0)
            return -1;
        *bar = table & 7;
        *offset = table & ~UINT32_C(7);
        if (*bar > 5) {
            snprintf(error, error_size, "MSI-X table BIR %u is reserved", *bar);
            return -1;
        }
        return 1;
    }
    return position < 0 ? -1 : 0;
}

int machine_bar_resource(const struct machine_function *function, unsigned index,
                         uint64_t *start, uint64_t *size, char *error, size_t error_size)
{
    char path[sizeof(function->path) + 16], line[160];
    snprintf(path, sizeof(path), "%s/resource", function->path);
    FILE *stream = fopen(path, "re");
    if (!stream) {
        snprintf(error, error_size, "cannot open %s: %s", path, strerror(errno));
        return -1;
    }
    int status = -1;
    for (unsigned i = 0; fgets(line, sizeof(line), stream); ++i) {
        if (i != index)
            continue;
        unsigned long long first, last, flags;
        if (sscanf(line, "%llx %llx %llx", &first, &last, &flags) == 3) {
            *start = first;
            *size = first || last ? last - first + 1 : 0;
            status = 0;
        }
        break;
    }
    fclose(stream);
    if (status < 0)
        snprintf(error, error_size, "%s has no line for BAR %u", path, index);
    return status;
}

int machine_phys_read32(uint64_t address, uint32_t *value, char *error, size_t error_size)
{
    struct rig_phys_mapping mapping;
    if (rig_phys_map(&mapping, address, sizeof(*value)) < 0) {
        snprintf(error, error_size, "cannot map 0x%" PRIx64 ": %s", address, strerror(errno));
        return -1;
    }
    *value = rig_mmio_read32(mapping.base);
    rig_phys_unmap(&mapping);
    return 0;
}

int machine_phys_write32(uint64_t address, uint32_t value, char *error, size_t error_size)
{
    struct rig_phys_mapping mapping;
    if (rig_phys_map(&mapping, address, sizeof(value)) < 0) {
        snprintf(error, error_size, "cannot map 0x%" PRIx64 ": %s", address, strerror(errno));
        return -1;
    }
    rig_mmio_write32(mapping.base, value);
    rig_phys_unmap(&mapping);
    return 0;
}

static __thread sigjmp_buf *bus_error_target;

static void on_bus_error(int signal)
{
    if (!bus_error_target) {
        struct sigaction action = {.sa_handler = SIG_DFL};
        sigaction(signal, &action, NULL);
        raise(signal);
        return;
    }
    siglongjmp(*bus_error_target, 1);
}

static int phys_try(uint64_t address, uint32_t *value, int write, char *error,
                    size_t error_size)
{
    static const struct sigaction action = {.sa_handler = on_bus_error};
    struct rig_phys_mapping mapping;
    if (sigaction(SIGBUS, &action, NULL) < 0) {
        snprintf(error, error_size, "cannot handle SIGBUS: %s", strerror(errno));
        return -1;
    }
    if (rig_phys_map(&mapping, address, sizeof(*value)) < 0) {
        snprintf(error, error_size, "cannot map 0x%" PRIx64 ": %s", address, strerror(errno));
        return -1;
    }
    sigjmp_buf target;
    volatile int completed = 0;
    if (!sigsetjmp(target, 1)) {
        bus_error_target = &target;
        if (write)
            rig_mmio_write32(mapping.base, *value);
        else
            *value = rig_mmio_read32(mapping.base);
        completed = 1;
    }
    bus_error_target = NULL;
    rig_phys_unmap(&mapping);
    return completed;
}

int machine_phys_try_read32(uint64_t address, uint32_t *value, char *error, size_t error_size)
{
    return phys_try(address, value, 0, error, error_size);
}

int machine_phys_try_write32(uint64_t address, uint32_t value, char *error, size_t error_size)
{
    return phys_try(address, &value, 1, error, error_size);
}

void machine_probes_release(struct machine_probe *probes, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        if (probes[i].fd >= 0)
            close(probes[i].fd);
    free(probes);
}

int machine_probes(struct machine_probe **probes, size_t *count, char *error, size_t error_size)
{
    struct machine_function *functions;
    size_t total;
    if (machine_pci_functions(&functions, &total, error, error_size) < 0)
        return -1;
    struct machine_probe *list = total ? calloc(total, sizeof(*list)) : NULL;
    size_t used = 0;
    int status = total && !list ? -1 : 0;
    if (status < 0)
        snprintf(error, error_size, "cannot allocate the probe list");
    for (size_t i = 0; status == 0 && i < total; ++i) {
        const struct machine_function *function = &functions[i];
        if ((function->header_type & PCI_HEADER_LAYOUT) || function->has_driver ||
            function->class_code >> 8 == PCI_CLASS_HOST_BRIDGE)
            continue;
        struct machine_probe *probe = &list[used];
        probe->function = *function;
        probe->fd = pci_cfg_open(function->path);
        if (probe->fd < 0) {
            snprintf(error, error_size, "cannot open %s/config: %s", function->path,
                     strerror(errno));
            status = -1;
            break;
        }
        unsigned bar;
        uint32_t readback[2];
        int found = machine_msix_table(probe->fd, &bar, &probe->table_offset,
                                       error, error_size);
        if (found == 1)
            found = machine_bar_read(probe->fd, bar, &probe->bar, error, error_size) < 0 ? -1 :
                    !probe->bar.io && probe->bar.address;
        if (found == 1)
            found = machine_bar_size(probe->fd, &probe->bar, readback, &probe->size,
                                     error, error_size) < 0 ? -1 :
                    probe->size > probe->table_offset + 16;
        if (found < 0) {
            status = -1;
            break;
        }
        if (found)
            ++used;
        else
            close(probe->fd);
    }
    free(functions);
    if (status < 0) {
        machine_probes_release(list, used + (list && used < total && list[used].fd >= 0));
        return -1;
    }
    *probes = list;
    *count = used;
    return 0;
}

int machine_probe_enable(struct machine_probe *probe, char *error, size_t error_size)
{
    pci_enable(probe->function.path);
    uint16_t command;
    if (machine_command_update(probe->fd, 0, PCI_COMMAND_MEMORY, NULL, error, error_size) < 0 ||
        pci_cfg_read_checked(probe->fd, PCI_COMMAND, &command, sizeof(command),
                             error, error_size) < 0)
        return -1;
    if (!(command & PCI_COMMAND_MEMORY)) {
        snprintf(error, error_size, "%s: Memory Space Enable does not stay set, Command 0x%04x",
                 machine_pci_name(&probe->function), command);
        return -1;
    }
    return 0;
}

uint64_t machine_probe_register(const struct machine_probe *probe, uint64_t bar_address)
{
    return bar_address + probe->table_offset + 8;
}

int machine_probe_roundtrip(const struct machine_probe *probe, uint64_t bar_address,
                            uint32_t value, uint32_t *actual, char *error, size_t error_size)
{
    uint64_t address = machine_probe_register(probe, bar_address);
    if (machine_phys_write32(address, value, error, error_size) < 0)
        return -1;
    return machine_phys_read32(address, actual, error, error_size);
}

struct iomem_entry {
    uint64_t start, end;
    unsigned depth;
    char name[64];
};

static int iomem_read(const char *path, struct iomem_entry **entries, size_t *count,
                      char *error, size_t error_size)
{
    FILE *stream = fopen(path, "re");
    if (!stream) {
        snprintf(error, error_size, "cannot open %s: %s", path, strerror(errno));
        return -1;
    }
    struct iomem_entry *list = NULL;
    size_t used = 0, capacity = 0;
    char line[256];
    while (fgets(line, sizeof(line), stream)) {
        size_t indent = strspn(line, " ");
        unsigned long long start, end;
        int name = 0;
        if (sscanf(line + indent, "%llx-%llx : %n", &start, &end, &name) != 2 || !name ||
            start > end)
            continue;
        if (used == capacity) {
            size_t grown_capacity = capacity ? capacity * 2 : 64;
            struct iomem_entry *grown = realloc(list, grown_capacity * sizeof(*list));
            if (!grown) {
                snprintf(error, error_size, "cannot allocate the %s entries", path);
                free(list);
                fclose(stream);
                return -1;
            }
            list = grown;
            capacity = grown_capacity;
        }
        struct iomem_entry *entry = &list[used++];
        const char *text = line + indent + name;
        size_t length = strcspn(text, "\n");
        if (length >= sizeof(entry->name))
            length = sizeof(entry->name) - 1;
        entry->start = start;
        entry->end = end;
        entry->depth = (unsigned)(indent / 2);
        memcpy(entry->name, text, length);
        entry->name[length] = '\0';
    }
    fclose(stream);
    *entries = list;
    *count = used;
    return 0;
}

static int align_up(uint64_t value, uint64_t alignment, uint64_t *aligned)
{
    if (value > UINT64_MAX - (alignment - 1))
        return -1;
    *aligned = (value + alignment - 1) & ~(alignment - 1);
    return 0;
}

int machine_iomem_free(const char *iomem, uint64_t inside, uint64_t size,
                       uint64_t *address, char *error, size_t error_size)
{
    if (!size || (size & (size - 1)) || inside > UINT64_MAX - (size - 1)) {
        snprintf(error, error_size, "invalid range 0x%" PRIx64 " size 0x%" PRIx64, inside, size);
        return -1;
    }
    struct iomem_entry *entries;
    size_t count;
    if (iomem_read(iomem, &entries, &count, error, error_size) < 0)
        return -1;
    size_t window = count;
    for (size_t i = 0; i < count; ++i) {
        if (!strncmp(entries[i].name, "PCI Bus ", 8) && entries[i].start <= inside &&
            inside + (size - 1) <= entries[i].end &&
            (window == count || entries[i].depth > entries[window].depth))
            window = i;
    }
    if (window == count) {
        snprintf(error, error_size, "no PCI bus window in %s holds 0x%" PRIx64, iomem, inside);
        free(entries);
        return -1;
    }
    const struct iomem_entry *bus = &entries[window];
    uint64_t candidate;
    int status = align_up(bus->start, size, &candidate);
    for (int moved = 1; status == 0 && moved;) {
        moved = 0;
        if (bus->end - bus->start < size - 1 || candidate > bus->end - (size - 1)) {
            status = -1;
            break;
        }
        for (size_t i = window + 1; i < count && entries[i].depth > bus->depth; ++i) {
            if (entries[i].depth != bus->depth + 1 || entries[i].start > candidate + (size - 1) ||
                entries[i].end < candidate)
                continue;
            if (entries[i].end == UINT64_MAX ||
                align_up(entries[i].end + 1, size, &candidate) < 0) {
                status = -1;
                break;
            }
            moved = 1;
        }
    }
    if (status < 0)
        snprintf(error, error_size, "no free 0x%" PRIx64 " byte range in %s", size, bus->name);
    else
        *address = candidate;
    free(entries);
    return status;
}

int machine_iomem_ram_overlap(const char *iomem, uint64_t start, uint64_t end,
                              char *error, size_t error_size)
{
    struct iomem_entry *entries;
    size_t count;
    if (iomem_read(iomem, &entries, &count, error, error_size) < 0)
        return -1;
    int overlap = 0;
    for (size_t i = 0; i < count && !overlap; ++i)
        overlap = !entries[i].depth && !strcmp(entries[i].name, "System RAM") &&
                  entries[i].start <= end && start <= entries[i].end;
    free(entries);
    return overlap;
}

unsigned machine_phys_bits(void)
{
#if defined(__x86_64__)
    unsigned eax, ebx, ecx, edx;
    if (!__get_cpuid(0x80000008, &eax, &ebx, &ecx, &edx))
        return 0;
    return eax & 0xff;
#else
    return 0;
#endif
}
