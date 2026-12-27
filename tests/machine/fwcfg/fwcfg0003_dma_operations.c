/* SPDX-License-Identifier: Apache-2.0 */
/*
 * FWCFG0003: fw_cfg DMA selects, skips, reads and refuses writes as specified.
 *
 * The fw_cfg specification of QEMU starts an operation with a write to the
 * low half of the DMA address register, which is 0 at startup and after an
 * operation. A finished operation clears the control field, or leaves only
 * the error bit. Select has the effect of the selector register. A read
 * copies length bytes of the item to memory, and like the data register it
 * returns 00h behind the end of the item. Skip advances the offset. Read takes
 * precedence over write, and both over skip. Items from the host are read
 * only, so a write to them sets the error bit and changes nothing.
 */
#include <endian.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/fwcfg.h"
#include "machine/guest.h"
#include "rig/util.h"

#define FILL 0x5a
#define SKIP 5

struct bench {
    const struct machine_fwcfg *device;
    volatile struct machine_fwcfg_dma *access;
    uint8_t *buffer;
    uint64_t address;
    uint32_t select, size;
};

static unsigned failures;

static uint32_t run(const struct bench *bench, uint32_t control, uint32_t length)
{
    return machine_fwcfg_dma(bench->device, bench->access, control, length, bench->address);
}

static void expect_clear(const char *what, uint32_t result)
{
    if (result)
        MACHINE_REPORT(failures, "%s ends with control 0x%08" PRIx32 " instead of 0", what,
                       result);
}

static void expect_text(const struct bench *bench, const char *what, uint32_t skip,
                        uint32_t length)
{
    if (memcmp(bench->buffer, FWCFG_TEST_TEXT + skip, length))
        MACHINE_REPORT(failures, "%s does not return bytes %" PRIu32 " to %" PRIu32 " of the"
                       " item", what, skip, skip + length - 1);
    for (uint32_t i = length; i < PAGE_SIZE; ++i)
        if (bench->buffer[i] != FILL) {
            MACHINE_REPORT(failures, "%s writes behind its %" PRIu32 " bytes at offset %" PRIu32,
                           what, length, i);
            break;
        }
}

static void check_reads(const struct bench *bench)
{
    memset(bench->buffer, FILL, PAGE_SIZE);
    expect_clear("select and read", run(bench, bench->select | FWCFG_DMA_READ, bench->size));
    expect_text(bench, "select and read", 0, bench->size);

    memset(bench->buffer, FILL, PAGE_SIZE);
    expect_clear("select", run(bench, bench->select, 0));
    expect_clear("skip", run(bench, FWCFG_DMA_SKIP, SKIP));
    expect_clear("read after skip", run(bench, FWCFG_DMA_READ, bench->size - SKIP));
    expect_text(bench, "read after skip", SKIP, bench->size - SKIP);

    memset(bench->buffer, FILL, PAGE_SIZE);
    expect_clear("select and skip", run(bench, bench->select | FWCFG_DMA_SKIP, SKIP));
    expect_clear("split read", run(bench, FWCFG_DMA_READ, 4));
    expect_text(bench, "split read", SKIP, 4);
    uint8_t next;
    machine_fwcfg_read(bench->device, &next, 1);
    if (next != (uint8_t)FWCFG_TEST_TEXT[SKIP + 4])
        MACHINE_REPORT(failures, "the data register returns 0x%02x after a DMA read instead of"
                       " the next byte 0x%02x", next, FWCFG_TEST_TEXT[SKIP + 4]);

    memset(bench->buffer, FILL, PAGE_SIZE);
    expect_clear("read with write and skip set",
                 run(bench, bench->select | FWCFG_DMA_READ | FWCFG_DMA_WRITE | FWCFG_DMA_SKIP,
                     bench->size));
    expect_text(bench, "read with write and skip set", 0, bench->size);
}

