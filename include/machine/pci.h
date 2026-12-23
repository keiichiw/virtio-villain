/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_PCI_H
#define MACHINE_PCI_H

#include <stddef.h>
#include <stdint.h>
#include "rig/mmio.h"

/* PCI Express Base 6.4 section 7.5.1 */
#define PCI_VENDOR_ID 0x00
#define PCI_DEVICE_ID 0x02
#define PCI_COMMAND 0x04
#define PCI_COMMAND_IO 0x0001
#define PCI_COMMAND_MEMORY 0x0002
#define PCI_COMMAND_INTX_DISABLE 0x0400
#define PCI_COMMAND_RESERVED 0xf800
#define PCI_REVISION_ID 0x08
#define PCI_CLASS_PROG 0x09
#define PCI_HEADER_TYPE 0x0e
#define PCI_HEADER_LAYOUT 0x7f
#define PCI_HEADER_MULTIFUNCTION 0x80
#define PCI_BASE_ADDRESS_0 0x10
#define PCI_SUBSYSTEM_VENDOR_ID 0x2c
#define PCI_SUBSYSTEM_ID 0x2e
#define PCI_ROM_ADDRESS 0x30
#define PCI_ROM_ADDRESS_TYPE1 0x38
#define PCI_ROM_ENABLE 0x00000001u
#define PCI_ROM_ADDRESS_MASK 0xfffff800u
#define PCI_INTERRUPT_LINE 0x3c
#define PCI_INTERRUPT_PIN 0x3d
#define PCI_STATUS_INTERRUPT 0x0008
#define PCI_STATUS_CAP_LIST 0x0010
#define PCI_STATUS_RSVDZ 0x0046
#define PCI_STATUS_RW1C 0xf900
#define PCI_CLASS_HOST_BRIDGE 0x0600
#define PCI_CAP_ID_EXP 0x10
#define PCI_EXT_CAP_OFFSET 0x100
#define PCI_ECAM_BUS_SIZE (UINT64_C(1) << 20)
#define PCI_ECAM_FUNCTION_SIZE 4096u

/* PCI-compatible Configuration Mechanism, PCIe Base 6.4 section 7.2.1 */
#define PCI_CONF1_ADDRESS_PORT 0xcf8
#define PCI_CONF1_DATA_PORT 0xcfc
#define PCI_CONF1_ENABLE 0x80000000u

struct machine_function {
    char path[64];
    unsigned domain, bus, device, function;
    uint8_t header_type;
    uint32_t class_code;
    int has_driver;
};

/* Functions that Linux enumerated, sorted by segment, bus, device and function. */
int machine_pci_functions(struct machine_function **functions, size_t *count,
                          char *error, size_t error_size);
const char *machine_pci_name(const struct machine_function *function);
unsigned machine_bar_count(uint8_t header_type);

struct machine_ecam {
    uint64_t base;
    uint16_t segment;
    uint8_t start_bus;
    uint8_t end_bus;
    struct rig_phys_mapping mapping;
};

/* Read the MCFG allocations that the OS uses. */
int machine_ecam_regions(struct machine_ecam *regions, size_t max, size_t *count,
                         char *error, size_t error_size);
/* Map the buses of one allocation. */
int machine_ecam_map(struct machine_ecam *region, char *error, size_t error_size);
void machine_ecam_unmap(struct machine_ecam *region);
volatile uint8_t *machine_ecam_config(const struct machine_ecam *region, unsigned bus,
                                      unsigned device, unsigned function);
/* Map the 4 KiB ECAM page of one function. */
int machine_ecam_function(const struct machine_function *function,
                          struct rig_phys_mapping *mapping, char *error, size_t error_size);
/* Return 1 when Interrupt Line at config holds a written value. The value is restored. */
int machine_ecam_line_writable(volatile uint8_t *config);

/* Return 1 and the offset of capability id, 0 when absent and -1 on error. */
int machine_pci_capability(int fd, uint8_t id, uint8_t *offset, char *error, size_t error_size);

/* CONFIG_ADDRESS value with the Enable bit for a register of a function. */
uint32_t machine_conf1_address(unsigned bus, unsigned device, unsigned function,
                               unsigned offset);
/*
 * Gain access to ports CF8h to CFFh. Return 1 when CONFIG_ADDRESS returns a
 * DWORD written to it, 0 when the mechanism is absent, as on architectures
 * without x86 I/O ports, and -1 on error.
 */
