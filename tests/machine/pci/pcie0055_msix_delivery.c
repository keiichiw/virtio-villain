/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0055: MSI-X masks hold back messages and set Pending bits.
 *
 * PCIe Base 6.4 section 6.1.4.5 prohibits a message while its vector or the
 * whole function is masked. The function then sets the Pending bit of the
 * vector, sends the message once software unmasks it and clears the bit.
 * The test needs a device that interrupts on request, so it brings up the
 * admin queue of an NVMe controller without a driver. Each Identify command
 * completes with an interrupt on vector 0, which VFIO counts. One command
 * runs without a mask, one while the Mask bit in Vector Control is set and
 * one while Function Mask in Message Control is set.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/irq.h"
#include "rig/pci.h"
#include "rig/util.h"

#define NVME_CLASS 0x010802
#define NVME_CAP_HIGH 0x04
#define NVME_CC 0x14
#define NVME_CSTS 0x1c
#define NVME_AQA 0x24
#define NVME_ASQ 0x28
#define NVME_ACQ 0x30
#define NVME_DOORBELLS 0x1000
/* 64 byte submission and 16 byte completion entries, enabled */
#define NVME_CC_VALUE (6u << 16 | 4u << 20 | 1u)
#define NVME_IDENTIFY 0x06
#define QUEUE_ENTRIES 16
#define TIMEOUT_MS 5000
#define QUIET_MS 200
#define VECTOR_CONTROL 12

struct controller {
    struct machine_probe *probe;
    struct rig_phys_mapping registers;
    struct rig_irq irq;
    uint32_t *submission, *completion;
    void *data;
    unsigned stride, next;
    uint8_t msix;
    uint64_t vector_control, pending;
    char error[MACHINE_ERROR_SIZE];
};

static uint32_t reg_read(const struct controller *nvme, unsigned offset)
{
    return rig_mmio_read32(nvme->registers.base + offset);
}

static void reg_write(const struct controller *nvme, unsigned offset, uint32_t value)
{
    rig_mmio_write32(nvme->registers.base + offset, value);
}

static void reg_write_address(const struct controller *nvme, unsigned offset, void *memory)
{
    uint64_t address = rig_virt_to_phys(memory);
    reg_write(nvme, offset, (uint32_t)address);
    reg_write(nvme, offset + 4, (uint32_t)(address >> 32));
}

static int ready(const struct controller *nvme, uint32_t wanted)
{
    for (unsigned waited = 0; waited < TIMEOUT_MS; ++waited) {
        if ((reg_read(nvme, NVME_CSTS) & 1) == wanted)
            return 1;
        usleep(1000);
    }
    return 0;
}

static int start(struct controller *nvme)
{
    nvme->submission = rig_alloc_pages(1);
    nvme->completion = rig_alloc_pages(1);
    nvme->data = rig_alloc_pages(1);
    nvme->stride = 4u << (reg_read(nvme, NVME_CAP_HIGH) & 0xf);
    reg_write(nvme, NVME_CC, 0);
    if (!ready(nvme, 0))
        return 0;
    reg_write(nvme, NVME_AQA, (QUEUE_ENTRIES - 1) << 16 | (QUEUE_ENTRIES - 1));
    reg_write_address(nvme, NVME_ASQ, nvme->submission);
    reg_write_address(nvme, NVME_ACQ, nvme->completion);
    reg_write(nvme, NVME_CC, NVME_CC_VALUE);
    return ready(nvme, 1);
}

/* Run one Identify Controller command by polling. Return 1 when it succeeded. */
static int identify(struct controller *nvme)
{
    volatile uint32_t *status = nvme->completion + 4 * nvme->next + 3;
    uint32_t *command = nvme->submission + 16 * nvme->next;
    uint64_t data = rig_virt_to_phys(nvme->data);
    memset(command, 0, 64);
    command[0] = NVME_IDENTIFY | (nvme->next + 1) << 16;
    command[6] = (uint32_t)data;
    command[7] = (uint32_t)(data >> 32);
    command[10] = 1;
    ++nvme->next;
    __sync_synchronize();
    reg_write(nvme, NVME_DOORBELLS, nvme->next);
    for (unsigned waited = 0; waited < TIMEOUT_MS && !(*status & 0x10000); ++waited)
        usleep(1000);
    return (*status & 0x10000) && !(*status >> 17);
}

/* Tell the controller that every completion was seen. */
static void consume(const struct controller *nvme)
{
    reg_write(nvme, NVME_DOORBELLS + nvme->stride, nvme->next);
}

/* Wait up to timeout_ms until vector 0 has seen wanted interrupts. */
static int interrupts(struct controller *nvme, uint64_t wanted, unsigned timeout_ms,
                      uint64_t *count)
{
    for (unsigned waited = 0;; waited += 10) {
        if (rig_irq_read(&nvme->irq, 0, count)) {
            snprintf(nvme->error, sizeof(nvme->error), "%s", nvme->irq.error);
            return -1;
        }
        if (*count >= wanted || waited >= timeout_ms)
            return 0;
        usleep(10000);
    }
}

static int set_mask(struct controller *nvme, int whole_function, int masked)
{
    uint32_t value;
    char *error = nvme->error;
    size_t size = sizeof(nvme->error);
    if (!whole_function)
        return machine_phys_write32(nvme->vector_control, (uint32_t)masked, error, size);
    if (machine_cfg_read(nvme->probe->fd, nvme->msix + PCI_MSIX_FLAGS, 2, &value, error, size) < 0)
        return -1;
    value = masked ? value | PCI_MSIX_FLAGS_MASKALL : value & ~(uint32_t)PCI_MSIX_FLAGS_MASKALL;
    return machine_cfg_write(nvme->probe->fd, nvme->msix + PCI_MSIX_FLAGS, 2, value, error, size);
}