static void check_end(const struct bench *bench)
{
    static const struct {
        uint32_t key;
        const char *name;
    } items[] = {{0, "a read behind the end"}, {FWCFG_UNKNOWN, "a read of a missing item"}};
    for (size_t i = 0; i < 2; ++i) {
        uint32_t select = items[i].key ? FWCFG_DMA_SELECT | items[i].key << 16 : bench->select;
        uint32_t valid = items[i].key ? 0 : bench->size, length = valid + 32, dirty = 0;
        memset(bench->buffer, FILL, PAGE_SIZE);
        uint32_t result = run(bench, select | FWCFG_DMA_READ, length);
        if (result) {
            printf(RIG_TAG "-note %s ends with control 0x%08" PRIx32 "\n", items[i].name, result);
            continue;
        }
        for (uint32_t at = valid; at < length; ++at)
            dirty += bench->buffer[at] != 0;
        if (dirty)
            MACHINE_REPORT(failures, "%s succeeds but leaves %" PRIu32 " of 32 bytes without the"
                           " value 00h", items[i].name, dirty);
    }
}

static void check_writes(const struct bench *bench)
{
    memset(bench->buffer, FILL, PAGE_SIZE);
    uint32_t result = run(bench, bench->select | FWCFG_DMA_WRITE, bench->size);
    if (result != FWCFG_DMA_ERROR)
        MACHINE_REPORT(failures, "a write to a read only item ends with control 0x%08" PRIx32
                       " instead of the error bit", result);
    result = run(bench, bench->select | FWCFG_DMA_WRITE, bench->size + 1);
    if (result != FWCFG_DMA_ERROR)
        MACHINE_REPORT(failures, "a write beyond the item ends with control 0x%08" PRIx32
                       " instead of the error bit", result);
    memset(bench->buffer, FILL, PAGE_SIZE);
    expect_clear("read after writes", run(bench, bench->select | FWCFG_DMA_READ, bench->size));
    expect_text(bench, "read after writes", 0, bench->size);
}

/* The high half returns to 0 after an operation, so the next one needs only the low half. */
static void check_address_reset(const struct bench *bench)
{
    uint64_t access = rig_virt_to_phys((void *)(uintptr_t)bench->access);
    if (access >> 32) {
        printf(RIG_TAG "-note the address reset needs a page below 4 GiB\n");
        return;
    }
    machine_fwcfg_dma_high(bench->device, 0x00ffffff);
    machine_fwcfg_dma_low(bench->device, (uint32_t)access);
    memset(bench->buffer, FILL, PAGE_SIZE);
    bench->access->control = htobe32(bench->select | FWCFG_DMA_READ);
    bench->access->length = htobe32(bench->size);
    bench->access->address = htobe64(bench->address);
    machine_fwcfg_dma_low(bench->device, (uint32_t)access);
    usleep(10000);
    if (bench->access->control) {
        MACHINE_REPORT(failures, "the high half of the DMA address survives an operation, so a"
                       " write of the low half alone does not start the next one");
        return;
    }
    expect_text(bench, "a read after a high address", 0, bench->size);
}

static test_result_t dma_operations(void *context)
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
    struct machine_fwcfg_file *files;
    size_t count;
    if (machine_fwcfg_files(&device, &files, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    const struct machine_fwcfg_file *file = machine_fwcfg_find(files, count, FWCFG_TEST_ITEM);
    if (!file || file->size != strlen(FWCFG_TEST_TEXT))
        TINFRA("the directory does not list the item from the host");
    struct bench bench = {.device = &device, .access = rig_alloc_pages(1),
                          .buffer = rig_alloc_pages(1), .size = file->size,
                          .select = FWCFG_DMA_SELECT | (uint32_t)file->select << 16};
    bench.address = rig_virt_to_phys(bench.buffer);
    free(files);
    check_reads(&bench);
    check_end(&bench);
    check_writes(&bench);
    check_address_reset(&bench);
    machine_fwcfg_close(&device);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(FWCFG0003, dma_operations,
                      "fw_cfg DMA selects, skips, reads and refuses writes as specified",
                      MACHINE_QEMU_FW_CFG, "Guest-side DMA Interface");
