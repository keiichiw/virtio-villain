/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0046: Power management states change decoding as PCI Express defines.
 *
 * PCIe Base 6.4 section 7.5.2.1 hardwires the PMC Version to 011b and PME
 * Clock to 0b. Section 7.5.2.2 starts PowerState at D0 and discards writes of
 * an unsupported D1 or D2 without a state change. Bits 2 and 7:4 of PMCSR are
 * RsvdP. Section 5.3.1.4 requires D3Hot, and section 5.3.1.4.1 accepts only
 * Configuration and Message Requests in D3Hot, so memory reads of a BAR cannot
 * return a Function register and writes are dropped while configuration space
 * still answers. With No_Soft_Reset Set the Function keeps its functional
 * context through D3Hot and returns to D0active. The test waits the 10 ms
 * recovery time after each transition and uses Message Data of MSI-X Table
 * entry 0 as the memory register. It only changes the state of Functions
 * without a driver and restores their BARs and Command register afterwards.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/pci.h"

#define PCI_CAP_ID_PM 0x01
#define PMC 0x02
#define PMC_VERSION 0x0007
#define PMC_PME_CLOCK 0x0008
#define PMC_IMMEDIATE 0x0010
#define PMC_D1 0x0200
#define PMC_D2 0x0400
#define PMCSR 0x04
#define PMCSR_STATE 0x0003
#define PMCSR_NO_SOFT_RESET 0x0008
#define PMCSR_RESERVED 0x00f4
#define D3HOT 3
#define RECOVERY_US 10000
#define HEADER_SIZE 0x40

struct power {
    const struct machine_function *function;
    const char *name;
    int fd;
    uint8_t offset;
    uint32_t capabilities;
    uint64_t data;
};

static int set_state(const struct power *power, unsigned state, uint32_t *readback,
                     char *error, size_t error_size)
{
    uint32_t control;
    if (machine_cfg_read(power->fd, power->offset + PMCSR, 2, &control, error, error_size) < 0 ||
        machine_cfg_write(power->fd, power->offset + PMCSR, 2,
                          (control & ~(PMCSR_STATE | 0x8000u)) | state, error, error_size) < 0)
        return -1;
    if (!(power->capabilities & PMC_IMMEDIATE) || state == D3HOT)
        usleep(RECOVERY_US);
    return machine_cfg_read(power->fd, power->offset + PMCSR, 2, readback, error, error_size);
}

/* Find Message Data of MSI-X Table entry 0 in a memory BAR. Return 1, 0 when absent or -1. */
static int data_register(struct power *power, char *error, size_t error_size)
{
    unsigned bar;
    uint64_t offset, start, size;
    struct machine_bar decoded;
    int found = machine_msix_table(power->fd, &bar, &offset, error, error_size);
    if (found <= 0)
        return found;
    if (machine_bar_read(power->fd, bar, &decoded, error, error_size) < 0 ||
        machine_bar_resource(power->function, bar, &start, &size, error, error_size) < 0)
        return -1;
    if (decoded.io || !size || offset + 16 > size)
        return 0;
    power->data = start + offset + 8;
    return 1;
}

