/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0059: Errors of a function reach the AER registers of the root port.
 *
 * PCIe Base 6.4 section 6.2 logs an error in the status register of the
 * detecting function and sends an error Message to the root port, which
 * records its class and the Requester ID, sections 7.8.4.10 and 7.8.4.11,
 * and raises the interrupt that the Root Error Command register enables.
 * The first unmasked uncorrectable error also sets the First Error Pointer
 * and the Header Log. A masked error sets only its status bit, section
 * 6.2.3.2.2. SERR# Enable lets uncorrectable errors through without the
 * enables in Device Control. All status bits are cleared by writing a 1. The
 * sidecar injects these errors into a function below a root port. The root port sends its MSI-X message into a page of
 * RAM, where the test sees it. Linux leaves the port alone.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/port.h"
#include "rig/pci.h"
#include "rig/util.h"

#define PCI_EXT_CAP_ID_AER 0x0001
#define AER_UNCORRECTABLE_STATUS 0x04
#define AER_UNCORRECTABLE_MASK 0x08
#define AER_UNCORRECTABLE_SEVERITY 0x0c
#define AER_CORRECTABLE_STATUS 0x10
#define AER_CORRECTABLE_MASK 0x14
#define AER_CAPABILITIES 0x18
#define AER_HEADER_LOG 0x1c
#define AER_ROOT_COMMAND 0x2c
#define AER_ROOT_STATUS 0x30
#define AER_ROOT_SOURCE 0x34
#define ROOT_CORRECTABLE 0x01u
#define ROOT_UNCORRECTABLE 0x04u
#define ROOT_FIRST_FATAL 0x10u
#define ROOT_NONFATAL 0x20u
#define ROOT_FATAL 0x40u
#define ROOT_STATUS_BITS 0x7fu
#define DEVCTL_REPORTING 0x000fu
#define COMMAND_BITS 0x0106u
#define BRIDGE_SERR 0x0002u
/* The sidecar injects the same bits and header. */
#define BAD_TLP (1u << 6)
#define UNSUPPORTED_REQUEST (1u << 20)
#define COMPLETION_TIMEOUT (1u << 14)
#define COMPLETER_ABORT (1u << 15)
#define MALFORMED_TLP (1u << 18)
#define TIMEOUT_MS 5000

struct target {
    int fd;
    unsigned aer;
    uint8_t express;
    unsigned id;
    const char *name, *path;
};

struct state {
    struct target port, device;
    volatile uint32_t *messages;
    unsigned vectors, failures;
    int status;
    char error[MACHINE_ERROR_SIZE];
};

static uint32_t get(struct state *state, const struct target *target, unsigned offset)
{
    uint32_t value = 0;
    if (machine_cfg_read(target->fd, offset, 4, &value, state->error, sizeof(state->error)) < 0)
        state->status = -1;
    return value;
}

static void put(struct state *state, const struct target *target, unsigned offset, size_t size,
                uint32_t value)
{
    if (machine_cfg_write(target->fd, offset, size, value, state->error,
                          sizeof(state->error)) < 0)
        state->status = -1;
}

static void clear_errors(struct state *state)
{
    const struct target *targets[] = {&state->device, &state->port};
    for (unsigned i = 0; i < 2; ++i) {
        put(state, targets[i], targets[i]->aer + AER_UNCORRECTABLE_STATUS, 4, UINT32_MAX);
        put(state, targets[i], targets[i]->aer + AER_CORRECTABLE_STATUS, 4, UINT32_MAX);
        put(state, targets[i], targets[i]->express + PCI_EXP_DEVSTA, 2, 0x000f);
    }
    put(state, &state->port, state->port.aer + AER_ROOT_STATUS, 4, ROOT_STATUS_BITS);
    memset((void *)(uintptr_t)state->messages, 0, PAGE_SIZE);
}

static int prepare(struct state *state)
{
    const struct target *targets[] = {&state->device, &state->port};
    uint32_t value;
    for (unsigned i = 0; i < 2; ++i) {
        const struct target *target = targets[i];
        value = get(state, target, target->express + PCI_EXP_DEVCTL);
        put(state, target, target->express + PCI_EXP_DEVCTL, 2, value | DEVCTL_REPORTING);
        put(state, target, PCI_COMMAND, 2, get(state, target, PCI_COMMAND) | COMMAND_BITS);
        put(state, target, target->aer + AER_UNCORRECTABLE_MASK, 4, COMPLETER_ABORT);
        put(state, target, target->aer + AER_CORRECTABLE_MASK, 4, 0);
        put(state, target, target->aer + AER_UNCORRECTABLE_SEVERITY, 4, MALFORMED_TLP);
    }
    value = get(state, &state->port, PCI_BRIDGE_CONTROL & ~3u) >> 16;
    put(state, &state->port, PCI_BRIDGE_CONTROL, 2, value | BRIDGE_SERR);
    put(state, &state->port, state->port.aer + AER_ROOT_COMMAND, 4, 7);
    return state->status;
}

