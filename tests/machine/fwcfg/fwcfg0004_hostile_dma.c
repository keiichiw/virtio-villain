/* SPDX-License-Identifier: Apache-2.0 */
/*
 * FWCFG0004: Hostile fw_cfg DMA requests leave the VMM and RAM intact.
 *
 * The fw_cfg specification of QEMU lets the guest choose the address of the
 * request structure, the target and a length of up to 4 GiB. The test points
 * targets and structures behind RAM, at a device BAR, at the top of the
 * address space where they wrap, and lets a target overlap its own
 * structure. It uses unaligned structures, structures that cross the end of
 * RAM, lengths of FFFFFFFFh and every control value. The outcome of such a
 * request is open, but the VMM has to survive, may write only to the target
 * and must finish the next valid request. At the end two vCPUs issue select
 * and read in one request each at the same time. Every request is complete
 * in itself, so each one must return its own item.
 */
#include <endian.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "machine/fwcfg.h"
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/platform.h"
#include "rig/util.h"

#define FAR_ADDRESS (UINT64_C(1) << 40)
#define CANARY_SIZE (4u << 20)
#define TARGET_OFFSET 1024
#define ROUNDS 2000

static unsigned failures;

struct worker {
    const struct machine_fwcfg *device;
    pthread_mutex_t *start;
    unsigned cpu, wrong;
    uint16_t key;
    char expected[4];
    char error[MACHINE_ERROR_SIZE];
    int status;
};

/* Request the 4 bytes of the signature and check that the device still works. */
static void check_alive(const struct machine_fwcfg *device,
                        volatile struct machine_fwcfg_dma *access, uint8_t *buffer,
                        const char *after)
{
    memset(buffer, 0, 4);
    uint32_t result = machine_fwcfg_dma(device, access,
                                        FWCFG_DMA_SELECT | FWCFG_DMA_READ |
                                        FWCFG_SIGNATURE << 16, 4, rig_virt_to_phys(buffer));
    if (result || memcmp(buffer, "QEMU", 4))
        MACHINE_REPORT(failures, "after %s a valid read ends with control 0x%08" PRIx32
                       " and returns %02x %02x %02x %02x", after, result, buffer[0], buffer[1],
                       buffer[2], buffer[3]);
}

static void *worker_run(void *argument)
{
    struct worker *worker = argument;
    volatile struct machine_fwcfg_dma *access = rig_alloc_pages(1);
    uint8_t *buffer = rig_alloc_pages(1);
    uint64_t address = rig_virt_to_phys(buffer);
    worker->status = machine_pin_cpu(worker->cpu, worker->error, sizeof(worker->error));
    pthread_mutex_lock(worker->start);
    pthread_mutex_unlock(worker->start);
    for (unsigned i = 0; !worker->status && i < ROUNDS; ++i) {
        memset(buffer, 0, 4);
        uint32_t result = machine_fwcfg_dma(worker->device, access,
                                            FWCFG_DMA_SELECT | FWCFG_DMA_READ |
                                            (uint32_t)worker->key << 16, 4, address);
        worker->wrong += result || memcmp(buffer, worker->expected, 4);
    }
    return NULL;
}

static void check_concurrent(const struct machine_fwcfg *device)
{
    pthread_mutex_t start = PTHREAD_MUTEX_INITIALIZER;
    struct worker workers[2] = {
        {.device = device, .start = &start, .cpu = 0, .key = FWCFG_SIGNATURE},
        {.device = device, .start = &start, .cpu = 1, .key = FWCFG_ID},
    };
    pthread_t threads[2];
    uint32_t id = htole32(machine_fwcfg_id(device));
    memcpy(workers[0].expected, "QEMU", 4);
    memcpy(workers[1].expected, &id, 4);
    pthread_mutex_lock(&start);
    unsigned running = 0;
    while (running < 2 &&
           !pthread_create(&threads[running], NULL, worker_run, &workers[running]))
        ++running;
    pthread_mutex_unlock(&start);
    for (unsigned i = 0; i < running; ++i)
        pthread_join(threads[i], NULL);
    for (unsigned i = 0; i < running; ++i) {
        if (workers[i].status < 0)
            printf(RIG_TAG "-note %s\n", workers[i].error);
        if (workers[i].wrong)
            MACHINE_REPORT(failures, "%u of %u requests on vCPU %u return the wrong item while"
                           " another vCPU uses DMA", workers[i].wrong, ROUNDS, i);
    }
}

static void check_targets(const struct machine_fwcfg *device,
                          volatile struct machine_fwcfg_dma *access, uint8_t *buffer,
                          const uint64_t *targets, size_t count)
{
    static const uint32_t controls[] = {
        FWCFG_DMA_READ, FWCFG_DMA_WRITE, FWCFG_DMA_SKIP, FWCFG_DMA_READ | FWCFG_DMA_WRITE,
    };
    static const uint32_t lengths[] = {0, 1, 4, 4096, 65536};
    static const uint32_t keys[] = {FWCFG_SIGNATURE, FWCFG_FILE_DIR, FWCFG_UNKNOWN, 0x7fff,
                                    0x8000, 0xffff};
    for (size_t t = 0; t < count; ++t)
        for (size_t c = 0; c < sizeof(controls) / sizeof(controls[0]); ++c)
            for (size_t l = 0; l < sizeof(lengths) / sizeof(lengths[0]); ++l)
                for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); ++k)
                    machine_fwcfg_dma(device, access,
                                      FWCFG_DMA_SELECT | controls[c] | keys[k] << 16, lengths[l],
                                      targets[t]);
    check_alive(device, access, buffer, "targets outside RAM");
}

