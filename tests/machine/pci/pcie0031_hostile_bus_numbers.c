/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0031: Hostile bus numbers leave the VMM running and routing intact.
 *
 * PCIe Base 6.4 sections 7.5.1.3.3 and 7.5.1.3.4 make the Secondary and
 * Subordinate Bus Numbers read write registers that section 7.3.3 uses to
 * route Configuration Requests, while section 2.2.4.1 routes Memory
 * Requests by address. For each port with a decoding function directly
 * below it, the test moves the secondary bus to an unused bus number, after
 * which the function must answer Configuration Requests there and no longer
 * at the old number. It then programs a secondary bus of 0, a subordinate
 * bus below the secondary bus and the bus range of another port, and
 * renumbers the port repeatedly while another CPU accesses the function.
 * Memory accesses must reach the function throughout. After the original
 * numbers return, every function must answer at its original location and
 * the function must still decode.
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/mmio.h"

#define MAX_REGIONS 16
#define MAX_NUMBERINGS 5
#define ROUNDS 200
#define PATTERN 0x62757365u

struct numbering {
    uint8_t secondary, subordinate;
    const char *what;
};

struct worker {
    const struct machine_probe *probe;
    atomic_int stop;
    unsigned long accesses, misses;
    int status;
    char error[MACHINE_ERROR_SIZE];
};

struct context {
    const struct machine_function *functions;
    size_t count;
    struct machine_port *ports;
    size_t port_count;
    struct machine_ecam *region;
    uint32_t *ids;
    unsigned failures;
    char *error;
    size_t error_size;
};

static uint32_t ecam_id(const struct machine_ecam *region, unsigned bus, unsigned device,
                        unsigned function)
{
    volatile uint8_t *config = machine_ecam_config(region, bus, device, function);
    return config ? rig_mmio_read32(config + PCI_VENDOR_ID) : UINT32_MAX;
}

static int set_buses(const struct machine_port *port, uint8_t secondary, uint8_t subordinate,
                     char *error, size_t error_size)
{
    return machine_cfg_write(port->fd, PCI_SECONDARY_BUS, 2,
                             secondary | (uint32_t)subordinate << 8, error, error_size);
}

/* Return 1 when value written through the probe register reads back. */
static int roundtrip(const struct machine_probe *probe, uint32_t value, char *error,
                     size_t error_size)
{
    uint64_t address = machine_probe_register(probe, probe->bar.address);
    uint32_t actual;
    int written = machine_phys_try_write32(address, value, error, error_size);
    if (written <= 0)
        return written;
    int read = machine_phys_try_read32(address, &actual, error, error_size);
    return read <= 0 ? read : actual == value;
}

static void *accessor(void *argument)
{
    struct worker *worker = argument;
    for (uint32_t i = 0; !atomic_load(&worker->stop); ++i) {
        int status = roundtrip(worker->probe, PATTERN ^ i, worker->error,
                               sizeof(worker->error));
        if (status < 0) {
            worker->status = -1;
            break;
        }
        worker->misses += !status;
        ++worker->accesses;
    }
    return NULL;
}

/* An unused bus number inside the ECAM range of the segment, or 0. */
static unsigned unused_bus(const struct context *context, unsigned segment)
{
    unsigned highest = context->region->start_bus;
    for (size_t i = 0; i < context->count; ++i)
        if (context->functions[i].domain == segment && context->functions[i].bus > highest)
            highest = context->functions[i].bus;
    for (size_t i = 0; i < context->port_count; ++i)
        if (context->ports[i].function.domain == segment &&
            context->ports[i].subordinate > highest)
            highest = context->ports[i].subordinate;
    return highest < context->region->end_bus ? highest + 1 : 0;
}

