/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_ACPI_H
#define MACHINE_ACPI_H

#include <stddef.h>
#include <stdint.h>

/* ACPI 6.6 Table 5.3 */
struct acpi_rsdp {
    char signature[8];
    uint8_t checksum;
    char oem_id[6];
    uint8_t revision;
    uint32_t rsdt_address;
    uint32_t length;
    uint64_t xsdt_address;
    uint8_t extended_checksum;
    uint8_t reserved[3];
} __attribute__((packed));

/* ACPI 6.6 Table 5.4 */
struct acpi_header {
    char signature[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oem_id[6];
    char oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed));

/* PCI Firmware 3.3 Table 4-3 */
struct acpi_mcfg_allocation {
    uint64_t base;
    uint16_t segment;
    uint8_t start_bus;
    uint8_t end_bus;
    uint32_t reserved;
} __attribute__((packed));

#define ACPI_RSDP_V1_LENGTH 20
#define ACPI_MCFG_ALLOCATIONS 44
#define ACPI_MADT_ENTRIES 44
#define ACPI_MADT_IO_APIC 1
#define ACPI_MADT_LOCAL_APIC_OVERRIDE 5
/* Upper bound for one table copy. The largest tables are DSDTs of a few MiB. */
#define ACPI_TABLE_LIMIT (16u << 20)

uint8_t machine_acpi_sum(const void *data, size_t size);
int machine_phys_read(uint64_t address, void *buffer, size_t size,
                      char *error, size_t error_size);
/* Find the RSDP through the EFI system table or the kernel boot log. */
int machine_acpi_rsdp_address(uint64_t *address, char *error, size_t error_size);
/* Copy the table at address. The caller frees the result. */
void *machine_acpi_read_table(uint64_t address, char *error, size_t error_size);
/* Copy the OS view of the first table with signature. The caller frees the result. */
void *machine_acpi_sysfs_table(const char *signature, size_t *size,
                               char *error, size_t error_size);

struct machine_madt_addresses {
    uint64_t local_apic;
    uint64_t io_apic[8];
    size_t io_apics;
};

int machine_madt_addresses(struct machine_madt_addresses *addresses,
                           char *error, size_t error_size);

#endif
