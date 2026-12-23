/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PCIE0061: Data Object Exchange discovers its types and discards bad objects.
 *
 * PCIe Base 6.4 section 6.30.1.1 requires the DOE Discovery feature. Index 0
 * names the discovery type of the PCI-SIG, each response names the next
 * index or 0 and an index out of range returns Vendor ID FFFFh. Section
 * 6.30.1 discards an object whose length does not match the transferred
 * DWORDs, that is too short for its type or whose type is not supported, so
 * no response and no error follows. Section 6.30.2 sets DOE Error when the
 * Write Data Mailbox overflows. DOE Abort clears DOE Error and Data Object
 * Ready within 1 second, and the instance must then work again. Section
 * 7.9.24 returns 0 from DOE Abort, DOE Go, the Write Data Mailbox and from
 * the Read Data Mailbox without a ready object, and a write to the latter
 * has no effect then.
 */
#include <inttypes.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/port.h"

#define PCI_EXT_CAP_ID_DOE 0x002e
#define DOE_CONTROL 0x08
#define DOE_ABORT 0x00000001u
#define DOE_GO 0x80000000u
#define DOE_STATUS 0x0c
#define DOE_BUSY 0x00000001u
#define DOE_ERROR 0x00000004u
#define DOE_READY 0x80000000u
#define DOE_WRITE 0x10
#define DOE_READ 0x14
#define PCI_SIG 0x0001u
#define DISCOVERY 0x00u
#define UNSUPPORTED_TYPE (0xfeu << 16 | PCI_SIG)
#define DISCOVERY_DWORDS 3
/* The largest object has 256K DWORDS. */
#define MAILBOX_DWORDS (1u << 18)
#define TIMEOUT_MS 1000
#define MAX_TYPES 256

struct mailbox {
    volatile uint8_t *registers;
    const char *name;
    unsigned failures;
};

static uint32_t get(const struct mailbox *doe, unsigned offset)
{
    return rig_mmio_read32(doe->registers + offset);
}

static void put(const struct mailbox *doe, unsigned offset, uint32_t value)
{
    rig_mmio_write32(doe->registers + offset, value);
}

/* Wait until the bits of mask equal value for up to 1 s. */
static int status_wait(const struct mailbox *doe, uint32_t mask, uint32_t value)
{
    for (unsigned waited = 0; waited < TIMEOUT_MS; ++waited) {
        if ((get(doe, DOE_STATUS) & mask) == value)
            return 1;
        usleep(1000);
    }
    return 0;
}

static int abort_exchange(struct mailbox *doe, const char *after)
{
    put(doe, DOE_CONTROL, DOE_ABORT);
    if (status_wait(doe, DOE_ERROR | DOE_READY | DOE_BUSY, 0))
        return 1;
    MACHINE_REPORT(doe->failures, "%s Status reads 0x%08" PRIx32 " 1 s after DOE Abort, %s",
                   doe->name, get(doe, DOE_STATUS), after);
    return 0;
}

static void send(const struct mailbox *doe, const uint32_t *object, unsigned dwords)
{
    for (unsigned i = 0; i < dwords; ++i)
        put(doe, DOE_WRITE, object[i]);
    put(doe, DOE_CONTROL, DOE_GO);
}

/* Return 1 and the third DWORD of the response, 0 when none is ready within 1 s. */
static int discover(struct mailbox *doe, uint32_t index, unsigned version, uint32_t *entry)
{
    uint32_t request[DISCOVERY_DWORDS] = {DISCOVERY << 16 | PCI_SIG, DISCOVERY_DWORDS,
                                          index | (version >= 2 ? 0x200u : 0)};
    send(doe, request, DISCOVERY_DWORDS);
    if (!status_wait(doe, DOE_READY, DOE_READY))
        return 0;
    uint32_t type = get(doe, DOE_READ);
    put(doe, DOE_READ, 0);
    uint32_t length = get(doe, DOE_READ) & 0x3ffff;
    put(doe, DOE_READ, 0);
    *entry = get(doe, DOE_READ);
    for (uint32_t i = 2; i < length && i < 16; ++i)
        put(doe, DOE_READ, 0);
    if (type != (DISCOVERY << 16 | PCI_SIG) || length < DISCOVERY_DWORDS || length > 4)
        MACHINE_REPORT(doe->failures, "%s returns an object of type 0x%08" PRIx32 " with %" PRIu32
                       " DWORDS for a discovery request", doe->name, type, length);
    if (get(doe, DOE_STATUS) & DOE_READY)
        MACHINE_REPORT(doe->failures, "%s keeps Data Object Ready after the last DWORD was read",
                       doe->name);
    return 1;
}

