/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0060: Virtual functions appear, decode and leave as SR-IOV defines.
 *
 * PCIe Base 6.4 section 9.4.3 keeps InitialVFs equal to TotalVFs, requires
 * page sizes of 4 KiB, 8 KiB, 64 KiB, 256 KiB, 1 MiB and 4 MiB and starts
 * System Page Size at 4 KiB and VF Enable and VF MSE at 0b. After VF Enable
 * exactly NumVFs functions answer at the Routing IDs of section 9.2.1.2.
 * Their Vendor and Device ID read FFFFh, sections 7.5.1.1.1 and 7.5.1.1.2,
 * and their own BARs read 0. Each VF BAR of the capability holds the range of
 * the first function and the others follow it, section 9.4.3.14, but only
 * while VF MSE is set. The test writes a value to the MSI-X Table of each
 * virtual function and expects every function to keep its own. It then
 * writes invalid NumVFs values, changes NumVFs while VFs are enabled and
 * toggles VF Enable while another CPU reads the VFs. The VMM must survive
 * and the physical function must still answer.
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/sriov.h"
#include "rig/pci.h"

#define VFS 3u
#define REQUIRED_PAGES 0x553u
#define PCI_CAPABILITY_POINTER 0x34
#define MESSAGE_DATA 8
#define SENTINEL 0x76660000u
#define TOGGLES 200

struct context {
    struct machine_sriov sriov;
    unsigned failures;
    int status;
    char error[MACHINE_ERROR_SIZE];
};

static uint32_t get(struct context *context, unsigned offset, size_t size)
{
    uint32_t value = 0;
    if (machine_cfg_read(context->sriov.fd, context->sriov.capability + offset, size, &value,
                         context->error, sizeof(context->error)) < 0)
        context->status = -1;
    return value;
}

static void put(struct context *context, unsigned offset, size_t size, uint32_t value)
{
    if (machine_cfg_write(context->sriov.fd, context->sriov.capability + offset, size, value,
                          context->error, sizeof(context->error)) < 0)
        context->status = -1;
}

static void enable(struct context *context, unsigned count)
{
    if (machine_sriov_enable(&context->sriov, count, context->error,
                             sizeof(context->error)) < 0)
        context->status = -1;
}

static int answers(const struct context *context, unsigned index)
{
    volatile uint8_t *config = machine_sriov_config(&context->sriov, index);
    return config && rig_mmio_read32(config + PCI_REVISION_ID) != UINT32_MAX;
}

static void check_defaults(struct context *context)
{
    uint32_t initial = get(context, PCI_SRIOV_INITIAL_VFS, 2);
    uint32_t total = get(context, PCI_SRIOV_TOTAL_VFS, 2);
    uint32_t pages = get(context, PCI_SRIOV_SUPPORTED_PAGES, 4);
    uint32_t page = get(context, PCI_SRIOV_SYSTEM_PAGE, 4);
    uint32_t control = get(context, PCI_SRIOV_CONTROL, 2);
    printf(RIG_TAG "-note TotalVFs %" PRIu32 ", supported pages 0x%" PRIx32 "\n", total, pages);
    if (initial != total)
        MACHINE_REPORT(context->failures, "InitialVFs is %" PRIu32 " and TotalVFs %" PRIu32,
                       initial, total);
    if ((pages & REQUIRED_PAGES) != REQUIRED_PAGES)
        MACHINE_REPORT(context->failures, "Supported Page Sizes 0x%08" PRIx32 " lacks a required"
                       " size of 0x%x", pages, REQUIRED_PAGES);
    if (page != 1)
        MACHINE_REPORT(context->failures, "System Page Size starts at 0x%" PRIx32
                       ", expected 1", page);
    /* Firmware may have set ARI Capable Hierarchy. */
    if (control & ~(uint32_t)PCI_SRIOV_ARI)
        MACHINE_REPORT(context->failures, "SR-IOV Control starts at 0x%04" PRIx32
                       ", expected no enable", control);
    if (answers(context, 0))
        MACHINE_REPORT(context->failures, "a virtual function answers before VF Enable is set");
}

static void check_presence(struct context *context)
{
    for (unsigned i = 0; i <= VFS; ++i)
        if (answers(context, i) != (i < VFS))
            MACHINE_REPORT(context->failures, "virtual function %u %s with NumVFs %u", i + 1,
                           i < VFS ? "does not answer" : "answers", VFS);
    for (unsigned i = 0; i < VFS && answers(context, i); ++i) {
        volatile uint8_t *config = machine_sriov_config(&context->sriov, i);
        uint32_t id = rig_mmio_read32(config + PCI_VENDOR_ID), bars = 0;
        if (id != UINT32_MAX)
            MACHINE_REPORT(context->failures, "virtual function %u has the ID 0x%08" PRIx32
                           ", expected FFFFh for both halves", i + 1, id);
        for (unsigned bar = 0; bar < 6; ++bar) {
            rig_mmio_write32(config + PCI_BASE_ADDRESS_0 + 4 * bar, UINT32_MAX);
            bars |= rig_mmio_read32(config + PCI_BASE_ADDRESS_0 + 4 * bar);
        }
        if (bars)
            MACHINE_REPORT(context->failures, "a BAR of virtual function %u keeps 0x%08" PRIx32
                           ", expected 0", i + 1, bars);
    }
}

