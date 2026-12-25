/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0053: Link Disable and Retrain Link act on the Link below a port.
 *
 * PCIe Base 6.4 section 7.5.3.7 makes Link Disable read write on Downstream
 * Ports, with writes reflected immediately, and keeps Retrain Link reading
 * 0b. While the Link is disabled, section 2.9.1 completes Non-Posted
 * Requests to the Device below with Unsupported Request status, so its
 * configuration space reads all ones, and section 7.5.3.8 clears Data Link
 * Layer Link Active when the port reports it. Once Link Disable is clear the
 * Link trains again, and the Device answers after the 100 ms of section
 * 6.6.1. Its Upstream Port handled DL_Down as a reset, so the Command
 * register that the test set before is back at its default of 0, as TD_3_21
 * of the CST checks. Finally the test sets Retrain Link many times in a row
 * while a second vCPU reads the Device. Link Training of section 7.5.3.8
 * must clear afterwards and the Device must still answer.
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/pci.h"

#define LNKSTA_TRAINING 0x0800
#define SETTLE_MS 1000
#define READY_US 100000
#define RETRAINS 200
#define HEADER_SIZE 0x40

struct below {
    const struct machine_function *function;
    int fd;
    uint32_t identity;
};

struct reader {
    int fd;
    atomic_int stop;
    atomic_ulong reads;
};

static void *read_loop(void *argument)
{
    struct reader *reader = argument;
    char error[MACHINE_ERROR_SIZE];
    if (machine_pin_cpu(1, error, sizeof(error)) < 0)
        return NULL;
    uint8_t header[HEADER_SIZE];
    while (!atomic_load(&reader->stop)) {
        if (pci_cfg_read_checked(reader->fd, 0, header, sizeof(header), error,
                                 sizeof(error)) < 0)
            break;
        atomic_fetch_add(&reader->reads, 1);
    }
    return NULL;
}

static int link_status(const struct machine_port *port, uint32_t *status, char *error,
                       size_t error_size)
{
    return machine_cfg_read(port->fd, port->express + PCI_EXP_LNKSTA, 2, status, error,
                            error_size);
}

/* Wait until the bits of mask in Link Status equal value. Return 1, 0 on timeout or -1. */
static int wait_status(const struct machine_port *port, uint32_t mask, uint32_t value,
                       char *error, size_t error_size)
{
    for (unsigned waited = 0;; ++waited) {
        uint32_t status;
        if (link_status(port, &status, error, error_size) < 0)
            return -1;
        if ((status & mask) == value)
            return 1;
        if (waited >= SETTLE_MS)
            return 0;
        usleep(1000);
    }
}

static int disable_link(const struct machine_port *port, const struct below *below,
                        uint32_t control, int reporting, uint16_t command, unsigned *failures,
                        char *error, size_t error_size)
{
    const char *name = machine_pci_name(&port->function);
    const char *device = machine_pci_name(below->function);
    uint32_t identity, after_command;
    int down = reporting ? wait_status(port, PCI_EXP_LNKSTA_DLLLA, 0, error, error_size) : 1;
    if (down < 0 || machine_cfg_read(below->fd, 0, 4, &identity, error, error_size) < 0)
        return -1;
    if (!down)
        MACHINE_REPORT(*failures, "%s keeps Data Link Layer Link Active with Link Disable set",
                       name);
    if (identity != UINT32_MAX)
        MACHINE_REPORT(*failures, "%s answers with 0x%08" PRIx32 " while the Link above it is"
                       " disabled", device, identity);
    if (machine_cfg_write(port->fd, port->express + PCI_EXP_LNKCTL, 2,
                          control & ~(PCI_EXP_LNKCTL_RL | PCI_EXP_LNKCTL_LD), error,
                          error_size) < 0)
        return -1;
    int up = reporting ? wait_status(port, PCI_EXP_LNKSTA_DLLLA, PCI_EXP_LNKSTA_DLLLA, error,
                                     error_size) : 1;
    if (up < 0)
        return -1;
    if (!up)
        MACHINE_REPORT(*failures, "%s Link stays down after Link Disable was cleared", name);
    usleep(READY_US);
    if (machine_cfg_read(below->fd, 0, 4, &identity, error, error_size) < 0 ||
        machine_cfg_read(below->fd, PCI_COMMAND, 2, &after_command, error, error_size) < 0)
        return -1;
    if (identity != below->identity)
        MACHINE_REPORT(*failures, "%s answers with 0x%08" PRIx32 " instead of 0x%08" PRIx32
                       " after its Link came back", device, identity, below->identity);
    else if (after_command & command)
        MACHINE_REPORT(*failures, "%s keeps Command 0x%04" PRIx32 " through the Link Disable,"
                       " which resets its Upstream Port", device, after_command);
    return 0;
}

