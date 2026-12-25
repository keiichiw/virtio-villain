/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0015: General-purpose event blocks hold matching status and enable bits.
 *
 * ACPI 6.6 section 4.8.4.1 aligns each GPE block to 32 bits and splits it
 * into a status and an enable register of equal length, which software
 * accesses as bytes. Table 5.9 makes both block lengths multiples of 2 and
 * places GPE1 events at GPE1_BASE, so they must lie above the GPE0 events.
 * Enable bits are read write. Status bits are set by events only, so a
 * write of 1 never sets one and a write of 0 changes nothing. Bits without
 * hardware are ignored, but every event that has a handler in the namespace
 * needs a working enable bit. Linux lists those events below
 * /sys/firmware/acpi/interrupts and marks the others invalid. The test
 * enables an event only while its status bit is clear.
 */
#include <inttypes.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/aml.h"
#include "machine/guest.h"

struct block {
    const char *name;
    struct acpi_gas address;
    unsigned half, base;
};

/* Return 1 when the namespace handles event, 0 when not. */
static int handled(unsigned event)
{
    char path[64], line[128] = "";
    snprintf(path, sizeof(path), "/sys/firmware/acpi/interrupts/gpe%02X", event);
    FILE *stream = fopen(path, "re");
    if (!stream)
        return 0;
    int found = fgets(line, sizeof(line), stream) && !strstr(line, "invalid");
    fclose(stream);
    return found;
}

static int access_byte(const struct block *block, unsigned offset, uint32_t *value, int write,
                       char *error, size_t error_size)
{
    uint64_t address = block->address.address + offset;
    return write ? machine_space_write(block->address.space, address, 1, *value, error,
                                       error_size) :
                   machine_space_read(block->address.space, address, 1, value, error, error_size);
}

static int check_byte(const struct block *block, unsigned index, unsigned *implemented,
                      unsigned *failures, char *error, size_t error_size)
{
    unsigned enable = block->half + index;
    uint32_t status, zeros, zero = 0, ones = 0xff, after, original, set, clear;
    if (access_byte(block, index, &status, 0, error, error_size) < 0 ||
        access_byte(block, index, &zero, 1, error, error_size) < 0 ||
        access_byte(block, index, &zeros, 0, error, error_size) < 0 ||
        access_byte(block, index, &ones, 1, error, error_size) < 0 ||
        access_byte(block, index, &after, 0, error, error_size) < 0 ||
        access_byte(block, enable, &original, 0, error, error_size) < 0)
        return -1;
    if (status & ~zeros)
        MACHINE_REPORT(*failures, "%s_STS byte %u changes from 0x%02" PRIx32 " to 0x%02" PRIx32
                       " on a write of zero", block->name, index, status, zeros);
    if (after & ~status)
        MACHINE_REPORT(*failures, "%s_STS byte %u reads 0x%02" PRIx32 " after writing ones,"
                       " which only clear status bits", block->name, index, after);
    else if (after)
        printf(RIG_TAG "-note %s_STS byte %u keeps 0x%02" PRIx32 " active\n", block->name, index,
               after);
    uint32_t written = original | (0xff & ~after), cleared = original & after;
    if (access_byte(block, enable, &written, 1, error, error_size) < 0 ||
        access_byte(block, enable, &set, 0, error, error_size) < 0 ||
        access_byte(block, enable, &cleared, 1, error, error_size) < 0 ||
        access_byte(block, enable, &clear, 0, error, error_size) < 0 ||
        access_byte(block, enable, &original, 1, error, error_size) < 0)
        return -1;
    if (clear & ~cleared)
        MACHINE_REPORT(*failures, "%s_EN byte %u reads 0x%02" PRIx32 " after a write of 0x%02"
                       PRIx32, block->name, index, clear, cleared);
    for (unsigned bit = 0; bit < 8; ++bit) {
        unsigned event = block->base + index * 8 + bit;
        *implemented += !!(set & (1u << bit));
        if (!(set & (1u << bit)) && !(after & (1u << bit)) && handled(event))
            MACHINE_REPORT(*failures, "GPE %02Xh has a handler in the namespace but %s_EN does"
                           " not keep its enable bit", event, block->name);
    }
    return 0;
}

static test_result_t gpe_blocks(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    if (machine_fadt_read(&fadt, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (fadt.flags & ACPI_FADT_HW_REDUCED_ACPI)
        TSKIP("HW_REDUCED_ACPI provides no GPE blocks");
    const struct {
        const char *name;
        struct acpi_gas address;
        unsigned length, base;
    } blocks[] = {
        {"GPE0", machine_fadt_block(&fadt.x_gpe0, fadt.gpe0), fadt.gpe0_length, 0},
        {"GPE1", machine_fadt_block(&fadt.x_gpe1, fadt.gpe1), fadt.gpe1_length, fadt.gpe1_base},
    };
    unsigned failures = 0, present = 0;
    for (size_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); ++i) {
        if (!blocks[i].address.address || !blocks[i].length)
            continue;
        ++present;
        if (blocks[i].length & 1)
            MACHINE_REPORT(failures, "%s_BLK_LEN %u is not a multiple of 2", blocks[i].name,
                           blocks[i].length);
        if (blocks[i].address.address & 3)
            MACHINE_REPORT(failures, "the %s block at 0x%" PRIx64 " is not aligned to 32 bits",
                           blocks[i].name, blocks[i].address.address);
        if (i == 1 && blocks[0].address.address && blocks[1].base < blocks[0].length / 2 * 8)
            MACHINE_REPORT(failures, "GPE1_BASE %u overlaps the %u events of GPE0",
                           blocks[1].base, blocks[0].length / 2 * 8);
        struct block block = {blocks[i].name, blocks[i].address, blocks[i].length / 2,
                              blocks[i].base};
        unsigned implemented = 0;
        for (unsigned index = 0; index < block.half; ++index)
            if (check_byte(&block, index, &implemented, &failures, error, sizeof(error)) < 0)
                TINFRA("%s", error);
        printf(RIG_TAG "-note %s block at 0x%" PRIx64 " implements %u of %u events\n",
               block.name, block.address.address, implemented, block.half * 8);
    }
    if (!present)
        TSKIP("the FADT describes no GPE block");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0015, gpe_blocks,
                      "General-purpose event blocks hold matching status and enable bits",
                      MACHINE_ACPI_6_6, "4.8.4.1");
