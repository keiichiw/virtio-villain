/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include <endian.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <sys/io.h>
#endif
#include "machine/acpidbg.h"
#include "machine/fwcfg.h"
#include "machine/resource.h"
#include "rig/util.h"

#define PORT_SELECTOR 0x510
#define PORT_DATA 0x511
#define PORT_DMA 0x514
#define PORT_COUNT 12
#define MMIO_DATA 0
#define MMIO_SELECTOR 8
#define MMIO_DMA 16
#define MMIO_SIZE 24
#define MAX_FILES 4096
#define DMA_TIMEOUT_MS 1000

#if !defined(__x86_64__)
/* The MMIO range from _CRS of the QEMU0002 device. Return 1, 0 when absent and -1 on error. */
static int find_range(uint64_t *base, char *error, size_t error_size)
{
    char path[128] = "", method[160];
    FILE *stream = fopen("/sys/bus/acpi/devices/QEMU0002:00/path", "re");
    if (!stream)
        return 0;
    if (!fgets(path, sizeof(path), stream))
        path[0] = '\0';
    fclose(stream);
    path[strcspn(path, "\n")] = '\0';
    struct machine_acpidbg debugger;
    struct machine_acpi_value value;
    struct machine_resource resources[8];
    if (machine_acpidbg_open(&debugger, error, error_size) < 0)
        return -1;
    snprintf(method, sizeof(method), "%s._CRS", path);
    int count = machine_acpidbg_evaluate(&debugger, method, NULL, &value, error, error_size);
    if (count == 0) {
        count = value.buffer ? machine_resources_parse(value.buffer, value.length, resources, 8,
                                                       error, error_size) : 0;
        machine_acpi_value_release(&value);
    }
    machine_acpidbg_close(&debugger);
    if (count < 0)
        return -1;
    for (int i = 0; i < count; ++i)
        if (resources[i].kind == RESOURCE_MEMORY || resources[i].kind == RESOURCE_MEMORY32) {
            *base = resources[i].minimum;
            return 1;
        }
    return 0;
}
#endif

int machine_fwcfg_open(struct machine_fwcfg *device, char *error, size_t error_size)
{
    memset(device, 0, sizeof(*device));
#if defined(__x86_64__)
    device->base = PORT_SELECTOR;
    if (ioperm(PORT_SELECTOR, PORT_COUNT, 1) < 0) {
        snprintf(error, error_size, "cannot access the fw_cfg ports: %s", strerror(errno));
        return -1;
    }
#else
    int found = find_range(&device->base, error, error_size);
    if (found <= 0)
        return found;
    device->mmio = 1;
    if (rig_phys_map(&device->mapping, device->base, MMIO_SIZE) < 0) {
        snprintf(error, error_size, "cannot map fw_cfg at 0x%" PRIx64 ": %s", device->base,
                 strerror(errno));
        return -1;
    }
#endif
    char signature[4];
    machine_fwcfg_select(device, FWCFG_SIGNATURE);
    machine_fwcfg_read(device, signature, sizeof(signature));
    if (!memcmp(signature, "QEMU", 4))
        return 1;
    machine_fwcfg_close(device);
    return 0;
}

void machine_fwcfg_close(struct machine_fwcfg *device)
{
    if (device->mmio)
        rig_phys_unmap(&device->mapping);
    memset(device, 0, sizeof(*device));
}

void machine_fwcfg_select(const struct machine_fwcfg *device, uint16_t key)
{
#if defined(__x86_64__)
    if (!device->mmio) {
        outw(key, PORT_SELECTOR);
        return;
    }
#endif
    rig_mmio_write16((volatile uint8_t *)device->mapping.base + MMIO_SELECTOR, htobe16(key));
}

void machine_fwcfg_read(const struct machine_fwcfg *device, void *buffer, size_t size)
{
    uint8_t *bytes = buffer;
    for (size_t i = 0; i < size; ++i) {
#if defined(__x86_64__)
        if (!device->mmio) {
            bytes[i] = inb(PORT_DATA);
            continue;
        }
#endif
        bytes[i] = rig_mmio_read8((volatile uint8_t *)device->mapping.base + MMIO_DATA);
    }
}

