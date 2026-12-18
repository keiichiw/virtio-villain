/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0002: The root tables and every table they reference are valid.
 *
 * ACPI 6.6 sections 5.2.7 and 5.2.8 give the RSDT and the XSDT revision 1,
 * a length that implies whole 32 bit or 64 bit entries, a zero sum over the
 * entire table and an OEM Table ID that must match the one in the FADT.
 * Section 5.2.6 Table 5.4 requires every referenced table to sum to zero
 * over its Length. Each root table the RSDP provides is checked.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/guest.h"

static unsigned check_root(uint64_t address, const char *signature, size_t entry_size)
{
    char error[MACHINE_ERROR_SIZE];
    unsigned failures = 0;
    struct acpi_header *table = machine_acpi_read_table(address, error, sizeof(error));
    if (!table) {
        MACHINE_REPORT(failures, "%s at 0x%" PRIx64 ": %s", signature, address, error);
        return failures;
    }
    if (memcmp(table->signature, signature, sizeof(table->signature)))
        MACHINE_REPORT(failures, "%s signature: actual \"%.4s\"", signature, table->signature);
    if (table->revision != 1)
        MACHINE_REPORT(failures, "%s revision: expected 1, actual %u", signature, table->revision);
    if ((table->length - sizeof(*table)) % entry_size)
        MACHINE_REPORT(failures, "%s length %" PRIu32 " leaves a partial entry after the header",
                       signature, table->length);
    uint8_t sum = machine_acpi_sum(table, table->length);
    if (sum)
        MACHINE_REPORT(failures, "%s checksum: expected sum 0, actual 0x%02x", signature, sum);
    size_t entries = (table->length - sizeof(*table)) / entry_size;
    int fadt = 0;
    for (size_t i = 0; i < entries; ++i) {
        uint64_t entry = 0;
        memcpy(&entry, (const uint8_t *)table + sizeof(*table) + i * entry_size, entry_size);
        if (!entry) {
            MACHINE_REPORT(failures, "%s entry %zu is 0", signature, i);
            continue;
        }
        struct acpi_header *referenced = machine_acpi_read_table(entry, error, sizeof(error));
        if (!referenced) {
            MACHINE_REPORT(failures, "%s entry %zu at 0x%" PRIx64 ": %s", signature, i, entry,
                           error);
            continue;
        }
        sum = machine_acpi_sum(referenced, referenced->length);
        if (sum)
            MACHINE_REPORT(failures, "%.4s at 0x%" PRIx64 ": expected checksum sum 0, actual 0x%02x",
                           referenced->signature, entry, sum);
        if (!memcmp(referenced->signature, "FACP", sizeof(referenced->signature))) {
            fadt = 1;
            if (memcmp(referenced->oem_table_id, table->oem_table_id,
                       sizeof(table->oem_table_id)))
                MACHINE_REPORT(failures, "%s OEM Table ID \"%.8s\" differs from the FADT \"%.8s\"",
                               signature, table->oem_table_id, referenced->oem_table_id);
        }
        free(referenced);
    }
    if (!fadt)
        MACHINE_REPORT(failures, "%s references no FADT", signature);
    free(table);
    return failures;
}

static test_result_t root_tables(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    uint64_t address;
    struct acpi_rsdp rsdp;
    if (machine_acpi_rsdp_address(&address, error, sizeof(error)) < 0 ||
        machine_phys_read(address, &rsdp, sizeof(rsdp), error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int xsdt = rsdp.revision >= 2 && rsdp.xsdt_address;
    if (!xsdt && !rsdp.rsdt_address)
        TFAIL("RSDP revision %u provides neither an RSDT nor an XSDT", rsdp.revision);
    unsigned failures = 0;
    if (rsdp.rsdt_address)
        failures += check_root(rsdp.rsdt_address, "RSDT", sizeof(uint32_t));
    if (xsdt)
        failures += check_root(rsdp.xsdt_address, "XSDT", sizeof(uint64_t));
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0002, root_tables, "Root tables and every table they reference are valid",
                      MACHINE_ACPI_6_6, "5.2.7");
