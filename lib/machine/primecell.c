/* SPDX-License-Identifier: Apache-2.0 */
/* Arm PrimeCell peripherals on virtual platforms. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "machine/device.h"
#include "machine/pci.h"
#include "machine/primecell.h"

#if defined(__aarch64__)
/* The legacy device windows of the QEMU virt machine and Cloud Hypervisor */
static const uint64_t candidates[] = {0x09000000, 0x09010000, 0x09020000, 0x09030000, 0x09040000};

/* Return 1 when a PrimeCell with part lies at address, 0 when not and -1 on error. */
static int identify(uint64_t address, unsigned part, uint32_t *id, char *error, size_t error_size)
{
    uint32_t cell = 0;
    *id = 0;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t low, high;
        int first = machine_phys_try_read32(address + PRIMECELL_PERIPHERAL_ID + 4 * i, &low,
                                            error, error_size);
        int second = machine_phys_try_read32(address + PRIMECELL_CELL_ID + 4 * i, &high, error,
                                             error_size);
        if (first <= 0 || second <= 0)
            return first < 0 || second < 0 ? -1 : 0;
        *id |= (low & 0xff) << (8 * i);
        cell |= (high & 0xff) << (8 * i);
    }
    return cell == PRIMECELL_CELL_VALUE && (*id & 0xfff) == part;
}

static int add(uint64_t address, unsigned part, uint64_t exclude,
               struct machine_primecell *cells, size_t *count, size_t max, char *error,
               size_t error_size)
{
    struct machine_primecell cell = {.address = address};
    for (size_t i = 0; i < *count; ++i)
        if (cells[i].address == address)
            return 0;
    if (!address || address == exclude || *count == max)
        return 0;
    int found = identify(address, part, &cell.id, error, error_size);
    if (found <= 0)
        return found;
    if (rig_phys_map(&cell.mapping, address, PRIMECELL_SIZE) < 0) {
        snprintf(error, error_size, "cannot map the peripheral at 0x%llx",
                 (unsigned long long)address);
        return -1;
    }
    cells[(*count)++] = cell;
    return 0;
}
#endif

int machine_primecell_find(unsigned part, const char *hid, uint64_t exclude,
                           struct machine_primecell *cells, size_t max, char *error,
                           size_t error_size)
{
#if defined(__aarch64__)
    struct machine_acpidbg debugger;
    struct machine_acpi_device *devices;
    size_t count = 0, total;
    if (machine_acpidbg_open(&debugger, error, error_size) < 0)
        return -1;
    int status = machine_acpi_devices(&debugger, &devices, &total, error, error_size);
    machine_acpidbg_close(&debugger);
    if (status < 0)
        return -1;
    for (size_t i = 0; status == 0 && i < total; ++i)
        for (int r = 0; status == 0 && machine_acpi_device_is(&devices[i], hid) &&
             r < devices[i].resource_count; ++r)
            if (devices[i].resources[r].kind == RESOURCE_MEMORY32 ||
                devices[i].resources[r].kind == RESOURCE_MEMORY)
                status = add(devices[i].resources[r].minimum, part, exclude, cells, &count, max,
                             error, error_size);
    free(devices);
    for (size_t i = 0; status == 0 && i < sizeof(candidates) / sizeof(candidates[0]); ++i)
        status = add(candidates[i], part, exclude, cells, &count, max, error, error_size);
    if (status < 0) {
        machine_primecell_release(cells, (int)count);
        return -1;
    }
    return (int)count;
#else
    (void)part;
    (void)hid;
    (void)exclude;
    (void)cells;
    (void)max;
    (void)error;
    (void)error_size;
    return 0;
#endif
}

void machine_primecell_release(struct machine_primecell *cells, int count)
{
    for (int i = 0; i < count; ++i)
        rig_phys_unmap(&cells[i].mapping);
}

uint32_t machine_primecell_read(const struct machine_primecell *cell, unsigned offset)
{
    return rig_mmio_read32(cell->mapping.base + offset);
}

void machine_primecell_write(const struct machine_primecell *cell, unsigned offset,
                             uint32_t value)
{
    rig_mmio_write32(cell->mapping.base + offset, value);
}

uint64_t machine_console_address(void)
{
    char name[32] = "", path[96];
    unsigned long long address = 0;
    FILE *stream = fopen("/sys/class/tty/console/active", "re");
    if (!stream)
        return 0;
    int found = fscanf(stream, "%31s", name) == 1;
    fclose(stream);
    snprintf(path, sizeof(path), "/sys/class/tty/%s/iomem_base", name);
    stream = found ? fopen(path, "re") : NULL;
    if (!stream)
        return 0;
    if (fscanf(stream, "%llx", &address) != 1)
        address = 0;
    fclose(stream);
    return address;
}

void machine_primecell_flood(const struct machine_primecell *cell, unsigned first,
                             unsigned last, unsigned skip, unsigned rounds, unsigned seed)
{
    static const uint32_t edges[] = {0, 1, 0x7fffffff, 0x80000000, 0xfffffffe, UINT32_MAX};
    for (unsigned i = 0; i < rounds; ++i) {
        unsigned size = 1u << (rand_r(&seed) & 3);
        unsigned offset = (first + (unsigned)rand_r(&seed) % (last - first)) & ~(size - 1);
        uint32_t value = rand_r(&seed) & 1 ? edges[(unsigned)rand_r(&seed) % 6]
                                           : (uint32_t)rand_r(&seed) << 1;
        volatile uint8_t *address = cell->mapping.base + offset;
        if (offset + size > skip && offset < skip + 4)
            continue;
        if (size == 1) {
            rig_mmio_write8(address, (uint8_t)value);
            (void)rig_mmio_read8(address);
        } else if (size == 2) {
            rig_mmio_write16(address, (uint16_t)value);
            (void)rig_mmio_read16(address);
        } else if (size == 4) {
            rig_mmio_write32(address, value);
            (void)rig_mmio_read32(address);
        } else {
            *(volatile uint64_t *)address = (uint64_t)value << 32 | value;
            (void)*(volatile uint64_t *)address;
        }
    }
}