void machine_fwcfg_write(const struct machine_fwcfg *device, uint8_t value)
{
#if defined(__x86_64__)
    if (!device->mmio) {
        outb(value, PORT_DATA);
        return;
    }
#endif
    rig_mmio_write8((volatile uint8_t *)device->mapping.base + MMIO_DATA, value);
}

uint32_t machine_fwcfg_id(const struct machine_fwcfg *device)
{
    uint32_t id;
    machine_fwcfg_select(device, FWCFG_ID);
    machine_fwcfg_read(device, &id, sizeof(id));
    return le32toh(id);
}

int machine_fwcfg_files(const struct machine_fwcfg *device, struct machine_fwcfg_file **files,
                        size_t *count, char *error, size_t error_size)
{
    uint32_t total;
    machine_fwcfg_select(device, FWCFG_FILE_DIR);
    machine_fwcfg_read(device, &total, sizeof(total));
    total = be32toh(total);
    if (total > MAX_FILES) {
        snprintf(error, error_size, "the fw_cfg directory announces %" PRIu32 " files", total);
        return -1;
    }
    struct machine_fwcfg_file *list = calloc(total ? total : 1, sizeof(*list));
    if (!list) {
        snprintf(error, error_size, "cannot allocate the fw_cfg directory");
        return -1;
    }
    for (uint32_t i = 0; i < total; ++i) {
        machine_fwcfg_read(device, &list[i].size, 4);
        machine_fwcfg_read(device, &list[i].select, 2);
        machine_fwcfg_read(device, &list[i].reserved, 2);
        machine_fwcfg_read(device, list[i].name, FWCFG_NAME_SIZE);
        list[i].size = be32toh(list[i].size);
        list[i].select = be16toh(list[i].select);
    }
    *files = list;
    *count = total;
    return 0;
}

const struct machine_fwcfg_file *machine_fwcfg_find(const struct machine_fwcfg_file *files,
                                                    size_t count, const char *name)
{
    for (size_t i = 0; i < count; ++i)
        if (!strcmp(files[i].name, name))
            return &files[i];
    return NULL;
}

uint64_t machine_fwcfg_dma_register(const struct machine_fwcfg *device)
{
#if defined(__x86_64__)
    if (!device->mmio) {
        uint32_t high = be32toh(inl(PORT_DMA));
        uint32_t low = be32toh(inl(PORT_DMA + 4));
        return (uint64_t)high << 32 | low;
    }
#endif
    volatile uint8_t *dma = (volatile uint8_t *)device->mapping.base + MMIO_DMA;
    uint32_t high = be32toh(rig_mmio_read32(dma)), low = be32toh(rig_mmio_read32(dma + 4));
    return (uint64_t)high << 32 | low;
}

static void write_half(const struct machine_fwcfg *device, unsigned offset, uint32_t value)
{
    __sync_synchronize();
#if defined(__x86_64__)
    if (!device->mmio) {
        outl(htobe32(value), (unsigned short)(PORT_DMA + offset));
        return;
    }
#endif
    rig_mmio_write32((volatile uint8_t *)device->mapping.base + MMIO_DMA + offset,
                     htobe32(value));
}

void machine_fwcfg_dma_high(const struct machine_fwcfg *device, uint32_t value)
{
    write_half(device, 0, value);
}

void machine_fwcfg_dma_low(const struct machine_fwcfg *device, uint32_t value)
{
    write_half(device, 4, value);
}

void machine_fwcfg_dma_start(const struct machine_fwcfg *device, uint64_t address)
{
    machine_fwcfg_dma_high(device, (uint32_t)(address >> 32));
    machine_fwcfg_dma_low(device, (uint32_t)address);
}

uint32_t machine_fwcfg_dma(const struct machine_fwcfg *device,
                           volatile struct machine_fwcfg_dma *access, uint32_t control,
                           uint32_t length, uint64_t address)
{
    access->control = htobe32(control);
    access->length = htobe32(length);
    access->address = htobe64(address);
    machine_fwcfg_dma_start(device, rig_virt_to_phys((void *)(uintptr_t)access));
    uint32_t result = be32toh(access->control);
    for (unsigned i = 0; (result & ~FWCFG_DMA_ERROR) && i < DMA_TIMEOUT_MS; ++i) {
        usleep(1000);
        result = be32toh(access->control);
    }
    return result;
}
