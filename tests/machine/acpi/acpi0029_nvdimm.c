/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0029: The NFIT describes the persistent memory of the VM.
 *
 * ACPI 6.6 section 5.2.26 lists the address ranges of NVDIMMs in SPA Range
 * structures and connects them to devices with Region Mapping structures.
 * Structure indexes are unique and not 0, a mapping refers to a range and a
 * control region that exist, and the size of a region without interleaving
 * equals the length of its range. Section 9.19 describes the NVDIMMs below a
 * root device ACPI0012, and the NFIT Device Handle of each mapping is the
 * _ADR of one of them. The ranges of type persistent memory must add up to
 * the configured size, must not overlap RAM that the memory map reports as
 * usable and must hold data at both ends.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/acpidbg.h"
#include "machine/device.h"
#include "machine/guest.h"
#include "machine/host.h"
#include "machine/pci.h"

#define NFIT_REVISION 1
#define NFIT_STRUCTURES 40
#define TYPE_RANGE 0
#define TYPE_MAPPING 1
#define TYPE_CONTROL 4
#define RANGE_LENGTH 56
#define MAPPING_LENGTH 48
#define MAX_ITEMS 32
#define MAX_RAM 64
#define PERSISTENT_MEMORY "66F0D379-B4F3-4074-AC43-0D3318B78CDB"

struct range {
    unsigned index;
    uint64_t base, length;
};

struct nfit {
    struct range ranges[MAX_ITEMS];
    unsigned controls[MAX_ITEMS];
    const uint8_t *mappings[MAX_ITEMS];
    size_t range_count, control_count, mapping_count;
    uint64_t persistent;
};

static uint64_t field(const uint8_t *data, size_t offset, size_t size)
{
    uint64_t value = 0;
    memcpy(&value, data + offset, size);
    return value;
}

static unsigned check_range(struct nfit *nfit, const uint8_t *data, size_t length,
                            const struct machine_range *ram, size_t ram_count, char *error,
                            size_t error_size)
{
    unsigned failures = 0;
    uint8_t guid[16];
    size_t expected = RANGE_LENGTH + ((field(data, 6, 2) & 4) ? 8 : 0);
    if (length != expected && length != RANGE_LENGTH + 8) {
        MACHINE_REPORT(failures, "an SPA Range structure has %zu bytes, expected %zu", length,
                       expected);
        return failures;
    }
    struct range range = {.index = (unsigned)field(data, 4, 2), .base = field(data, 32, 8),
                          .length = field(data, 40, 8)};
    machine_acpi_uuid(PERSISTENT_MEMORY, guid);
    int persistent = !memcmp(data + 16, guid, 16);
    printf(RIG_TAG "-note SPA range %u at 0x%" PRIx64 " with 0x%" PRIx64 " bytes is%s persistent"
           " memory\n", range.index, range.base, range.length, persistent ? "" : " not");
    for (size_t i = 0; i < nfit->range_count; ++i)
        if (nfit->ranges[i].index == range.index)
            MACHINE_REPORT(failures, "SPA range index %u is not unique", range.index);
    if (!range.index)
        MACHINE_REPORT(failures, "an SPA range has the reserved index 0");
    if (nfit->range_count < MAX_ITEMS)
        nfit->ranges[nfit->range_count++] = range;
    if (!persistent || !range.length)
        return failures;
    nfit->persistent += range.length;
    for (size_t i = 0; i < ram_count; ++i)
        if (range.base <= ram[i].end && ram[i].start <= range.base + range.length - 1)
            MACHINE_REPORT(failures, "SPA range %u overlaps usable RAM at 0x%" PRIx64,
                           range.index, ram[i].start);
    const uint64_t addresses[2] = {range.base, range.base + range.length - 4};
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t original = 0, value = 0, pattern = 0x6e766400u + i;
        if (machine_phys_try_read32(addresses[i], &original, error, error_size) != 1 ||
            machine_phys_try_write32(addresses[i], pattern, error, error_size) != 1 ||
            machine_phys_try_read32(addresses[i], &value, error, error_size) != 1 ||
            value != pattern)
            MACHINE_REPORT(failures, "persistent memory at 0x%" PRIx64 " reads 0x%08" PRIx32
                           " after a write of 0x%08" PRIx32, addresses[i], value, pattern);
        machine_phys_try_write32(addresses[i], original, error, error_size);
    }
    return failures;
}

static unsigned check_mapping(const struct nfit *nfit, const uint8_t *data,
                              const uint64_t *addresses, size_t address_count)
{
    unsigned failures = 0, known = 0;
    unsigned range = (unsigned)field(data, 12, 2), control = (unsigned)field(data, 14, 2);
    unsigned ways = (unsigned)field(data, 42, 2);
    uint64_t handle = field(data, 4, 4), size = field(data, 16, 8);
    for (size_t i = 0; i < nfit->control_count; ++i)
        known |= nfit->controls[i] == control;
    if (!known)
        MACHINE_REPORT(failures, "the mapping of NVDIMM 0x%" PRIx64 " names control region %u,"
                       " which does not exist", handle, control);
    const struct range *target = NULL;
    for (size_t i = 0; i < nfit->range_count; ++i)
        if (nfit->ranges[i].index == range)
            target = &nfit->ranges[i];
    if (range && !target)
        MACHINE_REPORT(failures, "the mapping of NVDIMM 0x%" PRIx64 " names SPA range %u, which"
                       " does not exist", handle, range);
    if (target && ways && size != target->length / ways)
        MACHINE_REPORT(failures, "the region of NVDIMM 0x%" PRIx64 " has 0x%" PRIx64 " bytes,"
                       " its SPA range 0x%" PRIx64 " and %u ways", handle, size, target->length,
                       ways);
    known = 0;
    for (size_t i = 0; i < address_count; ++i)
        known |= addresses[i] == handle;
    if (!known)
        MACHINE_REPORT(failures, "no device below the NVDIMM root has the _ADR 0x%" PRIx64,
                       handle);
    return failures;
}

