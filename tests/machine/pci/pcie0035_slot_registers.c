/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0035: Slot registers of PCI Express ports behave as defined.
 *
 * PCIe Base 6.4 section 7.5.3.9 gives each slot a Physical Slot Number that
 * is unique within the chassis and zero for integrated devices, so nonzero
 * numbers must differ. Section 7.5.3.11 makes Presence Detect State report
 * whether an adapter is present, so on a powered slot it must match a device
 * on the secondary bus. Status bits of features that Slot Capabilities does
 * not report must not be Set and bits 15:9 are RsvdZ. A write of 1b clears an
 * RW1C bit, a write of 0b leaves it alone and the RO bits ignore both.
 * Section 7.5.3.10 makes a Slot Control write a hot-plug command only on a
 * hot-plug capable port. Section 6.7.3.2 requires such a port to set Command
 * Completed within 1 second unless it sets No Command Completed Support, in
 * which case Command Completed and its interrupt enable are hardwired to 0b.
 * A port that is not hot-plug capable must not complete a command. An
 * implemented Attention or Power Indicator holds a defined state and the
 * Attention Indicator reads back the latest written state. Section 7.5.3.11
 * leaves Slot Status undefined without Slot Implemented, so only slots are
 * checked.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"

struct slot {
    struct machine_port *port;
    const char *name;
    uint32_t capabilities, link_capabilities, control, status;
    unsigned failures;
};

static int read16(const struct slot *slot, unsigned offset, uint32_t *value, char *error,
                  size_t error_size)
{
    return machine_cfg_read(slot->port->fd, slot->port->express + offset, 2, value, error,
                            error_size);
}

static int write16(const struct slot *slot, unsigned offset, uint32_t value, char *error,
                   size_t error_size)
{
    return machine_cfg_write(slot->port->fd, slot->port->express + offset, 2, value, error,
                             error_size);
}

/* Status bits that the capabilities of slot leave unimplemented. */
static uint32_t unimplemented(const struct slot *slot)
{
    uint32_t bits = PCI_EXP_SLTSTA_RSVDZ;
    if (!(slot->capabilities & PCI_EXP_SLTCAP_ABP))
        bits |= PCI_EXP_SLTSTA_ABP;
    if (!(slot->capabilities & PCI_EXP_SLTCAP_PCP))
        bits |= PCI_EXP_SLTSTA_PFD;
    if (!(slot->capabilities & PCI_EXP_SLTCAP_MRLSP))
        bits |= PCI_EXP_SLTSTA_MRLSC | PCI_EXP_SLTSTA_MRLSS;
    if (!(slot->capabilities & PCI_EXP_SLTCAP_EIP))
        bits |= PCI_EXP_SLTSTA_EIS;
    if (slot->capabilities & PCI_EXP_SLTCAP_NCCS)
        bits |= PCI_EXP_SLTSTA_CC;
    if (!(slot->link_capabilities & PCI_EXP_LNKCAP_DLLLA))
        bits |= PCI_EXP_SLTSTA_DLLSC;
    return bits;
}

/* Wait up to the command limit for Command Completed. Return 1, 0 or -1. */
static int completed(const struct slot *slot, char *error, size_t error_size)
{
    for (unsigned waited = 0;; ++waited) {
        uint32_t status;
        if (read16(slot, PCI_EXP_SLTSTA, &status, error, error_size) < 0)
            return -1;
        if (status & PCI_EXP_SLTSTA_CC)
            return 1;
        if (waited >= PCI_EXP_COMMAND_TIMEOUT_MS)
            return 0;
        usleep(1000);
    }
}