int machine_conf1_open(char *error, size_t error_size);
uint32_t machine_conf1_read32(uint32_t address);
void machine_conf1_write32(uint32_t address, uint32_t value);

/* Pin the calling thread to one CPU. */
int machine_pin_cpu(unsigned cpu, char *error, size_t error_size);

struct machine_bar {
    unsigned index;
    int io;
    int is64;
    uint32_t flags;
    uint64_t address;
};

/* Decode a BAR register without sizing it. */
int machine_bar_read(int fd, unsigned index, struct machine_bar *bar,
                     char *error, size_t error_size);
/* Write the register or register pair of bar without touching decode. */
int machine_bar_write(int fd, const struct machine_bar *bar, uint64_t address,
                      char *error, size_t error_size);
/* Program a new address with decode disabled, then restore the Command register. */
int machine_bar_move(int fd, struct machine_bar *bar, uint64_t address,
                     char *error, size_t error_size);
/* The same sequence through the ECAM page of the function, without the kernel. */
void machine_ecam_bar_move(volatile uint8_t *config, const struct machine_bar *bar,
                           uint64_t address);
/*
 * Size bar with decode disabled and restore its registers and the Command
 * register. readback holds the low and high register values read after
 * writing all ones. size is 0 for an unimplemented BAR.
 */
int machine_bar_size(int fd, const struct machine_bar *bar, uint32_t readback[2],
                     uint64_t *size, char *error, size_t error_size);
int machine_command_update(int fd, uint16_t clear, uint16_t set, uint16_t *previous,
                           char *error, size_t error_size);

/* BAR and offset of the MSI-X table. Return 1 when present, 0 when absent and -1 on error. */
int machine_msix_table(int fd, unsigned *bar, uint64_t *offset, char *error, size_t error_size);
/*
 * The range of BAR index from the sysfs resource file of function, which
 * also lists BARs that Linux could not assign. size is 0 when the BAR is
 * not implemented or is the upper half of a 64 bit BAR.
 */
int machine_bar_resource(const struct machine_function *function, unsigned index,
                         uint64_t *start, uint64_t *size, char *error, size_t error_size);
int machine_phys_read32(uint64_t address, uint32_t *value, char *error, size_t error_size);
int machine_phys_write32(uint64_t address, uint32_t value, char *error, size_t error_size);
/*
 * Access a DWORD that may not decode. Return 1 when the access completed, 0
 * when it raised a bus error, as ARM64 does for addresses that nothing
 * decodes, and -1 on error.
 */
int machine_phys_try_read32(uint64_t address, uint32_t *value, char *error, size_t error_size);
int machine_phys_try_write32(uint64_t address, uint32_t value, char *error, size_t error_size);

/*
 * A function without a driver whose MSI-X table lies in a memory BAR. The
 * Message Data register of table entry 0 shows whether the BAR decodes,
 * without any device protocol.
 */
struct machine_probe {
    struct machine_function function;
    int fd;
    struct machine_bar bar;
    uint64_t size;
    uint64_t table_offset;
};

int machine_probes(struct machine_probe **probes, size_t *count, char *error, size_t error_size);
void machine_probes_release(struct machine_probe *probes, size_t count);
/* Enable the function and its bridges, then set Memory Space Enable. */
int machine_probe_enable(struct machine_probe *probe, char *error, size_t error_size);
uint64_t machine_probe_register(const struct machine_probe *probe, uint64_t bar_address);
/* Write value through the probe register at bar_address and read the register back. */
int machine_probe_roundtrip(const struct machine_probe *probe, uint64_t bar_address,
                            uint32_t value, uint32_t *actual, char *error, size_t error_size);

/*
 * Find a size aligned free range inside the innermost PCI bus window of
 * iomem that contains [inside, inside + size). Return 0 or -1.
 */
int machine_iomem_free(const char *iomem, uint64_t inside, uint64_t size,
                       uint64_t *address, char *error, size_t error_size);
/* Return 1 when [start, end] overlaps System RAM, 0 when not and -1 on error. */
int machine_iomem_ram_overlap(const char *iomem, uint64_t start, uint64_t end,
                              char *error, size_t error_size);

/* Guest physical address width from CPUID, or 0 when unknown. */
unsigned machine_phys_bits(void);

#endif
