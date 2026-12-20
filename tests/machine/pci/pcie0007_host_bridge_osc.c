/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0007: Host bridge _OSC follows the negotiation rules.
 *
 * ACPI 6.6 section 6.2.12 returns a buffer of DWORDs of the same length as
 * the Capabilities Buffer. Status bit 2 reports an unrecognized UUID with
 * the capabilities preserved, bit 3 an unrecognized revision, and bit 4
 * reports that firmware cleared capability bits that the OS set. Set bits
 * of the returned Control Field grant control, so firmware cannot grant
 * more than the OS requested. Section 6.2.12.1.1 forbids hardware changes
 * during a query, so the test only issues queries and repeats one to
 * require the same answer. PCI Firmware 3.3 section 4.5.2.4 requires
 * firmware to refuse native hot plug, PME, AER, LTR, DPC and Completion
 * Timeout control requested without PCI Express Capability control, and DPC
 * control requested without AER control.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "machine/bridge.h"
#include "machine/guest.h"

#define PCI_OSC_UUID "33DB4D5B-1FF7-401C-9657-7441C03DD766"
#define OTHER_UUID "B3A1E0F2-5C9D-4E8A-9F1B-6D2C7A0E4F35"
#define STATUS_QUERY 0x01
#define STATUS_UUID 0x04
#define STATUS_REVISION 0x08
#define STATUS_MASKED 0x10
#define SUPPORT_ALL 0x1ff
#define CONTROL_ALL 0x3ff
#define CONTROL_CAPABILITY 0x10
#define CONTROL_AER 0x08
#define CONTROL_DPC 0x80
/* Controls that section 4.5.2.4 ties to PCI Express Capability control */
#define CONTROL_DEPENDENT 0x1ad

struct answer {
    int returned;
    char status[48];
    uint32_t dwords[3];
    size_t length;
};

static int query(struct machine_acpidbg *debugger, const char *path, const char *uuid,
                 uint32_t revision, uint32_t support, uint32_t control, struct answer *answer,
                 char *error, size_t error_size)
{
    uint8_t id[16], capabilities[12];
    uint32_t dwords[3] = {STATUS_QUERY, support, control};
    char uuid_text[64], buffer_text[64], arguments[192], method[160];
    machine_acpi_uuid(uuid, id);
    memcpy(capabilities, dwords, sizeof(capabilities));
    machine_acpidbg_buffer(id, sizeof(id), uuid_text, sizeof(uuid_text));
    machine_acpidbg_buffer(capabilities, sizeof(capabilities), buffer_text, sizeof(buffer_text));
    snprintf(arguments, sizeof(arguments), "%s %" PRIx32 " 3 %s", uuid_text, revision,
             buffer_text);
    snprintf(method, sizeof(method), "%s._OSC", path);
    struct machine_acpi_value value;
    if (machine_acpidbg_evaluate(debugger, method, arguments, &value, error, error_size) < 0)
        return -1;
    memset(answer, 0, sizeof(*answer));
    answer->returned = value.returned && value.buffer;
    snprintf(answer->status, sizeof(answer->status), "%s", value.status);
    answer->length = value.length;
    if (value.buffer)
        memcpy(answer->dwords, value.buffer, value.length < 12 ? value.length : 12);
    machine_acpi_value_release(&value);
    return 0;
}

static unsigned check_grant(const char *path, const char *what, uint32_t requested,
                            const struct answer *answer)
{
    unsigned failures = 0;
    uint32_t granted = answer->dwords[2];
    if (granted & ~requested)
        MACHINE_REPORT(failures, "%s _OSC grants Control 0x%03" PRIx32 " for a request of 0x%03"
                       PRIx32 " %s", path, granted, requested, what);
    if (granted != requested && !(answer->dwords[0] & STATUS_MASKED))
        MACHINE_REPORT(failures, "%s _OSC clears requested Control bits 0x%03" PRIx32 " %s"
                       " without Capabilities Masked, status 0x%" PRIx32, path,
                       requested & ~granted, what, answer->dwords[0]);
    return failures;
}

