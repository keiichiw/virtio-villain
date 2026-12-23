/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0064: The ECAM base is aligned to the bus range that it decodes.
 *
 * PCIe Base 6.4 section 7.2.2 maps n address bits to the Bus Number, where
 * n is 1 to 8, and aligns the base address of the range to 2^(n+20) bytes.
 * PCI Firmware 3.3 section 4.1.4 makes the MCFG base the address of bus 0,
 * so n covers the end bus even when the start bus is not 0. A range that
 * decodes bus 0 only still needs 2 MiB.
 *
 * Cloud Hypervisor gives such a segment 1 MiB, so every odd segment misses
 * the alignment. That deviation is accepted and reported as WONTFIX. Any
 * other misaligned base fails.
 */
#include <inttypes.h>
#include "machine/guest.h"
#include "machine/pci.h"

#define MAX_REGIONS 64

static test_result_t ecam_alignment(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_ecam regions[MAX_REGIONS];
    size_t count;
    if (machine_ecam_regions(regions, MAX_REGIONS, &count, error, sizeof(error)) < 0)
        TFAIL("%s", error);
    unsigned failures = 0;
    const struct machine_ecam *accepted = NULL;
    for (size_t i = 0; i < count; ++i) {
        unsigned bits = 1;
        while (regions[i].end_bus >> bits)
            ++bits;
        if (!(regions[i].base % (UINT64_C(1) << (bits + 20))))
            continue;
        if (!regions[i].end_bus && !(regions[i].base % PCI_ECAM_BUS_SIZE))
            accepted = &regions[i];
        else
            MACHINE_REPORT(failures, "segment %u: base 0x%" PRIx64 " is not aligned to 2^%u for"
                           " end bus %u", regions[i].segment, regions[i].base, bits + 20,
                           regions[i].end_bus);
    }
    if (failures)
        return TEST_FAIL;
    if (accepted)
        TWONTFIX("segment %u: base 0x%" PRIx64 " is not aligned to 2 MiB. The segment decodes"
                 " bus 0 only, no guest is known to fail and moving ECAM needs compatibility"
                 " code to restore existing snapshots", accepted->segment, accepted->base);
    return TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0064, ecam_alignment,
                      "The ECAM base is aligned to the bus range that it decodes",
                      MACHINE_PCIE_6_4, "7.2.2");