static int check_move(struct context *context, const struct machine_port *port,
                      const struct machine_probe *probe, unsigned unused, uint32_t id)
{
    const char *name = machine_pci_name(&probe->function);
    unsigned device = probe->function.device, function = probe->function.function;
    if (set_buses(port, (uint8_t)unused, (uint8_t)unused, context->error,
                  context->error_size) < 0)
        return -1;
    uint32_t moved = ecam_id(context->region, unused, device, function);
    uint32_t stale = ecam_id(context->region, port->secondary, device, function);
    if (set_buses(port, port->secondary, port->subordinate, context->error,
                  context->error_size) < 0)
        return -1;
    if (moved != id)
        MACHINE_REPORT(context->failures, "%s reads ID 0x%08" PRIx32 " at bus %02x after its"
                       " port moved the secondary bus there, expected 0x%08" PRIx32, name,
                       moved, unused, id);
    if (stale != UINT32_MAX)
        MACHINE_REPORT(context->failures, "bus %02x still answers with ID 0x%08" PRIx32
                       " after %s moved to bus %02x", port->secondary, stale, name, unused);
    return 0;
}

static int check_hostile(struct context *context, const struct machine_port *port,
                         const struct machine_probe *probe, const struct numbering *numberings,
                         size_t count)
{
    const char *name = machine_pci_name(&probe->function);
    for (size_t i = 0; i < count; ++i) {
        if (set_buses(port, numberings[i].secondary, numberings[i].subordinate, context->error,
                      context->error_size) < 0)
            return -1;
        int decoded = roundtrip(probe, PATTERN + (uint32_t)i, context->error,
                                context->error_size);
        if (set_buses(port, port->secondary, port->subordinate, context->error,
                      context->error_size) < 0 || decoded < 0)
            return -1;
        if (!decoded)
            MACHINE_REPORT(context->failures, "%s does not decode memory after its port"
                           " programmed %s", name, numberings[i].what);
    }
    struct worker worker = {.probe = probe};
    pthread_t thread;
    if (pthread_create(&thread, NULL, accessor, &worker)) {
        snprintf(context->error, context->error_size, "cannot start the access thread");
        return -1;
    }
    int status = 0;
    for (unsigned round = 0; status == 0 && round < ROUNDS; ++round)
        for (size_t i = 0; status == 0 && i < count; ++i)
            status = set_buses(port, numberings[i].secondary, numberings[i].subordinate,
                               context->error, context->error_size);
    atomic_store(&worker.stop, 1);
    pthread_join(thread, NULL);
    if (set_buses(port, port->secondary, port->subordinate, context->error,
                  context->error_size) < 0 || status < 0)
        return -1;
    if (worker.status < 0) {
        snprintf(context->error, context->error_size, "%s", worker.error);
        return -1;
    }
    printf(RIG_TAG "-note %s: %lu memory round trips during %u renumbering rounds\n", name,
           worker.accesses, ROUNDS);
    if (worker.misses)
        MACHINE_REPORT(context->failures, "%s missed %lu of %lu memory round trips while its"
                       " port changed bus numbers", name, worker.misses, worker.accesses);
    return 0;
}

static int check_port(struct context *context, const struct machine_port *port,
                      const struct machine_probe *probe)
{
    const char *name = machine_pci_name(&probe->function);
    uint32_t id = ecam_id(context->region, port->secondary, probe->function.device,
                          probe->function.function);
    int decoded = roundtrip(probe, PATTERN, context->error, context->error_size);
    if (decoded < 0)
        return -1;
    if (!decoded) {
        snprintf(context->error, context->error_size, "%s does not decode memory before the"
                 " test", name);
        return -1;
    }
    unsigned unused = unused_bus(context, port->function.domain);
    if (unused && check_move(context, port, probe, unused, id) < 0)
        return -1;
    struct numbering numberings[MAX_NUMBERINGS];
    size_t count = 0;
    numberings[count++] = (struct numbering){0, 0, "a secondary bus of 0"};
    if (port->secondary > 0)
        numberings[count++] = (struct numbering){port->secondary, (uint8_t)(port->secondary - 1),
                                                 "a subordinate bus below the secondary bus"};
    for (size_t i = 0; i < context->port_count; ++i) {
        const struct machine_port *other = &context->ports[i];
        if (other == port || other->function.domain != port->function.domain ||
            !other->secondary)
            continue;
        numberings[count++] = (struct numbering){other->secondary, other->subordinate,
                                                 "the bus range of another port"};
        break;
    }
    if (unused)
        numberings[count++] = (struct numbering){(uint8_t)unused, (uint8_t)unused,
                                                 "an unused bus number"};
    numberings[count++] = (struct numbering){port->secondary, port->subordinate,
                                             "its original bus numbers"};
    return check_hostile(context, port, probe, numberings, count);
}

