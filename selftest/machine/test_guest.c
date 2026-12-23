/* SPDX-License-Identifier: Apache-2.0 */
/* Host checks for the machine guest helpers that need no device. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/acpi.h"
#include "machine/acpidbg.h"
#include "machine/aml.h"
#include "machine/pci.h"
#include "machine/device.h"
#include "machine/resource.h"

static void write_file(const char *path, const char *text)
{
    FILE *stream = fopen(path, "w");
    assert(stream);
    fputs(text, stream);
    fclose(stream);
}

static void iomem_free_range(const char *path)
{
    char error[256];
    uint64_t address = 0;
    write_file(path,
               "00000000-0009ffff : System RAM\n"
               "c0000000-febfffff : PCI Bus 0000:00\n"
               "  c0000000-c00fffff : PCI Bus 0000:01\n"
               "    c0000000-c0003fff : 0000:01:00.0\n"
               "    c0010000-c0013fff : 0000:01:00.1\n"
               "      c0010000-c0010fff : child of a child\n"
               "  c1000000-c1003fff : 0000:00:02.0\n");
    /* The innermost window holds the BAR, and children push the range upward. */
    assert(machine_iomem_free(path, 0xc0000000, 0x4000, &address, error, sizeof(error)) == 0);
    assert(address == 0xc0004000);
    assert(machine_iomem_free(path, 0xc0000000, 0x10000, &address, error, sizeof(error)) == 0);
    assert(address == 0xc0020000);
    /* A range that only fits the outer window comes from the outer window. */
    assert(machine_iomem_free(path, 0xc1000000, 0x4000, &address, error, sizeof(error)) == 0);
    assert(address == 0xc0100000);
    assert(machine_iomem_free(path, 0xc0000000, 0x200000, &address, error, sizeof(error)) == 0);
    assert(address == 0xc0200000);
    /* Ranges outside any window and sizes other than powers of two fail. */
    assert(machine_iomem_free(path, 0x1000, 0x1000, &address, error, sizeof(error)) < 0);
    assert(machine_iomem_free(path, 0xc0000000, 0x3000, &address, error, sizeof(error)) < 0);
    assert(machine_iomem_ram_overlap(path, 0x9f000, 0xa0fff, error, sizeof(error)) == 1);
    assert(machine_iomem_ram_overlap(path, 0xc0000000, 0xc0000fff, error, sizeof(error)) == 0);
    write_file(path, "c0000000-c0003fff : PCI Bus 0000:00\n"
                     "  c0000000-c0003fff : 0000:00:01.0\n");
    assert(machine_iomem_free(path, 0xc0000000, 0x4000, &address, error, sizeof(error)) < 0);
}

static void ecam_addresses(void)
{
    const uintptr_t base = 0x10000000;
    struct machine_ecam region = {.base = 0, .segment = 1, .start_bus = 4, .end_bus = 5};
    region.mapping.base = (volatile void *)base;
    assert((uintptr_t)machine_ecam_config(&region, 4, 0, 0) == base);
    assert((uintptr_t)machine_ecam_config(&region, 5, 31, 7) ==
           base + PCI_ECAM_BUS_SIZE + (31u << 15) + (7u << 12));
    assert(!machine_ecam_config(&region, 3, 0, 0));
    assert(!machine_ecam_config(&region, 6, 0, 0));
    assert(!machine_ecam_config(&region, 4, 32, 0));
    assert(!machine_ecam_config(&region, 4, 0, 8));
}

