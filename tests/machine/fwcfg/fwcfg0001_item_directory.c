/* SPDX-License-Identifier: Apache-2.0 */
/*
 * FWCFG0001: The fw_cfg directory describes items that read as announced.
 *
 * The fw_cfg specification of QEMU stores "QEMU" at key 0000h and a feature
 * bitmap at key 0001h whose bit 0 is always set. The directory at key 0019h
 * lists every item from key 0020h on with its size, key and a name of 56
 * bytes that ends with a null byte. A write to the selector register sets the
 * data offset to zero. After the end of an item, and for a key without an
 * item, reads return 00h. Bit 14 of the key selects the same generic item for
 * writing, and writes to the data register are ignored. The sidecar adds an
 * item with a known text.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/fwcfg.h"
#include "machine/guest.h"

#define PAST_END 16
#define COMPARE_LIMIT 65536u

static unsigned failures;

static int zero(const uint8_t *bytes, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        if (bytes[i])
            return 0;
    return 1;
}

static void check_names(const struct machine_fwcfg_file *files, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        const struct machine_fwcfg_file *file = &files[i];
        size_t length = strlen(file->name);
        if (!length || length >= FWCFG_NAME_SIZE)
            MACHINE_REPORT(failures, "file %zu has a name of %zu bytes without a null byte in 56"
                           " bytes", i, length);
        for (size_t c = 0; c < length; ++c)
            if ((unsigned char)file->name[c] < 0x20 || (unsigned char)file->name[c] > 0x7e) {
                MACHINE_REPORT(failures, "the name of file %zu is not ASCII", i);
                break;
            }
        if (file->select < FWCFG_FILE_FIRST || file->select >= FWCFG_WRITE_MODE)
            MACHINE_REPORT(failures, "%s has key 0x%04x outside the generic files", file->name,
                           file->select);
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(files[j].name, file->name) || files[j].select == file->select)
                MACHINE_REPORT(failures, "files %zu and %zu share the name %s or key 0x%04x", j,
                               i, file->name, file->select);
    }
}

/* Read a file twice and behind its end. */
static int check_file(const struct machine_fwcfg *device, const struct machine_fwcfg_file *file)
{
    uint32_t size = file->size;
    uint8_t *first = malloc((size_t)size + PAST_END), *second = malloc(COMPARE_LIMIT);
    if (!first || !second) {
        free(first);
        free(second);
        return -1;
    }
    machine_fwcfg_select(device, file->select);
    machine_fwcfg_read(device, first, (size_t)size + PAST_END);
    uint32_t compared = size < COMPARE_LIMIT ? size : COMPARE_LIMIT;
    machine_fwcfg_select(device, file->select);
    machine_fwcfg_read(device, second, compared);
    if (!zero(first + size, PAST_END))
        MACHINE_REPORT(failures, "%s returns data behind its %" PRIu32 " bytes", file->name,
                       size);
    if (memcmp(first, second, compared))
        MACHINE_REPORT(failures, "%s returns other data after a new select", file->name);
    if (!strcmp(file->name, FWCFG_TEST_ITEM) &&
        (size != strlen(FWCFG_TEST_TEXT) || memcmp(first, FWCFG_TEST_TEXT, size)))
        MACHINE_REPORT(failures, "%s does not hold the text from the host", file->name);
    free(first);
    free(second);
    return 0;
}

static test_result_t item_directory(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fwcfg device;
    int found = machine_fwcfg_open(&device, error, sizeof(error));
    if (found < 0)
        TINFRA("%s", error);
    if (!found)
        TSKIP("the VM has no fw_cfg device");
    uint32_t id = machine_fwcfg_id(&device);
    printf(RIG_TAG "-note fw_cfg features 0x%" PRIx32 "\n", id);
    if (!(id & FWCFG_ID_TRADITIONAL))
        MACHINE_REPORT(failures, "FW_CFG_ID 0x%" PRIx32 " clears bit 0, which is always set", id);
    uint8_t bytes[PAST_END];
    machine_fwcfg_select(&device, FWCFG_SIGNATURE);
    machine_fwcfg_write(&device, 0xaa);
    machine_fwcfg_select(&device, FWCFG_SIGNATURE);
    machine_fwcfg_read(&device, bytes, sizeof(bytes));
    if (memcmp(bytes, "QEMU", 4))
        MACHINE_REPORT(failures, "a write to the data register changes the signature");
    if (!zero(bytes + 4, sizeof(bytes) - 4))
        MACHINE_REPORT(failures, "the signature item returns data behind its 4 bytes");
    machine_fwcfg_select(&device, FWCFG_SIGNATURE | FWCFG_WRITE_MODE);
    machine_fwcfg_read(&device, bytes, 4);
    if (memcmp(bytes, "QEMU", 4))
        MACHINE_REPORT(failures, "key 0x4000 does not select the signature item of key 0x0000");
    machine_fwcfg_select(&device, FWCFG_UNKNOWN);
    machine_fwcfg_read(&device, bytes, sizeof(bytes));
    if (!zero(bytes, sizeof(bytes)))
        MACHINE_REPORT(failures, "key 0x%04x without an item returns data", FWCFG_UNKNOWN);
    struct machine_fwcfg_file *files;
    size_t count;
    if (machine_fwcfg_files(&device, &files, &count, error, sizeof(error)) < 0)
        TFAIL("%s", error);
    check_names(files, count);
    for (size_t i = 0; i < count; ++i) {
        printf(RIG_TAG "-note key 0x%04x %s of %" PRIu32 " bytes\n", files[i].select,
               files[i].name, files[i].size);
        if (check_file(&device, &files[i]) < 0)
            TINFRA("cannot allocate a copy of %s", files[i].name);
    }
    if (machine_fwcfg_find(files, count, FWCFG_TEST_ITEM) == NULL)
        MACHINE_REPORT(failures, "the directory does not list %s from the host", FWCFG_TEST_ITEM);
    free(files);
    machine_fwcfg_close(&device);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(FWCFG0001, item_directory,
                      "The fw_cfg directory describes items that read as announced",
                      MACHINE_QEMU_FW_CFG, "Firmware Configuration Items");
