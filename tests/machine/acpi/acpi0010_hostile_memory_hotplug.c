/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0010: Hostile memory hotplug register writes keep the VM running.
 *
 * ACPI 6.6 section 6.3.3 lets OSPM eject a device through its _EJ0 method.
 * The memory devices of a VMM implement _EJ0 and the insert and remove
 * notifications with registers that the DSDT declares as the fields MSEL,
 * MINS, MRMV, an enabled flag and an eject flag. The test selects slots
 * beyond any plausible slot count and every slot whose enabled flag is
 * clear, and requests eject and acknowledgements there. Slots that hold
 * memory are left alone, since ejecting memory in use is a legitimate
 * request of the guest. The VMM must keep running and the guest must keep
 * its memory size.
 */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "machine/aml.h"
#include "machine/guest.h"

#define SLOTS 256

struct registers {
    struct machine_aml_field select, enabled, inserting, removing, eject;
};

static int either(const struct machine_aml *aml, const char *first, const char *second,
                  struct machine_aml_field *field)
{
    return machine_aml_field(aml, first, field) || machine_aml_field(aml, second, field);
}

static int request(const struct machine_aml_field *flag, char *error, size_t error_size)
{
    return machine_field_write(flag, 1, 1u << (flag->bit_offset % 8), error, error_size);
}

static int hostile(const struct registers *registers, uint32_t slot, char *error,
                   size_t error_size)
{
    return machine_field_write(&registers->select, 4, slot, error, error_size) < 0 ||
           request(&registers->inserting, error, error_size) < 0 ||
           request(&registers->removing, error, error_size) < 0 ||
           request(&registers->eject, error, error_size) < 0 ? -1 : 0;
}

static long memory_kib(void)
{
    FILE *stream = fopen("/proc/meminfo", "re");
    char line[128];
    long total = -1;
    while (stream && fgets(line, sizeof(line), stream))
        if (sscanf(line, "MemTotal: %ld kB", &total) == 1)
            break;
    if (stream)
        fclose(stream);
    return total;
}

static test_result_t hostile_memory_hotplug(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_aml aml;
    struct registers registers;
    if (machine_aml_load(&aml, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int found = machine_aml_field(&aml, "MSEL", &registers.select) &&
                either(&aml, "MEN_", "MES_", &registers.enabled) &&
                machine_aml_field(&aml, "MINS", &registers.inserting) &&
                machine_aml_field(&aml, "MRMV", &registers.removing) &&
                either(&aml, "MEJ0", "MEJ_", &registers.eject);
    machine_aml_release(&aml);
    if (!found)
        TSKIP("the DSDT declares no memory hotplug register fields");
    long before = memory_kib();
    printf(RIG_TAG "-note memory hotplug registers in space %u at 0x%" PRIx64 "\n",
           registers.select.region.space, registers.select.region.offset);
    fflush(stdout);
    static const uint32_t beyond[] = {0x7fffffff, UINT32_MAX};
    int status = 0;
    unsigned skipped = 0;
    for (size_t i = 0; status == 0 && i < sizeof(beyond) / sizeof(beyond[0]); ++i)
        status = hostile(&registers, beyond[i], error, sizeof(error));
    for (uint32_t slot = 0; status == 0 && slot < SLOTS; ++slot) {
        uint32_t flags;
        if (machine_field_write(&registers.select, 4, slot, error, sizeof(error)) < 0 ||
            machine_field_read(&registers.enabled, 1, &flags, error, sizeof(error)) < 0) {
            status = -1;
            break;
        }
        if (flags & (1u << (registers.enabled.bit_offset % 8))) {
            ++skipped;
            continue;
        }
        status = hostile(&registers, slot, error, sizeof(error));
    }
    if (status < 0)
        TINFRA("%s", error);
    usleep(200000);
    long after = memory_kib();
    printf(RIG_TAG "-note %u enabled slots left alone, MemTotal %ld kB before and %ld kB"
           " after\n", skipped, before, after);
    if (after != before)
        TFAIL("MemTotal changed from %ld kB to %ld kB", before, after);
    return TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0010, hostile_memory_hotplug,
                      "Hostile memory hotplug register writes keep the VM running",
                      MACHINE_ACPI_6_6, "6.3.3");
