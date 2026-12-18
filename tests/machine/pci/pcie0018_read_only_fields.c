/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0018: Read only header fields ignore writes.
 *
 * PCIe Base 6.4 section 7.4 Table 7-2: software cannot alter RO and HwInit
 * bits, and RsvdP bits read as zero. Section 7.5.1.1 defines Vendor ID,
 * Device ID, Revision ID, Class Code, Header Type, Capabilities Pointer and
 * Interrupt Pin as read only and Command bits 15:11 as RsvdP. Section
 * 7.5.1.2 makes the Type 0 Subsystem Vendor ID and Subsystem ID HwInit. A
 * changed value is restored after the check.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/pci.h"

struct field {
    uint8_t offset;
    uint8_t size;
    const char *name;
};

static const struct field common[] = {
    {PCI_VENDOR_ID, 2, "Vendor ID"},
    {PCI_DEVICE_ID, 2, "Device ID"},
    {PCI_REVISION_ID, 1, "Revision ID"},
    {PCI_CLASS_PROG, 1, "Programming Interface"},
    {PCI_CLASS_PROG + 1, 2, "Class Code"},
    {PCI_HEADER_TYPE, 1, "Header Type"},
    {PCI_CAP_PTR, 1, "Capabilities Pointer"},
    {PCI_INTERRUPT_PIN, 1, "Interrupt Pin"},
};

static const struct field type0[] = {
    {PCI_SUBSYSTEM_VENDOR_ID, 2, "Subsystem Vendor ID"},
    {PCI_SUBSYSTEM_ID, 2, "Subsystem ID"},
};

/* Return the number of violations, or -1 when configuration access fails. */
static int check_field(int fd, const char *name, const struct field *field,
                       char *error, size_t error_size)
{
    uint16_t original = 0, written, actual = 0;
    if (pci_cfg_read_checked(fd, field->offset, &original, field->size, error, error_size) < 0)
        return -1;
    written = (uint16_t)~original;
    if (pci_cfg_write_checked(fd, field->offset, &written, field->size, error, error_size) < 0 ||
        pci_cfg_read_checked(fd, field->offset, &actual, field->size, error, error_size) < 0)
        return -1;
    if (actual == original)
        return 0;
    unsigned failures = 0;
    MACHINE_REPORT(failures, "%s %s: expected 0x%x after writing 0x%x, actual 0x%x", name,
                   field->name, original, field->size == 1 ? written & 0xff : written, actual);
    if (pci_cfg_write_checked(fd, field->offset, &original, field->size, error, error_size) < 0)
        return -1;
    return (int)failures;
}

static int check_command(int fd, const char *name, char *error, size_t error_size)
{
    uint16_t original, written, actual;
    if (pci_cfg_read_checked(fd, PCI_COMMAND, &original, sizeof(original), error, error_size) < 0)
        return -1;
    unsigned failures = 0;
    if (original & PCI_COMMAND_RESERVED)
        MACHINE_REPORT(failures, "%s Command 0x%04x sets RsvdP bits 15:11", name, original);
    written = original | PCI_COMMAND_RESERVED;
    if (pci_cfg_write_checked(fd, PCI_COMMAND, &written, sizeof(written), error, error_size) < 0 ||
        pci_cfg_read_checked(fd, PCI_COMMAND, &actual, sizeof(actual), error, error_size) < 0)
        return -1;
    if (actual & PCI_COMMAND_RESERVED)
        MACHINE_REPORT(failures, "%s Command reads 0x%04x after writing 0x%04x to RsvdP bits",
                       name, actual, written);
    if (pci_cfg_write_checked(fd, PCI_COMMAND, &original, sizeof(original), error, error_size) < 0)
        return -1;
    return (int)failures;
}

static test_result_t read_only_fields(void *context)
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
            status = -1;
            snprintf(error, sizeof(error), "cannot open %s configuration space", name);
            break;
        }
        for (size_t j = 0; status >= 0 && j < sizeof(common) / sizeof(common[0]); ++j)
            if ((status = check_field(fd, name, &common[j], error, sizeof(error))) > 0)
                failures += (unsigned)status;
        for (size_t j = 0; status >= 0 && !(functions[i].header_type & PCI_HEADER_LAYOUT) &&
             j < sizeof(type0) / sizeof(type0[0]); ++j)
            if ((status = check_field(fd, name, &type0[j], error, sizeof(error))) > 0)
                failures += (unsigned)status;
        if (status >= 0 && (status = check_command(fd, name, error, sizeof(error))) > 0)
            failures += (unsigned)status;
        close(fd);
    }
    free(functions);
    if (status < 0)
        TINFRA("%s", error);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0018, read_only_fields,
                      "Read only and HwInit header fields ignore writes on every function",
                      MACHINE_PCIE_6_4, "7.5.1.1");