static void check_discovery(struct mailbox *doe, unsigned version)
{
    uint32_t entry = 0, index = 0;
    for (unsigned count = 0; count < MAX_TYPES; ++count) {
        if (!discover(doe, index, version, &entry)) {
            MACHINE_REPORT(doe->failures, "%s does not answer discovery index %" PRIu32, doe->name,
                           index);
            return;
        }
        printf(RIG_TAG "-note %s index %" PRIu32 " is vendor %04" PRIx32 " type %02" PRIx32
               "\n", doe->name, index, entry & 0xffff, entry >> 16 & 0xff);
        if (!index && (entry & 0xffffff) != (DISCOVERY << 16 | PCI_SIG))
            MACHINE_REPORT(doe->failures, "%s has 0x%06" PRIx32 " at index 0, not DOE Discovery",
                           doe->name, entry & 0xffffff);
        if ((entry & 0xffff) == 0xffff)
            MACHINE_REPORT(doe->failures, "%s names index %" PRIu32 ", which is out of range",
                           doe->name, index);
        uint32_t next = entry >> 24;
        if (!next)
            break;
        if (next != index + 1) {
            MACHINE_REPORT(doe->failures, "%s names index %" PRIu32 " after %" PRIu32, doe->name,
                           next, index);
            return;
        }
        index = next;
    }
    if (index < 255 && discover(doe, 255, version, &entry) && (entry & 0xffff) != 0xffff)
        MACHINE_REPORT(doe->failures, "%s returns vendor %04" PRIx32 " for index 255, expected"
                       " FFFFh", doe->name, entry & 0xffff);
}

static void check_discarded(struct mailbox *doe, unsigned version)
{
    static const struct {
        const char *name;
        uint32_t object[4];
        unsigned dwords;
    } objects[] = {
        {"with fewer DWORDS than its length", {PCI_SIG, 3, 0, 0}, 2},
        {"with more DWORDS than its length", {PCI_SIG, 3, 0, 0}, 4},
        {"that is too short for discovery", {PCI_SIG, 2, 0, 0}, 2},
        {"of an unsupported type", {UNSUPPORTED_TYPE, 3, 0, 0}, 3},
        {"without any DWORD", {0}, 0},
    };
    for (size_t i = 0; i < sizeof(objects) / sizeof(objects[0]); ++i) {
        uint32_t entry;
        send(doe, objects[i].object, objects[i].dwords);
        usleep(TIMEOUT_MS * 1000);
        uint32_t status = get(doe, DOE_STATUS);
        if (status & (DOE_READY | DOE_BUSY))
            MACHINE_REPORT(doe->failures, "%s Status reads 0x%08" PRIx32 " 1 s after an object %s",
                           doe->name, status, objects[i].name);
        /* An error is permitted only for an object that is too short. */
        if ((status & DOE_ERROR) && i != 2)
            MACHINE_REPORT(doe->failures, "%s sets DOE Error for an object %s", doe->name,
                           objects[i].name);
        if ((status & (DOE_READY | DOE_ERROR)) && !abort_exchange(doe, objects[i].name))
            return;
        if (!discover(doe, 0, version, &entry)) {
            MACHINE_REPORT(doe->failures, "%s does not answer discovery after an object %s",
                           doe->name, objects[i].name);
            abort_exchange(doe, objects[i].name);
        }
    }
}

