/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0020: Clearing Memory Space Enable stops BAR decode.
 *
 * PCIe Base 6.4 section 7.5.1.1.3: while Memory Space Enable is clear the
 * function handles all memory accesses as Unsupported Requests. A read
 * through the BAR then cannot return a function register and a write
 * cannot change one. Setting the bit restores decode at the programmed
 * address. The MSI-X Message Data of table entry 0 serves as the register.
 */
#include <inttypes.h>
#include "machine/guest.h"
#include "machine/pci.h"

#define DECODED 0x6d616368u
#define DROPPED 0x76696c6eu

static int check_probe(struct machine_probe *probe, char *error, size_t error_size)
{
    const char *name = machine_pci_name(&probe->function);
    uint64_t address = machine_probe_register(probe, probe->bar.address);
    uint32_t original, actual;
    unsigned failures = 0;
    if (machine_probe_enable(probe, error, error_size) < 0 ||
        machine_phys_read32(address, &original, error, error_size) < 0 ||
        machine_probe_roundtrip(probe, probe->bar.address, DECODED, &actual,
                                error, error_size) < 0)
        return -1;
    if (actual != DECODED) {
        MACHINE_REPORT(failures, "%s MSI-X Message Data reads 0x%08" PRIx32
                       " after writing 0x%08x with Memory Space Enable set", name, actual, DECODED);
        return (int)failures;
    }
    if (machine_command_update(probe->fd, PCI_COMMAND_MEMORY, 0, NULL, error, error_size) < 0 ||
        machine_phys_read32(address, &actual, error, error_size) < 0)
        return -1;
    if (actual == DECODED)
        MACHINE_REPORT(failures, "%s BAR %u still returns the register value with Memory Space "
                       "Enable clear", name, probe->bar.index);
    if (machine_phys_write32(address, DROPPED, error, error_size) < 0 ||
        machine_command_update(probe->fd, 0, PCI_COMMAND_MEMORY, NULL, error, error_size) < 0 ||
        machine_phys_read32(address, &actual, error, error_size) < 0)
        return -1;
    if (actual == DROPPED)
        MACHINE_REPORT(failures, "%s BAR %u accepted a write with Memory Space Enable clear",
                       name, probe->bar.index);
    else if (actual != DECODED)
        MACHINE_REPORT(failures, "%s MSI-X Message Data reads 0x%08" PRIx32 " after decode "
                       "returned, expected 0x%08x", name, actual, DECODED);
    if (machine_phys_write32(address, original, error, error_size) < 0)
        return -1;
    return (int)failures;
}

static test_result_t memory_space_enable(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_probe *probes;
    size_t count;
    if (machine_probes(&probes, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (!count) {
        machine_probes_release(probes, count);
        TSKIP("no driverless function has an MSI-X table in a memory BAR");
    }
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status >= 0 && i < count; ++i)
        if ((status = check_probe(&probes[i], error, sizeof(error))) > 0)
            failures += (unsigned)status;
    machine_probes_release(probes, count);
    if (status < 0)
        TINFRA("%s", error);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0020, memory_space_enable,
                      "Clearing Memory Space Enable stops BAR decode until it is set again",
                      MACHINE_PCIE_6_4, "7.5.1.1.3");
