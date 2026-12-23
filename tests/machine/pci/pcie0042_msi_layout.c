/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0042: The MSI Capability layout follows its Message Control flags.
 *
 * PCIe Base 6.4 section 7.7.1 allows one MSI Capability per Function. Its
 * size follows from the 64-bit Address Capable, Per-Vector Masking Capable
 * and Extended Message Data Capable bits of Message Control, section
 * 7.7.1.2, and must not overlap another capability. Multiple Message
 * Capable and Multiple Message Enable reserve 110b and 111b, bits 15:11 are
 * RsvdP and a PCI Express Endpoint must set 64-bit Address Capable.
 * Extended Message Data Enable is hardwired to 0b without Extended Message
 * Data Capable. While MSI is disabled the test writes the read write fields
 * and restores them. Multiple Message Enable keeps every value up to Multiple
 * Message Capable. Message Address bits 1:0 read 0 and ignore writes, as
 * section 7.7.1.3 defines, while the address and data bits keep written
 * values. With Per-Vector Masking, section 7.7.1.7 makes the Mask bits of
 * implemented vectors read write and the others reserved, and section 7.7.1.8
 * makes Pending bits read only. Without a driver the Mask and Pending bits
 * still hold their default of 0.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/pci.h"

#define MSI_FLAGS 0x02
#define MSI_ADDRESS 0x04
#define MSI_ENABLE 0x0001
#define MSI_MMC 0x000e
#define MSI_MME 0x0070
#define MSI_64BIT 0x0080
#define MSI_PVM 0x0100
#define MSI_EMD_CAPABLE 0x0200
#define MSI_EMD_ENABLE 0x0400
#define MSI_RESERVED 0xf800

struct msi {
    const char *name;
    int fd;
    uint8_t offset;
    uint32_t control;
    unsigned data, mask, size;
};

static unsigned layout(struct msi *msi)
{
    int wide = !!(msi->control & MSI_64BIT), masking = !!(msi->control & MSI_PVM);
    msi->data = wide ? 0x0c : 0x08;
    msi->mask = masking ? msi->data + 4 : 0;
    if (masking)
        return msi->mask + 8;
    return msi->data + (msi->control & MSI_EMD_CAPABLE ? 4 : 2);
}

static int roundtrip(const struct msi *msi, unsigned offset, size_t size, uint32_t value,
                     uint32_t *actual, char *error, size_t error_size)
{
    return machine_cfg_try(msi->fd, msi->offset + offset, size, UINT32_MAX, value, actual, error,
                           error_size);
}

static unsigned check_writes(const struct msi *msi, char *error, size_t error_size, int *status)
{
    unsigned failures = 0, capable = (msi->control & MSI_MMC) >> 1;
    uint32_t actual;
    for (unsigned value = 0; *status == 0 && value <= capable && capable < 6; ++value) {
        if (machine_cfg_try(msi->fd, msi->offset + MSI_FLAGS, 2, MSI_MME, value << 4, &actual,
                            error, error_size) < 0) {
            *status = -1;
            break;
        }
        if (((actual & MSI_MME) >> 4) != value)
            MACHINE_REPORT(failures, "%s Multiple Message Enable reads %" PRIu32 " after a"
                           " write of %u with Multiple Message Capable %u", msi->name,
                           (actual & MSI_MME) >> 4, value, capable);
    }
    const uint32_t address = 0xfeedbeefu;
    if (*status == 0 && roundtrip(msi, MSI_ADDRESS, 4, address, &actual, error, error_size) < 0)
        *status = -1;
    else if (*status == 0 && actual != (address & ~UINT32_C(3)))
        MACHINE_REPORT(failures, "%s Message Address reads 0x%08" PRIx32 " after a write of"
                       " 0x%08" PRIx32 ", expected bits 1:0 to stay 0", msi->name, actual,
                       address);
    if (*status == 0 && (msi->control & MSI_64BIT)) {
        if (roundtrip(msi, MSI_ADDRESS + 4, 4, 0x89abcdefu, &actual, error, error_size) < 0)
            *status = -1;
        else if (actual != 0x89abcdefu)
            MACHINE_REPORT(failures, "%s Message Upper Address reads 0x%08" PRIx32 " after a"
                           " write of 0x89abcdef", msi->name, actual);
    }
    if (*status == 0 && roundtrip(msi, msi->data, 2, 0xa55a, &actual, error, error_size) < 0)
        *status = -1;
    else if (*status == 0 && actual != 0xa55a)
        MACHINE_REPORT(failures, "%s Message Data reads 0x%04" PRIx32 " after a write of 0xa55a",
                       msi->name, actual);
    if (*status == 0 && (msi->control & MSI_PVM) && !(msi->control & MSI_EMD_CAPABLE)) {
        if (roundtrip(msi, msi->data + 2, 2, 0xffff, &actual, error, error_size) < 0)
            *status = -1;
        else if (actual)
            MACHINE_REPORT(failures, "%s Extended Message Data is RsvdP without Extended Message"
                           " Data Capable but reads 0x%04" PRIx32 " after a write of 0xffff",
                           msi->name, actual);
    }
    if (*status == 0 && !(msi->control & MSI_EMD_CAPABLE)) {
        if (machine_cfg_try(msi->fd, msi->offset + MSI_FLAGS, 2, MSI_EMD_ENABLE, MSI_EMD_ENABLE,
                            &actual, error, error_size) < 0)
            *status = -1;
        else if (actual & MSI_EMD_ENABLE)
            MACHINE_REPORT(failures, "%s Extended Message Data Enable keeps a written 1 without"
                           " Extended Message Data Capable", msi->name);
    }
    if (*status != 0 || !(msi->control & MSI_PVM) || capable > 5)
        return failures;
    uint32_t implemented = capable == 5 ? UINT32_MAX : (UINT32_C(1) << (1u << capable)) - 1;
    uint32_t mask, pending;
    if (machine_cfg_read(msi->fd, msi->offset + msi->mask, 4, &mask, error, error_size) < 0 ||
        machine_cfg_read(msi->fd, msi->offset + msi->mask + 4, 4, &pending, error,
                         error_size) < 0 ||
        roundtrip(msi, msi->mask, 4, UINT32_MAX, &actual, error, error_size) < 0) {
        *status = -1;
        return failures;
    }
    if (actual != implemented)
        MACHINE_REPORT(failures, "%s Mask Bits read 0x%08" PRIx32 " after a write of all ones,"
                       " expected 0x%08" PRIx32 " for %u vectors", msi->name, actual,
                       implemented, 1u << capable);
    if (machine_cfg_try(msi->fd, msi->offset + msi->mask + 4, 4, UINT32_MAX, ~pending, &actual,
                        error, error_size) < 0) {
        *status = -1;
        return failures;
    }
    if (actual != pending)
        MACHINE_REPORT(failures, "%s Pending Bits change from 0x%08" PRIx32 " to 0x%08" PRIx32
                       " on a write", msi->name, pending, actual);
    return failures;
}

