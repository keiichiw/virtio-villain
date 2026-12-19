/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0024: Expansion ROMs size correctly and decode only when enabled.
 *
 * PCIe Base 6.4 section 7.5.1.2.4 sizes an Expansion ROM like a 32 bit BAR
 * of at most 16 MiB. Bits 10:1 do not change through writes. A function
 * must claim accesses to its ROM only while both Memory Space Enable and
 * Expansion ROM Enable are set, and must allow any combination of byte
 * enables. PCI Firmware 3.3 section 5.1.1 starts each ROM image with the
 * signature 55h AAh. The ROM is placed in a free range of the window that
 * holds a 32 bit memory BAR of the same function. Type 1 functions keep
 * the register at 38h as section 7.5.1.3.12 defines. Functions without an
 * Expansion ROM are permitted to hardwire the register to 0.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/mmio.h"
#include "rig/pci.h"

#define ROM_LIMIT (16u << 20)
#define ROM_READ_ONLY 0xfeu
#define ROM_RESERVED 0x700u
#define WINDOW_LIMIT (UINT64_C(1) << 32)

struct rom {
    const char *name;
    int fd;
    unsigned offset;
    uint32_t original;
    uint16_t command;
};

static int rom_write(const struct rom *rom, uint32_t value, char *error, size_t error_size)
{
    return pci_cfg_write_checked(rom->fd, rom->offset, &value, sizeof(value), error, error_size);
}

static int command_write(const struct rom *rom, uint16_t value, char *error, size_t error_size)
{
    return pci_cfg_write_checked(rom->fd, PCI_COMMAND, &value, sizeof(value), error, error_size);
}

/* Write the ROM register with decode disabled, then set the Command register. */
static int program(const struct rom *rom, uint32_t value, uint16_t command, char *error,
                   size_t error_size)
{
    if (command_write(rom, rom->command & ~PCI_COMMAND_MEMORY, error, error_size) < 0 ||
        rom_write(rom, value, error, error_size) < 0)
        return -1;
    return command_write(rom, command, error, error_size);
}

/* An address below 4 GiB in the window of a 32 bit memory BAR, or 0. */
static int window_address(const struct rom *rom, const struct machine_function *function,
                          uint64_t *address, char *error, size_t error_size)
{
    *address = 0;
    for (unsigned index = 0; index < machine_bar_count(function->header_type); ++index) {
        struct machine_bar bar;
        if (machine_bar_read(rom->fd, index, &bar, error, error_size) < 0)
            return -1;
        if (!bar.io && !bar.is64 && bar.address) {
            *address = bar.address;
            return 0;
        }
        if (bar.is64)
            ++index;
    }
    return 0;
}

static void read_bytes(const volatile uint8_t *base, uint8_t *bytes, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        bytes[i] = rig_mmio_read8(base + i);
}

/* Return violations or -1. */
static int check_decode(const struct rom *rom, uint64_t target, uint32_t size, char *error,
                        size_t error_size)
{
    unsigned failures = 0;
    struct rig_phys_mapping mapping;
    if (rig_phys_map(&mapping, target, 16) < 0) {
        snprintf(error, error_size, "cannot map 0x%" PRIx64 ": %s", target, strerror(errno));
        return -1;
    }
    uint8_t enabled[16], disabled[16], unclaimed[16];
    uint16_t memory = rom->command | PCI_COMMAND_MEMORY;
    int status = program(rom, (uint32_t)target | PCI_ROM_ENABLE, memory, error, error_size);
    if (status == 0) {
        read_bytes(mapping.base, enabled, sizeof(enabled));
        if (enabled[0] != 0x55 || enabled[1] != 0xaa)
            MACHINE_REPORT(failures, "%s ROM of 0x%" PRIx32 " bytes at 0x%" PRIx64 " starts with"
                           " %02x %02x, not the signature 55h AAh", rom->name, size, target,
                           enabled[0], enabled[1]);
        for (unsigned offset = 0; offset < sizeof(enabled); offset += 4) {
            uint32_t dword = rig_mmio_read32(mapping.base + offset);
            uint16_t low = rig_mmio_read16(mapping.base + offset);
            uint16_t high = rig_mmio_read16(mapping.base + offset + 2);
            uint32_t expected;
            memcpy(&expected, enabled + offset, sizeof(expected));
            if (dword != expected || low != (uint16_t)expected || high != expected >> 16)
                MACHINE_REPORT(failures, "%s ROM offset %u reads 0x%08" PRIx32 " as a DWORD and"
                               " 0x%04x 0x%04x as words, bytes give 0x%08" PRIx32, rom->name,
                               offset, dword, low, high, expected);
        }
    }
    if (status == 0 && !failures) {
        status = program(rom, (uint32_t)target, memory, error, error_size);
        if (status == 0) {
            read_bytes(mapping.base, disabled, sizeof(disabled));
            if (!memcmp(disabled, enabled, sizeof(enabled)))
                MACHINE_REPORT(failures, "%s ROM still decodes at 0x%" PRIx64 " with Expansion"
                               " ROM Enable clear", rom->name, target);
            status = program(rom, (uint32_t)target | PCI_ROM_ENABLE,
                             rom->command & ~PCI_COMMAND_MEMORY, error, error_size);
        }
        if (status == 0) {
            read_bytes(mapping.base, unclaimed, sizeof(unclaimed));
            if (!memcmp(unclaimed, enabled, sizeof(enabled)))
                MACHINE_REPORT(failures, "%s ROM decodes at 0x%" PRIx64 " with Memory Space"
                               " Enable clear", rom->name, target);
        }
    }
    rig_phys_unmap(&mapping);
    return status < 0 ? -1 : (int)failures;
}

