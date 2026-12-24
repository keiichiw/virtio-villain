/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0048: FLR and D3Hot during concurrent access leave the VMM working.
 *
 * PCIe Base 6.4 section 6.6.2 lets a Function discard Requests while an FLR
 * is in progress, and section 5.3.1.4 makes accesses during the recovery
 * time after D3Hot undefined. Neither may disturb anything outside the
 * Function. A thread on a second vCPU keeps reading and writing MSI-X Table
 * entries and reading configuration space while the main thread issues a
 * second FLR during the first, writes the Command register and BARs during
 * the reset and switches between D3Hot and D0 without waiting. After the 100
 * ms that an FLR may take, the test restores the Function and expects it to
 * decode its BAR again, every Function to answer with its identity and a
 * RAM pattern to stay intact. Only Functions without a driver are used.
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"
#include "rig/pci.h"

#define PCI_CAP_ID_PM 0x01
#define PMCSR 0x04
#define D3HOT 3
#define TOGGLES 64
#define FLR_WAIT_US 100000
#define RECOVERY_US 10000
#define HEADER_SIZE 0x40
#define CANARY_SIZE (4u << 20)
#define MSIX_TABLE 0x04

struct target {
    const struct machine_express *function;
    const char *name;
    int fd;
    uint8_t power;
    int reset;
    uint64_t table;
    unsigned entries;
};

struct hammer {
    const struct target *target;
    atomic_int stop;
    atomic_ulong rounds;
    char error[MACHINE_ERROR_SIZE];
    int status;
};

static void *hammer_run(void *argument)
{
    struct hammer *hammer = argument;
    const struct target *target = hammer->target;
    if (machine_pin_cpu(1, hammer->error, sizeof(hammer->error)) < 0) {
        hammer->status = -1;
        return NULL;
    }
    uint8_t header[HEADER_SIZE];
    for (unsigned long round = 0; !atomic_load(&hammer->stop); ++round) {
        uint64_t entry = target->table + (round % target->entries) * 16;
        uint32_t value;
        if (machine_phys_read32(entry + 8, &value, hammer->error, sizeof(hammer->error)) < 0 ||
            machine_phys_write32(entry + 8, (uint32_t)round, hammer->error,
                                 sizeof(hammer->error)) < 0 ||
            pci_cfg_read_checked(target->fd, 0, header, sizeof(header), hammer->error,
                                 sizeof(hammer->error)) < 0) {
            hammer->status = -1;
            break;
        }
        atomic_store(&hammer->rounds, round);
    }
    return NULL;
}

static int find_table(struct target *target, char *error, size_t error_size)
{
    uint8_t offset;
    int found = machine_pci_capability(target->fd, PCI_CAP_ID_MSIX, &offset, error, error_size);
    if (found <= 0)
        return found;
    uint32_t message, table;
    uint64_t start, size;
    struct machine_bar bar;
    if (machine_cfg_read(target->fd, offset + PCI_MSIX_FLAGS, 2, &message, error,
                         error_size) < 0 ||
        machine_cfg_read(target->fd, offset + MSIX_TABLE, 4, &table, error, error_size) < 0)
        return -1;
    if ((table & 7) > 5)
        return 0;
    if (machine_bar_read(target->fd, table & 7, &bar, error, error_size) < 0 ||
        machine_bar_resource(&target->function->function, table & 7, &start, &size, error,
                             error_size) < 0)
        return -1;
    target->entries = (message & 0x7ff) + 1;
    if (bar.io || (table & ~UINT32_C(7)) + target->entries * 16ull > size)
        return 0;
    target->table = start + (table & ~UINT32_C(7));
    return 1;
}

static int set_power(const struct target *target, unsigned state, char *error,
                     size_t error_size)
{
    uint32_t control;
    if (machine_cfg_read(target->fd, target->power + PMCSR, 2, &control, error, error_size) < 0)
        return -1;
    return machine_cfg_write(target->fd, target->power + PMCSR, 2,
                             (control & ~0x8003u) | state, error, error_size);
}

static int abuse(const struct target *target, const uint8_t *header, char *error,
                 size_t error_size)
{
    unsigned base = target->function->express;
    uint32_t control;
    if (target->reset) {
        if (machine_cfg_read(target->fd, base + PCI_EXP_DEVCTL, 2, &control, error,
                             error_size) < 0)
            return -1;
        for (unsigned i = 0; i < 2; ++i)
            if (machine_cfg_write(target->fd, base + PCI_EXP_DEVCTL, 2,
                                  control | PCI_EXP_DEVCTL_FLR, error, error_size) < 0)
                return -1;
        for (unsigned offset = PCI_BASE_ADDRESS_0; offset < PCI_BASE_ADDRESS_0 + 24; offset += 4)
            if (pci_cfg_write_checked(target->fd, offset, header + offset, 4, error,
                                      error_size) < 0)
                return -1;
        uint16_t command = PCI_COMMAND_MEMORY | 0x0004;
        if (pci_cfg_write_checked(target->fd, PCI_COMMAND, &command, 2, error, error_size) < 0)
            return -1;
    }
    for (unsigned i = 0; target->power && i < TOGGLES; ++i)
        if (set_power(target, i % 2 ? 0 : D3HOT, error, error_size) < 0)
            return -1;
    if (target->reset && machine_cfg_write(target->fd, base + PCI_EXP_DEVCTL, 2,
                                           control | PCI_EXP_DEVCTL_FLR, error,
                                           error_size) < 0)
        return -1;
    usleep(FLR_WAIT_US);
    return 0;
}