static int check_command(struct slot *slot, char *error, size_t error_size)
{
    int capable = !!(slot->capabilities & PCI_EXP_SLTCAP_HPC);
    int notifies = !(slot->capabilities & PCI_EXP_SLTCAP_NCCS);
    if (write16(slot, PCI_EXP_SLTSTA, PCI_EXP_SLTSTA_CC, error, error_size) < 0 ||
        write16(slot, PCI_EXP_SLTCTL, slot->control, error, error_size) < 0)
        return -1;
    int done = completed(slot, error, error_size);
    if (done < 0)
        return -1;
    if (capable && notifies && !done)
        MACHINE_REPORT(slot->failures, "%s does not set Command Completed within 1 second of"
                       " a Slot Control write", slot->name);
    if (!capable && done)
        MACHINE_REPORT(slot->failures, "%s is not hot-plug capable but completes a command"
                       " after a Slot Control write", slot->name);
    if (capable && !notifies && done)
        MACHINE_REPORT(slot->failures, "%s sets No Command Completed Support but also sets"
                       " Command Completed", slot->name);
    if (!notifies) {
        uint32_t control;
        if (write16(slot, PCI_EXP_SLTCTL, slot->control | PCI_EXP_SLTCTL_CCIE, error,
                    error_size) < 0 ||
            read16(slot, PCI_EXP_SLTCTL, &control, error, error_size) < 0 ||
            write16(slot, PCI_EXP_SLTCTL, slot->control, error, error_size) < 0)
            return -1;
        if (control & PCI_EXP_SLTCTL_CCIE)
            MACHINE_REPORT(slot->failures, "%s sets No Command Completed Support but keeps"
                           " Command Completed Interrupt Enable", slot->name);
    }
    return 0;
}

static int check_status_writes(struct slot *slot, char *error, size_t error_size)
{
    uint32_t before, kept, cleared;
    if (read16(slot, PCI_EXP_SLTSTA, &before, error, error_size) < 0 ||
        write16(slot, PCI_EXP_SLTSTA, 0, error, error_size) < 0 ||
        read16(slot, PCI_EXP_SLTSTA, &kept, error, error_size) < 0 ||
        write16(slot, PCI_EXP_SLTSTA, PCI_EXP_SLTSTA_RW1C | PCI_EXP_SLTSTA_RO, error,
                error_size) < 0 ||
        read16(slot, PCI_EXP_SLTSTA, &cleared, error, error_size) < 0)
        return -1;
    if (before & PCI_EXP_SLTSTA_RW1C & ~kept)
        MACHINE_REPORT(slot->failures, "%s Slot Status 0x%04" PRIx32 " loses RW1C bits 0x%04"
                       PRIx32 " after a write of 0", slot->name, before,
                       before & PCI_EXP_SLTSTA_RW1C & ~kept);
    if (kept & PCI_EXP_SLTSTA_RW1C & cleared)
        MACHINE_REPORT(slot->failures, "%s Slot Status 0x%04" PRIx32 " keeps RW1C bits 0x%04"
                       PRIx32 " after writing 1b to every RW1C bit", slot->name, kept,
                       kept & PCI_EXP_SLTSTA_RW1C & cleared);
    if ((kept ^ before) & PCI_EXP_SLTSTA_RO || (cleared ^ before) & PCI_EXP_SLTSTA_RO)
        MACHINE_REPORT(slot->failures, "%s RO Slot Status bits change from 0x%04" PRIx32
                       " to 0x%04" PRIx32 " and 0x%04" PRIx32 " after writes", slot->name,
                       before & PCI_EXP_SLTSTA_RO, kept & PCI_EXP_SLTSTA_RO,
                       cleared & PCI_EXP_SLTSTA_RO);
    uint32_t forbidden = unimplemented(slot) & (kept | cleared);
    if (forbidden)
        MACHINE_REPORT(slot->failures, "%s Slot Status sets unimplemented or RsvdZ bits 0x%04"
                       PRIx32 " after writes", slot->name, forbidden);
    return 0;
}

static int check_indicators(struct slot *slot, char *error, size_t error_size)
{
    if ((slot->capabilities & PCI_EXP_SLTCAP_PIP) && !(slot->control & PCI_EXP_SLTCTL_PIC))
        MACHINE_REPORT(slot->failures, "%s Power Indicator Control holds the Reserved value"
                       " 00b", slot->name);
    if (!(slot->capabilities & PCI_EXP_SLTCAP_AIP))
        return 0;
    if (!(slot->control & PCI_EXP_SLTCTL_AIC))
        MACHINE_REPORT(slot->failures, "%s Attention Indicator Control holds the Reserved"
                       " value 00b", slot->name);
    uint32_t state = (slot->control & PCI_EXP_SLTCTL_AIC) == PCI_EXP_SLTCTL_AIC_ON ?
                     PCI_EXP_SLTCTL_AIC_OFF : PCI_EXP_SLTCTL_AIC_ON;
    uint32_t written = (slot->control & ~(uint32_t)PCI_EXP_SLTCTL_AIC) | state, control;
    if (machine_slot_command(slot->port, (uint16_t)written, error, error_size) < 0 ||
        read16(slot, PCI_EXP_SLTCTL, &control, error, error_size) < 0 ||
        machine_slot_command(slot->port, (uint16_t)slot->control, error, error_size) < 0)
        return -1;
    if ((control & PCI_EXP_SLTCTL_AIC) != state)
        MACHINE_REPORT(slot->failures, "%s Attention Indicator Control reads 0x%04" PRIx32
                       " after writing 0x%04" PRIx32, slot->name,
                       control & PCI_EXP_SLTCTL_AIC, state);
    return 0;
}

