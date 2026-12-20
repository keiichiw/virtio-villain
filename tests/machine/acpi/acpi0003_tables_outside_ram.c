/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0003: No ACPI table sits in memory that the address map reports as RAM.
 *
 * ACPI 6.6 section 16.3.2 places the ACPI tables in ACPI Reclaim Memory,
 * which the OS may reuse only after it read them, and section 5.2.10 forbids
 * reporting the memory of the FACS as AddressRangeMemory, which Table 15.1
 * defines as RAM that the OS may use. The test collects the RSDP, the RSDT,
 * the XSDT, every table they reference, the DSDT and the FACS, and no byte
 * of them may fall in a range that the firmware memory map reports as
 * usable RAM. The map comes from /sys/firmware/memmap, which keeps the map
 * that firmware or the VMM passed to the kernel, or from the System RAM
 * resources of /proc/iomem where that is missing.
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/guest.h"

#define MAX_RANGES 256
#define MAX_TABLES 128

struct range {
    uint64_t start, end;
    char name[16];
};

struct ranges {
    struct range items[MAX_TABLES];
    size_t count;
};

static void add(struct ranges *tables, const char *name, uint64_t start, uint64_t length)
{
    if (!length || tables->count >= MAX_TABLES)
        return;
    struct range *range = &tables->items[tables->count++];
    *range = (struct range){start, start + length - 1, ""};
    snprintf(range->name, sizeof(range->name), "%s", name);
}

static int add_table(struct ranges *tables, uint64_t address, struct acpi_header *header,
                     char *error, size_t error_size)
{
    if (machine_phys_read(address, header, sizeof(*header), error, error_size) < 0)
        return -1;
    char name[5];
    memcpy(name, header->signature, 4);
    name[4] = '\0';
    add(tables, name, address, header->length);
    return 0;
}

static int add_root(struct ranges *tables, uint64_t address, size_t entry_size, char *error,
                    size_t error_size)
{
    struct acpi_header *root = machine_acpi_read_table(address, error, error_size);
    if (!root)
        return -1;
    add(tables, entry_size == 4 ? "RSDT" : "XSDT", address, root->length);
    size_t entries = (root->length - sizeof(*root)) / entry_size;
    int status = 0;
    for (size_t i = 0; status == 0 && i < entries; ++i) {
        uint64_t entry = 0;
        struct acpi_header header;
        memcpy(&entry, (const uint8_t *)root + sizeof(*root) + i * entry_size, entry_size);
        if (entry)
            status = add_table(tables, entry, &header, error, error_size);
    }
    free(root);
    return status;
}

static int collect(struct ranges *tables, char *error, size_t error_size)
{
    uint64_t address;
    struct acpi_rsdp rsdp;
    struct machine_fadt fadt;
    if (machine_acpi_rsdp_address(&address, error, error_size) < 0 ||
        machine_phys_read(address, &rsdp, sizeof(rsdp), error, error_size) < 0 ||
        machine_fadt_read(&fadt, error, error_size) < 0)
        return -1;
    add(tables, "RSDP", address, rsdp.revision >= 2 ? rsdp.length : ACPI_RSDP_V1_LENGTH);
    if (rsdp.rsdt_address && add_root(tables, rsdp.rsdt_address, 4, error, error_size) < 0)
        return -1;
    if (rsdp.revision >= 2 && rsdp.xsdt_address &&
        add_root(tables, rsdp.xsdt_address, 8, error, error_size) < 0)
        return -1;
    struct acpi_header header;
    uint64_t dsdt = fadt.x_dsdt ? fadt.x_dsdt : fadt.dsdt;
    if (dsdt && add_table(tables, dsdt, &header, error, error_size) < 0)
        return -1;
    uint64_t facs = fadt.x_firmware_ctrl ? fadt.x_firmware_ctrl : fadt.firmware_ctrl;
    if (facs && add_table(tables, facs, &header, error, error_size) < 0)
        return -1;
    return 0;
}

static test_result_t tables_outside_ram(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    static struct ranges tables;
    static struct machine_range ram[MAX_RANGES];
    size_t ram_count;
    int firmware;
    if (machine_ram_ranges(ram, MAX_RANGES, &ram_count, &firmware, error, sizeof(error)) < 0 ||
        collect(&tables, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (!ram_count)
        TINFRA("the memory map reports no usable RAM");
    printf(RIG_TAG "-note %zu tables against %zu RAM ranges from %s\n", tables.count, ram_count,
           firmware ? "/sys/firmware/memmap" : "/proc/iomem");
    unsigned failures = 0;
    for (size_t t = 0; t < tables.count; ++t)
        for (size_t r = 0; r < ram_count; ++r)
            if (tables.items[t].start <= ram[r].end && ram[r].start <= tables.items[t].end)
                MACHINE_REPORT(failures, "%s at 0x%" PRIx64 "-0x%" PRIx64 " overlaps usable RAM"
                               " 0x%" PRIx64 "-0x%" PRIx64, tables.items[t].name,
                               tables.items[t].start, tables.items[t].end, ram[r].start,
                               ram[r].end);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0003, tables_outside_ram,
                      "ACPI tables do not sit in memory that the address map reports as RAM",
                      MACHINE_ACPI_6_6, "16.3.2");