static void aml_definitions(void)
{
    static const uint8_t body[] = {
        /* OperationRegion (PCST, SystemIO, 0xAE00, 0x10) */
        0x5b, 0x80, 'P', 'C', 'S', 'T', 0x01, 0x0b, 0x00, 0xae, 0x0a, 0x10,
        /* Field (PCST, DWordAcc) { PCIU, 32, PCID, 32, , 32, B0EJ, 32 } */
        0x5b, 0x81, 0x17, 'P', 'C', 'S', 'T', 0x03,
        'P', 'C', 'I', 'U', 0x20, 'P', 'C', 'I', 'D', 0x20, 0x00, 0x20, 'B', '0', 'E', 'J', 0x20,
        /* OperationRegion (\PRST, SystemMemory, 0xFE000000, 0x0C) */
        0x5b, 0x80, '\\', 'P', 'R', 'S', 'T', 0x00, 0x0c, 0x00, 0x00, 0x00, 0xfe, 0x0a, 0x0c,
        /* Field (\_SB.PRST, ByteAcc) { , 32, CPEN, 1, CINS, 1, CRMV, 1, CEJ0, 1 } */
        0x5b, 0x81, 0x22, '\\', 0x2e, '_', 'S', 'B', '_', 'P', 'R', 'S', 'T', 0x01,
        0x00, 0x20, 'C', 'P', 'E', 'N', 0x01, 'C', 'I', 'N', 'S', 0x01, 'C', 'R', 'M', 'V', 0x01,
        'C', 'E', 'J', '0', 0x01,
        /* Name (_S5, Package (2) { 5, Zero }) and Name (\_S3, Package (2) { One, One }) */
        0x08, '_', 'S', '5', '_', 0x12, 0x05, 0x02, 0x0a, 0x05, 0x00,
        0x08, '\\', '_', 'S', '3', '_', 0x12, 0x04, 0x02, 0x01, 0x01,
        /* OperationRegion (BIGR, SystemIO, 0x1000, 0x20) and a Field with a 2 byte PkgLength */
        0x5b, 0x80, 'B', 'I', 'G', 'R', 0x01, 0x0b, 0x00, 0x10, 0x0a, 0x20,
        0x5b, 0x81, 0x48, 0x04, 'B', 'I', 'G', 'R', 0x01,
        'F', '0', '0', '0', 0x08, 'F', '0', '0', '1', 0x08, 'F', '0', '0', '2', 0x08,
        'F', '0', '0', '3', 0x08, 'F', '0', '0', '4', 0x08, 'F', '0', '0', '5', 0x08,
        'F', '0', '0', '6', 0x08, 'F', '0', '0', '7', 0x08, 'F', '0', '0', '8', 0x08,
        'F', '0', '0', '9', 0x08, 'F', '0', '1', '0', 0x08, 'F', '0', '1', '1', 0x08,
        'F', '0', '1', '2', 0x08,
    };
    struct machine_aml aml = {.count = 1, .sizes = {sizeof(struct acpi_header) + sizeof(body)}};
    aml.tables[0] = calloc(1, aml.sizes[0]);
    assert(aml.tables[0]);
    memcpy(aml.tables[0], "DSDT", 4);
    memcpy(aml.tables[0] + sizeof(struct acpi_header), body, sizeof(body));
    struct machine_aml_region region;
    struct machine_aml_field field;
    uint8_t type = 0;
    assert(machine_aml_region(&aml, "PCST", &region) == 1);
    assert(region.space == ACPI_SPACE_IO && region.offset == 0xae00 && region.length == 0x10);
    assert(machine_aml_field(&aml, "B0EJ", &field) == 1);
    assert(field.bit_offset == 96 && field.bit_width == 32 && field.region.offset == 0xae00);
    assert(machine_aml_field(&aml, "CEJ0", &field) == 1);
    assert(field.bit_offset == 35 && field.bit_width == 1);
    assert(field.region.space == ACPI_SPACE_MEMORY && field.region.offset == 0xfe000000);
    assert(machine_aml_field(&aml, "F012", &field) == 1);
    assert(field.bit_offset == 96 && field.bit_width == 8 && field.region.offset == 0x1000);
    assert(machine_aml_field(&aml, "NONE", &field) == 0);
    assert(machine_aml_sleep_type(&aml, "_S5_", &type) == 1 && type == 5);
    assert(machine_aml_sleep_type(&aml, "_S3_", &type) == 1 && type == 1);
    assert(machine_aml_sleep_type(&aml, "_S4_", &type) == 0);
    machine_aml_release(&aml);
}