/* Return violations, -1 on errors and -2 for a function without a ROM. */
static int check_function(const struct machine_function *function, char *error,
                          size_t error_size)
{
    unsigned layout = function->header_type & PCI_HEADER_LAYOUT;
    if (layout > 1)
        return -2;
    struct rom rom = {
        .name = machine_pci_name(function),
        .offset = layout ? PCI_ROM_ADDRESS_TYPE1 : PCI_ROM_ADDRESS,
        .fd = pci_cfg_open(function->path),
    };
    if (rom.fd < 0) {
        snprintf(error, error_size, "cannot open %s/config", function->path);
        return -1;
    }
    unsigned failures = 0;
    uint32_t readback = 0;
    int status = pci_cfg_read_checked(rom.fd, rom.offset, &rom.original, sizeof(rom.original),
                                      error, error_size);
    if (status == 0)
        status = pci_cfg_read_checked(rom.fd, PCI_COMMAND, &rom.command, sizeof(rom.command),
                                      error, error_size);
    if (status == 0)
        status = program(&rom, ~PCI_ROM_ENABLE, rom.command & ~PCI_COMMAND_MEMORY, error,
                         error_size);
    if (status == 0)
        status = pci_cfg_read_checked(rom.fd, rom.offset, &readback, sizeof(readback), error,
                                      error_size);
    if (status == 0)
        status = program(&rom, rom.original, rom.command, error, error_size);
    uint32_t field = readback & PCI_ROM_ADDRESS_MASK, size = ~field + 1;
    if (status == 0) {
        if (readback & ROM_RESERVED)
            MACHINE_REPORT(failures, "%s ROM register reads 0x%08" PRIx32 " after writing all"
                           " ones, bits 10:8 are RsvdP", rom.name, readback);
        else if ((readback & ROM_READ_ONLY) != (rom.original & ROM_READ_ONLY))
            MACHINE_REPORT(failures, "%s ROM register bits 7:1 changed from 0x%02" PRIx32
                           " to 0x%02" PRIx32 " through a write", rom.name,
                           rom.original & ROM_READ_ONLY, readback & ROM_READ_ONLY);
        if (field && ((size & (size - 1)) || size > ROM_LIMIT))
            MACHINE_REPORT(failures, "%s ROM address field 0x%08" PRIx32 " does not describe a"
                           " power of two size up to 16 MiB", rom.name, field);
    }
    uint64_t inside = 0, target = 0;
    if (status == 0 && field && !failures) {
        status = window_address(&rom, function, &inside, error, error_size);
        if (status == 0 && !inside)
            inside = rom.original & PCI_ROM_ADDRESS_MASK;
        if (status == 0 && (!inside ||
                            machine_iomem_free("/proc/iomem", inside, size, &target, error,
                                               error_size) < 0 ||
                            target + size > WINDOW_LIMIT)) {
            printf(RIG_TAG "-note %s: no free 32 bit range holds its 0x%" PRIx32 " byte ROM\n",
                   rom.name, size);
            target = 0;
        }
        if (status == 0 && target) {
            int result = check_decode(&rom, target, size, error, error_size);
            if (result < 0)
                status = -1;
            else
                failures += (unsigned)result;
            char restore[128];
            if (program(&rom, rom.original, rom.command, restore, sizeof(restore)) < 0 &&
                status == 0) {
                snprintf(error, error_size, "%s", restore);
                status = -1;
            }
        }
    }
    close(rom.fd);
    if (status < 0)
        return -1;
    return field || failures ? (int)failures : -2;
}

static test_result_t expansion_rom(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_function *functions;
    size_t count, roms = 0;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status != -1 && i < count; ++i) {
        status = check_function(&functions[i], error, sizeof(error));
        if (status >= 0) {
            failures += (unsigned)status;
            ++roms;
        }
    }
    free(functions);
    if (status == -1)
        TINFRA("%s", error);
    if (!roms)
        TSKIP("no function implements an Expansion ROM");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0024, expansion_rom,
                      "Expansion ROMs size correctly and decode only while enabled",
                      MACHINE_PCIE_6_4, "7.5.1.2.4");
