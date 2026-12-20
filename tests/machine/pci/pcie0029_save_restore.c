/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0029: A moved BAR and the Command register survive save and restore.
 *
 * PCIe Base 6.4 section 7.5.1.2.1 has a function decode the base that
 * software programmed into its BAR, and section 7.5.1.1.3 keeps the
 * Command register as software wrote it. Saving and restoring the VM must
 * keep both. The test moves the BAR of a driverless function to a free
 * range of its bridge window, writes a pattern to its MSI-X table and sets
 * Interrupt Disable. The sidecar saves the VM, restores it from that state
 * and presses the power button to signal the end of the restore. The BAR
 * and the Command register must then read as programmed, the function must
 * return the pattern at the new base and a write to the old base must not
 * reach it.
 */
#include <inttypes.h>
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/pci.h"
#include "machine/port.h"

#define PATTERN 0x73617665u
#define STALE 0x6f6c6462u
#define MAX_BUTTONS 8
#define RESTORE_TIMEOUT_MS 120000

struct moved {
    struct machine_probe *probe;
    struct machine_bar bar;
    uint64_t original, target;
    uint32_t saved;
    uint16_t command, previous;
};

/* Return 1 when the probe moved, 0 when it has no free range and -1 on error. */
static int move(struct moved *moved, char *error, size_t size)
{
    struct machine_probe *probe = moved->probe;
    uint32_t actual;
    moved->bar = probe->bar;
    moved->original = probe->bar.address;
    if (machine_probe_enable(probe, error, size) < 0 ||
        machine_phys_read32(machine_probe_register(probe, moved->original), &moved->saved, error,
                            size) < 0)
        return -1;
    if (machine_iomem_free("/proc/iomem", moved->original, probe->size, &moved->target, error,
                           size) < 0)
        return 0;
    uint32_t command;
    if (machine_bar_move(probe->fd, &moved->bar, moved->target, error, size) < 0 ||
        machine_probe_roundtrip(probe, moved->target, PATTERN, &actual, error, size) < 0 ||
        machine_command_update(probe->fd, 0, PCI_COMMAND_INTX_DISABLE, &moved->previous, error,
                               size) < 0 ||
        machine_cfg_read(probe->fd, PCI_COMMAND, 2, &command, error, size) < 0)
        return -1;
    moved->command = (uint16_t)command;
    if (actual != PATTERN) {
        snprintf(error, size, "%s does not decode at 0x%" PRIx64 " after the move",
                 machine_pci_name(&probe->function), moved->target);
        return -1;
    }
    return 1;
}

static void check(const struct moved *moved, unsigned *failures, char *error, size_t size)
{
    const struct machine_probe *probe = moved->probe;
    const char *name = machine_pci_name(&probe->function);
    struct machine_bar bar;
    uint32_t command = 0, actual = 0;
    if (machine_bar_read(probe->fd, moved->bar.index, &bar, error, size) < 0 ||
        machine_cfg_read(probe->fd, PCI_COMMAND, 2, &command, error, size) < 0) {
        MACHINE_REPORT(*failures, "%s", error);
        return;
    }
    if (bar.address != moved->target)
        MACHINE_REPORT(*failures, "%s BAR %u reads 0x%" PRIx64 " after the restore instead of 0x%"
                       PRIx64, name, bar.index, bar.address, moved->target);
    if (command != moved->command)
        MACHINE_REPORT(*failures, "%s Command reads 0x%04" PRIx32 " after the restore instead of"
                       " 0x%04x", name, command, moved->command);
    if (bar.address != moved->target || !(command & PCI_COMMAND_MEMORY))
        return;
    if (machine_phys_read32(machine_probe_register(probe, moved->target), &actual, error,
                            size) < 0) {
        MACHINE_REPORT(*failures, "%s", error);
        return;
    }
    if (actual != PATTERN)
        MACHINE_REPORT(*failures, "%s returns 0x%08" PRIx32 " at 0x%" PRIx64 " after the restore"
                       " instead of 0x%08x", name, actual, moved->target, PATTERN);
    if (machine_phys_try_write32(machine_probe_register(probe, moved->original), STALE, error,
                                 size) < 0 ||
        machine_phys_read32(machine_probe_register(probe, moved->target), &actual, error,
                            size) < 0) {
        MACHINE_REPORT(*failures, "%s", error);
        return;
    }
    if (actual == STALE)
        MACHINE_REPORT(*failures, "%s decodes writes at its old base 0x%" PRIx64 " after the"
                       " restore", name, moved->original);
}

static int undo(struct moved *moved, char *error, size_t size)
{
    uint16_t intx = moved->previous & PCI_COMMAND_INTX_DISABLE;
    uint32_t actual;
    return machine_command_update(moved->probe->fd, PCI_COMMAND_INTX_DISABLE, intx, NULL, error,
                                  size) < 0 ||
           machine_bar_move(moved->probe->fd, &moved->bar, moved->original, error, size) < 0 ||
           machine_probe_roundtrip(moved->probe, moved->original, moved->saved, &actual, error,
                                   size) < 0 ? -1 : 0;
}

static test_result_t save_restore(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_probe *probes;
    size_t count;
    if (!machine_host_available())
        TSKIP("the sidecar cannot save and restore the VM on this VMM");
    if (machine_probes(&probes, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    struct moved moved = {0};
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        moved.probe = &probes[i];
        status = move(&moved, error, sizeof(error));
    }
    int buttons[MAX_BUTTONS];
    size_t button_count = status == 1 ? machine_power_buttons(buttons, MAX_BUTTONS) : 0;
    unsigned failures = 0;
    if (status == 1 && !button_count) {
        snprintf(error, sizeof(error), "no Power Button input device receives the restore signal");
        status = -1;
    }
    if (status == 1) {
        printf(RIG_TAG "-note %s BAR %u moved from 0x%" PRIx64 " to 0x%" PRIx64 "\n",
               machine_pci_name(&moved.probe->function), moved.bar.index, moved.original,
               moved.target);
        fflush(stdout);
        machine_host_request("save-restore");
        if (!machine_power_button_wait(buttons, button_count, RESTORE_TIMEOUT_MS)) {
            snprintf(error, sizeof(error), "the host did not signal a finished restore within"
                     " 120 s");
            status = -1;
        } else {
            check(&moved, &failures, error, sizeof(error));
        }
        if (undo(&moved, error, sizeof(error)) < 0)
            status = -1;
    }
    machine_probes_release(probes, count);
    if (status < 0)
        TINFRA("%s", error);
    if (status == 0)
        TSKIP("no driverless MSI-X function with a free range in its bridge window");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0029, save_restore,
                      "A moved BAR and the Command register survive save and restore",
                      MACHINE_PCIE_6_4, "7.5.1.2.1");