static void resource_templates(void)
{
    static const uint8_t template[] = {
        /* WordBusNumber 0 to FFh, fixed */
        0x88, 0x0d, 0x00, 0x02, 0x0c, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00,
        0x00, 0x01,
        /* IO (Decode16, 0xCF8, 0xCF8, 1, 8) */
        0x47, 0x01, 0xf8, 0x0c, 0xf8, 0x0c, 0x01, 0x08,
        /* DWordMemory 0xA0000 to 0xBFFFF, fixed */
        0x87, 0x17, 0x00, 0x00, 0x0c, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0a, 0x00,
        0xff, 0xff, 0x0b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00,
        /* WordIO with _LEN 1000h and only _MIF set */
        0x88, 0x0d, 0x00, 0x01, 0x04, 0x00, 0x00, 0x00, 0x00, 0x10, 0xff, 0x1f, 0x00, 0x00,
        0x00, 0x10,
        0x79, 0x00,
    };
    char error[256];
    struct machine_resource resources[8];
    assert(machine_resources_parse(template, sizeof(template), resources, 8, error,
                                   sizeof(error)) == 4);
    assert(resources[0].kind == RESOURCE_BUS && resources[0].maximum == 0xff &&
           resources[0].length == 0x100 && !machine_resource_invalid(&resources[0]));
    assert(resources[1].kind == RESOURCE_IO_PORT && resources[1].minimum == 0xcf8 &&
           resources[1].length == 8);
    assert(resources[2].kind == RESOURCE_MEMORY && resources[2].minimum == 0xa0000 &&
           resources[2].maximum == 0xbffff && !machine_resource_invalid(&resources[2]));
    assert(resources[3].kind == RESOURCE_IO && machine_resource_invalid(&resources[3]));
    assert(machine_resources_parse(template, sizeof(template) - 3, resources, 8, error,
                                   sizeof(error)) < 0);
}

static void fixed_ports_and_ids(void)
{
    static const uint8_t template[] = {0x4b, 0xf8, 0x03, 0x08, 0x79, 0x00};
    char error[256], text[8];
    struct machine_resource resource;
    assert(machine_resources_parse(template, sizeof(template), &resource, 1, error,
                                   sizeof(error)) == 1);
    assert(resource.kind == RESOURCE_IO_PORT && resource.minimum == 0x3f8 &&
           resource.length == 8);
    machine_eisa_id(0x030ad041, text);
    assert(!strcmp(text, "PNP0A03"));
    machine_eisa_id(0x800cd041, text);
    assert(!strcmp(text, "PNP0C80"));
}

static void debugger_arguments(void)
{
    uint8_t uuid[16];
    static const uint8_t expected[16] = {0x5b, 0x4d, 0xdb, 0x33, 0xf7, 0x1f, 0x1c, 0x40,
                                         0x96, 0x57, 0x74, 0x41, 0xc0, 0x3d, 0xd7, 0x66};
    assert(machine_acpi_uuid("33DB4D5B-1FF7-401C-9657-7441C03DD766", uuid) == 0);
    assert(!memcmp(uuid, expected, sizeof(uuid)));
    assert(machine_acpi_uuid("33DB4D5B-1FF7", uuid) < 0);
    char text[64];
    machine_acpidbg_buffer(expected, 3, text, sizeof(text));
    assert(!strcmp(text, "(5B 4D DB)"));
}

int main(void)
{
    char path[] = "/tmp/machine-iomem-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    iomem_free_range(path);
    unlink(path);
    ecam_addresses();
    aml_definitions();
    resource_templates();
    fixed_ports_and_ids();
    debugger_arguments();
    const uint8_t table[] = {1, 2, 3, 0xfa};
    assert(machine_acpi_sum(table, sizeof(table)) == 0);
    assert(machine_acpi_sum(table, 3) == 6);
    assert(machine_bar_count(0x80) == 6);
    assert(machine_bar_count(0x01) == 2);
    assert(machine_bar_count(0x02) == 0);
    puts("machine guest helper checks passed");
    return 0;
}
