/* SPDX-License-Identifier: Apache-2.0 */
/*
 * SMBIOS0001: The SMBIOS entry points are valid and describe one table.
 *
 * SMBIOS 3.10.0 section 5.2 lets an implementation provide a 32 bit entry
 * point, a 64 bit entry point or both. Without EFI they lie on a paragraph
 * boundary in F0000h to FFFFFh. Every byte sum over the Entry Point Length is
 * zero. The 32 bit form is 1Fh bytes long, carries the _DMI_ anchor with its
 * own checksum and repeats its version as BCD unless that byte is 00h. The
 * 64 bit form is 18h bytes long with revision 01h and a reserved byte of 0.
 * Two entry points report the same version. The table starts with a
 * structure, and it should lie outside the memory that the OS may reuse,
 * which is a note here because the specification leaves it to UEFI.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/smbios.h"

static void check32(const struct machine_smbios_entry *entry, unsigned *failures)
{
    const uint8_t *b = entry->bytes;
    unsigned bcd = b[0x1e];
    if (b[5] != SMBIOS_ENTRY32_SIZE)
        MACHINE_REPORT(*failures, "the 32 bit entry point is %u bytes long instead of 31", b[5]);
    if (memcmp(b + 0x10, "_DMI_", 5))
        MACHINE_REPORT(*failures, "the 32 bit entry point has no _DMI_ anchor");
    else if (machine_acpi_sum(b + 0x10, 0x0f))
        MACHINE_REPORT(*failures, "the checksum of the _DMI_ part is wrong");
    if (bcd && (bcd >> 4 != entry->major || (bcd & 0xf) != entry->minor))
        MACHINE_REPORT(*failures, "BCD Revision 0x%02x differs from version %u.%u", bcd,
                       entry->major, entry->minor);
    if (!b[0x0a])
        for (unsigned i = 0x0b; i <= 0x0f; ++i)
            if (b[i]) {
                MACHINE_REPORT(*failures, "the Formatted Area of revision 00h is not zero");
                break;
            }
}

static void check64(const struct machine_smbios_entry *entry, unsigned *failures)
{
    const uint8_t *b = entry->bytes;
    if (b[6] != SMBIOS_ENTRY64_SIZE)
        MACHINE_REPORT(*failures, "the 64 bit entry point is %u bytes long instead of 24", b[6]);
    if (b[0x0a] != 1)
        MACHINE_REPORT(*failures, "Entry Point Revision is %u instead of 1", b[0x0a]);
    if (b[0x0b])
        MACHINE_REPORT(*failures, "the reserved byte at 0Bh is 0x%02x", b[0x0b]);
    if (entry->major < 3)
        MACHINE_REPORT(*failures, "a 64 bit entry point reports version %u.%u, but it exists"
                       " since 3.0", entry->major, entry->minor);
}

/* Return 1 when the table is a sequence of structures that starts at its address. */
static void check_table(const struct machine_smbios_entry *entry, unsigned *failures,
                        int *status, char *error, size_t error_size)
{
    if (!entry->table || !entry->size) {
        MACHINE_REPORT(*failures, "the entry point at 0x%" PRIx64 " describes a table of %"
                       PRIu32 " bytes at 0x%" PRIx64, entry->address, entry->size, entry->table);
        return;
    }
    uint8_t *table = machine_smbios_table(entry, error, error_size);
    struct machine_smbios_structure structure;
    size_t offset = 0;
    if (!table) {
        *status = -1;
        return;
    }
    if (machine_smbios_next(table, entry->size, &offset, &structure, error, error_size) != 1)
        MACHINE_REPORT(*failures, "no structure starts at 0x%" PRIx64 ": %s", entry->table,
                       error);
    free(table);
    struct machine_range ranges[64];
    size_t count = 0;
    int firmware;
    if (machine_ram_ranges(ranges, 64, &count, &firmware, error, error_size) < 0) {
        *status = -1;
        return;
    }
    for (size_t i = 0; i < count; ++i)
        if (entry->table <= ranges[i].end && entry->table + entry->size > ranges[i].start)
            printf(RIG_TAG "-note the table at 0x%" PRIx64 " lies in usable RAM\n",
                   entry->table);
}

static test_result_t entry_points(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_smbios_entry entries[SMBIOS_ENTRIES];
    size_t count;
    if (machine_smbios_entries(entries, SMBIOS_ENTRIES, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("no SMBIOS entry point exists");
    const struct machine_smbios_entry *forms[2] = {NULL, NULL};
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        const struct machine_smbios_entry *entry = &entries[i];
        printf(RIG_TAG "-note %d bit entry point at 0x%" PRIx64 ", version %u.%u, table 0x%"
               PRIx64 " of %" PRIu32 " bytes, checksum %s\n", entry->wide ? 64 : 32,
               entry->address, entry->major, entry->minor, entry->table, entry->size,
               entry->valid ? "valid" : "invalid");
        if (!entry->valid || forms[entry->wide])
            continue;
        forms[entry->wide] = entry;
        if (entry->wide)
            check64(entry, &failures);
        else
            check32(entry, &failures);
        check_table(entry, &failures, &status, error, sizeof(error));
    }
    if (status < 0)
        TINFRA("%s", error);
    if (!forms[0] && !forms[1])
        MACHINE_REPORT(failures, "no entry point has a valid length and checksum");
    if (forms[0] && forms[1] &&
        (forms[0]->major != forms[1]->major || forms[0]->minor != forms[1]->minor))
        MACHINE_REPORT(failures, "the entry points report versions %u.%u and %u.%u",
                       forms[0]->major, forms[0]->minor, forms[1]->major, forms[1]->minor);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(SMBIOS0001, entry_points,
                      "The SMBIOS entry points are valid and describe one table",
                      MACHINE_SMBIOS_3_10, "5.2");
