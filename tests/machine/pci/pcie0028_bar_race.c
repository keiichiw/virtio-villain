/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0028: A BAR moves while another vCPU uses it.
 *
 * PCIe Base 6.4 section 7.5.1.2.1 lets software program a new base into a
 * BAR, and nothing stops another processor from accessing the old or the
 * new range meanwhile. One vCPU moves the BAR of a driverless function
 * between its original base and a free range of the same bridge window
 * through ECAM, with decode disabled during each write. Another vCPU keeps
 * writing and reading entry 0 of the MSI-X table at both bases. The VMM
 * must keep running and guest RAM must keep its contents. Afterwards the
 * BAR must hold its original base and decode only there.
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/mmio.h"
#include "rig/util.h"

#define DURATION_MS 1500
#define RESTORED 0x686f7374u
#define STALE 0x6f6c6462u

struct shared {
    volatile uint8_t *config;
    struct machine_bar bar;
    uint64_t original, target;
    volatile uint8_t *entries[2];
    atomic_int stop;
    unsigned long moves, accesses;
    int pinned[2];
};

static void *mover(void *argument)
{
    struct shared *shared = argument;
    char error[MACHINE_ERROR_SIZE];
    shared->pinned[0] = machine_pin_cpu(0, error, sizeof(error)) == 0;
    while (!atomic_load(&shared->stop)) {
        machine_ecam_bar_move(shared->config, &shared->bar, shared->target);
        machine_ecam_bar_move(shared->config, &shared->bar, shared->original);
        shared->moves += 2;
    }
    return NULL;
}

static void *accessor(void *argument)
{
    struct shared *shared = argument;
    char error[MACHINE_ERROR_SIZE];
    shared->pinned[1] = machine_pin_cpu(1, error, sizeof(error)) == 0;
    for (uint32_t i = 0; !atomic_load(&shared->stop); ++i) {
        for (unsigned base = 0; base < 2; ++base) {
            rig_mmio_write32(shared->entries[base], i);
            rig_mmio_write32(shared->entries[base] + 8, ~i);
            (void)rig_mmio_read32(shared->entries[base]);
            (void)rig_mmio_read32(shared->entries[base] + 8);
        }
        shared->accesses += 8;
    }
    return NULL;
}

static int run_threads(struct shared *shared, char *error, size_t error_size)
{
    pthread_t threads[2];
    void *(*bodies[2])(void *) = {mover, accessor};
    size_t started = 0;
    for (; started < 2; ++started)
        if (pthread_create(&threads[started], NULL, bodies[started], shared))
            break;
    if (started == 2) {
        struct timespec duration = {DURATION_MS / 1000, (DURATION_MS % 1000) * 1000000L};
        nanosleep(&duration, NULL);
    }
    atomic_store(&shared->stop, 1);
    for (size_t i = 0; i < started; ++i)
        pthread_join(threads[i], NULL);
    if (started < 2) {
        snprintf(error, error_size, "cannot start the BAR threads");
        return -1;
    }
    if (!shared->pinned[0] || !shared->pinned[1]) {
        snprintf(error, error_size, "cannot pin the BAR threads to CPUs 0 and 1");
        return -1;
    }
    return 0;
}

