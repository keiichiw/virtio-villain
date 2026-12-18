/* SPDX-License-Identifier: Apache-2.0 */
/* Host checks for the machine guest helpers that need no device. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/pci.h"

static void write_file(const char *path, const char *text)
{
    FILE *stream = fopen(path, "w");
    assert(stream);
    fputs(text, stream);
    fclose(stream);
}

static void iomem_free_range(const char *path)
{
    char error[256];
    uint64_t address = 0;
    write_file(path,
               "00000000-0009ffff : System RAM\n"
               "c0000000-febfffff : PCI Bus 0000:00\n"
               "  c0000000-c00fffff : PCI Bus 0000:01\n"
               "    c0000000-c0003fff : 0000:01:00.0\n"
               "    c0010000-c0013fff : 0000:01:00.1\n"
               "      c0010000-c0010fff : child of a child\n"
               "  c1000000-c1003fff : 0000:00:02.0\n");
    /* The innermost window holds the BAR, and children push the range upward. */
    assert(machine_iomem_free(path, 0xc0000000, 0x4000, &address, error, sizeof(error)) == 0);
    assert(address == 0xc0004000);
    assert(machine_iomem_free(path, 0xc0000000, 0x10000, &address, error, sizeof(error)) == 0);
    assert(address == 0xc0020000);
    /* A range that only fits the outer window comes from the outer window. */
    assert(machine_iomem_free(path, 0xc1000000, 0x4000, &address, error, sizeof(error)) == 0);
    assert(address == 0xc0100000);
    assert(machine_iomem_free(path, 0xc0000000, 0x200000, &address, error, sizeof(error)) == 0);
    assert(address == 0xc0200000);
    /* Ranges outside any window and sizes other than powers of two fail. */
    assert(machine_iomem_free(path, 0x1000, 0x1000, &address, error, sizeof(error)) < 0);
    assert(machine_iomem_free(path, 0xc0000000, 0x3000, &address, error, sizeof(error)) < 0);
    assert(machine_iomem_ram_overlap(path, 0x9f000, 0xa0fff, error, sizeof(error)) == 1);
    assert(machine_iomem_ram_overlap(path, 0xc0000000, 0xc0000fff, error, sizeof(error)) == 0);
    write_file(path, "c0000000-c0003fff : PCI Bus 0000:00\n"
                     "  c0000000-c0003fff : 0000:00:01.0\n");
    assert(machine_iomem_free(path, 0xc0000000, 0x4000, &address, error, sizeof(error)) < 0);
}

static void ecam_addresses(void)
{
    const uintptr_t base = 0x10000000;
    struct machine_ecam region = {.base = 0, .segment = 1, .start_bus = 4, .end_bus = 5};
    region.mapping.base = (volatile void *)base;
    assert((uintptr_t)machine_ecam_config(&region, 4, 0, 0) == base);
    assert((uintptr_t)machine_ecam_config(&region, 5, 31, 7) ==
           base + PCI_ECAM_BUS_SIZE + (31u << 15) + (7u << 12));
    assert(!machine_ecam_config(&region, 3, 0, 0));
    assert(!machine_ecam_config(&region, 6, 0, 0));
    assert(!machine_ecam_config(&region, 4, 32, 0));
    assert(!machine_ecam_config(&region, 4, 0, 8));
}

int main(void)
{
    char path[] = "/tmp/machine-iomem-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    iomem_free_range(path);
    unlink(path);
    ecam_addresses();
    const uint8_t table[] = {1, 2, 3, 0xfa};
    assert(machine_acpi_sum(table, sizeof(table)) == 0);
    assert(machine_acpi_sum(table, 3) == 6);
    assert(machine_bar_count(0x80) == 6);
    assert(machine_bar_count(0x01) == 2);
    assert(machine_bar_count(0x02) == 0);
    puts("machine guest helper checks passed");
    return 0;
}
