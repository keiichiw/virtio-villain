/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0027: Half written 64 bit BARs take effect with decode enabled.
 *
 * PCIe Base 6.4 section 7.5.1.2.1 requires that a BAR can be configured to
 * any appropriately aligned address, and a 64 bit BAR spans two registers
 * that software writes one at a time. With Memory Space Enable set, the BAR
 * decodes a mixed address between the two writes, including one above the
 * guest physical address width. After each sequence the BAR must hold the
 * final base, the function must decode there and a write to the previous
 * base must no longer reach it.
 */
#include <inttypes.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/pci.h"

#define MOVED 0x6c6f6869u
#define STALE 0x6f6c6462u

static int write_half(const struct machine_probe *probe, unsigned half, uint32_t value,
                      char *error, size_t error_size)
{
    if (!half)
        value = (value & ~UINT32_C(0xf)) | probe->bar.flags;
    return pci_cfg_write_checked(probe->fd, PCI_BASE_ADDRESS_0 + 4 * (probe->bar.index + half),
                                 &value, sizeof(value), error, error_size);
}

/* Check decode at base and that a write to previous does not reach the function. */
static int check_decode(const struct machine_probe *probe, uint64_t base, uint64_t previous,
                        const char *step, char *error, size_t error_size)
{
    const char *name = machine_pci_name(&probe->function);
    struct machine_bar bar;
    uint32_t actual;
    unsigned failures = 0;
    if (machine_bar_read(probe->fd, probe->bar.index, &bar, error, error_size) < 0)
        return -1;
    if (bar.address == previous && previous != base) {
        MACHINE_REPORT(failures, "%s BAR %u kept 0x%" PRIx64 " after %s with decode enabled,"
                       " expected 0x%" PRIx64, name, bar.index, bar.address, step, base);
        return (int)failures;
    }
    if (bar.address != base) {
        MACHINE_REPORT(failures, "%s BAR %u reads 0x%" PRIx64 " after %s, expected 0x%" PRIx64,
                       name, bar.index, bar.address, step, base);
        return (int)failures;
    }
    if (machine_probe_roundtrip(probe, base, MOVED, &actual, error, error_size) < 0)
        return -1;
    if (actual != MOVED) {
        MACHINE_REPORT(failures, "%s does not decode at 0x%" PRIx64 " after %s",
                       name, base, step);
        return (int)failures;
    }
    if (previous == base)
        return 0;
    if (machine_phys_write32(machine_probe_register(probe, previous), STALE,
                             error, error_size) < 0 ||
        machine_phys_read32(machine_probe_register(probe, base), &actual, error, error_size) < 0)
        return -1;
    if (actual == STALE)
        MACHINE_REPORT(failures, "%s still decodes writes at 0x%" PRIx64 " after %s",
                       name, previous, step);
    return (int)failures;
}

/* Return violations, -1 on infrastructure errors and -2 when no free range exists. */
static int check_probe(struct machine_probe *probe, char *error, size_t error_size)
{
    const char *name = machine_pci_name(&probe->function);
    const uint64_t original = probe->bar.address;
    uint64_t target;
    uint32_t saved;
    if (machine_probe_enable(probe, error, error_size) < 0 ||
        machine_phys_read32(machine_probe_register(probe, original), &saved,
                            error, error_size) < 0)
        return -1;
    if (machine_iomem_free("/proc/iomem", original, probe->size, &target, error, error_size) < 0) {
        printf(RIG_TAG "-note %s: %s\n", name, error);
        return -2;
    }
    int failures = 0, result;
    struct {
        const char *step;
        unsigned first_half;
        uint32_t first;
        unsigned second_half;
        uint32_t second;
        uint64_t base;
        uint64_t previous;
    } sequences[] = {
        {"writing the low half first", 0, (uint32_t)target, 1, (uint32_t)(target >> 32),
         target, original},
        {"writing the high half first", 1, (uint32_t)(original >> 32), 0, (uint32_t)original,
         original, target},
        {"a high half above the physical width", 1, UINT32_MAX, 1, (uint32_t)(original >> 32),
         original, original},
        {"a low half of all ones", 0, UINT32_MAX, 0, (uint32_t)original,
         original, original},
    };
    for (size_t i = 0; i < sizeof(sequences) / sizeof(sequences[0]); ++i) {
        if (write_half(probe, sequences[i].first_half, sequences[i].first, error, error_size) < 0 ||
            write_half(probe, sequences[i].second_half, sequences[i].second,
                       error, error_size) < 0)
            return -1;
        result = check_decode(probe, sequences[i].base, sequences[i].previous,
                              sequences[i].step, error, error_size);
        if (result < 0)
            return -1;
        failures += result;
        if (result)
            break;
    }
    struct machine_bar bar = probe->bar;
    if (machine_bar_move(probe->fd, &bar, original, error, error_size) < 0 ||
        machine_phys_write32(machine_probe_register(probe, original), saved,
                             error, error_size) < 0)
        return -1;
    return failures;
}

static test_result_t partial_update(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_probe *probes;
    size_t count, checked = 0;
    if (machine_probes(&probes, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status != -1 && i < count; ++i) {
        if (!probes[i].bar.is64)
            continue;
        status = check_probe(&probes[i], error, sizeof(error));
        if (status >= 0) {
            failures += (unsigned)status;
            ++checked;
        }
    }
    machine_probes_release(probes, count);
    if (status == -1)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no driverless MSI-X function with a 64 bit BAR and a free window range");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0027, partial_update,
                      "Half written 64 bit BARs recover and decode only at the final base",
                      MACHINE_PCIE_6_4, "7.5.1.2.1");