/* Return violations, -1 on infrastructure errors and -2 when no free range exists. */
static int check_probe(struct machine_probe *probe, char *error, size_t error_size)
{
    const char *name = machine_pci_name(&probe->function);
    struct shared shared = {.bar = probe->bar, .original = probe->bar.address};
    struct rig_phys_mapping ecam = {0}, entries[2] = {{0}};
    unsigned failures = 0;
    int status = 0;
    uint32_t saved[2], actual;
    if (machine_probe_enable(probe, error, error_size) < 0)
        return -1;
    if (machine_iomem_free("/proc/iomem", shared.original, probe->size, &shared.target,
                           error, error_size) < 0) {
        printf(RIG_TAG "-note %s: %s\n", name, error);
        return -2;
    }
    uint64_t bases[2] = {shared.original, shared.target};
    if (machine_ecam_function(&probe->function, &ecam, error, error_size) < 0)
        return -1;
    for (unsigned i = 0; status == 0 && i < 2; ++i) {
        if (rig_phys_map(&entries[i], bases[i] + probe->table_offset, 16) < 0) {
            snprintf(error, error_size, "cannot map the MSI-X table of %s at 0x%" PRIx64 ": %s",
                     name, bases[i] + probe->table_offset, strerror(errno));
            status = -1;
        } else {
            shared.entries[i] = entries[i].base;
        }
    }
    if (status == 0) {
        saved[0] = rig_mmio_read32(shared.entries[0]);
        saved[1] = rig_mmio_read32(shared.entries[0] + 8);
        shared.config = ecam.base;
        status = run_threads(&shared, error, error_size);
    }
    if (status == 0) {
        printf(RIG_TAG "-note %s: %lu BAR moves and %lu table accesses\n", name, shared.moves,
               shared.accesses);
        struct machine_bar bar;
        if (machine_bar_read(probe->fd, probe->bar.index, &bar, error, error_size) < 0)
            status = -1;
        else if (bar.address != shared.original)
            MACHINE_REPORT(failures, "%s BAR %u reads 0x%" PRIx64 " after the moves, expected"
                           " 0x%" PRIx64, name, bar.index, bar.address, shared.original);
    }
    if (status == 0 && !failures) {
        rig_mmio_write32(shared.entries[0] + 8, RESTORED);
        actual = rig_mmio_read32(shared.entries[0] + 8);
        if (actual != RESTORED)
            MACHINE_REPORT(failures, "%s does not decode at 0x%" PRIx64 " after the moves", name,
                           shared.original);
        rig_mmio_write32(shared.entries[1] + 8, STALE);
        actual = rig_mmio_read32(shared.entries[0] + 8);
        if (actual == STALE)
            MACHINE_REPORT(failures, "%s still decodes writes at 0x%" PRIx64 " after the moves",
                           name, shared.target);
        rig_mmio_write32(shared.entries[0], saved[0]);
        rig_mmio_write32(shared.entries[0] + 8, saved[1]);
    }
    for (unsigned i = 0; i < 2; ++i)
        if (entries[i].mapping)
            rig_phys_unmap(&entries[i]);
    rig_phys_unmap(&ecam);
    return status < 0 ? -1 : (int)failures;
}

static void fill(uint8_t *page)
{
    for (size_t i = 0; i < PAGE_SIZE; ++i)
        page[i] = (uint8_t)(i * 7 + 3);
}

static int intact(const uint8_t *page)
{
    for (size_t i = 0; i < PAGE_SIZE; ++i)
        if (page[i] != (uint8_t)(i * 7 + 3))
            return 0;
    return 1;
}

static test_result_t bar_race(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    if (sysconf(_SC_NPROCESSORS_ONLN) < 2)
        TSKIP("the guest has fewer than two online CPUs");
    uint8_t *canary = rig_alloc_pages(1);
    fill(canary);
    struct machine_probe *probes;
    size_t count, checked = 0;
    if (machine_probes(&probes, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status != -1 && i < count; ++i) {
        status = check_probe(&probes[i], error, sizeof(error));
        if (status >= 0) {
            failures += (unsigned)status;
            ++checked;
        }
    }
    machine_probes_release(probes, count);
    if (status == -1)
        TINFRA("%s", error);
    if (!intact(canary))
        MACHINE_REPORT(failures, "guest RAM at 0x%" PRIx64 " changed during the BAR moves",
                       rig_virt_to_phys(canary));
    if (!checked)
        TSKIP("no driverless MSI-X function with a free range in its bridge window");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0028, bar_race, "A BAR moves while another vCPU accesses both bases",
                      MACHINE_PCIE_6_4, "7.5.1.2.1");
