/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0001: The RSDP is valid and reaches its root tables.
 *
 * ACPI 6.6 section 5.2.5.3 Table 5.3 requires the "RSD PTR " signature with
 * its trailing blank and a zero sum over the first 20 bytes. Revision 0 is
 * the ACPI 1.0 structure, which only points to an RSDT. Revision 2 and
 * later add a Length that covers at least 36 bytes, an extended checksum
 * over that Length and the XSDT address. Each root address must reach a
 * table with the matching signature.
 */
#include <inttypes.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/guest.h"

static void reaches(uint64_t address, const char *signature, unsigned *failures)
{
    char error[MACHINE_ERROR_SIZE];
    struct acpi_header header;
    if (machine_phys_read(address, &header, sizeof(header), error, sizeof(error)) < 0) {
        MACHINE_REPORT(*failures, "%s address 0x%" PRIx64 " is unreadable: %s",
                       signature, address, error);
        return;
    }
    if (memcmp(header.signature, signature, sizeof(header.signature)))
        MACHINE_REPORT(*failures, "table at the %s address 0x%" PRIx64 " has signature \"%.4s\"",
                       signature, address, header.signature);
}

static test_result_t rsdp(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    uint64_t address;
    struct acpi_rsdp rsdp;
    if (machine_acpi_rsdp_address(&address, error, sizeof(error)) < 0 ||
        machine_phys_read(address, &rsdp, sizeof(rsdp), error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (memcmp(rsdp.signature, "RSD PTR ", sizeof(rsdp.signature)))
        TFAIL("RSDP at 0x%" PRIx64 ": expected signature \"RSD PTR \", actual \"%.8s\"",
              address, rsdp.signature);
    unsigned failures = 0;
    uint8_t sum = machine_acpi_sum(&rsdp, ACPI_RSDP_V1_LENGTH);
    if (sum)
        MACHINE_REPORT(failures, "RSDP checksum over %d bytes: expected sum 0, actual 0x%02x",
                       ACPI_RSDP_V1_LENGTH, sum);
    if (rsdp.revision == 1)
        MACHINE_REPORT(failures, "RSDP revision 1 is undefined, expected 0 or at least 2");
    if (rsdp.revision >= 2) {
        if (rsdp.length < sizeof(rsdp) || (rsdp.revision == 2 && rsdp.length != sizeof(rsdp))) {
            MACHINE_REPORT(failures, "RSDP revision %u length: expected %zu, actual %" PRIu32,
                           rsdp.revision, sizeof(rsdp), rsdp.length);
        } else {
            sum = machine_acpi_sum(&rsdp, sizeof(rsdp));
            if (sum)
                MACHINE_REPORT(failures, "RSDP extended checksum: expected sum 0, actual 0x%02x",
                               sum);
        }
        if (!rsdp.xsdt_address)
            MACHINE_REPORT(failures, "RSDP revision %u has XsdtAddress 0", rsdp.revision);
        else
            reaches(rsdp.xsdt_address, "XSDT", &failures);
    } else if (!rsdp.rsdt_address) {
        MACHINE_REPORT(failures, "RSDP revision %u has RsdtAddress 0", rsdp.revision);
    }
    if (rsdp.rsdt_address)
        reaches(rsdp.rsdt_address, "RSDT", &failures);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0001, rsdp, "RSDP checksums and revision are valid and reach the root tables",
                      MACHINE_ACPI_6_6, "5.2.5.3");
