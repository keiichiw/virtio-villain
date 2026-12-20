/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0037: Hostile Slot Control sequences leave the VMM running.
 *
 * PCIe Base 6.4 section 6.7.3.2 makes a Slot Control write issued before the
 * previous command completed a programming error that the port may accept
 * or discard. A following write that obeys the command completion rules
 * returns the controller to a consistent state, and section 7.5.3.10 then
 * requires the indicator and power controller fields to read back that
 * write. On every slot the test issues a burst of Slot Control writes
 * without waiting while another CPU clears Slot Status, followed by a
 * conforming write. A slot with a Power Controller is powered off while
 * the function below it is accessed, once with the Power Indicator on and
 * once with it off, and powered on again. Functions that are not below a
 * power cycled slot must keep decoding.
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"

#define BURST 1000
#define HELD 0x736c6f74u
#define POWER_OFF_US 100000
#define POWER_ON_US 1000000

struct clearer {
    const struct machine_port *port;
    atomic_int stop;
    unsigned long writes;
};

struct accessor {
    uint64_t address;
    atomic_int stop;
    unsigned long accesses, completed;
    int status;
    char error[MACHINE_ERROR_SIZE];
};

static void *clear_status(void *argument)
{
    struct clearer *clearer = argument;
    char error[MACHINE_ERROR_SIZE];
    while (!atomic_load(&clearer->stop) &&
           machine_cfg_write(clearer->port->fd, clearer->port->express + PCI_EXP_SLTSTA, 2,
                             PCI_EXP_SLTSTA_RW1C, error, sizeof(error)) == 0)
        ++clearer->writes;
    return NULL;
}

static void *access_function(void *argument)
{
    struct accessor *accessor = argument;
    for (uint32_t i = 0; !atomic_load(&accessor->stop); ++i) {
        uint32_t value;
        int written = machine_phys_try_write32(accessor->address, i, accessor->error,
                                               sizeof(accessor->error));
        int read = written < 0 ? -1 :
                   machine_phys_try_read32(accessor->address, &value, accessor->error,
                                           sizeof(accessor->error));
        if (read < 0) {
            accessor->status = -1;
            break;
        }
        accessor->completed += read && value == i;
        ++accessor->accesses;
    }
    return NULL;
}

/* Slot Control fields that the capabilities of a slot implement. */
static uint32_t implemented(uint32_t capabilities)
{
    uint32_t fields = 0;
    if (capabilities & PCI_EXP_SLTCAP_AIP)
        fields |= PCI_EXP_SLTCTL_AIC;
    if (capabilities & PCI_EXP_SLTCAP_PIP)
        fields |= PCI_EXP_SLTCTL_PIC;
    if (capabilities & PCI_EXP_SLTCAP_PCP)
        fields |= PCI_EXP_SLTCTL_PCC;
    return fields;
}

static int burst(const struct machine_port *port, uint32_t capabilities, uint32_t control,
                 unsigned *failures, char *error, size_t error_size)
{
    static const uint32_t states[] = {0x0040, 0x0080, 0x00c0};
    const char *name = machine_pci_name(&port->function);
    struct clearer clearer = {.port = port};
    pthread_t thread;
    if (pthread_create(&thread, NULL, clear_status, &clearer)) {
        snprintf(error, error_size, "cannot start the status thread");
        return -1;
    }
    int status = 0;
    uint32_t keep = control & ~(uint32_t)PCI_EXP_SLTCTL_AIC;
    for (unsigned i = 0; status == 0 && i < BURST; ++i)
        status = machine_cfg_write(port->fd, port->express + PCI_EXP_SLTCTL, 2,
                                   keep | (capabilities & PCI_EXP_SLTCAP_AIP ? states[i % 3] :
                                           control & PCI_EXP_SLTCTL_AIC), error, error_size);
    atomic_store(&clearer.stop, 1);
    pthread_join(thread, NULL);
    if (status < 0)
        return -1;
    printf(RIG_TAG "-note %s: %u Slot Control writes and %lu Slot Status clears\n", name, BURST,
           clearer.writes);
    uint32_t final = capabilities & PCI_EXP_SLTCAP_AIP ? keep | 0x0080 : control, readback;
    int done = machine_slot_command(port, (uint16_t)final, error, error_size);
    if (done < 0 ||
        machine_cfg_read(port->fd, port->express + PCI_EXP_SLTCTL, 2, &readback, error,
                         error_size) < 0)
        return -1;
    if (!done)
        MACHINE_REPORT(*failures, "%s does not complete a conforming command after a burst of"
                       " Slot Control writes", name);
    uint32_t fields = implemented(capabilities);
    if ((readback ^ final) & fields)
        MACHINE_REPORT(*failures, "%s Slot Control reads 0x%04" PRIx32 " after a conforming"
                       " write of 0x%04" PRIx32 " that followed a burst", name, readback, final);
    return machine_slot_command(port, (uint16_t)control, error, error_size) < 0 ? -1 : 0;
}

