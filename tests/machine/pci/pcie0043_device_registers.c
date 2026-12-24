/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0043: Device Capabilities, Control and Status follow their attributes.
 *
 * PCIe Base 6.4 sections 7.5.3.3 to 7.5.3.5 and 7.5.3.15 to 7.5.3.17 define
 * the Device registers of the PCI Express Capability, which the CST checks
 * in TD_1_4 and TD_1_40. Max_Payload_Size Supported reserves 110b and 111b,
 * and Max_Payload_Size keeps every supported value. Role-Based Error
 * Reporting is set by every Function since PCIe 1.1. Only Endpoints report
 * acceptable latencies or Function Level Reset. A nonzero Phantom Functions
 * Supported limits the other Functions of the Device. The four error
 * reporting enables are read write and start at 0b. Extended Tag Field
 * Enable is read write when its capability is supported and the Phantom
 * Functions Enable is hardwired to 0b otherwise. Enable Relaxed Ordering
 * and Enable No Snoop default to 1b and Max_Read_Request_Size to 010b unless
 * they are hardwired. The error bits of Device Status are RW1C, Transactions
 * Pending is clear without traffic and bits 15:7 are RsvdZ.
 *
 * Device Capabilities 2 must report a 10-Bit Tag Completer when the
 * Function supports a 10-Bit Tag Requester or 16.0 GT/s and above, section
 * 2.2.6.2.1. ARI Forwarding and AtomicOp Routing belong to Ports, and the
 * Completion Timeout Ranges Supported field has reserved encodings. Device
 * Control 2 hardwires Completion Timeout Value and ARI Forwarding Enable to
 * 0 without their capabilities and keeps End-End TLP Prefix Blocking RsvdP
 * outside Ports with that support. Its other enables start at 0b and Device
 * Status 2 is RsvdZ.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/pci.h"

#define DEVCAP_MPSS 0x00000007
#define DEVCAP_PHANTOM 0x00000018
#define DEVCAP_EXT_TAG 0x00000020
#define DEVCAP_L0S 0x000001c0
#define DEVCAP_L1 0x00000e00
#define DEVCAP_RBER 0x00008000
#define DEVCAP_RESERVED 0x80000000
#define DEVCTL_ERRORS 0x000f
#define DEVCTL_RELAXED 0x0010
#define DEVCTL_PAYLOAD 0x00e0
#define DEVCTL_EXT_TAG 0x0100
#define DEVCTL_PHANTOM 0x0200
#define DEVCTL_NO_SNOOP 0x0800
#define DEVCTL_READ 0x7000
#define DEVSTA_ERRORS 0x000f
#define DEVSTA_RSVDZ 0xff80
#define DEVCAP2_TIMEOUT_RANGES 0x0000000f
#define DEVCAP2_TIMEOUT_DISABLE 0x00000010
#define DEVCAP2_ARI 0x00000020
#define DEVCAP2_ATOMIC_ROUTING 0x00000040
#define DEVCAP2_TAG10_COMPLETER 0x00010000
#define DEVCAP2_TAG10_REQUESTER 0x00020000
#define DEVCAP2_EETLP 0x00200000
#define DEVCTL2_TIMEOUT 0x000f
#define DEVCTL2_EETLP_BLOCK 0x8000
/* Enables that Linux leaves alone without drivers: timeout, AtomicOp, IDO, EPR, 10-bit tag, OBFF */
#define DEVCTL2_DEFAULT_ZERO 0x7bdf
#define SPEED_16GT 4

struct device {
    const char *name;
    int fd;
    unsigned base, type;
    uint16_t flags;
    int multifunction;
};

static int endpoint(unsigned type)
{
    return type == PCI_EXP_TYPE_ENDPOINT || type == PCI_EXP_TYPE_LEGACY_ENDPOINT ||
           type == PCI_EXP_TYPE_RC_ENDPOINT;
}