/* Offset and BIR register of the MSI-X Table of a virtual function, or 0. */
static uint32_t msix_table(volatile uint8_t *config)
{
    unsigned at = rig_mmio_read8(config + PCI_CAPABILITY_POINTER) & 0xfcu;
    for (unsigned steps = 0; at >= 0x40 && steps < 48; ++steps) {
        uint32_t header = rig_mmio_read32(config + at);
        if ((header & 0xff) == PCI_CAP_ID_MSIX)
            return rig_mmio_read32(config + at + 4) | 0x80000000u;
        at = header >> 8 & 0xfc;
    }
    return 0;
}

/* Show whether the VMM takes the enable from the VF, where it is reserved. */
static void note_own_enable(const struct context *context, uint64_t address)
{
    char error[MACHINE_ERROR_SIZE];
    uint32_t value = 0;
    volatile uint8_t *config = machine_sriov_config(&context->sriov, 0);
    rig_mmio_write16(config + PCI_COMMAND, PCI_COMMAND_MEMORY);
    usleep(PCI_SRIOV_SETTLE_US);
    if (machine_phys_try_write32(address, SENTINEL, error, sizeof(error)) == 1 &&
        machine_phys_try_read32(address, &value, error, sizeof(error)) == 1 && value == SENTINEL)
        printf(RIG_TAG "-note virtual function 1 decodes only with Memory Space Enable in its own"
               " Command register\n");
    rig_mmio_write16(config + PCI_COMMAND, 0);
}

static void check_memory(struct context *context)
{
    struct machine_bar anchor;
    uint32_t table = msix_table(machine_sriov_config(&context->sriov, 0));
    if (!table) {
        printf(RIG_TAG "-note the virtual functions have no MSI-X Table\n");
        return;
    }
    unsigned bar = PCI_SRIOV_VF_BAR0 + 4 * (table & 7);
    uint64_t offset = table & 0x7ffffff8u, address;
    uint32_t original = get(context, bar, 4);
    put(context, PCI_SRIOV_CONTROL, 2, 0);
    usleep(PCI_SRIOV_SETTLE_US);
    put(context, bar, 4, UINT32_MAX);
    uint32_t mask = get(context, bar, 4);
    uint64_t size = (uint32_t)-(mask & ~0xfu);
    if (mask & 1 || !size || size & (size - 1)) {
        MACHINE_REPORT(context->failures, "VF BAR %u sizes to 0x%08" PRIx32 ", which is no"
                       " memory BAR", (unsigned)(table & 7), mask);
        put(context, bar, 4, original);
        return;
    }
    char *error = context->error;
    size_t error_size = sizeof(context->error);
    /* Alignment for all functions together is more than each needs. */
    if (machine_bar_read(context->sriov.fd, 0, &anchor, error, error_size) < 0 ||
        machine_iomem_free("/proc/iomem", anchor.address, 4 * size, &address, error,
                           error_size) < 0) {
        context->status = -1;
        return;
    }
    printf(RIG_TAG "-note VF BAR %u with 0x%" PRIx64 " bytes at 0x%" PRIx64 "\n",
           (unsigned)(table & 7), size, address);
    put(context, bar, 4, (uint32_t)address);
    if ((mask & 6) == 4)
        put(context, bar + 4, 4, (uint32_t)(address >> 32));
    put(context, PCI_SRIOV_NUM_VFS, 2, VFS);
    /* Linux sets both enables at once. VF MSE has to work on its own as well. */
    static const int decodes[] = {1, 0, 1};
    for (size_t step = 0; step < 3 && context->status == 0; ++step) {
        int decode = decodes[step];
        uint32_t sentinel = SENTINEL + ((unsigned)step << 8);
        put(context, PCI_SRIOV_CONTROL, 2, PCI_SRIOV_VF_ENABLE | PCI_SRIOV_ARI |
            (decode ? PCI_SRIOV_VF_MSE : 0));
        usleep(PCI_SRIOV_SETTLE_US);
        for (unsigned i = 0; decode && i <= VFS; ++i)
            if (machine_phys_try_write32(address + i * size + offset + MESSAGE_DATA,
                                         sentinel + i, error, error_size) < 0)
                context->status = -1;
        for (unsigned i = 0; i <= VFS; ++i) {
            uint32_t value = UINT32_MAX;
            if (machine_phys_try_read32(address + i * size + offset + MESSAGE_DATA, &value,
                                        error, error_size) < 0)
                context->status = -1;
            int holds = value == sentinel + i;
            if (holds != (decode && i < VFS))
                MACHINE_REPORT(context->failures, "step %zu with VF MSE %d: the range of virtual"
                               " function %u reads 0x%08" PRIx32 " after a write of 0x%08" PRIx32,
                               step, decode, i + 1, value, sentinel + i);
        }
    }
    if (context->failures)
        note_own_enable(context, address + offset + MESSAGE_DATA);
    enable(context, 0);
    put(context, bar, 4, original);
}

