/* SPDX-License-Identifier: Apache-2.0 */
/*
 * FWCFG0002: ACPI reserves the fw_cfg registers and DMA has its signature.
 *
 * The fw_cfg specification of QEMU gives the device the ACPI ID QEMU0002, so
 * the OS knows which I/O ports or MMIO range it uses. On x86 the selector is
 * at port 510h, the data register at 511h and the DMA address register of 8
 * bytes at 514h. Elsewhere the registers take 24 bytes. The range in _CRS has
 * to cover them, including the DMA register when bit 1 of FW_CFG_ID
 * announces it. A read of the DMA address register then returns "QEMU CFG",
 * also after an operation has finished.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/acpidbg.h"
#include "machine/fwcfg.h"
#include "machine/guest.h"
#include "machine/resource.h"
#include "rig/util.h"

#define NODE "/sys/bus/acpi/devices/QEMU0002:00/path"

static int check_resources(const struct machine_fwcfg *device, uint32_t size, unsigned *failures,
                           char *error, size_t error_size)
{
    char path[128] = "", method[160];
    FILE *stream = fopen(NODE, "re");
    if (!stream) {
        MACHINE_REPORT(*failures, "the ACPI namespace has no QEMU0002 device");
        return 0;
    }
    if (!fgets(path, sizeof(path), stream))
        path[0] = '\0';
    fclose(stream);
    path[strcspn(path, "\n")] = '\0';
    struct machine_acpidbg debugger;
    struct machine_acpi_value value;
    if (machine_acpidbg_open(&debugger, error, error_size) < 0)
        return -1;
    snprintf(method, sizeof(method), "%s._CRS", path);
    int status = machine_acpidbg_evaluate(&debugger, method, NULL, &value, error, error_size);
    machine_acpidbg_close(&debugger);
    if (status < 0)
        return -1;
    struct machine_resource resources[8];
    int count = value.buffer ? machine_resources_parse(value.buffer, value.length, resources, 8,
                                                       error, error_size) : 0;
    machine_acpi_value_release(&value);
    int covered = 0;
    for (int i = 0; i < count; ++i) {
        const struct machine_resource *resource = &resources[i];
        int memory = resource->kind == RESOURCE_MEMORY || resource->kind == RESOURCE_MEMORY32;
        if (memory != device->mmio)
            continue;
        printf(RIG_TAG "-note %s has %s 0x%" PRIx64 " with 0x%" PRIx64 " bytes\n", path,
               memory ? "MMIO" : "ports", resource->minimum, resource->length);
        covered |= resource->minimum <= device->base &&
                   resource->minimum + resource->length >= device->base + size;
    }
    if (!covered)
        MACHINE_REPORT(*failures, "_CRS of %s does not cover %" PRIu32 " bytes at 0x%" PRIx64,
                       path, size, device->base);
    return 0;
}

static test_result_t acpi_device(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fwcfg device;
    int found = machine_fwcfg_open(&device, error, sizeof(error));
    if (found < 0)
        TINFRA("%s", error);
    if (!found)
        TSKIP("the VM has no fw_cfg device");
    unsigned failures = 0;
    int dma = !!(machine_fwcfg_id(&device) & FWCFG_ID_DMA);
    uint32_t size = device.mmio ? (dma ? 24 : 10) : (dma ? 12 : 2);
    if (check_resources(&device, size, &failures, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (dma) {
        uint64_t before = machine_fwcfg_dma_register(&device);
        volatile struct machine_fwcfg_dma *access = rig_alloc_pages(1);
        uint32_t result = machine_fwcfg_dma(&device, access,
                                            FWCFG_DMA_SELECT | FWCFG_SIGNATURE << 16, 0, 0);
        uint64_t after = machine_fwcfg_dma_register(&device);
        if (before != FWCFG_DMA_SIGNATURE)
            MACHINE_REPORT(failures, "the DMA address register reads 0x%016" PRIx64 " instead of"
                           " \"QEMU CFG\"", before);
        if (result)
            MACHINE_REPORT(failures, "a DMA select ends with control 0x%08" PRIx32, result);
        if (after != FWCFG_DMA_SIGNATURE && after != before)
            MACHINE_REPORT(failures, "the DMA address register reads 0x%016" PRIx64 " after an"
                           " operation", after);
    }
    machine_fwcfg_close(&device);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(FWCFG0002, acpi_device,
                      "ACPI reserves the fw_cfg registers and DMA has its signature",
                      MACHINE_QEMU_FW_CFG, "ACPI Interface");
