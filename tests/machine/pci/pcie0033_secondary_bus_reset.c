/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0033: Secondary Bus Reset resets the functions below a port.
 *
 * PCIe Base 6.4 section 7.5.1.3.13 makes Secondary Bus Reset trigger a Hot
 * Reset on the secondary side of a port that software holds for at least
 * 1 ms. Section 6.6.1 then has software wait 100 ms, after Link training on
 * ports faster than 5.0 GT/s, and allow 1.0 s before a function counts as
 * broken. The reset returns the Command register to its default of 0000h
 * as section 7.5.1.1.3 defines and MSI-X Enable and Function Mask to 0b as
 * section 7.7.2.2 defines. For each port with a decoding function directly
 * below it, the test enables MSI-X with every vector masked and resets the
 * secondary bus while another CPU accesses the function. The function must
 * then answer with its Vendor and Device ID, hold the defaults and stop
 * decoding memory. Base Address Register defaults are implementation
 * specific, so the test restores the BARs and the Command register and
 * requires the function to decode again.
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/pci.h"

#define HELD 0x73627274u
#define RESTORED 0x72737464u
#define RESET_HOLD_US 2000
#define RESET_WAIT_US 100000
#define READY_MS 1000

struct saved {
    uint32_t id, command, msix, bars[6];
};

struct worker {
    uint64_t address;
    atomic_int stop;
    unsigned long accesses;
    int status;
    char error[MACHINE_ERROR_SIZE];
};

static void *accessor(void *argument)
{
    struct worker *worker = argument;
    while (!atomic_load(&worker->stop)) {
        uint32_t value;
        if (machine_phys_try_read32(worker->address, &value, worker->error,
                                    sizeof(worker->error)) < 0) {
            worker->status = -1;
            break;
        }
        ++worker->accesses;
    }
    return NULL;
}

static int save(int fd, uint8_t msix, struct saved *saved, char *error, size_t error_size)
{
    if (machine_cfg_read(fd, PCI_VENDOR_ID, 4, &saved->id, error, error_size) < 0 ||
        machine_cfg_read(fd, PCI_COMMAND, 2, &saved->command, error, error_size) < 0 ||
        machine_cfg_read(fd, msix + PCI_MSIX_FLAGS, 2, &saved->msix, error, error_size) < 0)
        return -1;
    for (unsigned i = 0; i < 6; ++i)
        if (machine_cfg_read(fd, PCI_BASE_ADDRESS_0 + 4 * i, 4, &saved->bars[i], error,
                             error_size) < 0)
            return -1;
    return 0;
}

static int restore(int fd, uint8_t msix, const struct saved *saved, char *error,
                   size_t error_size)
{
    for (unsigned i = 0; i < 6; ++i)
        if (machine_cfg_write(fd, PCI_BASE_ADDRESS_0 + 4 * i, 4, saved->bars[i], error,
                              error_size) < 0)
            return -1;
    if (machine_cfg_write(fd, msix + PCI_MSIX_FLAGS, 2, saved->msix, error, error_size) < 0)
        return -1;
    return machine_cfg_write(fd, PCI_COMMAND, 2, saved->command, error, error_size);
}

/* Hold Secondary Bus Reset, release it and wait as section 6.6.1 requires. */
static int reset_bus(const struct machine_port *port, char *error, size_t error_size)
{
    uint32_t control, capabilities, status;
    if (machine_cfg_read(port->fd, PCI_BRIDGE_CONTROL, 2, &control, error, error_size) < 0 ||
        machine_cfg_read(port->fd, port->express + PCI_EXP_LNKCAP, 4, &capabilities, error,
                         error_size) < 0 ||
        machine_cfg_write(port->fd, PCI_BRIDGE_CONTROL, 2, control | PCI_BRIDGE_CTL_BUS_RESET,
                          error, error_size) < 0)
        return -1;
    usleep(RESET_HOLD_US);
    if (machine_cfg_write(port->fd, PCI_BRIDGE_CONTROL, 2,
                          control & ~(uint32_t)PCI_BRIDGE_CTL_BUS_RESET, error, error_size) < 0)
        return -1;
    for (unsigned waited = 0; (capabilities & PCI_EXP_LNKCAP_DLLLA) && waited < READY_MS;
         ++waited) {
        if (machine_cfg_read(port->fd, port->express + PCI_EXP_LNKSTA, 2, &status, error,
                             error_size) < 0)
            return -1;
        if (status & PCI_EXP_LNKSTA_DLLLA)
            break;
        usleep(1000);
    }
    usleep(RESET_WAIT_US);
    return 0;
}

/* Read the ID until the function answers, for up to 1.0 s. */
static int read_id(int fd, uint32_t expected, uint32_t *id, char *error, size_t error_size)
{
    for (unsigned waited = 0;; waited += 10) {
        if (machine_cfg_read(fd, PCI_VENDOR_ID, 4, id, error, error_size) < 0)
            return -1;
        if (*id == expected || waited >= READY_MS)
            return 0;
        usleep(10000);
    }
}