/* Let every MSI-X vector of the port write its number plus one to its own DWORD. */
static int route_messages(struct state *state)
{
    unsigned bar_index;
    uint64_t offset;
    struct machine_bar bar;
    uint8_t msix;
    uint32_t control;
    char *error = state->error;
    size_t size = sizeof(state->error);
    int found = machine_msix_table(state->port.fd, &bar_index, &offset, error, size);
    if (found <= 0)
        return found;
    if (machine_pci_capability(state->port.fd, PCI_CAP_ID_MSIX, &msix, error, size) < 0 ||
        machine_cfg_read(state->port.fd, msix + PCI_MSIX_FLAGS, 2, &control, error, size) < 0 ||
        machine_bar_read(state->port.fd, bar_index, &bar, error, size) < 0)
        return -1;
    uint64_t page = rig_virt_to_phys((void *)(uintptr_t)state->messages);
    state->vectors = (control & 0x7ff) + 1;
    for (unsigned i = 0; i < state->vectors; ++i) {
        uint64_t entry = bar.address + offset + 16 * i, target = page + 4 * i;
        if (machine_phys_write32(entry, (uint32_t)target, error, size) < 0 ||
            machine_phys_write32(entry + 4, (uint32_t)(target >> 32), error, size) < 0 ||
            machine_phys_write32(entry + 8, i + 1, error, size) < 0 ||
            machine_phys_write32(entry + 12, 0, error, size) < 0)
            return -1;
    }
    return machine_cfg_write(state->port.fd, msix + PCI_MSIX_FLAGS, 2,
                             (control & ~(uint32_t)PCI_MSIX_FLAGS_MASKALL) |
                             PCI_MSIX_FLAGS_ENABLE, error, size) < 0 ? -1 : 1;
}

static int logged(void *pointer)
{
    struct state *state = pointer;
    return get(state, &state->device, state->device.aer + AER_UNCORRECTABLE_STATUS) ||
           get(state, &state->device, state->device.aer + AER_CORRECTABLE_STATUS) ||
           state->status < 0;
}

/* Expect the root status bits, the source and a message on the reported vector. */
static void check_root(struct state *state, const char *error, uint32_t bits, int correctable)
{
    uint32_t status = get(state, &state->port, state->port.aer + AER_ROOT_STATUS);
    uint32_t source = get(state, &state->port, state->port.aer + AER_ROOT_SOURCE);
    unsigned vector = status >> 27;
    if ((status & ROOT_STATUS_BITS) != bits)
        MACHINE_REPORT(state->failures, "%s: Root Error Status reads 0x%08" PRIx32 ", expected"
                       " bits 0x%02" PRIx32, error, status, bits);
    source = correctable ? source & 0xffff : source >> 16;
    if (bits && source != state->device.id)
        MACHINE_REPORT(state->failures, "%s: the source is 0x%04" PRIx32 ", the function has"
                       " 0x%04x", error, source, state->device.id);
    if (!state->vectors)
        return;
    uint32_t message = vector < state->vectors ? state->messages[vector] : 0;
    if (bits && message != vector + 1)
        MACHINE_REPORT(state->failures, "%s: no message arrives on vector %u of the root port",
                       error, vector);
    for (unsigned i = 0; !bits && i < state->vectors; ++i)
        if (state->messages[i])
            MACHINE_REPORT(state->failures, "%s: the root port sends a message on vector %u",
                           error, i);
}

static void inject(struct state *state, const char *request, const char *error,
                   uint32_t uncorrectable, uint32_t correctable, uint32_t root)
{
    clear_errors(state);
    machine_host_request(request);
    if (machine_wait(logged, state, TIMEOUT_MS) <= 0) {
        MACHINE_REPORT(state->failures, "%s: no status bit of the function is set within 5 s",
                       error);
        return;
    }
    /* The message follows the status bit. */
    usleep(100000);
    uint32_t status = get(state, &state->device, state->device.aer + AER_UNCORRECTABLE_STATUS);
    uint32_t other = get(state, &state->device, state->device.aer + AER_CORRECTABLE_STATUS);
    if (status != uncorrectable || other != correctable)
        MACHINE_REPORT(state->failures, "%s: the status registers read 0x%08" PRIx32 " and"
                       " 0x%08" PRIx32 ", expected 0x%08" PRIx32 " and 0x%08" PRIx32, error,
                       status, other, uncorrectable, correctable);
    uint32_t pointer = get(state, &state->device, state->device.aer + AER_CAPABILITIES) & 0x1f;
    if (uncorrectable && root && pointer != (unsigned)__builtin_ctz(uncorrectable))
        MACHINE_REPORT(state->failures, "%s: the First Error Pointer reads %" PRIu32
                       ", expected %d", error, pointer, __builtin_ctz(uncorrectable));
    check_root(state, error, root, correctable != 0);
    clear_errors(state);
    if (get(state, &state->device, state->device.aer + AER_UNCORRECTABLE_STATUS) ||
        get(state, &state->device, state->device.aer + AER_CORRECTABLE_STATUS) ||
        (get(state, &state->port, state->port.aer + AER_ROOT_STATUS) & ROOT_STATUS_BITS))
        MACHINE_REPORT(state->failures, "%s: a status bit survives a write of 1", error);
}