static int try_bits(const struct device *device, unsigned offset, uint32_t mask, uint32_t value,
                    uint32_t *readback, char *error, size_t error_size)
{
    return machine_cfg_try(device->fd, device->base + offset, 2, mask, value, readback, error,
                           error_size);
}

/* Report bits of mask that do not keep a written 1 and a written 0. */
static int expect_rw(const struct device *device, unsigned offset, uint32_t mask, const char *what,
                     unsigned *failures, char *error, size_t error_size)
{
    uint32_t set, clear;
    if (try_bits(device, offset, mask, mask, &set, error, error_size) < 0 ||
        try_bits(device, offset, mask, 0, &clear, error, error_size) < 0)
        return -1;
    if ((set & mask) != mask || (clear & mask))
        MACHINE_REPORT(*failures, "%s %s is read write but reads 0x%04" PRIx32 " after writing"
                       " ones and 0x%04" PRIx32 " after writing zeros", device->name, what,
                       set & mask, clear & mask);
    return 0;
}

static int expect_zero(const struct device *device, unsigned offset, uint32_t mask,
                       const char *what, unsigned *failures, char *error, size_t error_size)
{
    uint32_t set;
    if (try_bits(device, offset, mask, mask, &set, error, error_size) < 0)
        return -1;
    if (set & mask)
        MACHINE_REPORT(*failures, "%s %s must be hardwired to 0 but reads 0x%04" PRIx32
                       " after writing ones", device->name, what, set & mask);
    return 0;
}

/*
 * Return 1 when the field keeps another value, so it is not hardwired. The
 * probe is 0, or the lowest encoding above 0 when the field reads 0, which
 * avoids reserved encodings of multi bit fields.
 */
static int writable(const struct device *device, unsigned offset, uint32_t mask,
                    uint32_t original, int *status, char *error, size_t error_size)
{
    uint32_t readback, probe = original & mask ? 0 : mask & -mask;
    if (try_bits(device, offset, mask, probe, &readback, error, error_size) < 0) {
        *status = -1;
        return 0;
    }
    return ((readback ^ original) & mask) != 0;
}

static int phantom_conflict(const struct machine_express *functions, size_t count,
                            const struct machine_function *self, unsigned phantom)
{
    for (size_t i = 0; i < count; ++i) {
        const struct machine_function *other = &functions[i].function;
        if (other == self || other->domain != self->domain || other->bus != self->bus ||
            other->device != self->device)
            continue;
        if (phantom == 3 || (phantom == 2 && other->function >= 2) ||
            (phantom == 1 && other->function >= 4))
            return 1;
    }
    return 0;
}

static unsigned check_capabilities(const struct device *device, uint32_t capabilities,
                                   const struct machine_express *functions, size_t count,
                                   const struct machine_function *self)
{
    unsigned failures = 0, payload = capabilities & DEVCAP_MPSS;
    unsigned phantom = (capabilities & DEVCAP_PHANTOM) >> 3;
    if (payload > 5)
        MACHINE_REPORT(failures, "%s Max_Payload_Size Supported %u is reserved", device->name,
                       payload);
    if (!(capabilities & DEVCAP_RBER))
        MACHINE_REPORT(failures, "%s does not set Role-Based Error Reporting", device->name);
    if (!endpoint(device->type) && (capabilities & (DEVCAP_L0S | DEVCAP_L1)))
        MACHINE_REPORT(failures, "%s reports Endpoint acceptable latencies 0x%08" PRIx32
                       " although it is no Endpoint", device->name,
                       capabilities & (DEVCAP_L0S | DEVCAP_L1));
    if (!endpoint(device->type) && (capabilities & PCI_EXP_DEVCAP_FLR))
        MACHINE_REPORT(failures, "%s reports Function Level Reset although it is no Endpoint",
                       device->name);
    if (capabilities & DEVCAP_RESERVED)
        MACHINE_REPORT(failures, "%s Device Capabilities 0x%08" PRIx32 " sets reserved bit 31",
                       device->name, capabilities);
    if (phantom && phantom_conflict(functions, count, self, phantom))
        MACHINE_REPORT(failures, "%s Phantom Functions Supported %u conflicts with other"
                       " Functions of the Device", device->name, phantom);
    return failures;
}