static int check_port(const struct machine_port *port, struct machine_probe *probe,
                      unsigned *failures, char *error, size_t error_size)
{
    const char *name = machine_pci_name(&probe->function);
    uint64_t address = machine_probe_register(probe, probe->bar.address);
    uint8_t msix;
    struct saved saved;
    uint32_t value = 0;
    int found = machine_pci_capability(probe->fd, PCI_CAP_ID_MSIX, &msix, error, error_size);
    if (found <= 0)
        return found < 0 ? -1 : 0;
    if (save(probe->fd, msix, &saved, error, error_size) < 0 ||
        machine_cfg_write(probe->fd, msix + PCI_MSIX_FLAGS, 2,
                          saved.msix | PCI_MSIX_FLAGS_ENABLE | PCI_MSIX_FLAGS_MASKALL, error,
                          error_size) < 0 ||
        machine_phys_try_write32(address, HELD, error, error_size) < 0 ||
        machine_phys_try_read32(address, &value, error, error_size) < 0)
        return -1;
    if (value != HELD) {
        restore(probe->fd, msix, &saved, error, error_size);
        snprintf(error, error_size, "%s does not decode at 0x%" PRIx64 " before the reset",
                 name, address);
        return -1;
    }
    struct worker worker = {.address = address};
    pthread_t thread;
    if (pthread_create(&thread, NULL, accessor, &worker)) {
        snprintf(error, error_size, "cannot start the access thread");
        return -1;
    }
    int status = reset_bus(port, error, error_size);
    atomic_store(&worker.stop, 1);
    pthread_join(thread, NULL);
    if (status < 0)
        return -1;
    if (worker.status < 0) {
        snprintf(error, error_size, "%s", worker.error);
        return -1;
    }
    printf(RIG_TAG "-note %s: %lu memory accesses during Secondary Bus Reset\n", name,
           worker.accesses);
    uint32_t id, command, control;
    if (read_id(probe->fd, saved.id, &id, error, error_size) < 0 ||
        machine_cfg_read(probe->fd, PCI_COMMAND, 2, &command, error, error_size) < 0 ||
        machine_cfg_read(probe->fd, msix + PCI_MSIX_FLAGS, 2, &control, error, error_size) < 0)
        return -1;
    int decoded = machine_phys_try_read32(address, &value, error, error_size);
    if (decoded < 0)
        return -1;
    if (id != saved.id)
        MACHINE_REPORT(*failures, "%s reads ID 0x%08" PRIx32 " 1 s after Secondary Bus Reset,"
                       " expected 0x%08" PRIx32, name, id, saved.id);
    if (command)
        MACHINE_REPORT(*failures, "%s Command reads 0x%04" PRIx32 " after Secondary Bus Reset,"
                       " expected the default 0000h", name, command);
    if (control & (PCI_MSIX_FLAGS_ENABLE | PCI_MSIX_FLAGS_MASKALL))
        MACHINE_REPORT(*failures, "%s MSI-X Message Control reads 0x%04" PRIx32 " after"
                       " Secondary Bus Reset, expected MSI-X Enable and Function Mask clear",
                       name, control);
    if (!(command & PCI_COMMAND_MEMORY) && decoded && value == HELD)
        MACHINE_REPORT(*failures, "%s still returns 0x%08" PRIx32 " at 0x%" PRIx64 " with Memory"
                       " Space Enable clear after Secondary Bus Reset", name, value, address);
    if (restore(probe->fd, msix, &saved, error, error_size) < 0 ||
        machine_phys_try_write32(address, RESTORED, error, error_size) < 0)
        return -1;
    decoded = machine_phys_try_read32(address, &value, error, error_size);
    if (decoded < 0)
        return -1;
    if (!decoded || value != RESTORED)
        MACHINE_REPORT(*failures, "%s does not decode at 0x%" PRIx64 " after its BARs and"
                       " Command register were restored", name, address);
    return 0;
}

static test_result_t secondary_bus_reset(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_port *ports;
    struct machine_probe *probes;
    size_t port_count, probe_count, checked = 0;
    if (machine_ports(&ports, &port_count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_probes(&probes, &probe_count, error, sizeof(error)) < 0) {
        machine_ports_release(ports, port_count);
        TINFRA("%s", error);
    }
    unsigned failures = 0;
    int status = 0;
    for (size_t p = 0; status == 0 && p < port_count; ++p) {
        if (!machine_port_downstream(&ports[p]) || !ports[p].secondary)
            continue;
        for (size_t i = 0; status == 0 && i < probe_count; ++i) {
            if (probes[i].function.domain != ports[p].function.domain ||
                probes[i].function.bus != ports[p].secondary)
                continue;
            status = machine_probe_enable(&probes[i], error, sizeof(error));
            if (status == 0)
                status = check_port(&ports[p], &probes[i], &failures, error, sizeof(error));
            ++checked;
            break;
        }
    }
    machine_probes_release(probes, probe_count);
    machine_ports_release(ports, port_count);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no Downstream Port has a function with an MSI-X table directly below it");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0033, secondary_bus_reset,
                      "Secondary Bus Reset returns the functions below a port to defaults",
                      MACHINE_PCIE_6_4, "7.5.1.3.13");