static void check_header(struct state *state)
{
    static const uint32_t header[4] = {0x11223344, 0x55667788, 0x99aabbcc, 0xddeeff00};
    unsigned swapped = 0;
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t value = get(state, &state->device, state->device.aer + AER_HEADER_LOG + 4 * i);
        swapped += value == __builtin_bswap32(header[i]);
        if (value != header[i] && value != __builtin_bswap32(header[i]))
            MACHINE_REPORT(state->failures, "Header Log DWORD %u reads 0x%08" PRIx32
                           ", expected 0x%08" PRIx32, i, value, header[i]);
    }
    if (swapped)
        printf(RIG_TAG "-note the Header Log holds the injected DWORDs in reverse byte order\n");
}

/* SERR# Enable alone has to let uncorrectable errors through, section 7.5.1.1.3. */
static void check_serr(struct state *state)
{
    unsigned offset = state->device.express + PCI_EXP_DEVCTL;
    uint32_t control = get(state, &state->device, offset) & 0xffff;
    put(state, &state->device, offset, 2, control & ~DEVCTL_REPORTING);
    inject(state, "aer-serr", "Completion Timeout with only SERR# Enable", COMPLETION_TIMEOUT, 0,
           ROOT_UNCORRECTABLE | ROOT_NONFATAL);
    put(state, &state->device, offset, 2, control);
}

static int find_targets(struct state *state, const struct machine_port *ports, size_t port_count,
                        const struct machine_express *functions, size_t count)
{
    for (size_t p = 0; p < port_count; ++p) {
        if (machine_port_type(&ports[p]) != PCI_EXP_TYPE_ROOT_PORT || !ports[p].secondary)
            continue;
        for (size_t i = 0; i < count; ++i) {
            const struct machine_function *function = &functions[i].function;
            if (function->bus != ports[p].secondary ||
                function->domain != ports[p].function.domain || !functions[i].express)
                continue;
            state->port = (struct target){.fd = ports[p].fd, .express = ports[p].express,
                                          .name = machine_pci_name(&ports[p].function),
                                          .path = ports[p].function.path};
            state->device = (struct target){
                .fd = functions[i].fd, .express = functions[i].express,
                .id = function->bus << 8 | function->device << 3 | function->function,
                .name = machine_pci_name(function)};
            int port = machine_extended_capability(state->port.fd, PCI_EXT_CAP_ID_AER, 0,
                                                   &state->port.aer, state->error,
                                                   sizeof(state->error));
            int device = machine_extended_capability(state->device.fd, PCI_EXT_CAP_ID_AER, 0,
                                                     &state->device.aer, state->error,
                                                     sizeof(state->error));
            if (port < 0 || device < 0)
                return -1;
            if (port && device)
                return 1;
        }
    }
    return 0;
}

static test_result_t error_reporting(void *context)
{
    (void)context;
    static struct state state;
    struct machine_port *ports;
    struct machine_express *functions;
    size_t port_count, count;
    if (!machine_host_available())
        TSKIP("the sidecar cannot inject PCI Express errors on this VMM");
    if (machine_ports(&ports, &port_count, state.error, sizeof(state.error)) < 0)
        TINFRA("%s", state.error);
    if (machine_express_functions(&functions, &count, state.error, sizeof(state.error)) < 0) {
        machine_ports_release(ports, port_count);
        TINFRA("%s", state.error);
    }
    state.messages = rig_alloc_pages(1);
    state.status = find_targets(&state, ports, port_count, functions, count);
    int found = state.status > 0;
    if (found) {
        state.status = 0;
        printf(RIG_TAG "-note errors of %s are reported to %s\n", state.device.name,
               state.port.name);
        pci_enable(state.port.path);
        if (prepare(&state) < 0 || route_messages(&state) < 0)
            state.status = -1;
    }
    if (found && state.status == 0) {
        inject(&state, "aer-correctable", "Bad TLP", 0, BAD_TLP, ROOT_CORRECTABLE);
        inject(&state, "aer-nonfatal", "Unsupported Request", UNSUPPORTED_REQUEST, 0,
               ROOT_UNCORRECTABLE | ROOT_NONFATAL);
        check_header(&state);
        inject(&state, "aer-masked", "masked Completer Abort", COMPLETER_ABORT, 0, 0);
        check_header(&state);
        inject(&state, "aer-fatal", "Malformed TLP", MALFORMED_TLP, 0,
               ROOT_UNCORRECTABLE | ROOT_FIRST_FATAL | ROOT_FATAL);
        check_serr(&state);
    }
    machine_express_release(functions, count);
    machine_ports_release(ports, port_count);
    if (state.status < 0)
        TINFRA("%s", state.error);
    if (!found)
        TSKIP("no function with AER lies below a root port with AER");
    return state.failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0059, error_reporting,
                      "Errors of a function reach the AER registers of the root port",
                      MACHINE_PCIE_6_4, "6.2");