static unsigned check_function(struct power *power, char *error, size_t error_size,
                               int *status)
{
    unsigned failures = 0;
    uint32_t control, readback;
    uint8_t header[HEADER_SIZE];
    if (machine_cfg_read(power->fd, power->offset + PMC, 2, &power->capabilities, error,
                         error_size) < 0 ||
        machine_cfg_read(power->fd, power->offset + PMCSR, 2, &control, error, error_size) < 0)
        goto fail;
    if ((power->capabilities & PMC_VERSION) != 3)
        MACHINE_REPORT(failures, "%s PMC Version is %" PRIu32 ", expected 011b", power->name,
                       power->capabilities & PMC_VERSION);
    if (power->capabilities & PMC_PME_CLOCK)
        MACHINE_REPORT(failures, "%s sets PME Clock, which PCI Express hardwires to 0b",
                       power->name);
    if (control & PMCSR_RESERVED)
        MACHINE_REPORT(failures, "%s PMCSR 0x%04" PRIx32 " sets RsvdP bits", power->name,
                       control);
    if (control & PMCSR_STATE) {
        MACHINE_REPORT(failures, "%s starts in D%" PRIu32 " instead of D0", power->name,
                       control & PMCSR_STATE);
        return failures;
    }
    if (power->function->has_driver ||
        (power->function->header_type & PCI_HEADER_LAYOUT) != 0)
        return failures;
    static const struct {
        unsigned state;
        uint32_t support;
    } optional[] = {{1, PMC_D1}, {2, PMC_D2}};
    for (size_t i = 0; i < sizeof(optional) / sizeof(optional[0]); ++i) {
        if (power->capabilities & optional[i].support)
            continue;
        if (set_state(power, optional[i].state, &readback, error, error_size) < 0)
            goto fail;
        if (readback & PMCSR_STATE) {
            MACHINE_REPORT(failures, "%s enters D%" PRIu32 " after a write of unsupported D%u",
                           power->name, readback & PMCSR_STATE, optional[i].state);
            if (set_state(power, 0, &readback, error, error_size) < 0)
                goto fail;
        }
    }
    if (pci_cfg_read_checked(power->fd, 0, header, sizeof(header), error, error_size) < 0)
        goto fail;
    int memory = data_register(power, error, error_size);
    if (memory < 0)
        goto fail;
    const uint32_t before = 0x13579bdf, during = 0x2468ace0;
    uint32_t value = 0, vendor;
    if (memory) {
        pci_enable(power->function->path);
        if (machine_command_update(power->fd, 0, PCI_COMMAND_MEMORY, NULL, error,
                                   error_size) < 0 ||
            pci_cfg_read_checked(power->fd, 0, header, sizeof(header), error, error_size) < 0 ||
            machine_phys_write32(power->data, before, error, error_size) < 0 ||
            machine_phys_read32(power->data, &value, error, error_size) < 0)
            goto fail;
        if (value != before)
            memory = 0;
    }
    if (set_state(power, D3HOT, &readback, error, error_size) < 0 ||
        machine_cfg_read(power->fd, 0, 4, &vendor, error, error_size) < 0)
        goto fail;
    if ((readback & PMCSR_STATE) != D3HOT)
        MACHINE_REPORT(failures, "%s PowerState reads %" PRIu32 " after a write of D3Hot, which"
                       " every Function supports", power->name, readback & PMCSR_STATE);
    uint32_t identity;
    memcpy(&identity, header, sizeof(identity));
    if (vendor != identity)
        MACHINE_REPORT(failures, "%s reads Vendor and Device ID 0x%08" PRIx32 " in D3Hot instead"
                       " of 0x%08" PRIx32, power->name, vendor, identity);
    if (memory && (readback & PMCSR_STATE) == D3HOT) {
        uint32_t written;
        if (machine_phys_read32(power->data, &value, error, error_size) < 0 ||
            machine_phys_write32(power->data, during, error, error_size) < 0 ||
            machine_phys_read32(power->data, &written, error, error_size) < 0)
            goto fail;
        if (value == before)
            MACHINE_REPORT(failures, "%s returns its MSI-X Message Data 0x%08" PRIx32 " in D3Hot,"
                           " where memory reads are Unsupported Requests", power->name, value);
        if (written == during)
            MACHINE_REPORT(failures, "%s accepts a memory write in D3Hot", power->name);
    }
    if (set_state(power, 0, &readback, error, error_size) < 0)
        goto fail;
    if (readback & PMCSR_STATE)
        MACHINE_REPORT(failures, "%s stays in D%" PRIu32 " after a write of D0", power->name,
                       readback & PMCSR_STATE);
    if (control & PMCSR_NO_SOFT_RESET) {
        uint8_t after[HEADER_SIZE];
        if (pci_cfg_read_checked(power->fd, 0, after, sizeof(after), error, error_size) < 0)
            goto fail;
        if (memcmp(header + PCI_COMMAND, after + PCI_COMMAND, 2) ||
            memcmp(header + PCI_BASE_ADDRESS_0, after + PCI_BASE_ADDRESS_0, 24))
            MACHINE_REPORT(failures, "%s sets No_Soft_Reset but loses its Command register or"
                           " BARs through D3Hot", power->name);
        else if (memory && machine_phys_read32(power->data, &value, error, error_size) < 0)
            goto fail;
        else if (memory && value != before)
            MACHINE_REPORT(failures, "%s sets No_Soft_Reset but MSI-X Message Data reads 0x%08"
                           PRIx32 " after D3Hot, expected 0x%08" PRIx32 "%s", power->name, value,
                           before, value == during ? ", the value written in D3Hot" : "");
    }
    /* Restore the header in case the Function reset itself without No_Soft_Reset. */
    for (unsigned offset = PCI_BASE_ADDRESS_0; offset < PCI_BASE_ADDRESS_0 + 24; offset += 4)
        if (pci_cfg_write_checked(power->fd, offset, header + offset, 4, error, error_size) < 0)
            goto fail;
    if (pci_cfg_write_checked(power->fd, PCI_COMMAND, header + PCI_COMMAND, 2, error,
                              error_size) < 0)
        goto fail;
    return failures;
fail:
    *status = -1;
    return failures;
}

static test_result_t power_states(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_express *functions;
    size_t count, checked = 0;
    if (machine_express_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned failures = 0;
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        struct power power = {.function = &functions[i].function, .fd = functions[i].fd,
                              .name = machine_pci_name(&functions[i].function)};
        int found = machine_pci_capability(power.fd, PCI_CAP_ID_PM, &power.offset, error,
                                           sizeof(error));
        if (found < 0) {
            status = -1;
            break;
        }
        if (!found)
            continue;
        ++checked;
        failures += check_function(&power, error, sizeof(error), &status);
    }
    machine_express_release(functions, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no function has a Power Management Capability");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0046, power_states,
                      "Power management states change decoding as PCI Express defines",
                      MACHINE_PCIE_6_4, "5.3.1.4");
