/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0049: Functions of one Device agree on what they share.
 *
 * PCIe Base 6.4 section 7.5.1.1.9 recommends the Multi-Function Device bit
 * exactly when a Device has several Functions, which the CST reports as a
 * warning in TD_1_27 and this test as a note. Section 7.9.2 places the
 * Multi-Function Virtual Channel Capability only in Multi-Function Devices,
 * and section 7.9.1 uses the Virtual Channel Capability ID 0009h only next
 * to it, so a single Function implements neither. The Functions of a Device
 * on an Upstream Port share one Link, so TD_1_27 requires equal Link
 * Capabilities fields, Supported Link Speeds and Extended Fmt Field
 * Supported in all of them, and section 7.5.3.6 requires the same Port
 * Number. Section 7.8.8.2 points the ARI Next Function Number at the next
 * higher Function or 00h.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"

#define EXT_VC9 0x0009
#define EXT_MFVC 0x0008
#define EXT_ARI 0x000e
#define LNKCAP_SHARED 0xff03fff0
#define DEVCAP2_EXT_FMT 0x00100000
#define LNKCAP2_SPEEDS 0x000000fe

/* Return the offset of extended capability id, 0 when absent and -1 on error. */
static int extended(int fd, unsigned id, char *error, size_t error_size)
{
    struct stat status;
    if (fstat(fd, &status) < 0 || status.st_size <= 0x100)
        return 0;
    unsigned offset = 0x100;
    for (unsigned guard = 0; offset >= 0x100 && offset < 0x1000 && guard < 512; ++guard) {
        uint32_t header;
        if (machine_cfg_read(fd, offset, 4, &header, error, error_size) < 0)
            return -1;
        if (!header || header == UINT32_MAX)
            return 0;
        if ((header & 0xffff) == id)
            return (int)offset;
        offset = header >> 20;
    }
    return 0;
}

static int same_device(const struct machine_function *a, const struct machine_function *b)
{
    return a->domain == b->domain && a->bus == b->bus && a->device == b->device;
}

static unsigned check_ari(const struct machine_express *functions, size_t count, size_t index,
                          int offset, char *error, size_t error_size, int *status)
{
    unsigned failures = 0;
    const struct machine_express *self = &functions[index];
    uint32_t capability;
    if (machine_cfg_read(self->fd, (unsigned)offset + 4, 2, &capability, error,
                         error_size) < 0) {
        *status = -1;
        return 0;
    }
    unsigned next = (capability >> 8) & 0xff;
    unsigned current = self->function.device << 3 | self->function.function;
    if (!next)
        return 0;
    int found = 0;
    for (size_t i = 0; i < count; ++i)
        if (functions[i].function.domain == self->function.domain &&
            functions[i].function.bus == self->function.bus &&
            (functions[i].function.device << 3 | functions[i].function.function) == next)
            found = 1;
    if (next <= current || !found)
        MACHINE_REPORT(failures, "%s ARI Next Function Number %u is no higher implemented"
                       " Function", machine_pci_name(&self->function), next);
    return failures;
}

