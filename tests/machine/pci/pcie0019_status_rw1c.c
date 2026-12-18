/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0019: Status error bits are RW1C and the capability bits agree.
 *
 * PCIe Base 6.4 section 7.4 Table 7-2: writing 1 clears an RW1C bit,
 * writing 0 has no effect, RO bits cannot be altered and RsvdZ bits read
 * as zero. Section 7.5.1.1.4 defines Status bits 8 and 15:11 as RW1C, bits
 * 0, 3, 4, 5, 7 and 10:9 as RO and bits 2:1 and 6 as RsvdZ. Interrupt
 * Status reflects a changing state and is not compared. Section 7.5.1.1.11
 * places the first capability at or above 40h when Capabilities List is set.
 */
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/pci.h"

#define STATUS_STABLE_RO 0x06b1

static int check_status(int fd, const char *name, char *error, size_t error_size)
{
    uint16_t before, after_zero, after_ones;
    const uint16_t zero = 0, ones = (uint16_t)~PCI_STATUS_RSVDZ;
    if (pci_cfg_read_checked(fd, PCI_STATUS, &before, sizeof(before), error, error_size) < 0 ||
        pci_cfg_write_checked(fd, PCI_STATUS, &zero, sizeof(zero), error, error_size) < 0 ||
        pci_cfg_read_checked(fd, PCI_STATUS, &after_zero, sizeof(after_zero),
                             error, error_size) < 0 ||
        pci_cfg_write_checked(fd, PCI_STATUS, &ones, sizeof(ones), error, error_size) < 0 ||
        pci_cfg_read_checked(fd, PCI_STATUS, &after_ones, sizeof(after_ones),
                             error, error_size) < 0)
        return -1;
    unsigned failures = 0;
    if ((before | after_zero | after_ones) & PCI_STATUS_RSVDZ)
        MACHINE_REPORT(failures, "%s Status sets RsvdZ bits: 0x%04x, 0x%04x after 0, 0x%04x after 1s",
                       name, before, after_zero, after_ones);
    if ((after_zero ^ before) & PCI_STATUS_RW1C)
        MACHINE_REPORT(failures, "%s Status RW1C bits changed from 0x%04x to 0x%04x after writing 0",
                       name, before & PCI_STATUS_RW1C, after_zero & PCI_STATUS_RW1C);
    if (after_ones & PCI_STATUS_RW1C)
        MACHINE_REPORT(failures, "%s Status RW1C bits 0x%04x stay set after writing 1s",
                       name, after_ones & PCI_STATUS_RW1C);
    if ((after_zero ^ before) & STATUS_STABLE_RO || (after_ones ^ before) & STATUS_STABLE_RO)
        MACHINE_REPORT(failures, "%s Status RO bits changed: 0x%04x, 0x%04x after 0, 0x%04x after 1s",
                       name, before & STATUS_STABLE_RO, after_zero & STATUS_STABLE_RO,
                       after_ones & STATUS_STABLE_RO);
    if (before & PCI_STATUS_CAP_LIST) {
        uint8_t pointer;
        if (pci_cfg_read_checked(fd, PCI_CAP_PTR, &pointer, sizeof(pointer),
                                 error, error_size) < 0)
            return -1;
        if ((pointer & 0xfc) < 0x40)
            MACHINE_REPORT(failures, "%s sets Capabilities List with Capabilities Pointer 0x%02x",
                           name, pointer);
    }
    return (int)failures;
}

static test_result_t status_register(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_function *functions;
    size_t count;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status >= 0 && i < count; ++i) {
        const char *name = machine_pci_name(&functions[i]);
        int fd = pci_cfg_open(functions[i].path);
        if (fd < 0) {
            snprintf(error, sizeof(error), "cannot open %s configuration space", name);
            status = -1;
            break;
        }
        status = check_status(fd, name, error, sizeof(error));
        if (status > 0)
            failures += (unsigned)status;
        close(fd);
    }
    free(functions);
    if (status < 0)
        TINFRA("%s", error);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0019, status_register,
                      "Status error bits are RW1C and RO bits ignore writes on every function",
                      MACHINE_PCIE_6_4, "7.5.1.1.4");
