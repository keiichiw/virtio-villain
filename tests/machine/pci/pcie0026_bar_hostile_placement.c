/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0026: Hostile BAR placements leave RAM intact and the function usable.
 *
 * PCIe Base 6.4 section 7.5.1.2.1 requires that a BAR can be configured to
 * any appropriately aligned address. The guest places a decoding BAR over
 * its own RAM, over the BAR of another function, over ECAM, the local APIC
 * and the I/O APIC, at address 0, at the top of the address space and at
 * the first address above the guest physical address width. Each placement
 * is made once with decode disabled during the write, after which the BAR
 * must hold the target, and once with a direct write while decode stays
 * enabled. RAM must keep its contents, the VMM must keep running and the
 * function must decode again after the BAR returns to its original base.
 * Architectures that report decode errors, such as ARM64, may raise a bus
 * error when the guest reads a target that nothing decodes. The test
 * accepts that outcome.
 */
#include <errno.h>
#include <inttypes.h>
#include <setjmp.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/mmio.h"
#include "rig/util.h"

#define MAX_REGIONS 16
#define MAX_TARGETS 10
#define RESTORED 0x686f7374u

struct target {
    const char *name;
    uint64_t address;
    int readable;
};

struct placement {
    struct machine_ecam regions[MAX_REGIONS];
    size_t region_count;
    struct machine_madt_addresses madt;
    unsigned phys_bits;
    uint8_t *page;
    uint64_t page_address;
};

static sigjmp_buf bus_error;

static void on_bus_error(int signal)
{
    (void)signal;
    siglongjmp(bus_error, 1);
}

/* Read a target. A bus error means that nothing decodes it, which is allowed. */
static int target_read(uint64_t address, char *error, size_t error_size)
{
    struct rig_phys_mapping mapping;
    struct sigaction action = {.sa_handler = on_bus_error}, previous;
    sigemptyset(&action.sa_mask);
    if (rig_phys_map(&mapping, address, sizeof(uint32_t)) < 0) {
        snprintf(error, error_size, "cannot map 0x%" PRIx64 ": %s", address, strerror(errno));
        return -1;
    }
    if (sigaction(SIGBUS, &action, &previous) < 0) {
        snprintf(error, error_size, "cannot handle SIGBUS: %s", strerror(errno));
        rig_phys_unmap(&mapping);
        return -1;
    }
    if (!sigsetjmp(bus_error, 1))
        (void)rig_mmio_read32(mapping.base);
    sigaction(SIGBUS, &previous, NULL);
    rig_phys_unmap(&mapping);
    return 0;
}

static void fill(uint8_t *page)
{
    for (size_t i = 0; i < PAGE_SIZE; ++i)
        page[i] = (uint8_t)(i ^ 0x5a);
}

static int intact(const uint8_t *page)
{
    for (size_t i = 0; i < PAGE_SIZE; ++i)
        if (page[i] != (uint8_t)(i ^ 0x5a))
            return 0;
    return 1;
}

static size_t targets(const struct placement *placement, const struct machine_probe *probes,
                      size_t count, size_t index, struct target *list)
{
    const struct machine_probe *probe = &probes[index];
    uint64_t mask = ~(probe->size - 1);
    uint64_t limit = probe->bar.is64 ? UINT64_MAX : UINT32_MAX;
    size_t used = 0;
    list[used++] = (struct target){"guest RAM", placement->page_address & mask, 1};
    for (size_t i = 0; i < count; ++i)
        if (i != index) {
            list[used++] = (struct target){"another BAR", probes[i].bar.address & mask, 1};
            break;
        }
    for (size_t i = 0; i < placement->region_count; ++i)
        if (placement->regions[i].segment == probe->function.domain) {
            list[used++] = (struct target){"ECAM", placement->regions[i].base & mask, 1};
            break;
        }
    if (placement->madt.local_apic)
        list[used++] = (struct target){"the local APIC", placement->madt.local_apic & mask, 1};
    if (placement->madt.io_apics)
        list[used++] = (struct target){"the I/O APIC", placement->madt.io_apic[0] & mask, 1};
    list[used++] = (struct target){"address 0", 0, 1};
    list[used++] = (struct target){"the top of the address space", limit & mask,
                                   !probe->bar.is64};
    if (probe->bar.is64 && placement->phys_bits && placement->phys_bits < 64)
        list[used++] = (struct target){"the first address above the physical width",
                                       (UINT64_C(1) << placement->phys_bits) & mask, 0};
    size_t kept = 0;
    for (size_t i = 0; i < used; ++i)
        if (list[i].address <= limit)
            list[kept++] = list[i];
    return kept;
}