static unsigned check_function(const struct machine_express *function, char *error,
                               size_t error_size, int *status, int *found)
{
    struct msi msi = {.name = machine_pci_name(&function->function), .fd = function->fd};
    unsigned failures = 0, count = 0, headers = 0;
    uint8_t offsets[48], id;
    struct pci_cap_iterator iterator = {0};
    int position;
    while ((position = pci_cap_next(function->fd, &iterator, &id, error, error_size)) > 0) {
        if (headers < sizeof(offsets))
            offsets[headers++] = (uint8_t)position;
        if (id == PCI_CAP_ID_MSI && !count++)
            msi.offset = (uint8_t)position;
    }
    if (position < 0) {
        *status = -1;
        return 0;
    }
    if (count > 1)
        MACHINE_REPORT(failures, "%s has %u MSI Capabilities", msi.name, count);
    if (!count)
        return failures;
    *found = 1;
    if (machine_cfg_read(function->fd, msi.offset + MSI_FLAGS, 2, &msi.control, error,
                         error_size) < 0) {
        *status = -1;
        return failures;
    }
    unsigned capable = (msi.control & MSI_MMC) >> 1, enabled = (msi.control & MSI_MME) >> 4;
    msi.size = layout(&msi);
    if (capable > 5)
        MACHINE_REPORT(failures, "%s Multiple Message Capable %u is reserved", msi.name, capable);
    if (enabled > 5)
        MACHINE_REPORT(failures, "%s Multiple Message Enable %u is reserved", msi.name, enabled);
    if (msi.control & MSI_RESERVED)
        MACHINE_REPORT(failures, "%s Message Control 0x%04" PRIx32 " sets reserved bits 15:11",
                       msi.name, msi.control);
    if (function->express && machine_express_type(function) == PCI_EXP_TYPE_ENDPOINT &&
        !(msi.control & MSI_64BIT))
        MACHINE_REPORT(failures, "%s is a PCI Express Endpoint without 64-bit Address Capable",
                       msi.name);
    if (msi.offset + msi.size > 0x100)
        MACHINE_REPORT(failures, "%s MSI Capability at 0x%02x with %u bytes exceeds the"
                       " configuration header", msi.name, msi.offset, msi.size);
    for (unsigned i = 0; i < headers; ++i)
        if (offsets[i] > msi.offset && offsets[i] < msi.offset + msi.size)
            MACHINE_REPORT(failures, "%s capability at 0x%02x lies inside the MSI Capability at"
                           " 0x%02x with %u bytes", msi.name, offsets[i], msi.offset,
                           msi.size);
    if (msi.control & MSI_ENABLE)
        return failures;
    if (msi.control & MSI_PVM && !function->function.has_driver) {
        uint32_t mask, pending;
        if (machine_cfg_read(function->fd, msi.offset + msi.mask, 4, &mask, error,
                             error_size) < 0 ||
            machine_cfg_read(function->fd, msi.offset + msi.mask + 4, 4, &pending, error,
                             error_size) < 0) {
            *status = -1;
            return failures;
        }
        if (mask || pending)
            MACHINE_REPORT(failures, "%s Mask Bits 0x%08" PRIx32 " and Pending Bits 0x%08"
                           PRIx32 " differ from their default of 0", msi.name, mask, pending);
    }
    return failures + check_writes(&msi, error, error_size, status);
}

static test_result_t msi_layout(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_express *functions;
    size_t count;
    if (machine_express_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0, found = 0;
    for (size_t i = 0; status == 0 && i < count; ++i)
        failures += check_function(&functions[i], error, sizeof(error), &status, &found);
    machine_express_release(functions, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!found)
        TSKIP("no function has an MSI Capability");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0042, msi_layout,
                      "The MSI Capability layout follows its Message Control flags",
                      MACHINE_PCIE_6_4, "7.7.1");
