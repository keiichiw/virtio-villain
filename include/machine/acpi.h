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

/* ACPI 6.6 section 5.2.3.2 Generic Address Structure */
struct acpi_gas {
    uint8_t space;
    uint8_t bit_width;
    uint8_t bit_offset;
    uint8_t access_size;
    uint64_t address;
} __attribute__((packed));

/* ACPI 6.6 Table 5.10 Fixed ACPI Description Table Fixed Feature Flags */
#define ACPI_FADT_PWR_BUTTON (1u << 4)
#define ACPI_FADT_SLP_BUTTON (1u << 5)
#define ACPI_FADT_FIX_RTC (1u << 6)
#define ACPI_FADT_TMR_VAL_EXT (1u << 8)
#define ACPI_FADT_RESET_REG_SUP (1u << 10)
#define ACPI_FADT_HW_REDUCED_ACPI (1u << 20)

/* ACPI 6.6 Table 5.11 IA-PC Boot Architecture Flags */
#define ACPI_BOOT_8042 0x0002
#define ACPI_BOOT_NO_CMOS_RTC 0x0020
#define ACPI_BOOT_RESERVED 0xffc0

/* ACPI 6.6 Table 5.9 fields that tests use. Fields beyond the table length read zero. */
struct machine_fadt {
    uint32_t length, flags, firmware_ctrl, dsdt;
    uint64_t x_firmware_ctrl, x_dsdt;
    uint32_t pm1a_event, pm1a_control, pm_timer, gpe0, gpe1;
    uint8_t pm1_event_length, pm1_control_length, pm_timer_length, reset_value;
    uint8_t gpe0_length, gpe1_length, gpe1_base, century;
    uint16_t boot_flags;
    struct acpi_gas reset, x_pm1a_event, x_pm1a_control, x_pm_timer, sleep_control,
        sleep_status, x_gpe0, x_gpe1;
};

int machine_fadt_read(struct machine_fadt *fadt, char *error, size_t error_size);

/* ACPI 6.6 Table 4.19 Sleep Control Register */
#define ACPI_SLEEP_SLP_EN (1u << 5)

/* Write SLP_TYP type with SLP_EN to PM1a_CNT or to SLEEP_CONTROL_REG when HW-reduced. */
int machine_sleep_enter(const struct machine_fadt *fadt, unsigned type, char *error,
                        size_t error_size);
/*
 * Write RESET_VALUE to RESET_REG. Return 1 after the write, 0 when the FADT
 * describes no reset register and -1 on error.
 */
int machine_reset(const struct machine_fadt *fadt, char *error, size_t error_size);

struct machine_range {
    uint64_t start, end;
};

/*
 * Usable RAM from /sys/firmware/memmap, which keeps the map that firmware or
 * the VMM passed to the kernel, or from the System RAM resources of
 * /proc/iomem where that is missing. firmware tells which source was used.
 */
int machine_ram_ranges(struct machine_range *ranges, size_t max, size_t *count, int *firmware,
                       char *error, size_t error_size);
/* The X_ block when it holds an address, otherwise the System I/O block at legacy. */
struct acpi_gas machine_fadt_block(const struct acpi_gas *extended, uint32_t legacy);

#endif