/* Return the BAR to its base and check decode. Return violations or -1. */
static int restore(struct machine_probe *probe, struct machine_bar *bar, const char *step,
                   char *error, size_t error_size)
{
    const char *name = machine_pci_name(&probe->function);
    struct machine_bar after;
    uint32_t actual;
    unsigned failures = 0;
    if (machine_bar_move(probe->fd, bar, probe->bar.address, error, error_size) < 0 ||
        machine_bar_read(probe->fd, bar->index, &after, error, error_size) < 0)
        return -1;
    if (after.address != probe->bar.address) {
        MACHINE_REPORT(failures, "%s BAR %u reads 0x%" PRIx64 " after restoring it from %s",
                       name, bar->index, after.address, step);
        return (int)failures;
    }
    if (machine_probe_roundtrip(probe, probe->bar.address, RESTORED, &actual,
                                error, error_size) < 0)
        return -1;
    if (actual != RESTORED)
        MACHINE_REPORT(failures, "%s does not decode at 0x%" PRIx64 " after %s",
                       name, probe->bar.address, step);
    return (int)failures;
}

static int check_probe(const struct placement *placement, struct machine_probe *probes,
                       size_t count, size_t index, char *error, size_t error_size)
{
    struct machine_probe *probe = &probes[index];
    const char *name = machine_pci_name(&probe->function);
    struct machine_bar bar = probe->bar, after;
    struct target list[MAX_TARGETS];
    size_t total = targets(placement, probes, count, index, list);
    unsigned failures = 0;
    uint32_t saved;
    char step[96];
    if (machine_probe_enable(probe, error, error_size) < 0 ||
        machine_phys_read32(machine_probe_register(probe, bar.address), &saved,
                            error, error_size) < 0)
        return -1;
    for (size_t i = 0; i < 2 * total; ++i) {
        const struct target *target = &list[i / 2];
        int direct = i % 2;
        snprintf(step, sizeof(step), "%s placement over %s",
                 direct ? "a direct" : "a disabled decode", target->name);
        if (direct) {
            if (machine_bar_write(probe->fd, &bar, target->address, error, error_size) < 0)
                return -1;
        } else if (machine_bar_move(probe->fd, &bar, target->address, error, error_size) < 0 ||
                   machine_bar_read(probe->fd, bar.index, &after, error, error_size) < 0) {
            return -1;
        } else if (after.address != target->address) {
            MACHINE_REPORT(failures, "%s BAR %u reads 0x%" PRIx64 " after %s at 0x%" PRIx64,
                           name, bar.index, after.address, step, target->address);
        }
        if (target->readable &&
            target_read(machine_probe_register(probe, target->address), error, error_size) < 0)
            return -1;
        if (!intact(placement->page))
            MACHINE_REPORT(failures, "%s BAR %u changed guest RAM during %s at 0x%" PRIx64,
                           name, bar.index, step, target->address);
        int result = restore(probe, &bar, step, error, error_size);
        if (result < 0)
            return -1;
        failures += (unsigned)result;
        if (result)
            return (int)failures;
    }
    if (machine_phys_write32(machine_probe_register(probe, probe->bar.address), saved,
                             error, error_size) < 0)
        return -1;
    return (int)failures;
}

static test_result_t hostile_placement(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct placement placement = {0};
    struct machine_probe *probes;
    size_t count;
    if (machine_ecam_regions(placement.regions, MAX_REGIONS, &placement.region_count,
                             error, sizeof(error)) < 0 ||
        machine_madt_addresses(&placement.madt, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    placement.phys_bits = machine_phys_bits();
    placement.page = rig_alloc_pages(1);
    placement.page_address = rig_virt_to_phys(placement.page);
    if (!placement.page_address)
        TINFRA("cannot translate the guest RAM page");
    fill(placement.page);
    if (machine_probes(&probes, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (!count) {
        machine_probes_release(probes, count);
        TSKIP("no driverless function has an MSI-X table in a memory BAR");
    }
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status >= 0 && i < count; ++i)
        if ((status = check_probe(&placement, probes, count, i, error, sizeof(error))) > 0)
            failures += (unsigned)status;
    machine_probes_release(probes, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!intact(placement.page))
        MACHINE_REPORT(failures, "guest RAM page at 0x%" PRIx64 " changed during the placements",
                       placement.page_address);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0026, hostile_placement,
                      "BARs placed over RAM, BARs, ECAM, APICs and invalid addresses recover",
                      MACHINE_PCIE_6_4, "7.5.1.2.1");
