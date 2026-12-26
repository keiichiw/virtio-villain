/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_SMBIOS_H
#define MACHINE_SMBIOS_H

#include <stddef.h>
#include <stdint.h>

/* SMBIOS 3.10.0 section 5.2 */
#define SMBIOS_ENTRY32_SIZE 0x1f
#define SMBIOS_ENTRY64_SIZE 0x18
#define SMBIOS_HEADER_SIZE 4
#define SMBIOS_END_OF_TABLE 127
#define SMBIOS_ENTRIES 8

/* An entry point whose anchor string was found. valid tells whether its checksum is right. */
struct machine_smbios_entry {
    uint64_t address;
    int wide, valid;
    uint8_t bytes[SMBIOS_ENTRY32_SIZE];
    uint8_t major, minor;
    uint64_t table;
    /* Structure Table Length, or the maximum size of a 64 bit entry point */
    uint32_t size;
};

struct machine_smbios_structure {
    uint8_t type, length;
    uint16_t handle;
    const uint8_t *data;
    /* Offset in the table and the size with the string set */
    size_t offset, size;
    unsigned strings;
};

/* Find the entry points through EFI or in F0000h to FFFFFh. Return 0 or -1. */
int machine_smbios_entries(struct machine_smbios_entry *entries, size_t max, size_t *count,
                           char *error, size_t error_size);
/* The first valid 64 bit entry point, else the first valid 32 bit one, else NULL. */
const struct machine_smbios_entry *machine_smbios_best(const struct machine_smbios_entry *entries,
                                                       size_t count);
/* Copy the structure table of entry. The caller frees the result. */
uint8_t *machine_smbios_table(const struct machine_smbios_entry *entry, char *error,
                              size_t error_size);
/*
 * Decode the structure at offset and advance offset behind its string set.
 * Return 1, 0 at the end of the table and -1 when the structure exceeds it.
 */
int machine_smbios_next(const uint8_t *table, size_t size, size_t *offset,
                        struct machine_smbios_structure *structure, char *error,
                        size_t error_size);
/* String number of structure, or NULL when it does not exist. */
const char *machine_smbios_string(const struct machine_smbios_structure *structure,
                                  unsigned number);
/* A little endian field of 1, 2, 4 or 8 bytes. Fields beyond the length read 0. */
uint64_t machine_smbios_field(const struct machine_smbios_structure *structure, unsigned offset,
                              unsigned size);

#endif
