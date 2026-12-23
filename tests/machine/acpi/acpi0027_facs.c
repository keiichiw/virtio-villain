/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ACPI0027: The FACS is valid and its Global Lock excludes two CPUs.
 *
 * ACPI 6.6 section 5.2.10 requires a FACS unless the platform is
 * HW-reduced. It is aligned to 64 bytes, at least 64 bytes long, has version
 * 3, or 1 and 2 in earlier releases, and keeps its reserved fields, the reserved bits of its flags and the
 * OSPM flags at zero. Section 5.2.10.1 places the Global Lock in read/write
 * memory and gives the sequences that acquire and release it. Owned is bit 1
 * and Pending bit 0, which a waiting environment sets and the owner sees on
 * release. The lock is free at the start, since no firmware holds it. The
 * test takes it many times from two vCPUs with those sequences, where only
 * the owner changes a counter, and checks each kind of handover. It leaves
 * the lock free.
 */
#include <inttypes.h>
#include <pthread.h>
#include <sched.h>
#include <stddef.h>
#include <string.h>
#include "machine/acpi.h"
#include "machine/guest.h"
#include "machine/pci.h"
#include "rig/mmio.h"

#define PENDING 0x1u
#define OWNED 0x2u
#define ROUNDS 100000u
#define VERSION 3

struct facs {
    char signature[4];
    uint32_t length, hardware_signature, waking_vector, global_lock, flags;
    uint64_t x_waking_vector;
    uint8_t version, reserved0[3];
    uint32_t ospm_flags;
    uint8_t reserved1[24];
} __attribute__((packed));

_Static_assert(sizeof(struct facs) == 64, "The FACS has 64 bytes");

static volatile uint32_t *lock;
static volatile uint32_t counter;

/* The acquire sequence of section 5.2.10.1. Return 1 when acquired, 0 when pending. */
static int acquire(void)
{
    uint32_t old, new;
    do {
        old = *lock;
        new = (old & ~PENDING) | OWNED;
        if (old & OWNED)
            new |= PENDING;
    } while (!__sync_bool_compare_and_swap(lock, old, new));
    return !(new & PENDING);
}

/* The release sequence of section 5.2.10.1. Return 1 when the other side waits. */
static int release(void)
{
    uint32_t old;
    do {
        old = *lock;
    } while (!__sync_bool_compare_and_swap(lock, old, old & ~(PENDING | OWNED)));
    return (old & PENDING) != 0;
}

struct worker {
    unsigned cpu, waits;
    int status;
    char error[MACHINE_ERROR_SIZE];
};

static void *contend(void *argument)
{
    struct worker *worker = argument;
    worker->status = machine_pin_cpu(worker->cpu, worker->error, sizeof(worker->error));
    for (unsigned i = 0; worker->status == 0 && i < ROUNDS; ++i) {
        while (!acquire()) {
            ++worker->waits;
            sched_yield();
        }
        /* Two instructions, so a second owner loses an update. */
        uint32_t value = counter;
        counter = value + 1;
        release();
    }
    return NULL;
}

