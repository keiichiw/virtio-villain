/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0014: Extended capability lists start at 100h and end.
 *
 * PCIe Base 6.4 section 7.6.1 places the first PCI Express Extended
 * Capability header of a function at offset 100h and indicates the absence
 * of extended capabilities with a header of all zeros. Section 7.6.3 makes
 * every Next Capability Offset either 000h or greater than 0FFh and
 * requires its bits 1:0 to be implemented as 00b. A list that revisits an
 * offset never ends. Functions without a PCI Express Capability have no
 * extended configuration space and are skipped.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/mmio.h"
#include "rig/pci.h"

static unsigned check_function(const struct machine_function *function,
                               volatile uint8_t *config)
{
    const char *name = machine_pci_name(function);
    uint8_t visited[PCI_ECAM_FUNCTION_SIZE / 4] = {0};
    unsigned failures = 0, offset = PCI_EXT_CAP_OFFSET;
    for (;;) {
        visited[offset / 4] = 1;
        uint32_t header = rig_mmio_read32(config + offset);
        if (header == UINT32_MAX) {
            MACHINE_REPORT(failures, "%s Extended Capability header at %03xh reads all ones",
                           name, offset);
            break;
        }
        unsigned next = header >> 20;
        if (next & 3)
            MACHINE_REPORT(failures, "%s header 0x%08" PRIx32 " at %03xh sets bits 1:0 of its"
                           " Next Capability Offset", name, header, offset);
        next &= ~3u;
        if (!next)
            break;
        if (next < PCI_EXT_CAP_OFFSET) {
            MACHINE_REPORT(failures, "%s header 0x%08" PRIx32 " at %03xh points to %03xh below"
                           " 100h", name, header, offset, next);
            break;
        }
        if (visited[next / 4]) {
            MACHINE_REPORT(failures, "%s header 0x%08" PRIx32 " at %03xh points back to %03xh",
                           name, header, offset, next);
            break;
        }
        offset = next;
    }
    return failures;
}

static test_result_t extended_capabilities(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_function *functions;
    size_t count, checked = 0;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        int fd = pci_cfg_open(functions[i].path);
        uint8_t position;
        int express = fd < 0 ? -1 : machine_pci_capability(fd, PCI_CAP_ID_EXP, &position,
                                                            error, sizeof(error));
        if (fd < 0)
            snprintf(error, sizeof(error), "cannot open %s/config", functions[i].path);
        else
            close(fd);
        struct rig_phys_mapping mapping;
        if (express < 0 ||
            (express && machine_ecam_function(&functions[i], &mapping, error, sizeof(error)) < 0)) {
            status = -1;
            break;
        }
        if (!express)
            continue;
        failures += check_function(&functions[i], mapping.base);
        rig_phys_unmap(&mapping);
        ++checked;
    }
    free(functions);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no function has a PCI Express Capability");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0014, extended_capabilities,
                      "Extended capability lists start at 100h, use valid offsets and end",
                      MACHINE_PCIE_6_4, "7.6.1");
