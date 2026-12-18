/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0025: A BAR moved inside its window decodes only at the new base.
 *
 * PCIe Base 6.4 section 7.5.1.2.1: the BAR holds the base address that the
 * function decodes, and software programs a new base with decode disabled.
 * After a move to a free range of its bridge window the function must
 * respond there with its register state intact, and a write to the
 * previous base must no longer reach it.
 */
#include <inttypes.h>
#include "machine/guest.h"
#include "machine/pci.h"

#define FIRST 0x6d6f7665u
#define SECOND 0x6e657762u
#define STALE 0x6f6c6462u

/* Return violations, -1 on infrastructure errors and -2 when no free range exists. */
static int check_probe(struct machine_probe *probe, char *error, size_t error_size)
{
    const char *name = machine_pci_name(&probe->function);
    struct machine_bar bar = probe->bar, moved;
    const uint64_t original = bar.address;
    uint64_t target;
    uint32_t saved, actual;
    unsigned failures = 0;
    if (machine_probe_enable(probe, error, error_size) < 0 ||
        machine_phys_read32(machine_probe_register(probe, original), &saved,
                            error, error_size) < 0 ||
        machine_probe_roundtrip(probe, original, FIRST, &actual, error, error_size) < 0)
        return -1;
    if (actual != FIRST) {
        MACHINE_REPORT(failures, "%s does not decode at 0x%" PRIx64 " before the move: read 0x%08"
                       PRIx32, name, original, actual);
        return (int)failures;
    }
    if (machine_iomem_free("/proc/iomem", original, probe->size, &target, error, error_size) < 0) {
        printf(RIG_TAG "-note %s: %s\n", name, error);
        return -2;
    }
    if (machine_bar_move(probe->fd, &bar, target, error, error_size) < 0 ||
        machine_bar_read(probe->fd, bar.index, &moved, error, error_size) < 0)
        return -1;
    if (moved.address != target) {
        MACHINE_REPORT(failures, "%s BAR %u reads 0x%" PRIx64 " after programming 0x%" PRIx64,
                       name, bar.index, moved.address, target);
    } else {
        if (machine_phys_read32(machine_probe_register(probe, target), &actual,
                                error, error_size) < 0)
            return -1;
        if (actual != FIRST)
            MACHINE_REPORT(failures, "%s lost its register at the new base 0x%" PRIx64
                           ": read 0x%08" PRIx32 ", expected 0x%08x", name, target, actual, FIRST);
        if (machine_probe_roundtrip(probe, target, SECOND, &actual, error, error_size) < 0)
            return -1;
        if (actual != SECOND)
            MACHINE_REPORT(failures, "%s does not decode writes at the new base 0x%" PRIx64, name,
                           target);
        if (machine_phys_write32(machine_probe_register(probe, original), STALE,
                                 error, error_size) < 0 ||
            machine_phys_read32(machine_probe_register(probe, target), &actual,
                                error, error_size) < 0)
            return -1;
        if (actual == STALE)
            MACHINE_REPORT(failures, "%s still decodes writes at the previous base 0x%" PRIx64,
                           name, original);
    }
    if (machine_bar_move(probe->fd, &bar, original, error, error_size) < 0 ||
        machine_bar_read(probe->fd, bar.index, &moved, error, error_size) < 0)
        return -1;
    if (moved.address != original) {
        MACHINE_REPORT(failures, "%s BAR %u reads 0x%" PRIx64 " after restoring 0x%" PRIx64,
                       name, bar.index, moved.address, original);
        return (int)failures;
    }
    if (machine_probe_roundtrip(probe, original, saved, &actual, error, error_size) < 0)
        return -1;
    if (actual != saved)
        MACHINE_REPORT(failures, "%s does not decode at its original base 0x%" PRIx64
                       " after moving back", name, original);
    return (int)failures;
}

static test_result_t bar_move(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_probe *probes;
    size_t count, moved = 0;
    if (machine_probes(&probes, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status != -1 && i < count; ++i) {
        status = check_probe(&probes[i], error, sizeof(error));
        if (status >= 0) {
            failures += (unsigned)status;
            ++moved;
        }
    }
    machine_probes_release(probes, count);
    if (status == -1)
        TINFRA("%s", error);
    if (!moved)
        TSKIP("no driverless MSI-X function with a free range in its bridge window");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0025, bar_move, "A BAR moved inside its window decodes only at the new base",
                      MACHINE_PCIE_6_4, "7.5.1.2.1");