static unsigned check_control(const struct device *device, uint32_t capabilities,
                              char *error, size_t error_size, int *status)
{
    unsigned failures = 0, payload = capabilities & DEVCAP_MPSS;
    uint32_t control, readback;
    if (machine_cfg_read(device->fd, device->base + PCI_EXP_DEVCTL, 2, &control, error,
                         error_size) < 0) {
        *status = -1;
        return 0;
    }
    if (control & (DEVCTL_ERRORS | DEVCTL_PHANTOM))
        MACHINE_REPORT(failures, "%s Device Control 0x%04" PRIx32 " sets error reporting or"
                       " Phantom Functions enables, which default to 0b", device->name, control);
    if (control & PCI_EXP_DEVCTL_FLR)
        MACHINE_REPORT(failures, "%s Device Control bit 15 reads 1", device->name);
    if (device->type != PCI_EXP_TYPE_RC_ENDPOINT &&
        expect_rw(device, PCI_EXP_DEVCTL, DEVCTL_ERRORS, "error reporting enables", &failures,
                  error, error_size) < 0)
        goto fail;
    for (unsigned value = 0; payload <= 5 && value <= payload; ++value) {
        if (try_bits(device, PCI_EXP_DEVCTL, DEVCTL_PAYLOAD, value << 5, &readback, error,
                     error_size) < 0)
            goto fail;
        if (((readback & DEVCTL_PAYLOAD) >> 5) != value)
            MACHINE_REPORT(failures, "%s Max_Payload_Size reads %" PRIu32 " after a write of %u"
                           " with %u supported", device->name, (readback & DEVCTL_PAYLOAD) >> 5,
                           value, payload);
    }
    if ((capabilities & DEVCAP_EXT_TAG ?
         expect_rw(device, PCI_EXP_DEVCTL, DEVCTL_EXT_TAG, "Extended Tag Field Enable",
                   &failures, error, error_size) :
         expect_zero(device, PCI_EXP_DEVCTL, DEVCTL_EXT_TAG, "Extended Tag Field Enable",
                     &failures, error, error_size)) < 0)
        goto fail;
    if (!(capabilities & DEVCAP_PHANTOM) &&
        expect_zero(device, PCI_EXP_DEVCTL, DEVCTL_PHANTOM, "Phantom Functions Enable",
                    &failures, error, error_size) < 0)
        goto fail;
    static const struct {
        uint32_t mask, initial;
        const char *name;
    } defaults[] = {
        {DEVCTL_RELAXED, DEVCTL_RELAXED, "Enable Relaxed Ordering"},
        {DEVCTL_NO_SNOOP, DEVCTL_NO_SNOOP, "Enable No Snoop"},
        {DEVCTL_READ, 0x2000, "Max_Read_Request_Size"},
    };
    for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); ++i) {
        int variable = writable(device, PCI_EXP_DEVCTL, defaults[i].mask, control, status, error,
                                error_size);
        if (*status < 0)
            return failures;
        if (variable && (control & defaults[i].mask) != defaults[i].initial)
            MACHINE_REPORT(failures, "%s %s is read write and starts at 0x%04" PRIx32 ","
                           " the default is 0x%04" PRIx32, device->name, defaults[i].name,
                           control & defaults[i].mask, defaults[i].initial);
        else if (!variable && (control & defaults[i].mask))
            MACHINE_REPORT(failures, "%s %s reads 0x%04" PRIx32 " and keeps no other value,"
                           " but only 0 may be hardwired", device->name, defaults[i].name,
                           control & defaults[i].mask);
    }
    return failures;
fail:
    *status = -1;
    return failures;
}

