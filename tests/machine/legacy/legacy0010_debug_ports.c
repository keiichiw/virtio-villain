/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LEGACY0010: Floods of the debug ports do not harm the VM.
 *
 * Cloud Hypervisor documents three debug ports in docs/debug-port.md. It logs
 * each byte that the guest writes to port 80h, and port 402h and port E9h
 * take text from firmware and the kernel. A PC uses port 80h for POST codes,
 * so every VMM has to accept writes there. Ports 402h and E9h answer a read
 * with E9h when they exist. The test writes every value and accesses the
 * ports with 1, 2 and 4 bytes from two vCPUs. Without that answer port 402h
 * is left alone, because it may belong to another device. The VM must keep
 * running, and the time of a write is a note.
 */
#include <inttypes.h>
#include <pthread.h>
#include <unistd.h>
#include "machine/aml.h"
#include "machine/guest.h"
#include "machine/legacy.h"
#include "machine/pci.h"

#define ANSWER 0xe9
#define ROUNDS 8

struct flood {
    unsigned cpu;
    const uint16_t *ports;
    size_t count;
    int status;
    char error[MACHINE_ERROR_SIZE];
    int64_t slowest;
};

static void *flood_run(void *argument)
{
    struct flood *flood = argument;
    flood->status = machine_pin_cpu(flood->cpu, flood->error, sizeof(flood->error));
    for (size_t p = 0; !flood->status && p < flood->count; ++p)
        for (unsigned i = 0; !flood->status && i < ROUNDS * 256; ++i) {
            unsigned size = i % 16 ? 1 : i % 32 ? 2 : 4;
            uint32_t value;
            int64_t start = machine_now_ns();
            flood->status = machine_space_write(ACPI_SPACE_IO, flood->ports[p], size,
                                                i * 0x01010101u, flood->error,
                                                sizeof(flood->error));
            int64_t elapsed = machine_now_ns() - start;
            flood->slowest = elapsed > flood->slowest ? elapsed : flood->slowest;
            if (!flood->status && i % 64 == 0)
                flood->status = machine_space_read(ACPI_SPACE_IO, flood->ports[p], size, &value,
                                                   flood->error, sizeof(flood->error));
        }
    return NULL;
}

static test_result_t debug_ports(void *context)
{
    (void)context;
    static const uint16_t text_ports[] = {0x402, 0xe9};
    char error[MACHINE_ERROR_SIZE];
    uint16_t ports[3] = {0x80};
    size_t count = 1;
    int enabled = machine_ports_enable(0x80, 1, error, sizeof(error));
    if (enabled < 0)
        TINFRA("%s", error);
    if (!enabled)
        TSKIP("the architecture has no I/O ports");
    for (unsigned i = 0; i < 2; ++i) {
        if (machine_ports_enable(text_ports[i], 1, error, sizeof(error)) < 0)
            TINFRA("%s", error);
        if (machine_in8(text_ports[i]) == ANSWER)
            ports[count++] = text_ports[i];
    }
    struct flood floods[2] = {{.cpu = 0, .ports = ports, .count = count},
                              {.cpu = 1, .ports = ports, .count = count}};
    pthread_t threads[2];
    for (unsigned i = 0; i < 2; ++i)
        if (pthread_create(&threads[i], NULL, flood_run, &floods[i]))
            TINFRA("cannot start a writer thread");
    for (unsigned i = 0; i < 2; ++i)
        pthread_join(threads[i], NULL);
    for (unsigned i = 0; i < 2; ++i)
        if (floods[i].status < 0)
            TINFRA("%s", floods[i].error);
    int64_t slowest = floods[0].slowest > floods[1].slowest ? floods[0].slowest :
                                                              floods[1].slowest;
    printf(RIG_TAG "-note %zu debug ports, the slowest write takes %" PRId64 " us\n", count,
           slowest / 1000);
    return TEST_PASS;
}

REGISTER_MACHINE_TEST(LEGACY0010, debug_ports, "Floods of the debug ports do not harm the VM",
                      MACHINE_CLOUD_HYPERVISOR, "docs/debug-port.md");
