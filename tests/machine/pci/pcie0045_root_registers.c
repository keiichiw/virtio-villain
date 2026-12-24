/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0045: Root Control, Capabilities and Status follow their attributes.
 *
 * PCIe Base 6.4 sections 7.5.3.12 to 7.5.3.14 define the Root registers of
 * Root Ports and Root Complex Event Collectors, which the CST checks in
 * TD_1_51. The System Error enables and PME Interrupt Enable of Root
 * Control are read write and default to 0b. Configuration RRS Software
 * Visibility Enable is hardwired to 0b unless Root Capabilities reports the
 * capability, and the remaining bits of both registers are RsvdP. In Root
 * Status the PME Requester ID and PME Pending are read only, PME Status is
 * RW1C and bits 31:18 are RsvdZ. Without power management events PME Status
 * and PME Pending stay clear.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"

#define RTCTL_SYSTEM_ERRORS 0x0007
#define RTCTL_PME_INTERRUPT 0x0008
#define RTCTL_RRS 0x0010
#define RTCTL_RESERVED 0xffc0
#define RTCAP_RRS 0x0001
#define RTCAP_RESERVED 0xfffe
#define RTSTA_REQUESTER 0x0000ffff
#define RTSTA_PME_STATUS 0x00010000
#define RTSTA_PME_PENDING 0x00020000
#define RTSTA_RSVDZ 0xfffc0000

static unsigned check_root(const struct machine_express *function, char *error,
                           size_t error_size, int *status)
{
    const char *name = machine_pci_name(&function->function);
    unsigned failures = 0, base = function->express;
    int fd = function->fd;
    uint32_t control, capabilities, root, set, clear, readback;
    if (machine_cfg_read(fd, base + PCI_EXP_RTCTL, 2, &control, error, error_size) < 0 ||
        machine_cfg_read(fd, base + PCI_EXP_RTCAP, 2, &capabilities, error, error_size) < 0 ||
        machine_cfg_read(fd, base + PCI_EXP_RTSTA, 4, &root, error, error_size) < 0)
        goto fail;
    if (control & (RTCTL_SYSTEM_ERRORS | RTCTL_PME_INTERRUPT))
        MACHINE_REPORT(failures, "%s Root Control 0x%04" PRIx32 " sets enables that default to"
                       " 0b", name, control);
    if (control & RTCTL_RESERVED)
        MACHINE_REPORT(failures, "%s Root Control 0x%04" PRIx32 " sets RsvdP bits", name,
                       control);
    if (capabilities & RTCAP_RESERVED)
        MACHINE_REPORT(failures, "%s Root Capabilities 0x%04" PRIx32 " sets RsvdP bits", name,
                       capabilities);
    if (root & RTSTA_RSVDZ)
        MACHINE_REPORT(failures, "%s Root Status 0x%08" PRIx32 " sets RsvdZ bits 31:18", name,
                       root);
    if (root & (RTSTA_PME_STATUS | RTSTA_PME_PENDING))
        MACHINE_REPORT(failures, "%s Root Status 0x%08" PRIx32 " reports a PME although no"
                       " Function signaled one", name, root);
    uint32_t enables = RTCTL_SYSTEM_ERRORS | RTCTL_PME_INTERRUPT;
    if (machine_cfg_try(fd, base + PCI_EXP_RTCTL, 2, enables, enables, &set, error,
                        error_size) < 0 ||
        machine_cfg_try(fd, base + PCI_EXP_RTCTL, 2, enables, 0, &clear, error, error_size) < 0)
        goto fail;
    if ((set & enables) != enables || (clear & enables))
        MACHINE_REPORT(failures, "%s Root Control enables read 0x%04" PRIx32 " after writing"
                       " ones and 0x%04" PRIx32 " after writing zeros", name, set & enables,
                       clear & enables);
    if (machine_cfg_try(fd, base + PCI_EXP_RTCTL, 2, RTCTL_RRS | RTCTL_RESERVED,
                        RTCTL_RRS | RTCTL_RESERVED, &readback, error, error_size) < 0)
        goto fail;
    if (!(capabilities & RTCAP_RRS) && (readback & RTCTL_RRS))
        MACHINE_REPORT(failures, "%s keeps Configuration RRS Software Visibility Enable without"
                       " the capability", name);
    if ((readback ^ control) & RTCTL_RESERVED)
        MACHINE_REPORT(failures, "%s Root Control RsvdP bits change to 0x%04" PRIx32 " on a"
                       " write", name, readback & RTCTL_RESERVED);
    if (machine_cfg_try(fd, base + PCI_EXP_RTCAP, 2, UINT32_MAX, ~capabilities, &readback,
                        error, error_size) < 0)
        goto fail;
    if (readback != capabilities)
        MACHINE_REPORT(failures, "%s Root Capabilities change from 0x%04" PRIx32 " to 0x%04"
                       PRIx32 " on a write", name, capabilities, readback);
    /* Write 0 to PME Status, so a pending PME is not lost, and ones everywhere else. */
    uint32_t pattern = ~RTSTA_PME_STATUS;
    if (machine_cfg_write(fd, base + PCI_EXP_RTSTA, 4, pattern, error, error_size) < 0 ||
        machine_cfg_read(fd, base + PCI_EXP_RTSTA, 4, &readback, error, error_size) < 0)
        goto fail;
    if ((readback ^ root) & ~RTSTA_PME_STATUS)
        MACHINE_REPORT(failures, "%s Root Status changes from 0x%08" PRIx32 " to 0x%08" PRIx32
                       " on a write of 0x%08" PRIx32 ", which touches only read only and RsvdZ"
                       " bits", name, root, readback, pattern);
    return failures;
fail:
    *status = -1;
    return failures;
}

static test_result_t root_registers(void *context)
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
        unsigned type = machine_express_type(&functions[i]);
        if (!functions[i].express ||
            (type != PCI_EXP_TYPE_ROOT_PORT && type != PCI_EXP_TYPE_RC_EVENT_COLLECTOR))
            continue;
        ++checked;
        failures += check_root(&functions[i], error, sizeof(error), &status);
    }
    machine_express_release(functions, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no Root Port or Root Complex Event Collector");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0045, root_registers,
                      "Root Control, Capabilities and Status follow their attributes",
                      MACHINE_PCIE_6_4, "7.5.3.12");
