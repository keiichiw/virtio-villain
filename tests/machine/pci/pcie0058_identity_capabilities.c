/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0058: Serial number, vendor and subsystem capabilities are well formed.
 *
 * PCIe Base 6.4 section 7.9.3 makes the Device Serial Number read only. A
 * device with several functions that implements it must implement it in
 * function 0, and its other functions must return the same number. The
 * length fields of the Vendor-Specific Capability in section 7.9.4, of the
 * Vendor-Specific Extended Capability in section 7.9.5.2 and of the
 * Designated Vendor-Specific Extended Capability in section 7.9.6.2 cover at
 * least their own header, stay inside configuration space and do not reach
 * into another capability. Section 7.9.23 permits the Subsystem ID
 * Capability only in Type 1 functions.
 */
#include <inttypes.h>
#include <stdlib.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/pci.h"

#define PCI_CAPABILITY_POINTER 0x34
#define PCI_CAPABILITY_FIRST 0x40
#define PCI_CAPABILITY_END 0x100
#define PCI_CAP_ID_VENDOR 0x09
#define PCI_CAP_ID_SSVID 0x0d
#define PCI_EXT_CAP_ID_DSN 0x0003
#define PCI_EXT_CAP_ID_VSEC 0x000b
#define PCI_EXT_CAP_ID_DVSEC 0x0023
#define VENDOR_MINIMUM 3
#define VSEC_MINIMUM 8
#define DVSEC_MINIMUM 10

struct serial {
    int present;
    uint32_t low, high;
};

/* The lowest capability offset above at, or end when there is none. */
static unsigned next_start(const unsigned *offsets, size_t count, unsigned at, unsigned end)
{
    for (size_t i = 0; i < count; ++i)
        if (offsets[i] > at && offsets[i] < end)
            end = offsets[i];
    return end;
}

static void check_length(const char *name, const char *capability, unsigned at, unsigned length,
                         unsigned minimum, unsigned limit, unsigned *failures)
{
    if (length < minimum)
        MACHINE_REPORT(*failures, "%s %s at %03xh has a length of %u, expected at least %u",
                       name, capability, at, length, minimum);
    else if (at + length > limit)
        MACHINE_REPORT(*failures, "%s %s at %03xh with a length of %u reaches beyond %03xh",
                       name, capability, at, length, limit);
}

static int check_capabilities(const struct machine_express *function, unsigned *seen,
                              unsigned *failures, char *error, size_t error_size)
{
    const char *name = machine_pci_name(&function->function);
    unsigned offsets[48];
    size_t count = 0;
    uint32_t pointer, header;
    if (machine_cfg_read(function->fd, PCI_CAPABILITY_POINTER, 1, &pointer, error,
                         error_size) < 0)
        return -1;
    for (unsigned at = pointer & 0xfc; at >= PCI_CAPABILITY_FIRST && count < 48;) {
        offsets[count++] = at;
        if (machine_cfg_read(function->fd, at, 4, &header, error, error_size) < 0)
            return -1;
        at = header >> 8 & 0xfc;
    }
    for (size_t i = 0; i < count; ++i) {
        unsigned at = offsets[i];
        if (machine_cfg_read(function->fd, at, 4, &header, error, error_size) < 0)
            return -1;
        if ((header & 0xff) == PCI_CAP_ID_VENDOR) {
            ++*seen;
            check_length(name, "Vendor-Specific Capability", at, header >> 16 & 0xff,
                         VENDOR_MINIMUM, next_start(offsets, count, at, PCI_CAPABILITY_END),
                         failures);
        }
        if ((header & 0xff) != PCI_CAP_ID_SSVID)
            continue;
        ++*seen;
        if ((function->function.header_type & PCI_HEADER_LAYOUT) != 1)
            MACHINE_REPORT(*failures, "%s has a Subsystem ID Capability although it is not a"
                           " Type 1 function", name);
    }
    return 0;
}

