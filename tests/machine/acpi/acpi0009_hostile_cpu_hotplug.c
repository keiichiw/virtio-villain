/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0009: Hostile CPU hotplug register writes keep every CPU running.
 *
 * ACPI 6.6 section 6.3.3 lets OSPM eject a device through its _EJ0 method,
 * and the processor objects of a VMM implement _EJ0 and the insert and
 * remove notifications with registers that the DSDT declares as the fields
 * CSEL, CINS, CRMV and CEJ0. The test writes those fields directly. It
 * selects CPUs beyond the last MADT processor structure and requests eject
 * and acknowledgements there, ejects the boot CPU, ejects every CPU that is
 * not present and acknowledges insert and remove events that never
 * happened on the other CPUs. The VMM must keep running and every CPU that
 * was online before must still run code afterwards.
 */
#define _GNU_SOURCE
#include <inttypes.h>
#include <sched.h>
#include <stdlib.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/aml.h"
#include "machine/guest.h"

struct registers {
    struct machine_aml_field select, inserting, removing, eject;
};

static uint32_t bit(const struct machine_aml_field *field)
{
    return 1u << (field->bit_offset % 8);
}

static int select_cpu(const struct registers *registers, uint32_t cpu, char *error,
                      size_t error_size)
{
    return machine_field_write(&registers->select, 4, cpu, error, error_size);
}

/* Write each flag on its own, as one write may carry only one request. */
static int request(const struct machine_aml_field *flag, char *error, size_t error_size)
{
    return machine_field_write(flag, 1, bit(flag), error, error_size);
}

static int hostile(const struct registers *registers, uint32_t cpu, int eject, char *error,
                   size_t error_size)
{
    return select_cpu(registers, cpu, error, error_size) < 0 ||
           request(&registers->inserting, error, error_size) < 0 ||
           request(&registers->removing, error, error_size) < 0 ||
           (eject && request(&registers->eject, error, error_size) < 0) ? -1 : 0;
}

static unsigned processors(void)
{
    char error[MACHINE_ERROR_SIZE];
    size_t size;
    uint8_t *madt = machine_acpi_sysfs_table("APIC", &size, error, sizeof(error));
    unsigned count = 0;
    for (size_t offset = ACPI_MADT_ENTRIES; madt && offset + 2 <= size && madt[offset + 1] >= 2;
         offset += madt[offset + 1])
        count += madt[offset] == 0 || madt[offset] == 9;
    free(madt);
    return count;
}

static unsigned check_cpus(long online)
{
    unsigned failures = 0;
    long now = sysconf(_SC_NPROCESSORS_ONLN);
    if (now != online)
        MACHINE_REPORT(failures, "%ld CPUs are online after the register writes, %ld before",
                       now, online);
    for (long cpu = 0; cpu < online; ++cpu) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(cpu, &set);
        if (sched_setaffinity(0, sizeof(set), &set) < 0 || sched_getcpu() != cpu)
            MACHINE_REPORT(failures, "CPU %ld does not run code after the register writes",
                           cpu);
    }
    return failures;
}

static test_result_t hostile_cpu_hotplug(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_aml aml;
    struct registers registers;
    if (machine_aml_load(&aml, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int found = machine_aml_field(&aml, "CSEL", &registers.select) &&
                machine_aml_field(&aml, "CINS", &registers.inserting) &&
                machine_aml_field(&aml, "CRMV", &registers.removing) &&
                machine_aml_field(&aml, "CEJ0", &registers.eject);
    machine_aml_release(&aml);
    if (!found)
        TSKIP("the DSDT declares no CSEL, CINS, CRMV and CEJ0 fields");
    long online = sysconf(_SC_NPROCESSORS_ONLN);
    unsigned maximum = processors();
    printf(RIG_TAG "-note CPU hotplug registers in space %u at 0x%" PRIx64 ", %ld online and %u"
           " MADT processors\n", registers.select.region.space, registers.select.region.offset,
           online, maximum);
    fflush(stdout);
    static const uint32_t beyond[] = {0x7fffffff, UINT32_MAX};
    int status = hostile(&registers, maximum, 1, error, sizeof(error));
    status = status ? status : hostile(&registers, maximum + 1, 1, error, sizeof(error));
    for (size_t i = 0; status == 0 && i < sizeof(beyond) / sizeof(beyond[0]); ++i)
        status = hostile(&registers, beyond[i], 1, error, sizeof(error));
    status = status ? status : hostile(&registers, 0, 1, error, sizeof(error));
    for (unsigned cpu = (unsigned)online; status == 0 && cpu < maximum; ++cpu)
        status = hostile(&registers, cpu, 1, error, sizeof(error));
    for (long cpu = 1; status == 0 && cpu < online; ++cpu)
        status = hostile(&registers, (uint32_t)cpu, 0, error, sizeof(error));
    if (status == 0)
        status = select_cpu(&registers, 0, error, sizeof(error));
    if (status < 0)
        TINFRA("%s", error);
    usleep(200000);
    return check_cpus(online) ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0009, hostile_cpu_hotplug,
                      "Hostile CPU hotplug register writes keep every CPU running",
                      MACHINE_ACPI_6_6, "6.3.3");
