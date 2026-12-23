/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0056: ARI Forwarding Enable opens function numbers above 7.
 *
 * PCIe Base 6.4 section 6.13 interprets the Device and Function Number of an
 * ARI Device as one Function Number of 8 bits. A Downstream Port turns a
 * Configuration Request for a Device Number other than 0 on its secondary
 * bus into one for the device below only while ARI Forwarding Enable is set.
 * Otherwise section 7.3.1 terminates it as an Unsupported Request, which
 * reads all ones. The test enables a virtual function of an SR-IOV device
 * whose Function Number is above 7 and reads its configuration space with
 * and without ARI Forwarding Enable. The physical function answers in both
 * states and its ARI Capability names a Next Function Number of 0 or a
 * higher function that exists.
 */
#include <inttypes.h>
#include <stdio.h>
#include "machine/guest.h"
#include "machine/sriov.h"

#define PCI_EXT_CAP_ID_ARI 0x000e
#define ARI_CAPABILITY 0x04

static unsigned check_forwarding(struct machine_sriov *sriov, int enabled, int *status,
                                 char *error, size_t error_size)
{
    unsigned failures = 0;
    const struct machine_function *own = &sriov->function;
    volatile uint8_t *function = machine_sriov_config(sriov, 0);
    volatile uint8_t *physical = machine_ecam_config(&sriov->region, own->bus, own->device,
                                                     own->function);
    if (machine_sriov_forwarding(sriov, enabled, error, error_size) < 0) {
        *status = -1;
        return 0;
    }
    uint32_t class = rig_mmio_read32(function + PCI_REVISION_ID);
    uint32_t id = rig_mmio_read32(physical + PCI_VENDOR_ID);
    printf(RIG_TAG "-note ARI Forwarding Enable %d: the class of the virtual function reads"
           " 0x%08" PRIx32 "\n", enabled, class);
    if (enabled == (class == UINT32_MAX))
        MACHINE_REPORT(failures, "the function above 7 %s while ARI Forwarding Enable is %d",
                       class == UINT32_MAX ? "does not answer" : "answers", enabled);
    if (id == UINT32_MAX)
        MACHINE_REPORT(failures, "%s does not answer while ARI Forwarding Enable is %d",
                       machine_pci_name(own), enabled);
    return failures;
}

static int check_capability(struct machine_sriov *sriov, unsigned *failures, char *error,
                            size_t error_size)
{
    unsigned offset;
    uint32_t value;
    const struct machine_function *own = &sriov->function;
    int found = machine_extended_capability(sriov->fd, PCI_EXT_CAP_ID_ARI, 0, &offset, error,
                                            error_size);
    if (found < 0)
        return -1;
    if (!found) {
        MACHINE_REPORT(*failures, "%s locates functions above 7 without an ARI Capability",
                       machine_pci_name(own));
        return 0;
    }
    if (machine_cfg_read(sriov->fd, offset + ARI_CAPABILITY, 2, &value, error, error_size) < 0)
        return -1;
    unsigned next = value >> 8, number = own->device << 3 | own->function;
    if (!next)
        return 0;
    if (next <= number ||
        rig_mmio_read32(machine_ecam_config(&sriov->region, own->bus, next >> 3, next & 7)) ==
        UINT32_MAX)
        MACHINE_REPORT(*failures, "%s has the Next Function Number %u, which is not a higher"
                       " function that exists", machine_pci_name(own), next);
    return 0;
}

static test_result_t ari_forwarding(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_sriov sriov;
    unsigned failures = 0;
    uint32_t first;
    int found = machine_sriov_find(&sriov, error, sizeof(error));
    if (found < 0)
        TINFRA("%s", error);
    if (!found)
        TSKIP("no SR-IOV function without a driver lies below a port with ARI Forwarding");
    int status = machine_sriov_forwarding(&sriov, 1, error, sizeof(error));
    if (status == 0)
        status = check_capability(&sriov, &failures, error, sizeof(error));
    if (status == 0)
        status = machine_sriov_enable(&sriov, 1, error, sizeof(error));
    if (status == 0)
        status = machine_cfg_read(sriov.fd, sriov.capability + PCI_SRIOV_FIRST_VF, 2, &first,
                                  error, sizeof(error));
    int high = status == 0 && (first & 0xff) > 7 && machine_sriov_config(&sriov, 0);
    for (int enabled = 1; high && status == 0 && enabled >= 0; --enabled)
        failures += check_forwarding(&sriov, enabled, &status, error, sizeof(error));
    if (high && status == 0)
        failures += check_forwarding(&sriov, 1, &status, error, sizeof(error));
    if (status == 0)
        status = machine_sriov_enable(&sriov, 0, error, sizeof(error));
    machine_sriov_release(&sriov);
    if (status < 0)
        TINFRA("%s", error);
    if (!high)
        TSKIP("the first virtual function has no Function Number above 7");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0056, ari_forwarding,
                      "ARI Forwarding Enable opens function numbers above 7",
                      MACHINE_PCIE_6_4, "6.13");
