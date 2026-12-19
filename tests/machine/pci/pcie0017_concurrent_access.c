/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0017: Configuration mechanisms used from several vCPUs at once.
 *
 * PCIe Base 6.4 section 7.2.2 gives every function its own ECAM page and
 * section 7.2.1 keeps CONFIG_ADDRESS and CONFIG_DATA for segment 0.
 * Requests for different functions must not disturb each other. One vCPU
 * reads the ID and class registers of a function through CF8h/CFCh, or
 * through ECAM where the PCI-compatible mechanism is absent. A second vCPU
 * writes and reads the Interrupt Line of another function through ECAM. A
 * third thread moves the BAR of a driverless function through ECAM and
 * checks that it decodes at each base. Every read must return the expected
 * value, and the VMM and the functions must keep working.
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

#define DURATION_MS 2000
#define MOVED 0x6d6f7665u

struct counter {
    unsigned long done, wrong;
    uint64_t first_actual, first_expected;
    unsigned first_offset;
};

struct shared {
    atomic_int stop;
    int legacy;
    /* Reader */
    const struct machine_function *read_function;
    volatile uint8_t *read_config;
    uint32_t expected[2];
    struct counter reads;
    /* Writer */
    volatile uint8_t *write_config;
    struct counter writes;
    /* Mover */
    struct machine_probe *probe;
    volatile uint8_t *move_config;
    uint64_t bases[2];
    volatile uint8_t *registers[2];
    struct counter moves;
    int pinned[2];
};

static void miss(struct counter *counter, unsigned offset, uint64_t actual, uint64_t expected)
{
    if (!counter->wrong++) {
        counter->first_offset = offset;
        counter->first_actual = actual;
        counter->first_expected = expected;
    }
}

static void *reader(void *argument)
{
    struct shared *shared = argument;
    const struct machine_function *function = shared->read_function;
    char error[MACHINE_ERROR_SIZE];
    static const unsigned offsets[2] = {PCI_VENDOR_ID, PCI_REVISION_ID};
    shared->pinned[0] = machine_pin_cpu(0, error, sizeof(error)) == 0;
    while (!atomic_load(&shared->stop)) {
        for (unsigned i = 0; i < 2; ++i) {
            uint32_t value = shared->legacy ?
                             machine_conf1_read32(machine_conf1_address(
                                 function->bus, function->device, function->function,
                                 offsets[i])) :
                             rig_mmio_read32(shared->read_config + offsets[i]);
            if (value != shared->expected[i])
                miss(&shared->reads, offsets[i], value, shared->expected[i]);
            ++shared->reads.done;
        }
    }
    return NULL;
}

static void *writer(void *argument)
{
    struct shared *shared = argument;
    char error[MACHINE_ERROR_SIZE];
    shared->pinned[1] = machine_pin_cpu(1, error, sizeof(error)) == 0;
    for (unsigned i = 0; !atomic_load(&shared->stop); ++i) {
        rig_mmio_write8(shared->write_config + PCI_INTERRUPT_LINE, (uint8_t)i);
        uint8_t value = rig_mmio_read8(shared->write_config + PCI_INTERRUPT_LINE);
        if (value != (uint8_t)i)
            miss(&shared->writes, PCI_INTERRUPT_LINE, value, (uint8_t)i);
        ++shared->writes.done;
    }
    return NULL;
}

static void *mover(void *argument)
{
    struct shared *shared = argument;
    for (uint32_t i = 0; !atomic_load(&shared->stop); ++i) {
        for (unsigned base = 1; base <= 2; ++base) {
            machine_ecam_bar_move(shared->move_config, &shared->probe->bar,
                                  shared->bases[base % 2]);
            rig_mmio_write32(shared->registers[base % 2], MOVED ^ i);
            uint32_t value = rig_mmio_read32(shared->registers[base % 2]);
            if (value != (MOVED ^ i))
                miss(&shared->moves, (unsigned)(base % 2), value, MOVED ^ i);
            ++shared->moves.done;
        }
    }
    return NULL;
}

static unsigned report(const char *what, const char *name, const struct counter *counter)
{
    unsigned failures = 0;
    if (counter->wrong)
        MACHINE_REPORT(failures, "%s: %lu of %lu %s were wrong, first at %xh read 0x%" PRIx64
                       ", expected 0x%" PRIx64, name, counter->wrong, counter->done, what,
                       counter->first_offset, counter->first_actual, counter->first_expected);
    else
        printf(RIG_TAG "-note %s: %lu %s\n", name, counter->done, what);
    return failures;
}

static int same(const struct machine_function *a, const struct machine_function *b)
{
    return a && b && a->domain == b->domain && a->bus == b->bus && a->device == b->device &&
           a->function == b->function;
}

