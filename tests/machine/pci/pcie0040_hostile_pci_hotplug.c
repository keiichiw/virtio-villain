/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0040: Hostile PCI hotplug register writes keep the VMM running.
 *
 * ACPI 6.6 section 6.3.3 lets OSPM eject a device through its _EJ0 method.
 * A VMM with PCI segments implements _EJ0 of its slots with registers that
 * the DSDT declares as the fields PCIU, PCID, B0EJ and the segment selector
 * PSEG. The test writes them directly. On every segment it reads the up and
 * down bitmaps and requests eject of the host bridge slots together with
 * every empty slot. It then selects segments beyond the last one and ejects
 * a slot that is empty everywhere. Every function must still answer
 * Configuration Requests afterwards. Finally it ejects all functions without
 * a driver on every segment at once, after which the host bridges must
 * still answer and the VMM must keep running.
 */
#include <inttypes.h>
#include <stdlib.h>
#include "machine/aml.h"
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/mmio.h"

#define MAX_REGIONS 16

struct registers {
    struct machine_aml_field up, down, eject, segment;
};

struct context {
    struct registers registers;
    struct machine_function *functions;
    size_t count;
    uint32_t *ids;
    struct machine_ecam regions[MAX_REGIONS];
    size_t region_count;
    unsigned failures;
    char *error;
    size_t error_size;
};

static uint32_t ecam_id(const struct context *context, const struct machine_function *function)
{
    for (size_t i = 0; i < context->region_count; ++i) {
        if (context->regions[i].segment != function->domain)
            continue;
        volatile uint8_t *config = machine_ecam_config(&context->regions[i], function->bus,
                                                       function->device, function->function);
        if (config)
            return rig_mmio_read32(config + PCI_VENDOR_ID);
    }
    return UINT32_MAX;
}

static int host_bridge(const struct machine_function *function)
{
    return function->class_code >> 8 == PCI_CLASS_HOST_BRIDGE;
}

enum slot_kind { ANY, BRIDGE, DRIVERLESS };

static uint32_t slots(const struct context *context, unsigned segment, enum slot_kind kind)
{
    uint32_t used = 0;
    for (size_t i = 0; i < context->count; ++i) {
        const struct machine_function *function = &context->functions[i];
        int bridge = host_bridge(function);
        if (function->domain == segment && function->bus == 0 &&
            (kind == ANY || (kind == BRIDGE && bridge) ||
             (kind == DRIVERLESS && !bridge && !function->has_driver)))
            used |= 1u << function->device;
    }
    return used;
}

static int eject(struct context *context, uint32_t segment, uint32_t bits)
{
    uint32_t up, down;
    return machine_field_write(&context->registers.segment, 4, segment, context->error,
                               context->error_size) < 0 ||
           machine_field_read(&context->registers.up, 4, &up, context->error,
                              context->error_size) < 0 ||
           machine_field_read(&context->registers.down, 4, &down, context->error,
                              context->error_size) < 0 ||
           machine_field_write(&context->registers.eject, 4, bits, context->error,
                               context->error_size) < 0 ? -1 : 0;
}

static void check_present(struct context *context, int bridges_only, const char *after)
{
    for (size_t i = 0; i < context->count; ++i) {
        const struct machine_function *function = &context->functions[i];
        if (bridges_only && !host_bridge(function))
            continue;
        uint32_t id = ecam_id(context, function);
        if (id != context->ids[i])
            MACHINE_REPORT(context->failures, "%s reads ID 0x%08" PRIx32 " after %s, expected"
                           " 0x%08" PRIx32, machine_pci_name(function), id, after,
                           context->ids[i]);
    }
}

static int run(struct context *context, unsigned segments)
{
    uint32_t everywhere = 0;
    for (unsigned segment = 0; segment < segments; ++segment)
        everywhere |= slots(context, segment, ANY);
    for (unsigned segment = 0; segment < segments; ++segment)
        if (eject(context, segment, slots(context, segment, BRIDGE) |
                                    ~slots(context, segment, ANY)) < 0)
            return -1;
    check_present(context, 0, "ejecting host bridges and empty slots");
    uint32_t empty = ~everywhere;
    uint32_t spare = empty ? empty & -empty : 0;
    if (eject(context, segments, spare) < 0 || eject(context, UINT32_MAX, spare) < 0)
        return -1;
    check_present(context, 0, "ejecting an empty slot through segments that do not exist");
    for (unsigned segment = 0; segment < segments; ++segment)
        if (eject(context, segment, slots(context, segment, DRIVERLESS)) < 0)
            return -1;
    check_present(context, 1, "ejecting every function without a driver");
    return machine_field_write(&context->registers.segment, 4, 0, context->error,
                               context->error_size);
}

static test_result_t hostile_pci_hotplug(void *pointer)
{
    (void)pointer;
    char error[MACHINE_ERROR_SIZE];
    struct machine_aml aml;
    static struct context context;
    context.error = error;
    context.error_size = sizeof(error);
    if (machine_aml_load(&aml, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int found = machine_aml_field(&aml, "PCIU", &context.registers.up) &&
                machine_aml_field(&aml, "PCID", &context.registers.down) &&
                machine_aml_field(&aml, "B0EJ", &context.registers.eject) &&
                machine_aml_field(&aml, "PSEG", &context.registers.segment);
    machine_aml_release(&aml);
    if (!found)
        TSKIP("the DSDT declares no PCIU, PCID, B0EJ and PSEG fields");
    if (machine_ecam_regions(context.regions, MAX_REGIONS, &context.region_count, error,
                             sizeof(error)) < 0 ||
        machine_pci_functions(&context.functions, &context.count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    context.ids = calloc(context.count ? context.count : 1, sizeof(*context.ids));
    int status = context.ids ? 0 : -1;
    for (size_t i = 0; status == 0 && i < context.region_count; ++i)
        status = machine_ecam_map(&context.regions[i], error, sizeof(error));
    unsigned segments = 0;
    for (size_t i = 0; status == 0 && i < context.count; ++i) {
        context.ids[i] = ecam_id(&context, &context.functions[i]);
        if (context.functions[i].domain + 1 > segments)
            segments = context.functions[i].domain + 1;
    }
    printf(RIG_TAG "-note PCI hotplug registers in space %u at 0x%" PRIx64 ", %u segments\n",
           context.registers.eject.region.space, context.registers.eject.region.offset,
           segments);
    fflush(stdout);
    if (status == 0)
        status = run(&context, segments);
    for (size_t i = 0; i < context.region_count; ++i)
        machine_ecam_unmap(&context.regions[i]);
    free(context.functions);
    free(context.ids);
    if (status < 0)
        TINFRA("%s", error);
    return context.failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0040, hostile_pci_hotplug,
                      "Hostile PCI hotplug register writes keep the VMM running",
                      MACHINE_ACPI_6_6, "6.3.3");