static void check_lengths(const struct machine_fwcfg *device,
                          volatile struct machine_fwcfg_dma *access, uint8_t *buffer)
{
    machine_fwcfg_dma(device, access, FWCFG_DMA_SELECT | FWCFG_DMA_SKIP | FWCFG_FILE_DIR << 16,
                      UINT32_MAX, 0);
    machine_fwcfg_dma(device, access, FWCFG_DMA_SKIP, UINT32_MAX, 0);
    machine_fwcfg_dma(device, access, FWCFG_DMA_READ, UINT32_MAX, FAR_ADDRESS);
    machine_fwcfg_dma(device, access, FWCFG_DMA_WRITE, UINT32_MAX, FAR_ADDRESS);
    uint8_t byte;
    machine_fwcfg_read(device, &byte, 1);
    if (byte)
        MACHINE_REPORT(failures, "the data register returns 0x%02x after a skip over the item",
                       byte);
    for (uint32_t control = 0; control < 64; ++control)
        machine_fwcfg_dma(device, access, control | 0xffc0u | FWCFG_UNKNOWN << 16, 4,
                          rig_virt_to_phys(buffer));
    check_alive(device, access, buffer, "lengths of FFFFFFFFh and every control value");
}

static void check_structures(const struct machine_fwcfg *device,
                             volatile struct machine_fwcfg_dma *access, uint8_t *buffer,
                             const uint64_t *targets, size_t count, uint64_t ram_end)
{
    for (size_t t = 0; t < count; ++t)
        machine_fwcfg_dma_start(device, targets[t]);
    for (unsigned back = 1; back < 16; ++back)
        machine_fwcfg_dma_start(device, ram_end + 1 - back);
    /* An unaligned structure inside one page is a valid request. */
    volatile uint8_t *page = (volatile uint8_t *)access;
    for (unsigned shift = 1; shift < 16; ++shift) {
        struct machine_fwcfg_dma request = {
            .control = htobe32(FWCFG_DMA_SELECT | FWCFG_DMA_READ | FWCFG_SIGNATURE << 16),
            .length = htobe32(4), .address = htobe64(rig_virt_to_phys(buffer)),
        };
        memset(buffer, 0, 4);
        memcpy((void *)(uintptr_t)(page + 256 + shift), &request, sizeof(request));
        machine_fwcfg_dma_start(device,
                                rig_virt_to_phys((void *)(uintptr_t)page) + 256 + shift);
        if (memcmp(buffer, "QEMU", 4))
            MACHINE_REPORT(failures, "a request structure at offset %u of 16 bytes is not"
                           " processed", shift);
    }
    /* The target covers the structure that describes it. */
    machine_fwcfg_dma(device, access, FWCFG_DMA_SELECT | FWCFG_DMA_READ | FWCFG_FILE_DIR << 16,
                      sizeof(*access), rig_virt_to_phys((void *)(uintptr_t)access));
    check_alive(device, access, buffer, "request structures outside RAM");
}

static test_result_t hostile_dma(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fwcfg device;
    int found = machine_fwcfg_open(&device, error, sizeof(error));
    if (found < 0)
        TINFRA("%s", error);
    if (!found)
        TSKIP("the VM has no fw_cfg device");
    if (!(machine_fwcfg_id(&device) & FWCFG_ID_DMA))
        TSKIP("the fw_cfg device has no DMA interface");
    uint8_t *canary = malloc(CANARY_SIZE), *page = rig_alloc_pages(1);
    volatile struct machine_fwcfg_dma *access = rig_alloc_pages(1);
    if (!canary)
        TINFRA("cannot allocate the RAM pattern");
    for (size_t i = 0; i < CANARY_SIZE; ++i)
        canary[i] = (uint8_t)(i * 7 + 3);
    memset(page, 0x5a, PAGE_SIZE);
    uint8_t *buffer = page + TARGET_OFFSET;
    uint64_t behind = rig_parse_ram_top();
    uint64_t targets[8] = {FAR_ADDRESS, UINT64_MAX, UINT64_MAX - 0xfff, UINT64_C(1) << 63};
    size_t count = 4;
    if (behind)
        targets[count++] = behind;
    struct machine_probe *probes;
    size_t probe_count;
    if (machine_probes(&probes, &probe_count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (probe_count && machine_probe_enable(&probes[0], error, sizeof(error)) == 0)
        targets[count++] = machine_probe_register(&probes[0], probes[0].bar.address);
    machine_probes_release(probes, probe_count);
    check_alive(&device, access, buffer, "nothing");
    check_targets(&device, access, buffer, targets, count);
    check_lengths(&device, access, buffer);
    check_structures(&device, access, buffer, targets, count, behind ? behind - 1 : FAR_ADDRESS);
    check_concurrent(&device);
    for (size_t i = 0; i < PAGE_SIZE; ++i)
        if ((i < TARGET_OFFSET || i >= TARGET_OFFSET + 4) && page[i] != 0x5a) {
            MACHINE_REPORT(failures, "a request writes outside its target at offset %zu", i);
            break;
        }
    for (size_t i = 0; i < CANARY_SIZE; ++i)
        if (canary[i] != (uint8_t)(i * 7 + 3)) {
            MACHINE_REPORT(failures, "the RAM pattern changed at offset %zu", i);
            break;
        }
    free(canary);
    machine_fwcfg_close(&device);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(FWCFG0004, hostile_dma,
                      "Hostile fw_cfg DMA requests leave the VMM and RAM intact",
                      MACHINE_QEMU_FW_CFG, "Guest-side DMA Interface");