static unsigned check_layout(const struct facs *facs, uint64_t address)
{
    unsigned failures = 0;
    uint32_t nonzero = 0;
    if (address % 64)
        MACHINE_REPORT(failures, "the FACS at 0x%" PRIx64 " is not aligned to 64 bytes", address);
    if (memcmp(facs->signature, "FACS", 4))
        MACHINE_REPORT(failures, "the signature at 0x%" PRIx64 " is not FACS", address);
    if (facs->length < sizeof(*facs))
        MACHINE_REPORT(failures, "the FACS has a length of %" PRIu32 ", expected at least 64",
                       facs->length);
    if (!facs->version || facs->version > VERSION)
        MACHINE_REPORT(failures, "the FACS has version %u, expected 1 to %u", facs->version,
                       VERSION);
    for (size_t i = 0; i < sizeof(facs->reserved0); ++i)
        nonzero |= facs->reserved0[i];
    for (size_t i = 0; i < sizeof(facs->reserved1); ++i)
        nonzero |= facs->reserved1[i];
    if (nonzero)
        MACHINE_REPORT(failures, "a reserved field of the FACS is not zero");
    if (facs->flags & ~3u)
        MACHINE_REPORT(failures, "the FACS flags 0x%08" PRIx32 " have reserved bits", facs->flags);
    if (facs->ospm_flags)
        MACHINE_REPORT(failures, "the OSPM flags start at 0x%08" PRIx32 ", expected 0",
                       facs->ospm_flags);
    if (facs->global_lock)
        MACHINE_REPORT(failures, "the Global Lock starts at 0x%08" PRIx32 ", expected 0",
                       facs->global_lock);
    return failures;
}

static unsigned check_handover(void)
{
    unsigned failures = 0;
    int first = acquire(), second = acquire();
    uint32_t held = *lock;
    int waiting = release();
    if (!first || second || held != (PENDING | OWNED) || !waiting || *lock)
        MACHINE_REPORT(failures, "the Global Lock acquires as %d and %d with the value 0x%08"
                       PRIx32 ", releases as %d and ends at 0x%08" PRIx32
                       ", expected 1, 0, 3, 1 and 0", first, second, held, waiting, *lock);
    return failures;
}

static test_result_t facs(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    struct machine_fadt fadt;
    struct facs table;
    struct rig_phys_mapping mapping;
    unsigned failures = 0;
    if (machine_fadt_read(&fadt, error, sizeof(error)) < 0)
        TINFRA("%s", error);
    uint64_t address = fadt.x_firmware_ctrl ? fadt.x_firmware_ctrl : fadt.firmware_ctrl;
    if (!address && (fadt.flags & ACPI_FADT_HW_REDUCED_ACPI))
        TSKIP("the platform is HW-reduced and has no FACS");
    if (!address)
        TFAIL("the FADT has no FACS although the platform is not HW-reduced");
    if (machine_phys_read(address, &table, sizeof(table), error, sizeof(error)) < 0)
        TINFRA("%s", error);
    unsigned layout = check_layout(&table, address);
    if (memcmp(table.signature, "FACS", 4) || table.global_lock)
        return TEST_FAIL;
    if (rig_phys_map(&mapping, address, sizeof(table)) < 0)
        TINFRA("cannot map the FACS at 0x%" PRIx64, address);
    lock = (volatile uint32_t *)(mapping.base + offsetof(struct facs, global_lock));
    failures = check_handover();
    struct worker workers[2] = {{.cpu = 0}, {.cpu = 1}};
    pthread_t threads[2];
    unsigned started = 0;
    counter = 0;
    while (!failures && started < 2 &&
           !pthread_create(&threads[started], NULL, contend, &workers[started]))
        ++started;
    for (unsigned i = 0; i < started; ++i)
        pthread_join(threads[i], NULL);
    uint32_t left = *lock;
    *lock = 0;
    rig_phys_unmap(&mapping);
    if (failures)
        return TEST_FAIL;
    if (started < 2 || workers[0].status < 0 || workers[1].status < 0)
        TINFRA("cannot run two threads on two CPUs: %s%s", workers[0].error, workers[1].error);
    printf(RIG_TAG "-note %u and %u acquisitions found the lock owned\n", workers[0].waits,
           workers[1].waits);
    if (counter != 2 * ROUNDS || left)
        MACHINE_REPORT(failures, "two CPUs counted to %" PRIu32 " under the Global Lock, expected %u, and"
                       " left it"
                       " at 0x%08" PRIx32, counter, 2 * ROUNDS, left);
    return failures || layout ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(ACPI0027, facs, "The FACS is valid and its Global Lock excludes two CPUs",
                      MACHINE_ACPI_6_6, "5.2.10");