struct reader {
    const struct context *context;
    atomic_int stop;
    unsigned long reads;
};

static void *read_functions(void *argument)
{
    struct reader *reader = argument;
    while (!atomic_load(&reader->stop))
        for (unsigned i = 0; i < VFS; ++i, ++reader->reads)
            answers(reader->context, i);
    return NULL;
}

static void check_hostile(struct context *context)
{
    uint32_t total = get(context, PCI_SRIOV_TOTAL_VFS, 2);
    const uint32_t counts[] = {total + 1, 0x7fff, 0xffff, 0, total};
    struct reader reader = {.context = context};
    pthread_t thread;
    if (pthread_create(&thread, NULL, read_functions, &reader)) {
        snprintf(context->error, sizeof(context->error), "cannot start the reader thread");
        context->status = -1;
        return;
    }
    for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); ++i) {
        put(context, PCI_SRIOV_CONTROL, 2, 0);
        put(context, PCI_SRIOV_NUM_VFS, 2, counts[i]);
        put(context, PCI_SRIOV_CONTROL, 2, PCI_SRIOV_VF_ENABLE | PCI_SRIOV_VF_MSE |
            PCI_SRIOV_ARI);
        put(context, PCI_SRIOV_NUM_VFS, 2, 0xffff - counts[i]);
        put(context, PCI_SRIOV_SYSTEM_PAGE, 4, UINT32_MAX);
        for (unsigned bar = 0; bar < 6; ++bar)
            put(context, PCI_SRIOV_VF_BAR0 + 4 * bar, 4, UINT32_MAX);
    }
    put(context, PCI_SRIOV_CONTROL, 2, 0);
    put(context, PCI_SRIOV_SYSTEM_PAGE, 4, 1);
    for (unsigned bar = 0; bar < 6; ++bar)
        put(context, PCI_SRIOV_VF_BAR0 + 4 * bar, 4, 0);
    put(context, PCI_SRIOV_NUM_VFS, 2, VFS);
    for (unsigned i = 0; i < TOGGLES; ++i)
        put(context, PCI_SRIOV_CONTROL, 2, i & 1 ? 0 : PCI_SRIOV_VF_ENABLE | PCI_SRIOV_ARI);
    atomic_store(&reader.stop, 1);
    pthread_join(thread, NULL);
    printf(RIG_TAG "-note %lu reads of virtual functions during the changes\n", reader.reads);
}

static test_result_t virtual_functions(void *pointer)
{
    (void)pointer;
    static struct context context;
    int found = machine_sriov_find(&context.sriov, context.error, sizeof(context.error));
    if (found < 0)
        TINFRA("%s", context.error);
    if (!found)
        TSKIP("no SR-IOV function without a driver lies below a port with ARI Forwarding");
    const char *name = machine_pci_name(&context.sriov.function);
    printf(RIG_TAG "-note using %s\n", name);
    pci_enable(context.sriov.function.path);
    if (machine_command_update(context.sriov.fd, 0, PCI_COMMAND_MEMORY, NULL, context.error,
                               sizeof(context.error)) < 0 ||
        machine_sriov_forwarding(&context.sriov, 1, context.error, sizeof(context.error)) < 0)
        TINFRA("%s", context.error);
    check_defaults(&context);
    enable(&context, VFS);
    check_presence(&context);
    if (context.status == 0 && !context.failures)
        check_memory(&context);
    enable(&context, 0);
    if (answers(&context, 0))
        MACHINE_REPORT(context.failures, "a virtual function answers after VF Enable was"
                       " cleared");
    if (context.status == 0)
        check_hostile(&context);
    enable(&context, VFS);
    if (context.status == 0 && !answers(&context, 0))
        MACHINE_REPORT(context.failures, "no virtual function answers after the invalid"
                       " settings");
    enable(&context, 0);
    uint32_t id = 0;
    if (machine_cfg_read(context.sriov.fd, PCI_VENDOR_ID, 4, &id, context.error,
                         sizeof(context.error)) == 0 && id == UINT32_MAX)
        MACHINE_REPORT(context.failures, "%s no longer answers", name);
    machine_sriov_release(&context.sriov);
    if (context.status < 0)
        TINFRA("%s", context.error);
    return context.failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0060, virtual_functions,
                      "Virtual functions appear, decode and leave as SR-IOV defines",
                      MACHINE_PCIE_6_4, "9.4.3");
