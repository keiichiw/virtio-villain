/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0047: Function Level Reset returns non-sticky state to its defaults.
 *
 * PCIe Base 6.4 section 6.6.2 completes an FLR within 100 ms and sets
 * Function registers to their initialization values, which clears the
 * controls that let the Function initiate requests. Command bits, the error
 * reporting enables of Device Control, MSI-X Enable and Function Mask
 * return to 0b, and each MSI-X Vector Control returns to its default with
 * the Mask bit Set. The section exempts sticky and HwInit fields and lists
 * others that keep their values, among them Max_Payload_Size and the Read
 * Completion Boundary, Common Clock Configuration, Extended Synch, Enable
 * Clock Power Management and Hardware Autonomous Width Disable bits of Link
 * Control. Transactions Pending is clear afterwards and section 7.5.3.4
 * reads the Initiate Function Level Reset bit as 0b. The CST performs the
 * same sequence in TD_1_39, which also requires the other Functions of the
 * Device to keep their state. Only Functions without a driver are reset, and
 * the test restores their BARs and Command register.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/pci.h"

#define FLR_WAIT_US 100000
#define HEADER_SIZE 0x40
#define COMMAND_SET 0x0547
#define DEVCTL_ERRORS 0x000f
#define DEVCTL_PAYLOAD 0x00e0
#define LNKCTL_KEPT 0x03c8
#define LNKCTL2_HASD 0x0020
#define MSIX_TABLE 0x04

struct flr {
    const struct machine_express *function;
    const char *name;
    int fd;
    unsigned base;
    uint8_t msix;
    uint64_t table;
};

static int read16(const struct flr *flr, unsigned offset, uint32_t *value, char *error,
                  size_t error_size)
{
    return machine_cfg_read(flr->fd, offset, 2, value, error, error_size);
}

static int write16(const struct flr *flr, unsigned offset, uint32_t value, char *error,
                   size_t error_size)
{
    return machine_cfg_write(flr->fd, offset, 2, value, error, error_size);
}

/* Find MSI-X Table entry 0 in a memory BAR. Return 1, 0 when absent or -1. */
static int msix_entry(struct flr *flr, char *error, size_t error_size)
{
    struct pci_cap_iterator iterator = {0};
    uint8_t id;
    int position;
    while ((position = pci_cap_next(flr->fd, &iterator, &id, error, error_size)) > 0)
        if (id == PCI_CAP_ID_MSIX)
            break;
    if (position <= 0)
        return position;
    flr->msix = (uint8_t)position;
    uint32_t table;
    uint64_t start, size;
    struct machine_bar bar;
    if (machine_cfg_read(flr->fd, flr->msix + MSIX_TABLE, 4, &table, error, error_size) < 0 ||
        (table & 7) > 5 || machine_bar_read(flr->fd, table & 7, &bar, error, error_size) < 0 ||
        machine_bar_resource(&flr->function->function, table & 7, &start, &size, error,
                             error_size) < 0)
        return (table & 7) > 5 ? 0 : -1;
    if (bar.io || (table & ~UINT32_C(7)) + 16 > size)
        return 0;
    flr->table = start + (table & ~UINT32_C(7));
    return 1;
}

static int restore(const struct flr *flr, const uint8_t *header, char *error, size_t error_size)
{
    for (unsigned offset = PCI_BASE_ADDRESS_0; offset < PCI_BASE_ADDRESS_0 + 24; offset += 4)
        if (pci_cfg_write_checked(flr->fd, offset, header + offset, 4, error, error_size) < 0)
            return -1;
    return pci_cfg_write_checked(flr->fd, PCI_COMMAND, header + PCI_COMMAND, 2, error,
                                 error_size);
}

struct siblings {
    unsigned count;
    const struct machine_express *functions[7];
    uint8_t headers[7][HEADER_SIZE];
};

static int record_siblings(const struct flr *flr, const struct machine_express *functions,
                           size_t count, struct siblings *siblings, char *error,
                           size_t error_size)
{
    const struct machine_function *self = &flr->function->function;
    siblings->count = 0;
    for (size_t i = 0; i < count && siblings->count < 7; ++i) {
        const struct machine_function *other = &functions[i].function;
        if (&functions[i] == flr->function || other->domain != self->domain ||
            other->bus != self->bus || other->device != self->device)
            continue;
        siblings->functions[siblings->count] = &functions[i];
        if (pci_cfg_read_checked(functions[i].fd, 0, siblings->headers[siblings->count],
                                 HEADER_SIZE, error, error_size) < 0)
            return -1;
        ++siblings->count;
    }
    return 0;
}

