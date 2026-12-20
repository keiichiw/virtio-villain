/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0008: A CPU that the host adds and removes follows the MADT.
 *
 * ACPI 6.6 Table 5.23 describes a processor that system hardware can enable
 * at runtime with Enabled clear and Online Capable set, and section 6.3.3
 * lets OSPM eject a device through _EJ0. Online Capable exists from MADT
 * revision 5 of ACPI 6.3, and an earlier MADT marks such a processor only
 * with Enabled clear. The sidecar boots the VM with one of two CPUs, so the
 * MADT must describe the second CPU accordingly. The sidecar then adds the
 * CPU, which must become present
 * within 10 s, come online and run code with an APIC ID of such a
 * structure. After the guest takes it offline the sidecar removes it, and
 * it must leave the present CPUs within 10 s.
 */
#define _GNU_SOURCE
#include <inttypes.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <cpuid.h>
#endif
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/host.h"

#define TIMEOUT_MS 10000
#define MAX_SPARE 64
#define ENABLED 0x1u
#define ONLINE_CAPABLE 0x2u
/* The MADT revision of ACPI 6.3, which introduced Online Capable */
#define ONLINE_CAPABLE_REVISION 5

/* Return 1 when cpu is in the list of /sys/devices/system/cpu/present. */
static int present(unsigned cpu)
{
    char list[256] = "";
    FILE *stream = fopen("/sys/devices/system/cpu/present", "re");
    if (stream) {
        if (!fgets(list, sizeof(list), stream))
            list[0] = '\0';
        fclose(stream);
    }
    for (char *range = strtok(list, ",\n"); range; range = strtok(NULL, ",\n")) {
        unsigned first, last;
        int fields = sscanf(range, "%u-%u", &first, &last);
        if (fields == 1)
            last = first;
        if (fields >= 1 && first <= cpu && cpu <= last)
            return 1;
    }
    return 0;
}

static int second_present(void *context)
{
    (void)context;
    return present(1);
}

static int second_absent(void *context)
{
    (void)context;
    return !present(1);
}

static int write_online(unsigned cpu, const char *value)
{
    char path[64];
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%u/online", cpu);
    FILE *stream = fopen(path, "we");
    if (!stream)
        return -1;
    int status = fputs(value, stream) < 0 ? -1 : 0;
    return fclose(stream) || status ? -1 : 0;
}

/* APIC IDs of MADT structures that system hardware can enable at runtime. */
static size_t spare_ids(uint32_t *ids, char *error, size_t error_size)
{
    size_t size, count = 0;
    uint8_t *madt = machine_acpi_sysfs_table("APIC", &size, error, error_size);
    int legacy = madt && ((struct acpi_header *)madt)->revision < ONLINE_CAPABLE_REVISION;
    if (madt)
        printf(RIG_TAG "-note MADT revision %u\n", ((struct acpi_header *)madt)->revision);
    for (size_t offset = ACPI_MADT_ENTRIES; madt && offset + 2 <= size && madt[offset + 1] >= 2;
         offset += madt[offset + 1]) {
        uint32_t flags = 0, id = 0;
        if (madt[offset] == 0 && madt[offset + 1] >= 8) {
            id = madt[offset + 3];
            memcpy(&flags, madt + offset + 4, 4);
        } else if (madt[offset] == 9 && madt[offset + 1] >= 16) {
            memcpy(&id, madt + offset + 4, 4);
            memcpy(&flags, madt + offset + 8, 4);
        } else {
            continue;
        }
        if (!(flags & ENABLED) && (legacy || (flags & ONLINE_CAPABLE)) && count < MAX_SPARE)
            ids[count++] = id;
    }
    free(madt);
    return count;
}

static int apic_id_on(unsigned cpu, uint32_t *id)
{
#if defined(__x86_64__)
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    unsigned eax, ebx, ecx, edx;
    if (sched_setaffinity(0, sizeof(set), &set) < 0 || sched_getcpu() != (int)cpu ||
        !__get_cpuid_count(0xb, 0, &eax, &ebx, &ecx, &edx))
        return -1;
    *id = edx;
    return 0;
#else
    (void)cpu;
    (void)id;
    return -1;
#endif
}

static test_result_t cpu_hotplug(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    if (!machine_host_available())
        TSKIP("the sidecar cannot add CPUs on this VMM");
#if !defined(__x86_64__)
    TSKIP("the test identifies CPUs by APIC ID, which only x86 has");
#endif
    if (present(1))
        TINFRA("CPU 1 is present at boot, but the sidecar boots one CPU");
    uint32_t spares[MAX_SPARE];
    size_t count = spare_ids(spares, error, sizeof(error));
    if (!count)
        TFAIL("the MADT describes no processor that system hardware can enable at runtime");
    machine_host_request("cpu-add");
    if (!machine_wait(second_present, NULL, TIMEOUT_MS))
        TFAIL("CPU 1 did not become present within 10 s of the host adding it");
    uint32_t id = 0;
    int online = write_online(1, "1") == 0 && apic_id_on(1, &id) == 0;
    cpu_set_t all;
    CPU_ZERO(&all);
    CPU_SET(0, &all);
    sched_setaffinity(0, sizeof(all), &all);
    if (!online)
        TFAIL("CPU 1 is present but does not come online and run code");
    int listed = 0;
    for (size_t i = 0; i < count; ++i)
        listed |= spares[i] == id;
    printf(RIG_TAG "-note CPU 1 runs with APIC ID 0x%" PRIx32 "\n", id);
    if (!listed)
        TFAIL("CPU 1 runs with APIC ID 0x%" PRIx32 ", which no MADT structure for a runtime"
              " processor has", id);
    if (write_online(1, "0") < 0)
        TINFRA("cannot take CPU 1 offline");
    machine_host_request("cpu-remove");
    if (!machine_wait(second_absent, NULL, TIMEOUT_MS))
        TFAIL("CPU 1 is still present 10 s after the host removed it");
    return TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0008, cpu_hotplug, "A CPU that the host adds and removes follows the MADT",
                      MACHINE_ACPI_6_6, "5.2.12.2");
