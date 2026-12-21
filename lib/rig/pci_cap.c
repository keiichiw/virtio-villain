/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Generic PCI capability traversal and MSI-X register helpers shared
 * between guest sysfs PCI (lib/rig/pci.c) and userspace emulated PCI
 * (lib/virtio/oracle/pci_emu.c).
 */
#include "rig/mmio.h"
#include "rig/pci.h"
#include "rig/util.h"

#include <stdio.h>

volatile uint8_t *pci_msix_map_region(const char *slot, uint32_t location)
{
    unsigned bar = location & 7u;
    if (bar > 5)
        return NULL;
    volatile uint8_t *base = pci_map_bar(slot, bar);
    return base ? base + (location & ~7u) : NULL;
}

int pci_msix_vector_mask(volatile uint8_t *table, unsigned vector, int masked)
{
    volatile uint8_t *control = table + vector * 16 + 12;
    uint32_t value = rig_mmio_read32(control);
    rig_mmio_write32(control, masked ? value | 1u : value & ~1u);
    __sync_synchronize();
    return (rig_mmio_read32(control) & 1u) == !!masked ? 0 : -1;
}

int pci_msix_function_mask(int fd, uint8_t capability, int masked,
                           char *error, size_t error_size)
{
    uint16_t control, actual;
    if (pci_cfg_read_checked(fd, capability + 2, &control, sizeof(control),
                             error, error_size) < 0)
        return -1;
    control = masked ? control | 0x4000u : control & ~0x4000u;
    if (pci_cfg_write_checked(fd, capability + 2, &control, sizeof(control),
                              error, error_size) < 0 ||
        pci_cfg_read_checked(fd, capability + 2, &actual, sizeof(actual),
                             error, error_size) < 0)
        return -1;
    if (!(actual & 0x8000u) || !!(actual & 0x4000u) != !!masked) {
        snprintf(error, error_size,
                 "MSI-X function mask readback 0x%04x, expected mask %d and Enable",
                 actual, !!masked);
        return -1;
    }
    return 0;
}

uint32_t pci_msix_pending32(const volatile uint8_t *pba, unsigned word)
{
    return rig_mmio_read32(pba + word * sizeof(uint32_t));
}

uint8_t pci_find_capability(int fd, uint8_t id)
{
    struct pci_cap_iterator iterator = {0};
    uint8_t actual;
    char error[128];
    int pos;
    while ((pos = pci_cap_next(fd, &iterator, &actual, error, sizeof(error))) > 0) {
        if (actual == id)
            return pos;
    }
    if (pos < 0)
        fprintf(stderr, RIG_TAG "-pci-capability %s\n", error);
    return 0;
}

int pci_cap_next(int fd, struct pci_cap_iterator *iterator, uint8_t *id,
                 char *error, size_t error_size)
{
    if (!iterator->started) {
        uint16_t status;
        if (pci_cfg_read_checked(fd, PCI_STATUS, &status, sizeof(status),
                                 error, error_size) < 0)
            return -1;
        iterator->started = 1;
        if (!(status & 0x10))
            return 0;
        if (pci_cfg_read_checked(fd, PCI_CAP_PTR, &iterator->next, 1,
                                 error, error_size) < 0)
            return -1;
        iterator->next &= 0xfc;
    }
    uint8_t pos = iterator->next;
    if (!pos)
        return 0;
    if (pos < 0x40 || (iterator->visited & (UINT64_C(1) << (pos / 4)))) {
        snprintf(error, error_size, "invalid or cyclic capability pointer 0x%02x", pos);
        iterator->next = 0;
        return -1;
    }
    uint8_t header[2];
    if (pci_cfg_read_checked(fd, pos, header, sizeof(header), error, error_size) < 0)
        return -1;
    iterator->visited |= UINT64_C(1) << (pos / 4);
    iterator->next = header[PCI_CAP_LIST_NEXT] & 0xfc;
    *id = header[PCI_CAP_LIST_ID];
    return pos;
}