static unsigned check_restored(const struct context *context, const struct machine_probe *probe,
                               char *error, size_t error_size, int *status)
{
    unsigned failures = 0;
    for (size_t i = 0; i < context->count; ++i) {
        const struct machine_function *function = &context->functions[i];
        if (function->domain != context->region->segment)
            continue;
        uint32_t id = ecam_id(context->region, function->bus, function->device,
                              function->function);
        if (id != context->ids[i])
            MACHINE_REPORT(failures, "%s reads ID 0x%08" PRIx32 " after the bus numbers were"
                           " restored, expected 0x%08" PRIx32, machine_pci_name(function), id,
                           context->ids[i]);
    }
    int decoded = roundtrip(probe, ~PATTERN, error, error_size);
    if (decoded < 0)
        *status = -1;
    else if (!decoded)
        MACHINE_REPORT(failures, "%s does not decode memory after the bus numbers were restored",
                       machine_pci_name(&probe->function));
    return failures;
}

static test_result_t hostile_bus_numbers(void *context_pointer)
{
    (void)context_pointer;
    char error[MACHINE_ERROR_SIZE];
    struct machine_ecam regions[MAX_REGIONS];
    size_t region_count, count, port_count, probe_count, checked = 0;
    struct machine_function *functions;
    struct machine_port *ports;
    struct machine_probe *probes;
    if (machine_ecam_regions(regions, MAX_REGIONS, &region_count, error, sizeof(error)) < 0 ||
        machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_ports(&ports, &port_count, error, sizeof(error)) < 0) {
        free(functions);
        TINFRA("%s", error);
    }
    if (machine_probes(&probes, &probe_count, error, sizeof(error)) < 0) {
        machine_ports_release(ports, port_count);
        free(functions);
        TINFRA("%s", error);
    }
    uint32_t *ids = calloc(count ? count : 1, sizeof(*ids));
    struct context context = {
        .functions = functions, .count = count, .ports = ports, .port_count = port_count,
        .ids = ids, .error = error, .error_size = sizeof(error),
    };
    int status = ids ? 0 : -1;
    if (status < 0)
        snprintf(error, sizeof(error), "cannot allocate the ID list");
    for (size_t p = 0; status == 0 && p < port_count; ++p) {
        struct machine_port *port = &ports[p];
        struct machine_probe *probe = NULL;
        for (size_t i = 0; !probe && i < probe_count; ++i)
            if (probes[i].function.domain == port->function.domain && port->secondary &&
                probes[i].function.bus == port->secondary)
                probe = &probes[i];
        if (!probe || !machine_port_downstream(port))
            continue;
        context.region = NULL;
        for (size_t r = 0; r < region_count; ++r)
            if (regions[r].segment == port->function.domain &&
                port->secondary >= regions[r].start_bus && port->secondary <= regions[r].end_bus)
                context.region = &regions[r];
        if (!context.region)
            continue;
        if (machine_ecam_map(context.region, error, sizeof(error)) < 0 ||
            machine_probe_enable(probe, error, sizeof(error)) < 0) {
            status = -1;
            break;
        }
        for (size_t i = 0; i < count; ++i)
            if (functions[i].domain == context.region->segment)
                ids[i] = ecam_id(context.region, functions[i].bus, functions[i].device,
                                 functions[i].function);
        status = check_port(&context, port, probe);
        if (status == 0)
            context.failures += check_restored(&context, probe, error, sizeof(error), &status);
        else
            set_buses(port, port->secondary, port->subordinate, error, sizeof(error));
        machine_ecam_unmap(context.region);
        ++checked;
    }
    machine_probes_release(probes, probe_count);
    machine_ports_release(ports, port_count);
    free(functions);
    free(ids);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no Downstream Port has a function with an MSI-X table directly below it");
    return context.failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0031, hostile_bus_numbers,
                      "Hostile bus numbers keep the VMM running and routing intact",
                      MACHINE_PCIE_6_4, "7.5.1.3.3");