static int check_mask(struct controller *nvme, int whole_function, unsigned *failures)
{
    const char *name = whole_function ? "Function Mask" : "the vector Mask bit";
    uint64_t before, during, after;
    uint32_t pending, cleared;
    if (interrupts(nvme, 0, 0, &before) < 0 || set_mask(nvme, whole_function, 1) < 0)
        return -1;
    if (!identify(nvme)) {
        snprintf(nvme->error, sizeof(nvme->error), "an Identify command does not complete");
        return -1;
    }
    if (interrupts(nvme, before + 1, QUIET_MS, &during) < 0 ||
        machine_phys_read32(nvme->pending, &pending, nvme->error, sizeof(nvme->error)) < 0 ||
        set_mask(nvme, whole_function, 0) < 0 ||
        interrupts(nvme, before + 1, TIMEOUT_MS, &after) < 0 ||
        machine_phys_read32(nvme->pending, &cleared, nvme->error, sizeof(nvme->error)) < 0)
        return -1;
    consume(nvme);
    if (during != before)
        MACHINE_REPORT(*failures, "vector 0 delivers %" PRIu64 " messages while %s is set",
                       during - before, name);
    else if (!(pending & 1))
        MACHINE_REPORT(*failures, "the Pending bit of vector 0 stays clear while %s holds back"
                       " its message", name);
    if (after != before + 1)
        MACHINE_REPORT(*failures, "vector 0 delivered %" PRIu64 " messages in total after %s was"
                       " cleared, expected 1", after - before, name);
    if (cleared & 1)
        MACHINE_REPORT(*failures, "the Pending bit of vector 0 stays set after %s was cleared",
                       name);
    return 0;
}

static int prepare(struct controller *nvme)
{
    struct machine_probe *probe = nvme->probe;
    struct machine_bar bar;
    char *error = nvme->error;
    size_t size = sizeof(nvme->error);
    uint32_t pba;
    if (machine_pci_capability(probe->fd, PCI_CAP_ID_MSIX, &nvme->msix, error, size) < 0 ||
        machine_cfg_read(probe->fd, nvme->msix + 8, 4, &pba, error, size) < 0 ||
        machine_bar_read(probe->fd, pba & 7, &bar, error, size) < 0)
        return -1;
    nvme->pending = bar.address + (pba & ~7u);
    nvme->vector_control = probe->bar.address + probe->table_offset + VECTOR_CONTROL;
    if (rig_irq_open(&nvme->irq, probe->function.path, 1)) {
        snprintf(error, size, "cannot observe interrupts: %.200s", nvme->irq.error);
        return -1;
    }
    if (machine_command_update(probe->fd, 0, PCI_COMMAND_MEMORY | 0x4, NULL, error, size) < 0 ||
        machine_bar_read(probe->fd, 0, &bar, error, size) < 0)
        return -1;
    if (rig_phys_map(&nvme->registers, bar.address, 0x2000) < 0) {
        snprintf(error, size, "cannot map the controller at 0x%" PRIx64, bar.address);
        return -1;
    }
    if (!start(nvme)) {
        snprintf(error, size, "the NVMe controller does not become ready");
        return -1;
    }
    return 0;
}

static test_result_t msix_delivery(void *context)
{
    (void)context;
    static struct controller nvme;
    struct machine_probe *probes;
    size_t count;
    unsigned failures = 0;
    if (machine_probes(&probes, &count, nvme.error, sizeof(nvme.error)) < 0)
        TINFRA("%s", nvme.error);
    for (size_t i = 0; i < count && !nvme.probe; ++i)
        if (probes[i].function.class_code == NVME_CLASS)
            nvme.probe = &probes[i];
    if (!nvme.probe) {
        machine_probes_release(probes, count);
        TSKIP("no NVMe controller without a driver can raise interrupts");
    }
    printf(RIG_TAG "-note using %s\n", machine_pci_name(&nvme.probe->function));
    int status = prepare(&nvme);
    uint64_t delivered = 0;
    if (status == 0 && !identify(&nvme)) {
        snprintf(nvme.error, sizeof(nvme.error), "an Identify command does not complete");
        status = -1;
    }
    if (status == 0)
        status = interrupts(&nvme, 1, TIMEOUT_MS, &delivered);
    if (status == 0) {
        consume(&nvme);
        if (delivered != 1)
            MACHINE_REPORT(failures, "an Identify command raised %" PRIu64 " interrupts on an"
                           " unmasked vector, expected 1", delivered);
        else
            status = check_mask(&nvme, 0, &failures);
    }
    if (status == 0 && delivered == 1)
        status = check_mask(&nvme, 1, &failures);
    if (nvme.registers.base) {
        reg_write(&nvme, NVME_CC, 0);
        rig_phys_unmap(&nvme.registers);
    }
    rig_irq_close(&nvme.irq);
    machine_probes_release(probes, count);
    if (status < 0)
        TINFRA("%s", nvme.error);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0055, msix_delivery,
                      "MSI-X masks hold back messages and set Pending bits",
                      MACHINE_PCIE_6_4, "6.1.4.5");
