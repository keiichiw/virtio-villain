/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0021: BAR sizing reports power of two sizes.
 *
 * PCIe Base 6.4 section 7.5.1.2.1: software writes all ones to a BAR and
 * reads back the writable address bits. The type bits are read only, the
 * writable bits form a contiguous mask whose size is a power of two and a
 * 64 bit BAR combines two registers. An unimplemented BAR reads as zero.
 * Sizing runs with decode disabled and restores every register.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/pci.h"

static int check_bar(int fd, const char *name, const struct machine_bar *bar,
                     char *error, size_t error_size)
{
    uint32_t readback[2];
    uint64_t size;
    unsigned failures = 0;
    if (machine_bar_size(fd, bar, readback, &size, error, error_size) < 0)
        return -1;
    struct machine_bar after;
    if (machine_bar_read(fd, bar->index, &after, error, error_size) < 0)
        return -1;
    if (after.address != bar->address || after.flags != bar->flags)
        MACHINE_REPORT(failures, "%s BAR %u reads 0x%" PRIx64 " after sizing, expected 0x%" PRIx64,
                       name, bar->index, after.address | after.flags, bar->address | bar->flags);
    uint32_t type_mask = bar->io ? 0x1 : 0xf;
    if (!readback[0] && !readback[1]) {
        if (bar->address || bar->flags)
            MACHINE_REPORT(failures, "%s BAR %u holds 0x%" PRIx64 " but reads 0 after writing ones",
                           name, bar->index, bar->address | bar->flags);
        return (int)failures;
    }
    if ((readback[0] & type_mask) != (bar->flags & type_mask))
        MACHINE_REPORT(failures, "%s BAR %u type bits changed from 0x%x to 0x%x while sizing",
                       name, bar->index, bar->flags & type_mask, readback[0] & type_mask);
    if (bar->io && readback[0] & 0x2)
        MACHINE_REPORT(failures, "%s I/O BAR %u sets reserved bit 1", name, bar->index);
    if (!size || size & (size - 1))
        MACHINE_REPORT(failures, "%s BAR %u readback 0x%08" PRIx32 ":%08" PRIx32
                       " is not a contiguous power of two mask", name, bar->index,
                       readback[1], readback[0]);
    return (int)failures;
}

static int check_function(const struct machine_function *function, char *error, size_t error_size)
{
    const char *name = machine_pci_name(function);
    int fd = pci_cfg_open(function->path);
    if (fd < 0) {
        snprintf(error, error_size, "cannot open %s configuration space", name);
        return -1;
    }
    unsigned failures = 0;
    int status = 0;
    unsigned count = machine_bar_count(function->header_type);
    for (unsigned index = 0; status >= 0 && index < count; ++index) {
        uint32_t low;
        struct machine_bar bar;
        status = pci_cfg_read_checked(fd, PCI_BASE_ADDRESS_0 + 4 * index, &low, sizeof(low),
                                      error, error_size);
        if (status < 0)
            break;
        if (!(low & 1) && ((low >> 1) & 3) == 2 && index + 1 == count) {
            MACHINE_REPORT(failures, "%s BAR %u is 64 bit without an upper register",
                           name, index);
            break;
        }
        if ((status = machine_bar_read(fd, index, &bar, error, error_size)) < 0)
            break;
        if ((status = check_bar(fd, name, &bar, error, error_size)) > 0)
            failures += (unsigned)status;
        index += bar.is64;
    }
    close(fd);
    return status < 0 ? -1 : (int)failures;
}

static test_result_t bar_sizing(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_function *functions;
    size_t count;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status >= 0 && i < count; ++i)
        if ((status = check_function(&functions[i], error, sizeof(error))) > 0)
            failures += (unsigned)status;
    free(functions);
    if (status < 0)
        TINFRA("%s", error);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0021, bar_sizing, "BAR sizing returns read only type bits and power of two sizes",
                      MACHINE_PCIE_6_4, "7.5.1.2.1");