static unsigned check_port(const struct machine_port *port, struct below *below,
                           char *error, size_t error_size, int *status)
{
    const char *name = machine_pci_name(&port->function);
    const char *device = machine_pci_name(below->function);
    unsigned failures = 0;
    uint32_t capabilities, control, readback, status_before, identity;
    uint8_t header[HEADER_SIZE];
    if (machine_cfg_read(port->fd, port->express + PCI_EXP_LNKCAP, 4, &capabilities, error,
                         error_size) < 0 ||
        machine_cfg_read(port->fd, port->express + PCI_EXP_LNKCTL, 2, &control, error,
                         error_size) < 0 ||
        link_status(port, &status_before, error, error_size) < 0 ||
        pci_cfg_read_checked(below->fd, 0, header, sizeof(header), error, error_size) < 0)
        goto fail;
    int reporting = (capabilities & PCI_EXP_LNKCAP_DLLLA) &&
                    (status_before & PCI_EXP_LNKSTA_DLLLA);
    uint16_t command = PCI_COMMAND_MEMORY | 0x0004;
    pci_enable(below->function->path);
    if (pci_cfg_write_checked(below->fd, PCI_COMMAND, &command, 2, error, error_size) < 0 ||
        machine_cfg_write(port->fd, port->express + PCI_EXP_LNKCTL, 2,
                          (control & ~PCI_EXP_LNKCTL_RL) | PCI_EXP_LNKCTL_LD, error,
                          error_size) < 0 ||
        machine_cfg_read(port->fd, port->express + PCI_EXP_LNKCTL, 2, &readback, error,
                         error_size) < 0)
        goto fail;
    if (!(readback & PCI_EXP_LNKCTL_LD))
        MACHINE_REPORT(failures, "%s Link Disable reads 0 right after a write of 1", name);
    else if (disable_link(port, below, control, reporting, command, &failures, error,
                          error_size) < 0)
        goto fail;
    struct reader reader = {.fd = below->fd};
    pthread_t thread;
    if (pthread_create(&thread, NULL, read_loop, &reader)) {
        snprintf(error, error_size, "cannot start the reader thread");
        goto fail;
    }
    int written = 0;
    for (unsigned i = 0; i < RETRAINS; ++i) {
        if (machine_cfg_write(port->fd, port->express + PCI_EXP_LNKCTL, 2,
                              (control & ~PCI_EXP_LNKCTL_LD) | PCI_EXP_LNKCTL_RL, error,
                              error_size) < 0 ||
            machine_cfg_read(port->fd, port->express + PCI_EXP_LNKCTL, 2, &readback, error,
                             error_size) < 0) {
            written = -1;
            break;
        }
        if (readback & PCI_EXP_LNKCTL_RL)
            written = 1;
    }
    atomic_store(&reader.stop, 1);
    pthread_join(thread, NULL);
    if (written < 0)
        goto fail;
    if (written)
        MACHINE_REPORT(failures, "%s Retrain Link reads 1 after a write", name);
    int trained = wait_status(port, LNKSTA_TRAINING, 0, error, error_size);
    if (trained < 0 || machine_cfg_read(below->fd, 0, 4, &identity, error, error_size) < 0)
        goto fail;
    if (!trained)
        MACHINE_REPORT(failures, "%s Link Training stays set after %u retrains", name, RETRAINS);
    if (identity != below->identity)
        MACHINE_REPORT(failures, "%s answers with 0x%08" PRIx32 " after %u retrains", device,
                       identity, RETRAINS);
    printf(RIG_TAG "-note %s: %lu configuration reads during the retrains\n", name,
           atomic_load(&reader.reads));
    for (unsigned offset = PCI_BASE_ADDRESS_0; offset < PCI_BASE_ADDRESS_0 + 24; offset += 4)
        if (pci_cfg_write_checked(below->fd, offset, header + offset, 4, error, error_size) < 0)
            goto fail;
    if (pci_cfg_write_checked(below->fd, PCI_COMMAND, header + PCI_COMMAND, 2, error,
                              error_size) < 0)
        goto fail;
    return failures;
fail:
    *status = -1;
    return failures;
}

static test_result_t link_disable(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_function *functions;
    struct machine_port *ports;
    size_t count, port_count, checked = 0;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_ports(&ports, &port_count, error, sizeof(error)) < 0) {
        free(functions);
        TINFRA("%s", error);
    }
    unsigned failures = 0;
    int status = machine_pin_cpu(0, error, sizeof(error));
    for (size_t p = 0; status == 0 && p < port_count; ++p) {
        if (!machine_port_downstream(&ports[p]))
            continue;
        const struct machine_function *found = NULL;
        int busy = 0;
        for (size_t i = 0; i < count; ++i)
            if (machine_port_below(&ports[p], &functions[i])) {
                busy |= functions[i].has_driver;
                if (functions[i].bus == ports[p].secondary && !functions[i].device &&
                    !functions[i].function)
                    found = &functions[i];
            }
        if (!found || busy)
            continue;
        struct below below = {.function = found, .fd = pci_cfg_open(found->path)};
        if (below.fd < 0) {
            snprintf(error, sizeof(error), "cannot open %s/config", found->path);
            status = -1;
            break;
        }
        if (machine_cfg_read(below.fd, 0, 4, &below.identity, error, sizeof(error)) < 0)
            status = -1;
        else {
            ++checked;
            failures += check_port(&ports[p], &below, error, sizeof(error), &status);
        }
        close(below.fd);
    }
    machine_ports_release(ports, port_count);
    free(functions);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no Downstream Port has a Device without a driver below it");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0053, link_disable,
                      "Link Disable and Retrain Link act on the Link below a port",
                      MACHINE_PCIE_6_4, "7.5.3.7");