static unsigned check_function(struct flr *flr, const struct machine_express *functions,
                               size_t count, char *error, size_t error_size, int *status)
{
    unsigned failures = 0;
    uint8_t header[HEADER_SIZE];
    uint32_t capabilities, control, link = 0, link2 = 0, version;
    struct siblings siblings;
    if (pci_cfg_read_checked(flr->fd, 0, header, sizeof(header), error, error_size) < 0 ||
        machine_cfg_read(flr->fd, flr->base + PCI_EXP_DEVCAP, 4, &capabilities, error,
                         error_size) < 0 ||
        read16(flr, flr->base + PCI_EXP_DEVCTL, &control, error, error_size) < 0 ||
        record_siblings(flr, functions, count, &siblings, error, error_size) < 0)
        goto fail;
    version = flr->function->flags & PCI_EXP_FLAGS_VERSION;
    int msix = msix_entry(flr, error, error_size);
    if (msix < 0)
        goto fail;
    /* Move every field to a value other than its default, as TD_1_39 does. */
    uint32_t payload = (capabilities & 7) <= 5 ? (capabilities & 7) << 5 : 0;
    if (write16(flr, flr->base + PCI_EXP_DEVCTL,
                (control & ~(DEVCTL_PAYLOAD | PCI_EXP_DEVCTL_FLR)) | payload | DEVCTL_ERRORS,
                error, error_size) < 0 ||
        read16(flr, flr->base + PCI_EXP_LNKCTL, &link, error, error_size) < 0 ||
        write16(flr, flr->base + PCI_EXP_LNKCTL, link | LNKCTL_KEPT, error, error_size) < 0 ||
        (version >= 2 &&
         (read16(flr, flr->base + PCI_EXP_LNKCTL2, &link2, error, error_size) < 0 ||
          write16(flr, flr->base + PCI_EXP_LNKCTL2, link2 | LNKCTL2_HASD, error,
                  error_size) < 0)))
        goto fail;
    pci_enable(flr->function->function.path);
    if (machine_command_update(flr->fd, 0, COMMAND_SET, NULL, error, error_size) < 0)
        goto fail;
    if (msix) {
        uint32_t message;
        if (read16(flr, flr->msix + PCI_MSIX_FLAGS, &message, error, error_size) < 0 ||
            write16(flr, flr->msix + PCI_MSIX_FLAGS,
                    message | PCI_MSIX_FLAGS_ENABLE | PCI_MSIX_FLAGS_MASKALL, error,
                    error_size) < 0 ||
            machine_phys_write32(flr->table + 8, 0x464c5231, error, error_size) < 0 ||
            machine_phys_write32(flr->table + 12, 0, error, error_size) < 0)
            goto fail;
    }
    uint32_t before_control, before_link = 0, before_link2 = 0, before_capabilities;
    if (read16(flr, flr->base + PCI_EXP_DEVCTL, &before_control, error, error_size) < 0 ||
        read16(flr, flr->base + PCI_EXP_LNKCTL, &before_link, error, error_size) < 0 ||
        (version >= 2 &&
         read16(flr, flr->base + PCI_EXP_LNKCTL2, &before_link2, error, error_size) < 0) ||
        machine_cfg_read(flr->fd, flr->base + PCI_EXP_DEVCAP, 4, &before_capabilities, error,
                         error_size) < 0 ||
        write16(flr, flr->base + PCI_EXP_DEVCTL, before_control | PCI_EXP_DEVCTL_FLR, error,
                error_size) < 0)
        goto fail;
    usleep(FLR_WAIT_US);
    uint32_t vendor, command, after_control, after_link = 0, after_link2 = 0;
    uint32_t after_capabilities, device_status;
    if (machine_cfg_read(flr->fd, 0, 4, &vendor, error, error_size) < 0 ||
        read16(flr, PCI_COMMAND, &command, error, error_size) < 0 ||
        read16(flr, flr->base + PCI_EXP_DEVCTL, &after_control, error, error_size) < 0 ||
        read16(flr, flr->base + PCI_EXP_DEVSTA, &device_status, error, error_size) < 0 ||
        read16(flr, flr->base + PCI_EXP_LNKCTL, &after_link, error, error_size) < 0 ||
        (version >= 2 &&
         read16(flr, flr->base + PCI_EXP_LNKCTL2, &after_link2, error, error_size) < 0) ||
        machine_cfg_read(flr->fd, flr->base + PCI_EXP_DEVCAP, 4, &after_capabilities, error,
                         error_size) < 0)
        goto fail;
    uint32_t identity;
    memcpy(&identity, header, sizeof(identity));
    if (vendor != identity) {
        MACHINE_REPORT(failures, "%s reads Vendor and Device ID 0x%08" PRIx32 " 100 ms after"
                       " FLR", flr->name, vendor);
        return failures;
    }
    if (after_control & PCI_EXP_DEVCTL_FLR)
        MACHINE_REPORT(failures, "%s Initiate Function Level Reset reads 1b", flr->name);
    if (command & COMMAND_SET)
        MACHINE_REPORT(failures, "%s Command 0x%04" PRIx32 " keeps bits that FLR clears",
                       flr->name, command);
    if (after_control & DEVCTL_ERRORS)
        MACHINE_REPORT(failures, "%s keeps error reporting enables 0x%04" PRIx32 " after FLR",
                       flr->name, after_control & DEVCTL_ERRORS);
    if (device_status & PCI_EXP_DEVSTA_TRPND)
        MACHINE_REPORT(failures, "%s reports Transactions Pending after FLR", flr->name);
    if ((after_control ^ before_control) & DEVCTL_PAYLOAD)
        MACHINE_REPORT(failures, "%s Max_Payload_Size changes from %" PRIu32 " to %" PRIu32
                       " through FLR", flr->name, (before_control & DEVCTL_PAYLOAD) >> 5,
                       (after_control & DEVCTL_PAYLOAD) >> 5);
    if ((after_link ^ before_link) & LNKCTL_KEPT)
        MACHINE_REPORT(failures, "%s Link Control fields that FLR keeps change from 0x%04"
                       PRIx32 " to 0x%04" PRIx32, flr->name, before_link & LNKCTL_KEPT,
                       after_link & LNKCTL_KEPT);
    if ((after_link2 ^ before_link2) & LNKCTL2_HASD)
        MACHINE_REPORT(failures, "%s Hardware Autonomous Speed Disable changes through FLR",
                       flr->name);
    if ((after_capabilities ^ before_capabilities) & 0x0ffc0000)
        MACHINE_REPORT(failures, "%s Captured Slot Power Limit changes through FLR", flr->name);
    if (msix) {
        uint32_t message, vector;
        if (read16(flr, flr->msix + PCI_MSIX_FLAGS, &message, error, error_size) < 0 ||
            restore(flr, header, error, error_size) < 0 ||
            machine_command_update(flr->fd, 0, PCI_COMMAND_MEMORY, NULL, error,
                                   error_size) < 0 ||
            machine_phys_read32(flr->table + 12, &vector, error, error_size) < 0)
            goto fail;
        if (message & (PCI_MSIX_FLAGS_ENABLE | PCI_MSIX_FLAGS_MASKALL))
            MACHINE_REPORT(failures, "%s MSI-X Message Control 0x%04" PRIx32 " keeps Enable or"
                           " Function Mask after FLR", flr->name, message);
        if (!(vector & 1))
            MACHINE_REPORT(failures, "%s MSI-X entry 0 stays unmasked after FLR, Vector Control"
                           " 0x%08" PRIx32, flr->name, vector);
    }
    for (unsigned i = 0; i < siblings.count; ++i) {
        uint8_t now[HEADER_SIZE];
        if (pci_cfg_read_checked(siblings.functions[i]->fd, 0, now, sizeof(now), error,
                                 error_size) < 0)
            goto fail;
        if (memcmp(now + PCI_COMMAND, siblings.headers[i] + PCI_COMMAND, 2) ||
            memcmp(now + PCI_BASE_ADDRESS_0, siblings.headers[i] + PCI_BASE_ADDRESS_0, 24))
            MACHINE_REPORT(failures, "%s Command or BARs change after FLR of %s",
                           machine_pci_name(&siblings.functions[i]->function), flr->name);
    }
    if (restore(flr, header, error, error_size) < 0 ||
        write16(flr, flr->base + PCI_EXP_DEVCTL, control & ~PCI_EXP_DEVCTL_FLR, error,
                error_size) < 0 ||
        write16(flr, flr->base + PCI_EXP_LNKCTL, link, error, error_size) < 0 ||
        (version >= 2 && write16(flr, flr->base + PCI_EXP_LNKCTL2, link2, error, error_size) < 0))
        goto fail;
    return failures;
fail:
    *status = -1;
    return failures;
}

static test_result_t function_level_reset(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_express *functions;
    size_t count, checked = 0;
    if (machine_express_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        uint32_t capabilities;
        if (!functions[i].express || functions[i].function.has_driver)
            continue;
        if (machine_cfg_read(functions[i].fd, functions[i].express + PCI_EXP_DEVCAP, 4,
                             &capabilities, error, sizeof(error)) < 0) {
            status = -1;
            break;
        }
        if (!(capabilities & PCI_EXP_DEVCAP_FLR))
            continue;
        struct flr flr = {.function = &functions[i], .fd = functions[i].fd,
                          .base = functions[i].express,
                          .name = machine_pci_name(&functions[i].function)};
        ++checked;
        failures += check_function(&flr, functions, count, error, sizeof(error), &status);
    }
    machine_express_release(functions, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no function without a driver supports Function Level Reset");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0047, function_level_reset,
                      "Function Level Reset returns non-sticky state to its defaults",
                      MACHINE_PCIE_6_4, "6.6.2");
