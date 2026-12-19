/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0012: Both configuration mechanisms reach the same registers.
 *
 * PCIe Base 6.4 section 7.2.1 keeps the PCI-compatible Configuration
 * Mechanism and gives its requests the format of the ECAM in section 7.2.2.
 * PCI Firmware 3.3 section 4.1.1 lets software reach the first 256 bytes of
 * a function through either mechanism. Where the platform implements the
 * PCI-compatible mechanism, a DWORD read through CONFIG_ADDRESS and
 * CONFIG_DATA must return what the ECAM returns for every function of
 * segment 0. A register that changes between two ECAM reads is skipped.
 */
#include <inttypes.h>
#include <stdlib.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/mmio.h"

static unsigned check_function(const struct machine_function *function,
                               volatile uint8_t *config)
{
    unsigned failures = 0, differing = 0, first = 0;
    uint32_t first_legacy = 0, first_ecam = 0;
    for (unsigned offset = 0; offset < PCI_EXT_CAP_OFFSET; offset += 4) {
        uint32_t address = machine_conf1_address(function->bus, function->device,
                                                 function->function, offset);
        uint32_t before = 0, legacy = 0, after = 1;
        /* A second attempt rules out a kernel access between the two ports. */
        for (int attempt = 0; attempt < 2; ++attempt) {
            before = rig_mmio_read32(config + offset);
            legacy = machine_conf1_read32(address);
            after = rig_mmio_read32(config + offset);
            if (before != after || legacy == before)
                break;
        }
        if (before != after || legacy == before)
            continue;
        if (!differing++) {
            first = offset;
            first_legacy = legacy;
            first_ecam = before;
        }
    }
    if (differing)
        MACHINE_REPORT(failures, "%s: %u of 64 registers differ between the mechanisms, first"
                       " offset %02xh reads 0x%08" PRIx32 " through CF8h/CFCh and 0x%08" PRIx32
                       " through ECAM", machine_pci_name(function), differing, first,
                       first_legacy, first_ecam);
    return failures;
}

static test_result_t mechanisms_agree(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    int available = machine_conf1_open(error, sizeof(error));
    if (available < 0)
        TINFRA("%s", error);
    if (!available)
        TSKIP("CONFIG_ADDRESS does not return a DWORD written to it, the PCI-compatible"
              " mechanism is absent");
    struct machine_function *functions;
    size_t count, checked = 0;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    for (size_t i = 0; i < count; ++i) {
        if (functions[i].domain)
            continue;
        struct rig_phys_mapping mapping;
        if (machine_ecam_function(&functions[i], &mapping, error, sizeof(error)) < 0) {
            free(functions);
            TINFRA("%s", error);
        }
        failures += check_function(&functions[i], mapping.base);
        rig_phys_unmap(&mapping);
        ++checked;
    }
    free(functions);
    if (!checked)
        TSKIP("no function on segment 0");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0012, mechanisms_agree,
                      "CF8h/CFCh and ECAM return the same registers on segment 0",
                      MACHINE_PCIE_6_4, "7.2.1");