static unsigned check_status(const struct device *device, char *error, size_t error_size,
                             int *status)
{
    unsigned failures = 0;
    uint32_t value, cleared;
    if (machine_cfg_read(device->fd, device->base + PCI_EXP_DEVSTA, 2, &value, error,
                         error_size) < 0 ||
        machine_cfg_write(device->fd, device->base + PCI_EXP_DEVSTA, 2, DEVSTA_ERRORS, error,
                          error_size) < 0 ||
        machine_cfg_read(device->fd, device->base + PCI_EXP_DEVSTA, 2, &cleared, error,
                         error_size) < 0) {
        *status = -1;
        return 0;
    }
    if (value & DEVSTA_RSVDZ)
        MACHINE_REPORT(failures, "%s Device Status 0x%04" PRIx32 " sets RsvdZ bits 15:7",
                       device->name, value);
    if (value & PCI_EXP_DEVSTA_TRPND)
        MACHINE_REPORT(failures, "%s reports Transactions Pending without any traffic",
                       device->name);
    if (cleared & DEVSTA_ERRORS)
        MACHINE_REPORT(failures, "%s Device Status error bits 0x%04" PRIx32 " stay set after a"
                       " write of 1b", device->name, cleared & DEVSTA_ERRORS);
    return failures;
}

static unsigned check_version2(const struct device *device, uint32_t capabilities,
                               char *error, size_t error_size, int *status)
{
    unsigned failures = 0;
    uint32_t capabilities2, control2, status2, link, speeds;
    int fd = device->fd;
    unsigned base = device->base;
    if (machine_cfg_read(fd, base + PCI_EXP_DEVCAP2, 4, &capabilities2, error, error_size) < 0 ||
        machine_cfg_read(fd, base + PCI_EXP_DEVCTL2, 2, &control2, error, error_size) < 0 ||
        machine_cfg_read(fd, base + PCI_EXP_DEVSTA2, 2, &status2, error, error_size) < 0 ||
        machine_cfg_read(fd, base + PCI_EXP_LNKCAP, 4, &link, error, error_size) < 0 ||
        machine_cfg_read(fd, base + PCI_EXP_LNKCAP2, 4, &speeds, error, error_size) < 0) {
        *status = -1;
        return 0;
    }
    int linked = device->type != PCI_EXP_TYPE_RC_ENDPOINT &&
                 device->type != PCI_EXP_TYPE_RC_EVENT_COLLECTOR;
    int fast = linked && ((speeds & PCI_EXP_LNKCAP2_SPEEDS) >> 1 ?
                          ((speeds & PCI_EXP_LNKCAP2_SPEEDS) >> 1) >> (SPEED_16GT - 1) :
                          (link & PCI_EXP_LNKCAP_SPEED) >= SPEED_16GT);
    int port = device->type == PCI_EXP_TYPE_ROOT_PORT || device->type == PCI_EXP_TYPE_UPSTREAM ||
               device->type == PCI_EXP_TYPE_DOWNSTREAM;
    unsigned ranges = capabilities2 & DEVCAP2_TIMEOUT_RANGES;
    if ((capabilities2 & DEVCAP2_TAG10_REQUESTER) && !(capabilities2 & DEVCAP2_TAG10_COMPLETER))
        MACHINE_REPORT(failures, "%s supports a 10-Bit Tag Requester without the Completer",
                       device->name);
    if ((capabilities2 & DEVCAP2_TAG10_REQUESTER) && !(capabilities & DEVCAP_EXT_TAG))
        MACHINE_REPORT(failures, "%s supports a 10-Bit Tag Requester without Extended Tag"
                       " Field Supported", device->name);
    if (fast && !(capabilities2 & DEVCAP2_TAG10_COMPLETER))
        MACHINE_REPORT(failures, "%s supports 16.0 GT/s or more but no 10-Bit Tag Completer,"
                       " Device Capabilities 2 0x%08" PRIx32, device->name, capabilities2);
    if ((capabilities2 & DEVCAP2_ARI) && device->type != PCI_EXP_TYPE_ROOT_PORT &&
        device->type != PCI_EXP_TYPE_DOWNSTREAM)
        MACHINE_REPORT(failures, "%s reports ARI Forwarding Supported but is no Downstream"
                       " Port", device->name);
    if ((capabilities2 & DEVCAP2_ATOMIC_ROUTING) && !port)
        MACHINE_REPORT(failures, "%s reports AtomicOp Routing Supported but is no Port",
                       device->name);
    if (ranges && ranges != 1 && ranges != 2 && ranges != 3 && ranges != 6 && ranges != 7 &&
        ranges != 14 && ranges != 15)
        MACHINE_REPORT(failures, "%s Completion Timeout Ranges Supported %u is reserved",
                       device->name, ranges);
    if (endpoint(device->type) && !(capabilities2 & DEVCAP2_TIMEOUT_DISABLE))
        printf(RIG_TAG "-note %s has no Completion Timeout Disable, which Endpoints that issue"
               " Non-Posted Requests must support\n", device->name);
    if (control2 & DEVCTL2_DEFAULT_ZERO)
        MACHINE_REPORT(failures, "%s Device Control 2 0x%04" PRIx32 " sets enables that"
                       " default to 0b", device->name, control2);
    if (status2)
        MACHINE_REPORT(failures, "%s Device Status 2 0x%04" PRIx32 " is RsvdZ", device->name,
                       status2);
    if ((!ranges && expect_zero(device, PCI_EXP_DEVCTL2, DEVCTL2_TIMEOUT,
                                "Completion Timeout Value without its capability", &failures,
                                error, error_size) < 0) ||
        (!(capabilities2 & DEVCAP2_ARI) &&
         expect_zero(device, PCI_EXP_DEVCTL2, PCI_EXP_DEVCTL2_ARI,
                     "ARI Forwarding Enable without ARI Forwarding Supported", &failures, error,
                     error_size) < 0) ||
        ((!port || !(capabilities2 & DEVCAP2_EETLP)) &&
         expect_zero(device, PCI_EXP_DEVCTL2, DEVCTL2_EETLP_BLOCK,
                     "End-End TLP Prefix Blocking outside a Port with End-End TLP Prefixes",
                     &failures, error, error_size) < 0))
        *status = -1;
    return failures;
}