static void check_registers(struct mailbox *doe, unsigned version)
{
    static const uint32_t request[DISCOVERY_DWORDS] = {PCI_SIG, DISCOVERY_DWORDS, 0};
    uint32_t entry;
    put(doe, DOE_READ, UINT32_MAX);
    uint32_t idle = get(doe, DOE_READ), status = get(doe, DOE_STATUS);
    if (idle || (status & (DOE_ERROR | DOE_READY)))
        MACHINE_REPORT(doe->failures, "%s Read Data Mailbox reads 0x%08" PRIx32 " and Status"
                       " 0x%08" PRIx32 " after a write without a ready object, expected 0",
                       doe->name, idle, status);
    abort_exchange(doe, "after a write to an empty Read Data Mailbox");
    put(doe, DOE_WRITE, request[0]);
    if (get(doe, DOE_WRITE))
        MACHINE_REPORT(doe->failures, "%s Write Data Mailbox does not read 0", doe->name);
    abort_exchange(doe, "within an object");
    if (get(doe, DOE_CONTROL) & (DOE_GO | DOE_ABORT))
        MACHINE_REPORT(doe->failures, "%s Control reads 0x%08" PRIx32 " with DOE Go or Abort",
                       doe->name, get(doe, DOE_CONTROL));
    send(doe, request, DISCOVERY_DWORDS);
    if (status_wait(doe, DOE_READY, DOE_READY))
        abort_exchange(doe, "with a ready object");
    if (!discover(doe, 0, version, &entry))
        MACHINE_REPORT(doe->failures, "%s does not answer discovery after DOE Abort", doe->name);
}

static void check_hostile(struct mailbox *doe, unsigned version)
{
    uint32_t entry;
    for (unsigned size = 1; size <= 2; ++size)
        for (unsigned offset = DOE_CONTROL; offset < DOE_READ + 4; offset += size) {
            if (size == 1)
                rig_mmio_write8(doe->registers + offset, 0xfe);
            else
                rig_mmio_write16(doe->registers + offset, 0xfffe);
            (void)rig_mmio_read8(doe->registers + offset);
        }
    abort_exchange(doe, "after narrow accesses");
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (uint32_t i = 0; i <= MAILBOX_DWORDS; ++i)
        put(doe, DOE_WRITE, i ? i == 1 ? 0 : UINT32_MAX : PCI_SIG);
    clock_gettime(CLOCK_MONOTONIC, &end);
    printf(RIG_TAG "-note %u DWORDS written in %ld ms\n", MAILBOX_DWORDS + 1,
           (long)(end.tv_sec - start.tv_sec) * 1000 + (end.tv_nsec - start.tv_nsec) / 1000000);
    if (!(get(doe, DOE_STATUS) & DOE_ERROR))
        MACHINE_REPORT(doe->failures, "%s does not set DOE Error when the Write Data Mailbox"
                       " overflows", doe->name);
    abort_exchange(doe, "after an overflow");
    if (!discover(doe, 0, version, &entry))
        MACHINE_REPORT(doe->failures, "%s does not answer discovery after an overflow", doe->name);
}

static test_result_t data_object_exchange(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_express *functions;
    size_t count;
    unsigned failures = 0, instances = 0;
    if (machine_express_functions(&functions, &count, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    int status = 0;
    for (size_t i = 0; status == 0 && i < count; ++i) {
        struct rig_phys_mapping mapping;
        unsigned offset, after = 0;
        if (!functions[i].express)
            continue;
        int found;
        while ((found = machine_extended_capability(functions[i].fd, PCI_EXT_CAP_ID_DOE, after,
                                                    &offset, error, sizeof(error))) == 1) {
            char name[48];
            after = offset;
            if (machine_ecam_function(&functions[i].function, &mapping, error,
                                      sizeof(error)) < 0) {
                status = -1;
                break;
            }
            snprintf(name, sizeof(name), "%s DOE %03xh",
                     machine_pci_name(&functions[i].function), offset);
            struct mailbox doe = {.registers = mapping.base + offset, .name = name};
            unsigned version = rig_mmio_read32(doe.registers) >> 16 & 0xf;
            ++instances;
            if (abort_exchange(&doe, "at the start")) {
                check_discovery(&doe, version);
                check_registers(&doe, version);
                check_discarded(&doe, version);
                if (instances == 1)
                    check_hostile(&doe, version);
            }
            failures += doe.failures;
            rig_phys_unmap(&mapping);
        }
        if (found < 0)
            status = -1;
    }
    machine_express_release(functions, count);
    if (status < 0)
        TINFRA("%s", error);
    if (!instances)
        TSKIP("no function has a Data Object Exchange Capability");
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PCIE0061, data_object_exchange,
                      "Data Object Exchange discovers its types and discards bad objects",
                      MACHINE_PCIE_6_4, "6.30");