static int power_cycle(const struct machine_port *port, uint32_t control,
                       const struct machine_probe *probe, char *error, size_t error_size)
{
    const char *name = machine_pci_name(&port->function);
    struct accessor accessor = {
        .address = probe ? machine_probe_register(probe, probe->bar.address) : 0,
    };
    pthread_t thread;
    if (probe && pthread_create(&thread, NULL, access_function, &accessor)) {
        snprintf(error, error_size, "cannot start the access thread");
        return -1;
    }
    uint32_t off = control | PCI_EXP_SLTCTL_PCC;
    uint32_t dark = (control & ~(uint32_t)PCI_EXP_SLTCTL_PIC) | PCI_EXP_SLTCTL_PIC_OFF |
                    PCI_EXP_SLTCTL_PCC;
    int status = machine_slot_command(port, (uint16_t)off, error, error_size) < 0 ? -1 : 0;
    usleep(POWER_OFF_US);
    if (status == 0 && machine_slot_command(port, (uint16_t)control, error, error_size) < 0)
        status = -1;
    usleep(POWER_ON_US);
    if (status == 0 && machine_slot_command(port, (uint16_t)dark, error, error_size) < 0)
        status = -1;
    usleep(POWER_OFF_US);
    if (status == 0 && machine_slot_command(port, (uint16_t)control, error, error_size) < 0)
        status = -1;
    usleep(POWER_ON_US);
    if (probe) {
        atomic_store(&accessor.stop, 1);
        pthread_join(thread, NULL);
        if (status == 0 && accessor.status < 0) {
            snprintf(error, error_size, "%s", accessor.error);
            status = -1;
        }
        printf(RIG_TAG "-note %s: %lu of %lu accesses to %s completed during power cycles\n",
               name, accessor.completed, accessor.accesses, machine_pci_name(&probe->function));
    }
    return status;
}

static int below(const struct machine_port *port, const struct machine_probe *probe)
{
    return port->secondary && probe->function.domain == port->function.domain &&
           probe->function.bus >= port->secondary && probe->function.bus <= port->subordinate;
}

static test_result_t hostile_slot_control(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_port *ports;
    struct machine_probe *probes;
    size_t port_count, probe_count, slots = 0;
    if (machine_ports(&ports, &port_count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_probes(&probes, &probe_count, error, sizeof(error)) < 0) {
        machine_ports_release(ports, port_count);
        TINFRA("%s", error);
    }
    int *cycled = calloc(probe_count ? probe_count : 1, sizeof(*cycled));
    unsigned failures = 0;
    int status = cycled ? 0 : -1;
    if (status < 0)
        snprintf(error, sizeof(error), "cannot allocate the probe list");
    for (size_t i = 0; status == 0 && i < probe_count; ++i) {
        uint32_t value = 0;
        uint64_t address = machine_probe_register(&probes[i], probes[i].bar.address);
        status = machine_probe_enable(&probes[i], error, sizeof(error)) < 0 ||
                 machine_phys_try_write32(address, HELD, error, sizeof(error)) < 0 ||
                 machine_phys_try_read32(address, &value, error, sizeof(error)) < 0 ? -1 : 0;
        if (status == 0 && value != HELD) {
            snprintf(error, sizeof(error), "%s does not decode before the test",
                     machine_pci_name(&probes[i].function));
            status = -1;
        }
    }
    for (size_t p = 0; status == 0 && p < port_count; ++p) {
        const struct machine_port *port = &ports[p];
        if (!machine_port_downstream(port) || !(port->flags & PCI_EXP_FLAGS_SLOT))
            continue;
        uint32_t capabilities, control;
        if (machine_cfg_read(port->fd, port->express + PCI_EXP_SLTCAP, 4, &capabilities, error,
                             sizeof(error)) < 0 ||
            machine_cfg_read(port->fd, port->express + PCI_EXP_SLTCTL, 2, &control, error,
                             sizeof(error)) < 0 ||
            burst(port, capabilities, control, &failures, error, sizeof(error)) < 0) {
            status = -1;
            break;
        }
        ++slots;
        if (!(capabilities & PCI_EXP_SLTCAP_PCP))
            continue;
        const struct machine_probe *probe = NULL;
        for (size_t i = 0; i < probe_count; ++i)
            if (below(port, &probes[i])) {
                cycled[i] = 1;
                probe = probe ? probe : &probes[i];
            }
        status = power_cycle(port, control, probe, error, sizeof(error));
    }
    for (size_t i = 0; status == 0 && i < probe_count; ++i) {
        if (cycled[i])
            continue;
        uint32_t value = 0;
        uint64_t address = machine_probe_register(&probes[i], probes[i].bar.address);
        int read = machine_phys_try_read32(address, &value, error, sizeof(error));
        if (read < 0)
            status = -1;
        else if (!read || value != HELD)
            MACHINE_REPORT(failures, "%s reads 0x%08" PRIx32 " instead of 0x%08" PRIx32
                           " after Slot Control sequences on other ports",
                           machine_pci_name(&probes[i].function), value, HELD);
    }
    machine_probes_release(probes, probe_count);
    machine_ports_release(ports, port_count);
    free(cycled);
    if (status < 0)
        TINFRA("%s", error);
    if (!slots)
        TSKIP("no Downstream Port implements a slot");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0037, hostile_slot_control,
                      "Hostile Slot Control writes and power cycles keep the VMM running",
                      MACHINE_PCIE_6_4, "7.5.3.10");
