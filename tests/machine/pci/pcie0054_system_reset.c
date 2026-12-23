/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0054: A system reset returns PCI functions to their defaults.
 *
 * ACPI 6.6 section 4.8.3.6 makes a write to RESET_REG equivalent to power
 * cycling the system, including all buses and peripherals. PCIe Base 6.4
 * section 6.6.1 calls that a Conventional Reset, which sets every register
 * and state machine of a function to its initialization values. In its first
 * boot the test changes registers that neither firmware nor Linux programs for
 * a function without a driver. Those are Interrupt Disable in Command, the
 * error reporting enables in Device Control and MSI-X Enable and Function
 * Mask, all with a default of 0b, and the Mask bit of MSI-X vector 0 with a
 * default of 1b. It then resets the system. In the second boot the registers
 * must hold their defaults. Bits that differ from the default already in the
 * first boot show up in notes before the reset.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <sys/reboot.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/port.h"

#define PCI_CAP_ID_MSIX 0x11
#define COMMAND_BITS PCI_COMMAND_INTX_DISABLE
#define DEVCTL_BITS 0x000fu
#define MSIX_BITS (PCI_MSIX_FLAGS_ENABLE | PCI_MSIX_FLAGS_MASKALL)
#define VECTOR_CONTROL 12
#define EFFECT_S 10

struct state {
    uint32_t command, control, msix, vector;
};

struct offsets {
    uint8_t express, msix;
};

static int locate(const struct machine_probe *probe, struct offsets *offsets, char *error,
                  size_t error_size)
{
    int express = machine_pci_capability(probe->fd, PCI_CAP_ID_EXP, &offsets->express, error,
                                         error_size);
    if (!express)
        offsets->express = 0;
    return express < 0 || machine_pci_capability(probe->fd, PCI_CAP_ID_MSIX, &offsets->msix,
                                                 error, error_size) < 0 ? -1 : 0;
}

/* Read the registers, with memory decoding enabled only for the vector. */
static int read_state(struct machine_probe *probe, const struct offsets *offsets,
                      struct state *state, char *error, size_t error_size)
{
    state->control = 0;
    if (machine_cfg_read(probe->fd, PCI_COMMAND, 2, &state->command, error, error_size) < 0 ||
        machine_cfg_read(probe->fd, offsets->msix + PCI_MSIX_FLAGS, 2, &state->msix, error,
                         error_size) < 0 ||
        (offsets->express && machine_cfg_read(probe->fd, offsets->express + PCI_EXP_DEVCTL, 2,
                                              &state->control, error, error_size) < 0) ||
        machine_probe_enable(probe, error, error_size) < 0)
        return -1;
    state->command &= COMMAND_BITS;
    state->control &= DEVCTL_BITS;
    state->msix &= MSIX_BITS;
    uint64_t vector = probe->bar.address + probe->table_offset + VECTOR_CONTROL;
    if (machine_phys_read32(vector, &state->vector, error, error_size) < 0)
        return -1;
    state->vector &= 1;
    return 0;
}

static int change(struct machine_probe *probe, const struct offsets *offsets, char *error,
                  size_t error_size)
{
    uint32_t command, control;
    uint64_t vector = probe->bar.address + probe->table_offset + VECTOR_CONTROL;
    if (machine_phys_write32(vector, 0, error, error_size) < 0 ||
        machine_cfg_write(probe->fd, offsets->msix + PCI_MSIX_FLAGS, 2, MSIX_BITS, error,
                          error_size) < 0 ||
        machine_cfg_read(probe->fd, PCI_COMMAND, 2, &command, error, error_size) < 0 ||
        machine_cfg_write(probe->fd, PCI_COMMAND, 2, command | COMMAND_BITS, error,
                          error_size) < 0)
        return -1;
    if (!offsets->express)
        return 0;
    if (machine_cfg_read(probe->fd, offsets->express + PCI_EXP_DEVCTL, 2, &control, error,
                         error_size) < 0)
        return -1;
    return machine_cfg_write(probe->fd, offsets->express + PCI_EXP_DEVCTL, 2,
                             control | DEVCTL_BITS, error, error_size);
}

static test_result_t system_reset(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    struct machine_probe *probes;
    size_t count;
    unsigned failures = 0;
    if (!machine_host_available())
        TSKIP("the sidecar cannot signal a restart on this VMM");
    if (machine_fadt_read(&fadt, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int restarted = machine_host_restarted();
    if (restarted < 0)
        TINFRA("no Power Button input device receives the host signal");
    if (machine_probes(&probes, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        const char *name = machine_pci_name(&probes[i].function);
        struct offsets offsets;
        struct state before, after;
        status = locate(&probes[i], &offsets, error, sizeof(error));
        if (status == 0)
            status = read_state(&probes[i], &offsets, &before, error, sizeof(error));
        if (status < 0)
            break;
        int defaults = !before.command && !before.control && !before.msix && before.vector;
        if (restarted) {
            if (!defaults)
                MACHINE_REPORT(failures, "%s after the reset has Command bits 0x%04" PRIx32
                               ", Device Control bits 0x%04" PRIx32 ", MSI-X control 0x%04" PRIx32
                               " and Mask %" PRIu32 ", expected 0, 0, 0 and 1", name,
                               before.command, before.control, before.msix, before.vector);
            continue;
        }
        if (!defaults)
            printf(RIG_TAG "-note %s starts with Command bits 0x%04" PRIx32 ", Device Control"
                   " bits 0x%04" PRIx32 ", MSI-X control 0x%04" PRIx32 " and Mask %" PRIu32 "\n",
                   name, before.command, before.control, before.msix, before.vector);
        status = change(&probes[i], &offsets, error, sizeof(error));
        if (status == 0)
            status = read_state(&probes[i], &offsets, &after, error, sizeof(error));
        if (status == 0)
            printf(RIG_TAG "-note %s holds Command bits 0x%04" PRIx32 ", Device Control bits"
                   " 0x%04" PRIx32 ", MSI-X control 0x%04" PRIx32 " and Mask %" PRIu32
                   " before the reset\n", name, after.command, after.control, after.msix,
                   after.vector);
    }
    machine_probes_release(probes, count);
    if (status < 0)
        TINFRA("%s", error);
    if (restarted) {
        if (!count)
            TFAIL("no function of the first boot exists after the reset");
        return failures ? TEST_FAIL : TEST_PASS;
    }
    if (!count)
        TSKIP("no function without a driver has an MSI-X table in a memory BAR");
    rig_appliance_restart();
    int written = machine_reset(&fadt, error, sizeof(error));
    if (written < 0)
        TINFRA("%s", error);
    /* Linux then resets through PSCI or UEFI. */
    if (!written && reboot(RB_AUTOBOOT) < 0)
        TINFRA("cannot reset the system without a reset register");
    sleep(EFFECT_S);
    TFAIL("the system still runs %d s after a reset", EFFECT_S);
}

REGISTER_MACHINE_TEST(PCIE0054, system_reset,
                      "A system reset returns PCI functions to their defaults",
                      MACHINE_PCIE_6_4, "6.6.1");