static unsigned check_device(const struct machine_express *functions, size_t count,
                             size_t first, size_t members, char *error, size_t error_size,
                             int *status)
{
    unsigned failures = 0;
    const struct machine_express *zero = &functions[first];
    const char *name = machine_pci_name(&zero->function);
    int multifunction = !!(zero->function.header_type & PCI_HEADER_MULTIFUNCTION);
    for (size_t i = first; i < first + members; ++i) {
        int ari = extended(functions[i].fd, EXT_ARI, error, error_size);
        if (ari < 0) {
            *status = -1;
            return failures;
        }
        if (ari)
            failures += check_ari(functions, count, i, ari, error, error_size, status);
    }
    if (members == 1) {
        if (multifunction)
            printf(RIG_TAG "-note %s sets Multi-Function Device without other Functions\n",
                   name);
        int vc = extended(zero->fd, EXT_VC9, error, error_size);
        int mfvc = vc < 0 ? -1 : extended(zero->fd, EXT_MFVC, error, error_size);
        if (mfvc < 0) {
            *status = -1;
            return failures;
        }
        if (vc || mfvc)
            MACHINE_REPORT(failures, "%s is a single Function with a%s Virtual Channel Capability"
                           " for Multi-Function Devices", name, mfvc ? " Multi-Function" : "");
        return failures;
    }
    if (!multifunction)
        printf(RIG_TAG "-note %s has %zu Functions without Multi-Function Device\n", name,
               members);
    if (!zero->express || !machine_express_upstream(machine_express_type(zero)))
        return failures;
    uint32_t link, speeds = 0, capabilities2 = 0;
    int version2 = (zero->flags & PCI_EXP_FLAGS_VERSION) >= 2;
    if (machine_cfg_read(zero->fd, zero->express + PCI_EXP_LNKCAP, 4, &link, error,
                         error_size) < 0 ||
        (version2 && (machine_cfg_read(zero->fd, zero->express + PCI_EXP_LNKCAP2, 4, &speeds,
                                       error, error_size) < 0 ||
                      machine_cfg_read(zero->fd, zero->express + PCI_EXP_DEVCAP2, 4,
                                       &capabilities2, error, error_size) < 0))) {
        *status = -1;
        return failures;
    }
    for (size_t i = first + 1; i < first + members; ++i) {
        const struct machine_express *other = &functions[i];
        const char *other_name = machine_pci_name(&other->function);
        if (!other->express) {
            MACHINE_REPORT(failures, "%s has no PCI Express Capability although Function 0 of"
                           " its Device has one", other_name);
            continue;
        }
        uint32_t other_link, other_speeds = 0, other_capabilities2 = 0;
        if (machine_cfg_read(other->fd, other->express + PCI_EXP_LNKCAP, 4, &other_link, error,
                             error_size) < 0 ||
            (version2 &&
             (machine_cfg_read(other->fd, other->express + PCI_EXP_LNKCAP2, 4, &other_speeds,
                               error, error_size) < 0 ||
              machine_cfg_read(other->fd, other->express + PCI_EXP_DEVCAP2, 4,
                               &other_capabilities2, error, error_size) < 0))) {
            *status = -1;
            return failures;
        }
        if ((link ^ other_link) & LNKCAP_SHARED)
            MACHINE_REPORT(failures, "%s Link Capabilities 0x%08" PRIx32 " differ from 0x%08"
                           PRIx32 " of Function 0 in shared fields", other_name, other_link,
                           link);
        if ((speeds ^ other_speeds) & LNKCAP2_SPEEDS)
            MACHINE_REPORT(failures, "%s Supported Link Speeds differ from Function 0",
                           other_name);
        if ((capabilities2 ^ other_capabilities2) & DEVCAP2_EXT_FMT)
            MACHINE_REPORT(failures, "%s Extended Fmt Field Supported differs from Function 0",
                           other_name);
    }
    return failures;
}

static test_result_t device_functions(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_express *functions;
    size_t count;
    if (machine_express_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0, devices = 0;
    int status = 0;
    for (size_t first = 0; status == 0 && first < count;) {
        size_t members = 1;
        while (first + members < count &&
               same_device(&functions[first].function, &functions[first + members].function))
            ++members;
        if (functions[first].function.function != 0)
            MACHINE_REPORT(failures, "%s is enumerated without Function 0",
                           machine_pci_name(&functions[first].function));
        else
            failures += check_device(functions, count, first, members, error, sizeof(error),
                                     &status);
        ++devices;
        first += members;
    }
    machine_express_release(functions, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!devices)
        TSKIP("no PCI Device was enumerated");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0049, device_functions,
                      "Functions of one Device agree on what they share",
                      MACHINE_PCIE_6_4, "7.5.1.1.9");