/* Choose the mover, then the writer and the reader on distinct functions. */
static int prepare(struct shared *shared, struct machine_function *functions, size_t count,
                   struct machine_probe *probes, size_t probe_count,
                   struct rig_phys_mapping maps[5], const struct machine_function **writer_function,
                   char *error, size_t error_size)
{
    for (size_t i = 0; i < probe_count && !shared->probe; ++i) {
        uint64_t target;
        if (machine_iomem_free("/proc/iomem", probes[i].bar.address, probes[i].size, &target,
                               error, error_size) < 0)
            continue;
        if (machine_probe_enable(&probes[i], error, error_size) < 0 ||
            machine_ecam_function(&probes[i].function, &maps[2], error, error_size) < 0)
            return -1;
        shared->probe = &probes[i];
        shared->move_config = maps[2].base;
        shared->bases[0] = probes[i].bar.address;
        shared->bases[1] = target;
        for (unsigned base = 0; base < 2; ++base) {
            uint64_t address = machine_probe_register(&probes[i], shared->bases[base]);
            if (rig_phys_map(&maps[3 + base], address, 4) < 0) {
                snprintf(error, error_size, "cannot map 0x%" PRIx64 ": %s", address,
                         strerror(errno));
                return -1;
            }
            shared->registers[base] = maps[3 + base].base;
        }
    }
    const struct machine_function *mover_function = shared->probe ? &shared->probe->function
                                                                  : NULL;
    for (size_t i = 0; i < count && !*writer_function; ++i) {
        if (same(&functions[i], mover_function))
            continue;
        if (machine_ecam_function(&functions[i], &maps[1], error, error_size) < 0)
            return -1;
        if (machine_ecam_line_writable(maps[1].base)) {
            *writer_function = &functions[i];
            shared->write_config = maps[1].base;
        } else {
            rig_phys_unmap(&maps[1]);
        }
    }
    for (size_t i = 0; i < count && !shared->read_function; ++i) {
        if (same(&functions[i], mover_function) || same(&functions[i], *writer_function) ||
            (shared->legacy && functions[i].domain))
            continue;
        if (machine_ecam_function(&functions[i], &maps[0], error, error_size) < 0)
            return -1;
        shared->read_function = &functions[i];
        shared->read_config = maps[0].base;
        shared->expected[0] = rig_mmio_read32(maps[0].base + PCI_VENDOR_ID);
        shared->expected[1] = rig_mmio_read32(maps[0].base + PCI_REVISION_ID);
    }
    return 0;
}

static test_result_t concurrent_access(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    if (sysconf(_SC_NPROCESSORS_ONLN) < 2)
        TSKIP("the guest has fewer than two online CPUs");
    struct shared shared = {0};
    shared.legacy = machine_conf1_open(error, sizeof(error));
    if (shared.legacy < 0)
        TINFRA("%s", error);
    struct machine_function *functions;
    struct machine_probe *probes;
    size_t count, probe_count;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_probes(&probes, &probe_count, error, sizeof(error)) < 0) {
        free(functions);
        TINFRA("%s", error);
    }
    struct rig_phys_mapping maps[5] = {{0}};
    const struct machine_function *writer_function = NULL;
    uint8_t line = 0;
    int status = prepare(&shared, functions, count, probes, probe_count, maps, &writer_function,
                         error, sizeof(error));
    unsigned failures = 0;
    pthread_t handles[3];
    void *(*bodies[3])(void *) = {reader, writer, mover};
    int enabled[3] = {shared.read_function != NULL, writer_function != NULL,
                      shared.probe != NULL};
    if (status == 0 && enabled[1])
        line = rig_mmio_read8(shared.write_config + PCI_INTERRUPT_LINE);
    if (status == 0 && enabled[0] + enabled[1] + enabled[2] < 2) {
        status = -2;
    } else if (status == 0) {
        for (unsigned i = 0; i < 3; ++i) {
            if (!enabled[i])
                continue;
            if (pthread_create(&handles[i], NULL, bodies[i], &shared)) {
                enabled[i] = 0;
                status = -1;
                snprintf(error, sizeof(error), "cannot start the access threads");
                break;
            }
        }
        struct timespec duration = {DURATION_MS / 1000, (DURATION_MS % 1000) * 1000000L};
        if (status == 0)
            nanosleep(&duration, NULL);
        atomic_store(&shared.stop, 1);
        for (unsigned i = 0; i < 3; ++i)
            if (enabled[i])
                pthread_join(handles[i], NULL);
        if (status == 0 && ((enabled[0] && !shared.pinned[0]) ||
                            (enabled[1] && !shared.pinned[1]))) {
            status = -1;
            snprintf(error, sizeof(error), "cannot pin the access threads to CPUs 0 and 1");
        }
    }
    if (status == 0) {
        if (enabled[0])
            failures += report(shared.legacy ? "CF8h/CFCh reads" : "ECAM reads",
                               machine_pci_name(shared.read_function), &shared.reads);
        if (enabled[1])
            failures += report("Interrupt Line writes", machine_pci_name(writer_function),
                               &shared.writes);
        if (enabled[2])
            failures += report("BAR moves with decode checks",
                               machine_pci_name(&shared.probe->function), &shared.moves);
    }
    if (enabled[1] && shared.write_config)
        rig_mmio_write8(shared.write_config + PCI_INTERRUPT_LINE, line);
    if (shared.probe && shared.move_config)
        machine_ecam_bar_move(shared.move_config, &shared.probe->bar, shared.bases[0]);
    for (unsigned i = 0; i < 5; ++i)
        if (maps[i].mapping)
            rig_phys_unmap(&maps[i]);
    machine_probes_release(probes, probe_count);
    free(functions);
    if (status == -1)
        TINFRA("%s", error);
    if (status == -2)
        TSKIP("fewer than two distinct functions can take part");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0017, concurrent_access,
                      "CF8h/CFCh, ECAM and BAR moves from several vCPUs stay consistent",
                      MACHINE_PCIE_6_4, "7.2.2");