/* _ADR of every device below ACPI0012. Return their number, -1 on error, -2 without a root. */
static int nvdimm_addresses(uint64_t *addresses, char *error, size_t error_size)
{
    struct machine_acpidbg debugger;
    struct machine_acpi_device *devices;
    char **paths, root[130] = "";
    size_t count;
    int found = 0;
    if (machine_acpidbg_open(&debugger, error, error_size) < 0)
        return -1;
    int status = machine_acpi_devices(&debugger, &devices, &count, error, error_size);
    if (status == 0) {
        for (size_t i = 0; i < count; ++i)
            if (machine_acpi_device_is(&devices[i], "ACPI0012"))
                snprintf(root, sizeof(root), "%s.", devices[i].path);
        free(devices);
        status = machine_acpidbg_find(&debugger, "_ADR", &paths, &count, error, error_size);
    }
    if (status == 0) {
        for (size_t i = 0; root[0] && status == 0 && i < count && found < MAX_ITEMS; ++i) {
            struct machine_acpi_value value;
            if (strncmp(paths[i], root, strlen(root)))
                continue;
            status = machine_acpidbg_evaluate(&debugger, paths[i], NULL, &value, error,
                                              error_size);
            if (status == 0 && value.integer_count)
                addresses[found++] = value.integers[0];
            if (status == 0)
                machine_acpi_value_release(&value);
        }
        machine_acpidbg_paths_release(paths, count);
    }
    machine_acpidbg_close(&debugger);
    return status < 0 ? -1 : root[0] ? found : -2;
}

static test_result_t nvdimm(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE], text[32];
    struct machine_range ram[MAX_RAM];
    struct nfit nfit = {.range_count = 0};
    uint64_t addresses[MAX_ITEMS];
    size_t size, ram_count;
    int firmware, configured = machine_parameter("nvdimm", text, sizeof(text));
    unsigned failures = 0;
    uint8_t *table = machine_acpi_sysfs_table("NFIT", &size, error, sizeof(error));
    if (!table && configured)
        TFAIL("no NFIT exists although the host configured an NVDIMM");
    if (!table)
        TSKIP("the VM has no NFIT");
    int count = nvdimm_addresses(addresses, error, sizeof(error));
    if (count == -1 ||
        machine_ram_ranges(ram, MAX_RAM, &ram_count, &firmware, error, sizeof(error)) < 0) {
        free(table);
        TINFRA("%s", error);
    }
    if (count == -2)
        MACHINE_REPORT(failures, "the namespace has no NVDIMM root device ACPI0012");
    if (((struct acpi_header *)table)->revision != NFIT_REVISION)
        MACHINE_REPORT(failures, "the NFIT has revision %u, expected %u",
                       ((struct acpi_header *)table)->revision, NFIT_REVISION);
    size_t at = NFIT_STRUCTURES;
    while (at + 4 <= size) {
        const uint8_t *data = table + at;
        size_t length = (size_t)field(data, 2, 2);
        unsigned type = (unsigned)field(data, 0, 2);
        if (length < 8 || length > size - at)
            break;
        if (type == TYPE_RANGE && length >= RANGE_LENGTH)
            failures += check_range(&nfit, data, length, ram, ram_count, error, sizeof(error));
        else if (type == TYPE_MAPPING && length == MAPPING_LENGTH &&
                 nfit.mapping_count < MAX_ITEMS)
            nfit.mappings[nfit.mapping_count++] = data;
        else if (type == TYPE_CONTROL && nfit.control_count < MAX_ITEMS)
            nfit.controls[nfit.control_count++] = (unsigned)field(data, 4, 2);
        else if (type == TYPE_RANGE || type == TYPE_MAPPING)
            MACHINE_REPORT(failures, "structure type %u at offset %zu has %zu bytes", type, at,
                           length);
        at += length;
    }
    if (at != size)
        MACHINE_REPORT(failures, "the structures end at offset %zu of %zu", at, size);
    for (size_t i = 0; count >= 0 && i < nfit.mapping_count; ++i)
        failures += check_mapping(&nfit, nfit.mappings[i], addresses, (size_t)count);
    free(table);
    if (!nfit.mapping_count)
        MACHINE_REPORT(failures, "the NFIT maps no NVDIMM");
    if (configured && nfit.persistent != strtoull(text, NULL, 10) << 20)
        MACHINE_REPORT(failures, "the NFIT describes %" PRIu64 " MiB of persistent memory, the"
                       " host configured %s MiB", nfit.persistent >> 20, text);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0029, nvdimm, "The NFIT describes the persistent memory of the VM",
                      MACHINE_ACPI_6_6, "5.2.26");
