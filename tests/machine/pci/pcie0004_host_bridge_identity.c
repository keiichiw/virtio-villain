/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0004: Host bridges identify themselves and decode the MCFG buses.
 *
 * PCI Firmware 3.3 section 4.1.5 requires a host bridge with _HID PNP0A08
 * to carry the compatible ID PNP0A03. Section 4.1.2 gives each PCI Segment
 * Group present in the platform an MCFG allocation whose start and end bus
 * are the buses that the host bridge decodes, so the bus number ranges in
 * the _CRS of the host bridges of a segment must cover exactly the MCFG
 * buses of that segment. ACPI 6.6 section 6.5.6 places a host bridge
 * without _SEG in segment 0. Section 6.1.12 requires a _UID that is unique
 * among devices with a common _HID or _CID once more than one such device
 * exists, which applies to every host bridge through PNP0A03.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/bridge.h"
#include "machine/guest.h"
#include "machine/pci.h"

#define MAX_REGIONS 16
/* EISAID("PNP0A03") */
#define PNP0A03 0x030ad041u

struct identity {
    int present;
    uint64_t integer;
    char string[64];
};

static int compatible(struct machine_acpidbg *debugger, const char *path, int *pnp0a03,
                      char *error, size_t error_size)
{
    char method[160];
    struct machine_acpi_value value;
    snprintf(method, sizeof(method), "%s._CID", path);
    if (machine_acpidbg_evaluate(debugger, method, NULL, &value, error, error_size) < 0)
        return -1;
    *pnp0a03 = !strcmp(value.string, "PNP0A03");
    for (size_t i = 0; i < value.integer_count; ++i)
        *pnp0a03 |= value.integers[i] == PNP0A03;
    machine_acpi_value_release(&value);
    return 0;
}

static int unique_id(struct machine_acpidbg *debugger, const char *path, struct identity *id,
                     char *error, size_t error_size)
{
    char method[160];
    struct machine_acpi_value value;
    snprintf(method, sizeof(method), "%s._UID", path);
    if (machine_acpidbg_evaluate(debugger, method, NULL, &value, error, error_size) < 0)
        return -1;
    id->present = value.returned;
    id->integer = value.integer_count ? value.integers[0] : 0;
    snprintf(id->string, sizeof(id->string), "%s", value.string);
    machine_acpi_value_release(&value);
    return 0;
}

static unsigned check_buses(const struct machine_host_bridge *bridges, size_t count,
                            const struct machine_ecam *regions, size_t region_count)
{
    unsigned failures = 0;
    for (size_t r = 0; r < region_count; ++r) {
        int owned = 0;
        for (size_t b = 0; b < count; ++b)
            owned |= bridges[b].segment == regions[r].segment;
        if (!owned)
            MACHINE_REPORT(failures, "MCFG describes segment %u, but no host bridge has that"
                           " _SEG", regions[r].segment);
    }
    for (size_t b = 0; b < count; ++b) {
        int listed = 0;
        for (size_t r = 0; r < region_count; ++r)
            listed |= regions[r].segment == bridges[b].segment;
        if (!listed)
            MACHINE_REPORT(failures, "%s is in segment %" PRIu64 ", which has no MCFG"
                           " allocation", bridges[b].path, bridges[b].segment);
    }
    for (size_t r = 0; r < region_count; ++r) {
        for (unsigned bus = 0; bus < 256; ++bus) {
            int in_mcfg = 0, decoded = 0;
            for (size_t s = 0; s < region_count; ++s)
                in_mcfg |= regions[s].segment == regions[r].segment &&
                           bus >= regions[s].start_bus && bus <= regions[s].end_bus;
            for (size_t b = 0; b < count; ++b)
                decoded |= bridges[b].segment == regions[r].segment &&
                           machine_bridge_decodes_bus(&bridges[b], bus);
            if (in_mcfg != decoded)
                MACHINE_REPORT(failures, "segment %u bus %02x is %s MCFG but %s decoded by a"
                               " host bridge _CRS", regions[r].segment, bus,
                               in_mcfg ? "in" : "outside", decoded ? "is" : "is not");
            if (in_mcfg != decoded)
                break;
        }
    }
    return failures;
}

static test_result_t host_bridge_identity(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_ecam regions[MAX_REGIONS];
    size_t region_count, count;
    struct machine_acpidbg debugger;
    struct machine_host_bridge *bridges;
    if (machine_ecam_regions(regions, MAX_REGIONS, &region_count, error, sizeof(error)) < 0 ||
        machine_acpidbg_open(&debugger, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_host_bridges(&debugger, &bridges, &count, error, sizeof(error)) < 0) {
        machine_acpidbg_close(&debugger);
        TINFRA("%s", error);
    }
    struct identity *ids = calloc(count ? count : 1, sizeof(*ids));
    unsigned failures = 0;
    int status = ids ? 0 : -1;
    if (!ids)
        snprintf(error, sizeof(error), "cannot allocate the _UID list");
    for (size_t i = 0; status == 0 && i < count; ++i) {
        int pnp0a03 = 1;
        if (!strcmp(bridges[i].hid, "PNP0A08"))
            status = compatible(&debugger, bridges[i].path, &pnp0a03, error, sizeof(error));
        if (status == 0)
            status = unique_id(&debugger, bridges[i].path, &ids[i], error, sizeof(error));
        if (status == 0 && !pnp0a03)
            MACHINE_REPORT(failures, "%s has _HID PNP0A08 without _CID PNP0A03",
                           bridges[i].path);
        if (status == 0 && bridges[i].resource_count < 0)
            MACHINE_REPORT(failures, "%s _CRS returns %s", bridges[i].path,
                           bridges[i].crs_status);
        printf(RIG_TAG "-note %s %s segment %" PRIu64 "\n", bridges[i].hid, bridges[i].path,
               bridges[i].segment);
    }
    for (size_t i = 0; status == 0 && count > 1 && i < count; ++i) {
        if (!ids[i].present)
            MACHINE_REPORT(failures, "%s has no _UID among %zu host bridges", bridges[i].path,
                           count);
        for (size_t j = i + 1; j < count; ++j)
            if (ids[i].present && ids[j].present && ids[i].integer == ids[j].integer &&
                !strcmp(ids[i].string, ids[j].string))
                MACHINE_REPORT(failures, "%s and %s share _UID", bridges[i].path,
                               bridges[j].path);
    }
    if (status == 0)
        failures += check_buses(bridges, count, regions, region_count);
    free(ids);
    free(bridges);
    machine_acpidbg_close(&debugger);
    if (status < 0)
        TINFRA("%s", error);
    if (!count)
        TFAIL("the ACPI namespace has no PNP0A08 or PNP0A03 host bridge");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0004, host_bridge_identity,
                      "Host bridges identify themselves and decode the MCFG buses",
                      MACHINE_PCI_FW_3_3, "4.1.5");
