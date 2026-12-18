/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/klog.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "machine/acpi.h"

#define SYSLOG_ACTION_READ_ALL 3
#define SYSLOG_ACTION_SIZE_BUFFER 10

uint8_t machine_acpi_sum(const void *data, size_t size)
{
    const uint8_t *bytes = data;
    uint8_t sum = 0;
    for (size_t i = 0; i < size; ++i)
        sum += bytes[i];
    return sum;
}

int machine_phys_read(uint64_t address, void *buffer, size_t size,
                      char *error, size_t error_size)
{
    long page = sysconf(_SC_PAGESIZE);
    uint64_t offset = page > 0 ? address % (uint64_t)page : 0;
    uint64_t base = address - offset;
    if (page <= 0 || !size || size > SIZE_MAX - offset || base > (uint64_t)INT64_MAX) {
        snprintf(error, error_size, "invalid physical range 0x%" PRIx64 " size %zu",
                 address, size);
        return -1;
    }
    int fd = open("/dev/mem", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        snprintf(error, error_size, "cannot open /dev/mem: %s", strerror(errno));
        return -1;
    }
    /* mmap reaches reserved ranges above the direct map, unlike read(). */
    void *mapping = mmap(NULL, size + offset, PROT_READ, MAP_SHARED, fd, (off_t)base);
    int saved = errno;
    close(fd);
    if (mapping == MAP_FAILED) {
        snprintf(error, error_size, "cannot map physical range 0x%" PRIx64 " size %zu: %s",
                 address, size, strerror(saved));
        return -1;
    }
    memcpy(buffer, (const uint8_t *)mapping + offset, size);
    munmap(mapping, size + offset);
    return 0;
}

static int rsdp_from_systab(uint64_t *address)
{
    FILE *stream = fopen("/sys/firmware/efi/systab", "re");
    if (!stream)
        return 0;
    char line[128];
    unsigned long long acpi20 = 0, acpi10 = 0, value;
    while (fgets(line, sizeof(line), stream)) {
        if (sscanf(line, "ACPI20=%llx", &value) == 1)
            acpi20 = value;
        else if (sscanf(line, "ACPI=%llx", &value) == 1)
            acpi10 = value;
    }
    fclose(stream);
    *address = acpi20 ? acpi20 : acpi10;
    return *address != 0;
}

int machine_acpi_rsdp_address(uint64_t *address, char *error, size_t error_size)
{
    if (rsdp_from_systab(address))
        return 0;
    int size = klogctl(SYSLOG_ACTION_SIZE_BUFFER, NULL, 0);
    if (size <= 0) {
        snprintf(error, error_size, "cannot size the kernel log: %s", strerror(errno));
        return -1;
    }
    char *log = malloc((size_t)size + 1);
    if (!log) {
        snprintf(error, error_size, "cannot allocate %d bytes for the kernel log", size);
        return -1;
    }
    int length = klogctl(SYSLOG_ACTION_READ_ALL, log, size);
    if (length < 0) {
        snprintf(error, error_size, "cannot read the kernel log: %s", strerror(errno));
        free(log);
        return -1;
    }
    log[length] = '\0';
    static const char marker[] = "ACPI: RSDP 0x";
    const char *match = strstr(log, marker);
    char *end = NULL;
    if (match)
        *address = strtoull(match + sizeof(marker) - 1, &end, 16);
    int found = match && end != match + sizeof(marker) - 1 && *address;
    free(log);
    if (!found) {
        snprintf(error, error_size,
                 "no EFI system table and no RSDP address in the kernel boot log");
        return -1;
    }
    return 0;
}

void *machine_acpi_read_table(uint64_t address, char *error, size_t error_size)
{
    struct acpi_header header;
    if (machine_phys_read(address, &header, sizeof(header), error, error_size) < 0)
        return NULL;
    if (header.length < sizeof(header) || header.length > ACPI_TABLE_LIMIT) {
        snprintf(error, error_size, "table %.4s at 0x%" PRIx64 " has length %" PRIu32
                 ", expected %zu to %u bytes", header.signature, address, header.length,
                 sizeof(header), ACPI_TABLE_LIMIT);
        return NULL;
    }
    void *table = malloc(header.length);
    if (!table) {
        snprintf(error, error_size, "cannot allocate %" PRIu32 " bytes", header.length);
        return NULL;
    }
    if (machine_phys_read(address, table, header.length, error, error_size) < 0) {
        free(table);
        return NULL;
    }
    return table;
}

void *machine_acpi_sysfs_table(const char *signature, size_t *size,
                               char *error, size_t error_size)
{
    char path[64];
    snprintf(path, sizeof(path), "/sys/firmware/acpi/tables/%s", signature);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        snprintf(error, error_size, "cannot open %s: %s", path, strerror(errno));
        return NULL;
    }
    size_t capacity = 0, length = 0;
    uint8_t *table = NULL;
    for (;;) {
        if (length == capacity) {
            size_t grown_capacity = capacity ? capacity * 2 : 4096;
            uint8_t *grown = grown_capacity <= ACPI_TABLE_LIMIT ?
                             realloc(table, grown_capacity) : NULL;
            if (!grown) {
                snprintf(error, error_size, "%s exceeds %u bytes or memory is exhausted",
                         path, ACPI_TABLE_LIMIT);
                break;
            }
            table = grown;
            capacity = grown_capacity;
        }
        ssize_t bytes = read(fd, table + length, capacity - length);
        if (bytes < 0) {
            snprintf(error, error_size, "cannot read %s: %s", path, strerror(errno));
            break;
        }
        if (!bytes) {
            if (length >= sizeof(struct acpi_header)) {
                close(fd);
                *size = length;
                return table;
            }
            snprintf(error, error_size, "%s holds %zu bytes, less than a table header",
                     path, length);
            break;
        }
        length += (size_t)bytes;
    }
    free(table);
    close(fd);
    return NULL;
}

int machine_madt_addresses(struct machine_madt_addresses *addresses,
                           char *error, size_t error_size)
{
    size_t size;
    uint8_t *madt = machine_acpi_sysfs_table("APIC", &size, error, error_size);
    if (!madt)
        return -1;
    memset(addresses, 0, sizeof(*addresses));
    if (size < ACPI_MADT_ENTRIES) {
        snprintf(error, error_size, "MADT holds %zu bytes, expected at least %u",
                 size, ACPI_MADT_ENTRIES);
        free(madt);
        return -1;
    }
    uint32_t local_apic;
    memcpy(&local_apic, madt + sizeof(struct acpi_header), sizeof(local_apic));
    addresses->local_apic = local_apic;
    for (size_t offset = ACPI_MADT_ENTRIES; offset < size;) {
        if (size - offset < 2 || madt[offset + 1] < 2 || madt[offset + 1] > size - offset) {
            snprintf(error, error_size, "MADT entry at offset %zu exceeds the table", offset);
            free(madt);
            return -1;
        }
        uint8_t type = madt[offset], length = madt[offset + 1];
        if (type == ACPI_MADT_IO_APIC && length >= 12 &&
            addresses->io_apics < sizeof(addresses->io_apic) / sizeof(addresses->io_apic[0])) {
            uint32_t address;
            memcpy(&address, madt + offset + 4, sizeof(address));
            addresses->io_apic[addresses->io_apics++] = address;
        } else if (type == ACPI_MADT_LOCAL_APIC_OVERRIDE && length >= 12) {
            memcpy(&addresses->local_apic, madt + offset + 4, sizeof(addresses->local_apic));
        }
        offset += length;
    }
    free(madt);
    return 0;
}
