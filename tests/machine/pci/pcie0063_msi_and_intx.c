/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0063: MSI and legacy interrupts follow Command and Message Control.
 *
 * PCIe Base 6.4 section 6.1.4 sends an MSI as a memory write of the Message
 * Data to the Message Address, so the test points it at a page of RAM and
 * sees each message there. The write carries Message Data in its lower and
 * zeros in its upper 16 bits. Section 7.5.1.1.3 disables memory writes of
 * the function, and with them its messages, while Bus Master Enable is
 * clear. Interrupt Status in section 7.5.1.1.4 is set while a legacy
 * interrupt is pending in the function, whether Interrupt Disable is set or
 * not. A function without MSI enabled sends no message. The edu device of
 * QEMU raises and withdraws an interrupt on request.
 */
#include <inttypes.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/port.h"
#include "rig/pci.h"
#include "rig/util.h"

#define EDU_VENDOR 0x1234
#define EDU_DEVICE 0x11e8
#define EDU_RAISE 0x60
#define EDU_ACKNOWLEDGE 0x64
#define PCI_CAP_ID_MSI 0x05
#define PCI_STATUS 0x06
#define COMMAND_MASTER 0x0004
#define MSI_FLAGS 2
#define MSI_ENABLE 0x0001
#define MSI_64BIT 0x0080
#define MESSAGE 0x5a3cu
#define EMPTY 0xffffffffu
#define WAIT_MS 1000
#define QUIET_MS 100

struct edu {
    int fd;
    struct rig_phys_mapping registers;
    volatile uint32_t *target;
    unsigned failures;
    int status;
    char error[MACHINE_ERROR_SIZE];
};

static uint32_t config(struct edu *edu, unsigned offset, size_t size)
{
    uint32_t value = 0;
    if (machine_cfg_read(edu->fd, offset, size, &value, edu->error, sizeof(edu->error)) < 0)
        edu->status = -1;
    return value;
}

static void configure(struct edu *edu, unsigned offset, size_t size, uint32_t value)
{
    if (machine_cfg_write(edu->fd, offset, size, value, edu->error, sizeof(edu->error)) < 0)
        edu->status = -1;
}

static void command(struct edu *edu, uint16_t clear, uint16_t set)
{
    if (machine_command_update(edu->fd, clear, set, NULL, edu->error, sizeof(edu->error)) < 0)
        edu->status = -1;
}

static void device(const struct edu *edu, unsigned offset)
{
    rig_mmio_write32(edu->registers.base + offset, 1);
}

/* Raise the interrupt and return the DWORD that arrives at the Message Address. */
static uint32_t raise(struct edu *edu, unsigned timeout_ms)
{
    *edu->target = EMPTY;
    __sync_synchronize();
    device(edu, EDU_RAISE);
    for (unsigned waited = 0; *edu->target == EMPTY && waited < timeout_ms; ++waited)
        usleep(1000);
    return *edu->target;
}

static int pending(struct edu *edu)
{
    return (config(edu, PCI_STATUS, 2) & PCI_STATUS_INTERRUPT) != 0;
}

static void check_intx(struct edu *edu)
{
    int idle = pending(edu);
    command(edu, 0, PCI_COMMAND_INTX_DISABLE);
    uint32_t message = raise(edu, QUIET_MS);
    int disabled = pending(edu);
    command(edu, PCI_COMMAND_INTX_DISABLE, 0);
    int enabled = pending(edu);
    device(edu, EDU_ACKNOWLEDGE);
    int withdrawn = pending(edu);
    if (idle || !disabled || !enabled || withdrawn)
        MACHINE_REPORT(edu->failures, "Interrupt Status reads %d before, %d with Interrupt"
                       " Disable and %d without it during, and %d after a legacy interrupt,"
                       " expected 0, 1, 1 and 0", idle, disabled, enabled, withdrawn);
    if (message != EMPTY)
        MACHINE_REPORT(edu->failures, "a message 0x%08" PRIx32 " arrives while MSI is disabled",
                       message);
}

static void check_msi(struct edu *edu, uint8_t msi)
{
    uint32_t message = raise(edu, WAIT_MS);
    device(edu, EDU_ACKNOWLEDGE);
    if (message != MESSAGE)
        MACHINE_REPORT(edu->failures, "the message writes 0x%08" PRIx32 ", expected 0x%08x",
                       message, MESSAGE);
    command(edu, COMMAND_MASTER, 0);
    message = raise(edu, QUIET_MS);
    device(edu, EDU_ACKNOWLEDGE);
    if (message != EMPTY)
        MACHINE_REPORT(edu->failures, "a message 0x%08" PRIx32 " arrives while Bus Master Enable"
                       " is clear", message);
    command(edu, 0, COMMAND_MASTER);
    configure(edu, msi + MSI_FLAGS, 2, config(edu, msi + MSI_FLAGS, 2) & ~MSI_ENABLE);
    message = raise(edu, QUIET_MS);
    device(edu, EDU_ACKNOWLEDGE);
    if (message != EMPTY)
        MACHINE_REPORT(edu->failures, "a message 0x%08" PRIx32 " arrives after MSI Enable was"
                       " cleared", message);
}

static test_result_t msi_and_intx(void *context)
{
    (void)context;
    static struct edu edu;
    char slot[256];
    struct machine_bar bar;
    uint8_t msi;
    if (pci_find_device(EDU_VENDOR, EDU_DEVICE, slot, sizeof(slot)) != 0)
        TSKIP("the VM has no edu device, which only QEMU provides");
    edu.fd = pci_cfg_open(slot);
    if (edu.fd < 0)
        TINFRA("cannot open the configuration space of %s", slot);
    command(&edu, 0, PCI_COMMAND_MEMORY | COMMAND_MASTER);
    if (edu.status < 0 ||
        machine_bar_read(edu.fd, 0, &bar, edu.error, sizeof(edu.error)) < 0 ||
        machine_pci_capability(edu.fd, PCI_CAP_ID_MSI, &msi, edu.error, sizeof(edu.error)) != 1)
        TINFRA("the edu device is not usable: %s", edu.error);
    if (rig_phys_map(&edu.registers, bar.address, 0x100) < 0)
        TINFRA("cannot map the edu device at 0x%" PRIx64, bar.address);
    edu.target = rig_alloc_pages(1);
    check_intx(&edu);
    uint64_t address = rig_virt_to_phys((void *)(uintptr_t)edu.target);
    uint32_t flags = config(&edu, msi + MSI_FLAGS, 2);
    int wide = (flags & MSI_64BIT) != 0;
    if (!wide && address >> 32)
        TINFRA("the page at 0x%" PRIx64 " exceeds the 32 bit Message Address", address);
    configure(&edu, msi + 4, 4, (uint32_t)address);
    if (wide)
        configure(&edu, msi + 8, 4, (uint32_t)(address >> 32));
    configure(&edu, msi + (wide ? 12 : 8), 2, MESSAGE);
    configure(&edu, msi + MSI_FLAGS, 2, flags | MSI_ENABLE);
    if (edu.status == 0)
        check_msi(&edu, msi);
    rig_phys_unmap(&edu.registers);
    close(edu.fd);
    if (edu.status < 0)
        TINFRA("%s", edu.error);
    return edu.failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0063, msi_and_intx,
                      "MSI and legacy interrupts follow Command and Message Control",
                      MACHINE_PCIE_6_4, "6.1.4");
