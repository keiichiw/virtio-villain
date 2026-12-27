/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_FWCFG_H
#define MACHINE_FWCFG_H

#include <stddef.h>
#include <stdint.h>
#include "rig/mmio.h"

/* QEMU docs/specs/fw_cfg.rst */
#define FWCFG_SIGNATURE 0x0000
#define FWCFG_ID 0x0001
#define FWCFG_FILE_DIR 0x0019
#define FWCFG_FILE_FIRST 0x0020
#define FWCFG_WRITE_MODE 0x4000
/* A generic key far above the items that a VMM provides */
#define FWCFG_UNKNOWN 0x3ff0
#define FWCFG_ID_TRADITIONAL 0x1u
#define FWCFG_ID_DMA 0x2u
#define FWCFG_DMA_SIGNATURE UINT64_C(0x51454d5520434647)
#define FWCFG_DMA_ERROR 0x01u
#define FWCFG_DMA_READ 0x02u
#define FWCFG_DMA_SKIP 0x04u
#define FWCFG_DMA_SELECT 0x08u
#define FWCFG_DMA_WRITE 0x10u
#define FWCFG_NAME_SIZE 56

/* The item that the fw_cfg sidecars add */
#define FWCFG_TEST_ITEM "opt/org.virt-villain/item"
#define FWCFG_TEST_TEXT "virt-villain fw_cfg item 0123456789"

struct machine_fwcfg {
    /* I/O ports at 510h on x86, else an MMIO range */
    int mmio;
    uint64_t base;
    struct rig_phys_mapping mapping;
};

struct machine_fwcfg_file {
    uint32_t size;
    uint16_t select, reserved;
    char name[FWCFG_NAME_SIZE + 1];
};

/* A FWCfgDmaAccess structure in guest memory. Every field is big endian. */
struct machine_fwcfg_dma {
    uint32_t control;
    uint32_t length;
    uint64_t address;
};

/* Return 1 when the signature item reads "QEMU", 0 when the device is absent and -1 on error. */
int machine_fwcfg_open(struct machine_fwcfg *device, char *error, size_t error_size);
void machine_fwcfg_close(struct machine_fwcfg *device);
void machine_fwcfg_select(const struct machine_fwcfg *device, uint16_t key);
/* Read the next bytes of the selected item through the data register. */
void machine_fwcfg_read(const struct machine_fwcfg *device, void *buffer, size_t size);
void machine_fwcfg_write(const struct machine_fwcfg *device, uint8_t value);
uint32_t machine_fwcfg_id(const struct machine_fwcfg *device);
/* Read the file directory. The caller frees it. */
int machine_fwcfg_files(const struct machine_fwcfg *device, struct machine_fwcfg_file **files,
                        size_t *count, char *error, size_t error_size);
const struct machine_fwcfg_file *machine_fwcfg_find(const struct machine_fwcfg_file *files,
                                                    size_t count, const char *name);
uint64_t machine_fwcfg_dma_register(const struct machine_fwcfg *device);
/* Write one half of the DMA address register. The low half starts the operation. */
void machine_fwcfg_dma_high(const struct machine_fwcfg *device, uint32_t value);
void machine_fwcfg_dma_low(const struct machine_fwcfg *device, uint32_t value);
/* Start the operation that the structure at a physical address describes. */
void machine_fwcfg_dma_start(const struct machine_fwcfg *device, uint64_t address);
/*
 * Fill access, start it and wait up to 1 s. access must lie in one page.
 * Return the final control field, which is 0 on success.
 */
uint32_t machine_fwcfg_dma(const struct machine_fwcfg *device,
                           volatile struct machine_fwcfg_dma *access, uint32_t control,
                           uint32_t length, uint64_t address);

#endif
