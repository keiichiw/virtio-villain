/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LEGACY0007: Hostile 16550 UART access leaves the UART usable.
 *
 * The PC16550D datasheet leaves a divisor of 0, writes to the status
 * registers and characters beyond a full FIFO undefined. Two vCPUs write
 * random values to every register, which switches loopback, line formats,
 * interrupts and FIFO resets at random while characters are on their way,
 * and flood the transmitter with loopback on and off. The VMM has to
 * survive. After a new setup the UART must loop characters back in order.
 * The sidecar gives QEMU a second port that discards its output.
 */
#include <inttypes.h>
#include <pthread.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/pci.h"
#include "machine/uart.h"

#define FLOOD_NS 400000000LL
#define FLOOD_CHARACTERS 20000

struct flood {
    unsigned cpu;
    uint16_t base;
    uint32_t seed;
    unsigned long writes;
};

static void *flood_run(void *argument)
{
    struct flood *flood = argument;
    char error[MACHINE_ERROR_SIZE];
    if (machine_pin_cpu(flood->cpu, error, sizeof(error)) < 0 ||
        machine_ports_enable(flood->base, 8, error, sizeof(error)) < 0)
        return NULL;
    for (int64_t start = machine_now_ns(); machine_now_ns() - start < FLOOD_NS;)
        for (unsigned i = 0; i < 64; ++i, ++flood->writes) {
            flood->seed = flood->seed * 1103515245 + 12345;
            machine_out8((uint16_t)(flood->base + (flood->seed >> 16 & 7)),
                         (uint8_t)(flood->seed >> 20));
            (void)machine_in8((uint16_t)(flood->base + (flood->seed >> 28 & 7)));
        }
    return NULL;
}

static void flood_transmitter(uint16_t base, uint8_t modem)
{
    machine_uart_loopback(base, 0xc1);
    machine_out8((uint16_t)(base + UART_MCR), modem);
    machine_out8((uint16_t)(base + UART_IER), 0x0f);
    for (unsigned i = 0; i < FLOOD_CHARACTERS; ++i)
        machine_out8((uint16_t)(base + UART_DATA), (uint8_t)i);
}

static test_result_t hostile_uart(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    uint16_t base;
    int found = machine_uart_find(&base, error, sizeof(error));
    if (found < 0)
        TINFRA("%s", error);
    if (!found)
        TSKIP("the VM has no UART besides COM1");
    flood_transmitter(base, UART_MCR_LOOP);
    flood_transmitter(base, 0x0b);
    struct flood floods[2] = {{.cpu = 0, .base = base, .seed = 1},
                              {.cpu = 1, .base = base, .seed = 2}};
    pthread_t threads[2];
    unsigned running = 0;
    while (running < 2 && !pthread_create(&threads[running], NULL, flood_run, &floods[running]))
        ++running;
    for (unsigned i = 0; i < running; ++i)
        pthread_join(threads[i], NULL);
    printf(RIG_TAG "-note %lu random writes\n", floods[0].writes + floods[1].writes);
    unsigned failures = 0;
    machine_uart_loopback(base, 0x01);
    /* Characters that left before the reset may still arrive. */
    usleep(20000);
    machine_uart_loopback(base, 0x01);
    for (unsigned i = 0; i < 64; ++i) {
        machine_out8((uint16_t)(base + UART_DATA), (uint8_t)(i * 5));
        uint8_t value = 0;
        int ready = machine_uart_wait(base, UART_LSR_DR, NULL);
        if (ready)
            value = machine_in8((uint16_t)(base + UART_DATA));
        if (!ready || value != (uint8_t)(i * 5)) {
            MACHINE_REPORT(failures, "character %u returns %s 0x%02x instead of 0x%02x after the"
                           " flood", i, ready ? "as" : "no data,", value, (uint8_t)(i * 5));
            break;
        }
    }
    machine_out8((uint16_t)(base + UART_MCR), 0);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(LEGACY0007, hostile_uart,
                      "Hostile 16550 UART access leaves the UART usable", MACHINE_PC16550D,
                      "8.6");
