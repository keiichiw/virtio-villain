/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0006: MADT processor structures describe every processor consistently.
 *
 * ACPI 6.6 Table 5.23 makes Online Capable reserved and zero when Enabled is
 * set and keeps bits 31:2 of the Local APIC flags zero. Section 5.2.12.12
 * uses the same flags for the Processor Local x2APIC structure, and Table
 * 5.37 for the GICC structure reserves Online Capable the same way and keeps
 * bits 31:5 zero. Each processor has one structure, so APIC IDs, MPIDRs and
 * ACPI Processor UIDs must be unique. On x86 every present CPU must appear
 * as an Enabled structure with the APIC ID that CPUID reports, and no other
 * structure may be Enabled.
 */
#define _GNU_SOURCE
#include <inttypes.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <cpuid.h>
#endif
#include "machine/acpi.h"
#include "machine/guest.h"

#define MADT_LOCAL_APIC 0
#define MADT_X2APIC 9
#define MADT_GICC 11
#define FLAG_ENABLED 0x1u
#define FLAG_ONLINE_CAPABLE 0x2u
#define GICC_ONLINE_CAPABLE 0x8u
#define MAX_PROCESSORS 1024

struct processor {
    const char *kind;
    uint64_t id;
    uint32_t uid, flags;
};

static size_t collect(const uint8_t *madt, size_t size, struct processor *list, char *error,
                      size_t error_size, int *status)
{
    size_t count = 0;
    for (size_t offset = ACPI_MADT_ENTRIES; offset < size;) {
        uint8_t type = madt[offset], length = size - offset >= 2 ? madt[offset + 1] : 0;
        if (length < 2 || length > size - offset) {
            snprintf(error, error_size, "MADT entry at offset %zu exceeds the table", offset);
            *status = -1;
            return count;
        }
        struct processor processor = {0};
        uint32_t value;
        if (type == MADT_LOCAL_APIC && length >= 8) {
            processor.kind = "Local APIC";
            processor.uid = madt[offset + 2];
            processor.id = madt[offset + 3];
            memcpy(&processor.flags, madt + offset + 4, 4);
        } else if (type == MADT_X2APIC && length >= 16) {
            processor.kind = "x2APIC";
            memcpy(&value, madt + offset + 4, 4);
            processor.id = value;
            memcpy(&processor.flags, madt + offset + 8, 4);
            memcpy(&processor.uid, madt + offset + 12, 4);
        } else if (type == MADT_GICC && length >= 76) {
            processor.kind = "GICC";
            memcpy(&processor.uid, madt + offset + 8, 4);
            memcpy(&processor.flags, madt + offset + 12, 4);
            memcpy(&processor.id, madt + offset + 68, 8);
        }
        if (processor.kind && count < MAX_PROCESSORS)
            list[count++] = processor;
        offset += length;
    }
    return count;
}

static unsigned check_flags(const struct processor *processor)
{
    unsigned failures = 0;
    int gicc = !strcmp(processor->kind, "GICC");
    uint32_t online = gicc ? GICC_ONLINE_CAPABLE : FLAG_ONLINE_CAPABLE;
    uint32_t reserved = gicc ? ~UINT32_C(0x1f) : ~UINT32_C(0x3);
    if ((processor->flags & FLAG_ENABLED) && (processor->flags & online))
        MACHINE_REPORT(failures, "%s 0x%" PRIx64 " sets Online Capable together with Enabled,"
                       " flags 0x%08" PRIx32, processor->kind, processor->id, processor->flags);
    if (processor->flags & reserved)
        MACHINE_REPORT(failures, "%s 0x%" PRIx64 " sets reserved flag bits 0x%08" PRIx32,
                       processor->kind, processor->id, processor->flags & reserved);
    return failures;
}

#if defined(__x86_64__)
/* Check that every present CPU has an Enabled structure with its APIC ID. */
static unsigned check_present(const struct processor *list, size_t count, int *status,
                              char *error, size_t error_size)
{
    unsigned failures = 0;
    long cpus = sysconf(_SC_NPROCESSORS_ONLN);
    size_t enabled = 0;
    for (size_t i = 0; i < count; ++i)
        enabled += !!(list[i].flags & FLAG_ENABLED);
    for (long cpu = 0; cpu < cpus; ++cpu) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(cpu, &set);
        if (sched_setaffinity(0, sizeof(set), &set) < 0) {
            snprintf(error, error_size, "cannot pin to CPU %ld", cpu);
            *status = -1;
            return failures;
        }
        unsigned eax, ebx, ecx, edx;
        uint32_t apic_id;
        if (__get_cpuid_count(0xb, 0, &eax, &ebx, &ecx, &edx) && ebx)
            apic_id = edx;
        else if (__get_cpuid(1, &eax, &ebx, &ecx, &edx))
            apic_id = ebx >> 24;
        else
            continue;
        int found = 0;
        for (size_t i = 0; i < count; ++i)
            found |= list[i].id == apic_id && (list[i].flags & FLAG_ENABLED);
        if (!found)
            MACHINE_REPORT(failures, "CPU %ld with APIC ID 0x%" PRIx32 " has no Enabled MADT"
                           " structure", cpu, apic_id);
    }
    if (enabled != (size_t)cpus)
        MACHINE_REPORT(failures, "%zu MADT structures are Enabled, but %ld CPUs are present",
                       enabled, cpus);
    return failures;
}
#endif

static test_result_t processors(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    size_t size;
    uint8_t *madt = machine_acpi_sysfs_table("APIC", &size, error, sizeof(error));
    if (!madt)
        TINFRA("%s", error);
    struct processor *list = calloc(MAX_PROCESSORS, sizeof(*list));
    int status = list ? 0 : -1;
    if (status < 0)
        snprintf(error, sizeof(error), "cannot allocate the processor list");
    size_t count = status == 0 ? collect(madt, size, list, error, sizeof(error), &status) : 0;
    free(madt);
    unsigned failures = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        failures += check_flags(&list[i]);
        for (size_t j = i + 1; j < count; ++j) {
            if (list[i].id == list[j].id && !strcmp(list[i].kind, list[j].kind))
                MACHINE_REPORT(failures, "two %s structures use ID 0x%" PRIx64, list[i].kind,
                               list[i].id);
            if (list[i].uid == list[j].uid)
                MACHINE_REPORT(failures, "%s 0x%" PRIx64 " and %s 0x%" PRIx64 " share ACPI"
                               " Processor UID %" PRIu32, list[i].kind, list[i].id, list[j].kind,
                               list[j].id, list[i].uid);
        }
    }
    printf(RIG_TAG "-note %zu processor structures\n", count);
#if defined(__x86_64__)
    if (status == 0 && count)
        failures += check_present(list, count, &status, error, sizeof(error));
#endif
    free(list);
    if (status < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the MADT describes no processor with a Local APIC, x2APIC or GICC structure");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0006, processors,
                      "MADT processor structures describe every processor consistently",
                      MACHINE_ACPI_6_6, "5.2.12.2");