static int check_bridge(struct machine_acpidbg *debugger, const char *path, unsigned *failures,
                        char *error, size_t error_size)
{
    struct answer full, again, dependent, dpc, uuid, revision;
    if (query(debugger, path, PCI_OSC_UUID, 1, SUPPORT_ALL, CONTROL_ALL, &full, error,
              error_size) < 0)
        return -1;
    if (!full.returned) {
        if (!strcmp(full.status, "AE_NOT_FOUND"))
            return 0;
        MACHINE_REPORT(*failures, "%s _OSC fails with %s", path, full.status);
        return 1;
    }
    if (query(debugger, path, PCI_OSC_UUID, 1, SUPPORT_ALL, CONTROL_ALL, &again, error,
              error_size) < 0 ||
        query(debugger, path, PCI_OSC_UUID, 1, SUPPORT_ALL, CONTROL_DEPENDENT, &dependent,
              error, error_size) < 0 ||
        query(debugger, path, PCI_OSC_UUID, 1, SUPPORT_ALL, CONTROL_CAPABILITY | CONTROL_DPC,
              &dpc, error, error_size) < 0 ||
        query(debugger, path, OTHER_UUID, 1, SUPPORT_ALL, CONTROL_ALL, &uuid, error,
              error_size) < 0 ||
        query(debugger, path, PCI_OSC_UUID, 0x100, SUPPORT_ALL, CONTROL_ALL, &revision, error,
              error_size) < 0)
        return -1;
    printf(RIG_TAG "-note %s _OSC query of Control 0x%03x returns 0x%08" PRIx32 " 0x%08" PRIx32
           " 0x%08" PRIx32 "\n", path, CONTROL_ALL, full.dwords[0], full.dwords[1],
           full.dwords[2]);
    const struct answer *answers[] = {&full, &again, &dependent, &dpc, &uuid, &revision};
    for (size_t i = 0; i < sizeof(answers) / sizeof(answers[0]); ++i)
        if (answers[i]->returned && answers[i]->length != 12)
            MACHINE_REPORT(*failures, "%s _OSC returns %zu bytes for a 12 byte Capabilities"
                           " Buffer", path, answers[i]->length);
    *failures += check_grant(path, "of every control", CONTROL_ALL, &full);
    if (memcmp(full.dwords, again.dwords, sizeof(full.dwords)))
        MACHINE_REPORT(*failures, "%s _OSC answers the same query with Control 0x%03" PRIx32
                       " and then 0x%03" PRIx32, path, full.dwords[2], again.dwords[2]);
    *failures += check_grant(path, "without PCI Express Capability control", CONTROL_DEPENDENT,
                             &dependent);
    if (dependent.dwords[2] & CONTROL_DEPENDENT)
        MACHINE_REPORT(*failures, "%s _OSC grants Control 0x%03" PRIx32 " although PCI Express"
                       " Capability control was not requested", path,
                       dependent.dwords[2] & CONTROL_DEPENDENT);
    if (dpc.dwords[2] & CONTROL_DPC)
        MACHINE_REPORT(*failures, "%s _OSC grants DPC control although AER control was not"
                       " requested", path);
    if (!(uuid.dwords[0] & STATUS_UUID))
        MACHINE_REPORT(*failures, "%s _OSC returns status 0x%08" PRIx32 " for an unknown UUID"
                       " without Unrecognized UUID", path, uuid.dwords[0]);
    else if (uuid.dwords[1] != SUPPORT_ALL || uuid.dwords[2] != CONTROL_ALL)
        MACHINE_REPORT(*failures, "%s _OSC changes the capabilities of an unknown UUID to 0x%"
                       PRIx32 " and 0x%" PRIx32, path, uuid.dwords[1], uuid.dwords[2]);
    if (!(revision.dwords[0] & STATUS_REVISION))
        MACHINE_REPORT(*failures, "%s _OSC returns status 0x%08" PRIx32 " for revision 100h"
                       " without Unrecognized Revision", path, revision.dwords[0]);
    return 1;
}

static test_result_t host_bridge_osc(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_acpidbg debugger;
    struct machine_host_bridge *bridges;
    size_t count;
    if (machine_acpidbg_open(&debugger, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    if (machine_host_bridges(&debugger, &bridges, &count, error, sizeof(error)) < 0) {
        machine_acpidbg_close(&debugger);
        TINFRA("%s", error);
    }
    unsigned failures = 0, checked = 0;
    int status = 0;
    for (size_t i = 0; status >= 0 && i < count; ++i) {
        status = check_bridge(&debugger, bridges[i].path, &failures, error, sizeof(error));
        checked += status > 0;
    }
    free(bridges);
    machine_acpidbg_close(&debugger);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no host bridge implements _OSC");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0007, host_bridge_osc, "Host bridge _OSC follows the negotiation rules",
                      MACHINE_PCI_FW_3_3, "4.5.2.4");