static unsigned check_target(struct target *target, const struct machine_express *functions,
                             size_t count, const uint32_t *identities, const uint8_t *canary,
                             char *error, size_t error_size, int *status)
{
    unsigned failures = 0;
    uint8_t header[HEADER_SIZE];
    if (pci_cfg_read_checked(target->fd, 0, header, sizeof(header), error, error_size) < 0)
        goto fail;
    pci_enable(target->function->function.path);
    if (machine_command_update(target->fd, 0, PCI_COMMAND_MEMORY, NULL, error, error_size) < 0 ||
        pci_cfg_read_checked(target->fd, 0, header, sizeof(header), error, error_size) < 0)
        goto fail;
    struct hammer hammer = {.target = target};
    pthread_t thread;
    if (pthread_create(&thread, NULL, hammer_run, &hammer)) {
        snprintf(error, error_size, "cannot start the access thread");
        goto fail;
    }
    int abused = abuse(target, header, error, error_size);
    atomic_store(&hammer.stop, 1);
    pthread_join(thread, NULL);
    if (abused < 0)
        goto fail;
    if (hammer.status < 0) {
        snprintf(error, error_size, "%s", hammer.error);
        goto fail;
    }
    if ((target->power && set_power(target, 0, error, error_size) < 0))
        goto fail;
    usleep(RECOVERY_US);
    for (unsigned offset = PCI_BASE_ADDRESS_0; offset < PCI_BASE_ADDRESS_0 + 24; offset += 4)
        if (pci_cfg_write_checked(target->fd, offset, header + offset, 4, error, error_size) < 0)
            goto fail;
    if (pci_cfg_write_checked(target->fd, PCI_COMMAND, header + PCI_COMMAND, 2, error,
                              error_size) < 0)
        goto fail;
    uint32_t value;
    if (machine_phys_write32(target->table + 8, 0x686f7374, error, error_size) < 0 ||
        machine_phys_read32(target->table + 8, &value, error, error_size) < 0)
        goto fail;
    if (value != 0x686f7374)
        MACHINE_REPORT(failures, "%s does not decode its MSI-X Table after the abuse and a"
                       " restore, Message Data reads 0x%08" PRIx32, target->name, value);
    printf(RIG_TAG "-note %s: %lu concurrent access rounds\n", target->name,
           atomic_load(&hammer.rounds));
    for (size_t i = 0; i < count; ++i) {
        uint32_t now;
        if (pci_cfg_read_checked(functions[i].fd, 0, &now, sizeof(now), error, error_size) < 0)
            goto fail;
        if (now != identities[i])
            MACHINE_REPORT(failures, "%s reads Vendor and Device ID 0x%08" PRIx32 " instead of"
                           " 0x%08" PRIx32 " after the abuse of %s",
                           machine_pci_name(&functions[i].function), now, identities[i],
                           target->name);
    }
    for (size_t i = 0; i < CANARY_SIZE; ++i)
        if (canary[i] != (uint8_t)(i * 7 + 3)) {
            MACHINE_REPORT(failures, "RAM pattern changed at offset %zu during the abuse of %s",
                           i, target->name);
            break;
        }
    return failures;
fail:
    *status = -1;
    return failures;
}

static test_result_t hostile_reset(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_express *functions;
    size_t count, checked = 0;
    uint8_t *canary = malloc(CANARY_SIZE);
    if (!canary)
        TINFRA("cannot allocate the RAM pattern");
    for (size_t i = 0; i < CANARY_SIZE; ++i)
        canary[i] = (uint8_t)(i * 7 + 3);
    if (machine_express_functions(&functions, &count, error, sizeof(error)) < 0) {
        free(canary);
        TINFRA("%s", error);
    }
    unsigned failures = 0;
    int status = 0;
    uint32_t *identities = calloc(count ? count : 1, sizeof(*identities));
    if (!identities) {
        snprintf(error, sizeof(error), "cannot allocate the identity list");
        status = -1;
    }
    for (size_t i = 0; status == 0 && i < count; ++i)
        if (pci_cfg_read_checked(functions[i].fd, 0, &identities[i], sizeof(identities[i]),
                                 error, sizeof(error)) < 0)
            status = -1;
    if (status == 0 && machine_pin_cpu(0, error, sizeof(error)) < 0)
        status = -1;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        struct target target = {.function = &functions[i], .fd = functions[i].fd,
                                .name = machine_pci_name(&functions[i].function)};
        if (functions[i].function.has_driver ||
            (functions[i].function.header_type & PCI_HEADER_LAYOUT))
            continue;
        uint32_t capabilities = 0;
        int table = find_table(&target, error, sizeof(error));
        int power = table > 0 ? machine_pci_capability(target.fd, PCI_CAP_ID_PM, &target.power,
                                                       error, sizeof(error)) : 0;
        if (table < 0 || power < 0 ||
            (functions[i].express &&
             machine_cfg_read(target.fd, functions[i].express + PCI_EXP_DEVCAP, 4,
                              &capabilities, error, sizeof(error)) < 0)) {
            status = -1;
            break;
        }
        target.reset = functions[i].express && (capabilities & PCI_EXP_DEVCAP_FLR);
        if (!power)
            target.power = 0;
        if (!table || (!target.reset && !target.power))
            continue;
        ++checked;
        failures += check_target(&target, functions, count, identities, canary, error,
                                 sizeof(error), &status);
    }
    machine_express_release(functions, count);
    free(identities);
    free(canary);
    if (status < 0)
        TINFRA("%s", error);
    if (!checked)
        TSKIP("no function without a driver supports FLR or power management and has an"
              " MSI-X Table in a memory BAR");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0048, hostile_reset,
                      "FLR and D3Hot during concurrent access leave the VMM working",
                      MACHINE_PCIE_6_4, "6.6.2");
