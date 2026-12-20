/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_AML_H
#define MACHINE_AML_H

#include <stddef.h>
#include <stdint.h>

/* ACPI 6.6 section 5.2.3.2 address space identifiers */
#define ACPI_SPACE_MEMORY 0
#define ACPI_SPACE_IO 1
#define ACPI_SPACE_PCI_CONFIG 2

/* The DSDT and every SSDT as the OS loaded them. */
struct machine_aml {
    uint8_t *tables[64];
    size_t sizes[64];
    size_t count;
};

/* An OperationRegion with constant offset and length, ACPI 6.6 section 19.6.100. */
struct machine_aml_region {
    char name[5];
    uint8_t space;
    uint64_t offset, length;
};

/* A named field unit of a Field, ACPI 6.6 section 19.6.48. */
struct machine_aml_field {
    char name[5];
    struct machine_aml_region region;
    uint32_t bit_offset, bit_width;
};

int machine_aml_load(struct machine_aml *aml, char *error, size_t error_size);
void machine_aml_release(struct machine_aml *aml);
/* Return 1 and the region or field with name, 0 when absent. */
int machine_aml_region(const struct machine_aml *aml, const char *name,
                       struct machine_aml_region *region);
int machine_aml_field(const struct machine_aml *aml, const char *name,
                      struct machine_aml_field *field);
/* Return 1 and SLP_TYPa of a \_Sx package such as "_S5_", 0 when absent. */
int machine_aml_sleep_type(const struct machine_aml *aml, const char *name, uint8_t *type);

/* Access 1, 2 or 4 bytes in the System Memory or System I/O space. */
int machine_space_read(uint8_t space, uint64_t address, unsigned size, uint32_t *value,
                       char *error, size_t error_size);
int machine_space_write(uint8_t space, uint64_t address, unsigned size, uint32_t value,
                        char *error, size_t error_size);
/* Access the byte that holds bit offset of a field, or the field when it is byte aligned. */
int machine_field_read(const struct machine_aml_field *field, unsigned size, uint32_t *value,
                       char *error, size_t error_size);
int machine_field_write(const struct machine_aml_field *field, unsigned size, uint32_t value,
                        char *error, size_t error_size);

#endif