static test_result_t device_registers(void *context)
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
        if (!functions[i].express)
            continue;
        struct device device = {
            .name = machine_pci_name(&functions[i].function), .fd = functions[i].fd,
            .base = functions[i].express, .type = machine_express_type(&functions[i]),
            .flags = functions[i].flags,
        };
        unsigned found = 0;
        uint8_t id;
        struct pci_cap_iterator iterator = {0};
        int position;
        while ((position = pci_cap_next(device.fd, &iterator, &id, error, sizeof(error))) > 0)
            found += id == PCI_CAP_ID_EXP;
        uint32_t capabilities;
        if (position < 0 || machine_cfg_read(device.fd, device.base + PCI_EXP_DEVCAP, 4,
                                             &capabilities, error, sizeof(error)) < 0) {
            status = -1;
            break;
        }
        ++checked;
        if (found > 1)
            MACHINE_REPORT(failures, "%s has %u PCI Express Capabilities", device.name, found);
        failures += check_capabilities(&device, capabilities, functions, count,
                                       &functions[i].function);
        failures += check_control(&device, capabilities, error, sizeof(error), &status);
        if (status == 0)
            failures += check_status(&device, error, sizeof(error), &status);
        if (status == 0 && (device.flags & PCI_EXP_FLAGS_VERSION) >= 2)
            failures += check_version2(&device, capabilities, error, sizeof(error), &status);
    }
    machine_express_release(functions, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no function has a PCI Express Capability");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0043, device_registers,
                      "Device Capabilities, Control and Status follow their attributes",
                      MACHINE_PCIE_6_4, "7.5.3.3");
