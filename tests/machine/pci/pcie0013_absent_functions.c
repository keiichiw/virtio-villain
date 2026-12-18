/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0013: Absent functions read all ones and ignore writes.
 *
 * PCIe Base 6.4 section 7.3.1 completes any configuration request to an
 * unimplemented bus, device or function with Unsupported Request status,
 * and the section 2.3.2 implementation note has the Root Complex return
 * all ones for such reads. Section 7.5.1.1.9 makes functions 1 to 7 of a
 * device without the Multi-Function bit absent. Every function inside an
 * MCFG bus range that Linux did not enumerate must therefore read all ones,
 * and a write to it must not reach an enumerated function. Unpopulated
 * buses are sampled at function 0 of each device.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/mmio.h"

#define MAX_REGIONS 16
#define SCRATCH 0xa5

static int present(const struct machine_function *functions, size_t count, unsigned segment,
                   unsigned bus, unsigned device, unsigned function)
{
    for (size_t i = 0; i < count; ++i)
        if (functions[i].domain == segment && functions[i].bus == bus &&
            functions[i].device == device && functions[i].function == function)
            return 1;
    return 0;
}

static int populated(const struct machine_function *functions, size_t count, unsigned segment,
                     unsigned bus)
{
    for (size_t i = 0; i < count; ++i)
        if (functions[i].domain == segment && functions[i].bus == bus)
            return 1;
    return 0;
}

static unsigned check_region(const struct machine_ecam *region,
                             const struct machine_function *functions, size_t count)
{
    unsigned failures = 0;
    for (unsigned bus = region->start_bus; bus <= region->end_bus; ++bus) {
        int busy = populated(functions, count, region->segment, bus);
        uint8_t lines[32][8] = {{0}};
        for (unsigned device = 0; device < 32; ++device)
            for (unsigned function = 0; function < 8; ++function)
                if (present(functions, count, region->segment, bus, device, function))
                    lines[device][function] = rig_mmio_read8(
                        machine_ecam_config(region, bus, device, function) + PCI_INTERRUPT_LINE);
        for (unsigned device = 0; device < 32; ++device) {
            for (unsigned function = 0; function < (busy ? 8u : 1u); ++function) {
                if (present(functions, count, region->segment, bus, device, function))
                    continue;
                volatile uint8_t *config = machine_ecam_config(region, bus, device, function);
                uint32_t id = rig_mmio_read32(config + PCI_VENDOR_ID);
                if (id != UINT32_MAX)
                    MACHINE_REPORT(failures, "absent %04x:%02x:%02x.%u reads ID 0x%08" PRIx32
                                   ", expected all ones", region->segment, bus, device,
                                   function, id);
                if (!busy)
                    continue;
                rig_mmio_write8(config + PCI_INTERRUPT_LINE, SCRATCH);
                id = rig_mmio_read32(config + PCI_VENDOR_ID);
                if (id != UINT32_MAX)
                    MACHINE_REPORT(failures, "absent %04x:%02x:%02x.%u reads ID 0x%08" PRIx32
                                   " after a write", region->segment, bus, device, function, id);
            }
        }
        for (unsigned device = 0; busy && device < 32; ++device) {
            for (unsigned function = 0; function < 8; ++function) {
                if (!present(functions, count, region->segment, bus, device, function))
                    continue;
                volatile uint8_t *config = machine_ecam_config(region, bus, device, function);
                uint8_t line = rig_mmio_read8(config + PCI_INTERRUPT_LINE);
                if (line == lines[device][function])
                    continue;
                MACHINE_REPORT(failures, "%04x:%02x:%02x.%u Interrupt Line changed from 0x%02x"
                               " to 0x%02x by writes to absent functions", region->segment,
                               bus, device, function, lines[device][function], line);
                rig_mmio_write8(config + PCI_INTERRUPT_LINE, lines[device][function]);
            }
        }
    }
    return failures;
}

static test_result_t absent_functions(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_ecam regions[MAX_REGIONS];
    size_t region_count;
    struct machine_function *functions;
    size_t count;
    if (machine_ecam_regions(regions, MAX_REGIONS, &region_count, error, sizeof(error)) < 0)
        TFAIL("%s", error);
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    for (size_t i = 0; i < region_count; ++i) {
        if (machine_ecam_map(&regions[i], error, sizeof(error)) < 0) {
            free(functions);
            TINFRA("%s", error);
        }
        failures += check_region(&regions[i], functions, count);
        machine_ecam_unmap(&regions[i]);
    }
    free(functions);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0013, absent_functions,
                      "Absent functions in MCFG ranges read all ones and ignore writes",
                      MACHINE_PCIE_6_4, "7.3.1");