static int check_extended(const struct machine_express *function, struct serial *serial,
                          unsigned *seen, unsigned *failures, char *error, size_t error_size)
{
    static const struct {
        uint16_t id;
        const char *name;
        unsigned minimum;
    } kinds[] = {{PCI_EXT_CAP_ID_VSEC, "Vendor-Specific Extended Capability", VSEC_MINIMUM},
                 {PCI_EXT_CAP_ID_DVSEC, "Designated Vendor-Specific Capability", DVSEC_MINIMUM}};
    const char *name = machine_pci_name(&function->function);
    unsigned offsets[128], at = PCI_EXT_CAP_OFFSET;
    size_t count = 0;
    while (at >= PCI_EXT_CAP_OFFSET && count < 128) {
        uint32_t header;
        if (machine_cfg_read(function->fd, at, 4, &header, error, error_size) < 0)
            return -1;
        if (!header || header == UINT32_MAX)
            break;
        offsets[count++] = at;
        at = (header >> 20) & ~3u;
    }
    for (size_t k = 0; k < 2; ++k) {
        int found;
        for (unsigned after = 0; (found = machine_extended_capability(
                 function->fd, kinds[k].id, after, &at, error, error_size)) == 1; after = at) {
            uint32_t value;
            if (machine_cfg_read(function->fd, at + 4, 4, &value, error, error_size) < 0)
                return -1;
            ++*seen;
            check_length(name, kinds[k].name, at, value >> 20, kinds[k].minimum,
                         next_start(offsets, count, at, PCI_ECAM_FUNCTION_SIZE), failures);
        }
        if (found < 0)
            return -1;
    }
    int found = machine_extended_capability(function->fd, PCI_EXT_CAP_ID_DSN, 0, &at, error,
                                            error_size);
    if (found <= 0)
        return found;
    ++*seen;
    serial->present = 1;
    uint32_t low, high;
    if (machine_cfg_read(function->fd, at + 4, 4, &serial->low, error, error_size) < 0 ||
        machine_cfg_read(function->fd, at + 8, 4, &serial->high, error, error_size) < 0 ||
        machine_cfg_try(function->fd, at + 4, 4, UINT32_MAX, ~serial->low, &low, error,
                        error_size) < 0 ||
        machine_cfg_try(function->fd, at + 8, 4, UINT32_MAX, ~serial->high, &high, error,
                        error_size) < 0)
        return -1;
    printf(RIG_TAG "-note %s has the serial number %08" PRIx32 "%08" PRIx32 "\n", name,
           serial->high, serial->low);
    if (low != serial->low || high != serial->high)
        MACHINE_REPORT(*failures, "%s changes its serial number to %08" PRIx32 "%08" PRIx32
                       " after a write", name, high, low);
    return 0;
}

static unsigned check_serials(const struct machine_express *functions,
                              const struct serial *serials, size_t count)
{
    unsigned failures = 0;
    for (size_t i = 0; i < count; ++i) {
        const struct machine_function *own = &functions[i].function;
        /* Functions on the root bus are integrated and may differ. */
        if (!serials[i].present || !own->function || !functions[i].express ||
            !machine_express_upstream(machine_express_type(&functions[i])))
            continue;
        for (size_t j = 0; j < count; ++j) {
            const struct machine_function *zero = &functions[j].function;
            if (zero->domain != own->domain || zero->bus != own->bus ||
                zero->device != own->device || zero->function)
                continue;
            if (!serials[j].present || serials[j].low != serials[i].low ||
                serials[j].high != serials[i].high)
                MACHINE_REPORT(failures, "%s has a serial number that function 0 of its device"
                               " %s", machine_pci_name(own),
                               serials[j].present ? "does not share" : "does not have");
        }
    }
    return failures;
}

static test_result_t identity_capabilities(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_express *functions;
    size_t count;
    unsigned failures = 0, seen = 0;
    if (machine_express_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    struct serial *serials = calloc(count ? count : 1, sizeof(*serials));
    int status = serials ? 0 : -1;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        status = check_capabilities(&functions[i], &seen, &failures, error, sizeof(error));
        if (status == 0 && functions[i].express)
            status = check_extended(&functions[i], &serials[i], &seen, &failures, error,
                                    sizeof(error));
    }
    if (status == 0)
        failures += check_serials(functions, serials, count);
    free(serials);
    machine_express_release(functions, count);
    if (status < 0)
        TINFRA("%s", error);
    printf(RIG_TAG "-note %u capabilities checked\n", seen);
    if (!seen)
        TSKIP("no function has one of these capabilities");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0058, identity_capabilities,
                      "Serial number, vendor and subsystem capabilities are well formed",
                      MACHINE_PCIE_6_4, "7.9.3");