static int check_slot(struct slot *slot, int occupied, char *error, size_t error_size)
{
    const struct machine_port *port = slot->port;
    if (machine_cfg_read(port->fd, port->express + PCI_EXP_SLTCAP, 4, &slot->capabilities,
                         error, error_size) < 0 ||
        machine_cfg_read(port->fd, port->express + PCI_EXP_LNKCAP, 4, &slot->link_capabilities,
                         error, error_size) < 0 ||
        read16(slot, PCI_EXP_SLTCTL, &slot->control, error, error_size) < 0 ||
        read16(slot, PCI_EXP_SLTSTA, &slot->status, error, error_size) < 0)
        return -1;
    printf(RIG_TAG "-note %s: Slot Capabilities 0x%08" PRIx32 ", Control 0x%04" PRIx32
           ", Status 0x%04" PRIx32 "\n", slot->name, slot->capabilities, slot->control,
           slot->status);
    uint32_t forbidden = unimplemented(slot) & slot->status;
    if (forbidden)
        MACHINE_REPORT(slot->failures, "%s Slot Status 0x%04" PRIx32 " sets unimplemented or"
                       " RsvdZ bits 0x%04" PRIx32, slot->name, slot->status, forbidden);
    int powered = !(slot->capabilities & PCI_EXP_SLTCAP_PCP) ||
                  !(slot->control & PCI_EXP_SLTCTL_PCC);
    int present = !!(slot->status & PCI_EXP_SLTSTA_PDS);
    if (powered && present != occupied)
        MACHINE_REPORT(slot->failures, "%s Presence Detect State is %d, but the secondary bus"
                       " %s a device", slot->name, present, occupied ? "has" : "has no");
    if (check_command(slot, error, error_size) < 0 ||
        check_status_writes(slot, error, error_size) < 0 ||
        check_indicators(slot, error, error_size) < 0)
        return -1;
    return 0;
}

static test_result_t slot_registers(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_function *functions;
    struct machine_port *ports;
    size_t count, port_count, slots = 0;
    if (machine_pci_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_ports(&ports, &port_count, error, sizeof(error)) < 0) {
        free(functions);
        TINFRA("%s", error);
    }
    uint32_t *numbers = calloc(port_count ? port_count : 1, sizeof(*numbers));
    const char **owners = calloc(port_count ? port_count : 1, sizeof(*owners));
    unsigned failures = 0;
    int status = numbers && owners ? 0 : -1;
    if (status < 0)
        snprintf(error, sizeof(error), "cannot allocate the slot number list");
    for (size_t i = 0; status == 0 && i < port_count; ++i) {
        if (!machine_port_downstream(&ports[i]) || !(ports[i].flags & PCI_EXP_FLAGS_SLOT))
            continue;
        struct slot slot = {.port = &ports[i], .name = machine_pci_name(&ports[i].function)};
        status = check_slot(&slot, machine_port_occupied(&ports[i], functions, count), error,
                            sizeof(error));
        failures += slot.failures;
        uint32_t number = slot.capabilities >> PCI_EXP_SLTCAP_PSN_SHIFT;
        for (size_t s = 0; status == 0 && number && s < slots; ++s)
            if (numbers[s] == number)
                MACHINE_REPORT(failures, "%s and %s share Physical Slot Number %" PRIu32,
                               owners[s], slot.name, number);
        numbers[slots] = number;
        owners[slots++] = slot.name;
    }
    machine_ports_release(ports, port_count);
    free(functions);
    free(numbers);
    free(owners);
    if (status < 0)
        TINFRA("%s", error);
    if (!slots)
        TSKIP("no Downstream Port implements a slot");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0035, slot_registers,
                      "Slot Capabilities, Slot Control and Slot Status follow their definitions",
                      MACHINE_PCIE_6_4, "7.5.3.9");
