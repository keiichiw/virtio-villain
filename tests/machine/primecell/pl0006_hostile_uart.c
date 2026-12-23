/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PL0006: Hostile PL011 accesses leave the UART usable.
 *
 * The Arm PL011 manual DDI 0183 reserves a large part of the register range in
 * section 3.2 and asks software to disable the UART before it changes the
 * line control. Two vCPUs access the whole range with 1, 2, 4 and 8 bytes
 * and with random and extreme values, so loopback, FIFOs, line formats and
 * interrupts change while characters are on their way. The VMM must
 * survive, the identification registers must not change and a character
 * must loop back after a new setup. The test uses a UART that does not carry
 * the console.
 */
#include <inttypes.h>
#include <pthread.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/primecell.h"

#define UART_PART 0x011
#define UART_DR 0x000
#define UART_RSR 0x004
#define UART_FR 0x018
#define FR_RXFE 0x010u
#define UART_IBRD 0x024
#define UART_FBRD 0x028
#define UART_LCRH 0x02c
#define UART_CR 0x030
#define CR_LOOPBACK 0x0381u
#define UART_IMSC 0x038
#define UART_ICR 0x044
#define UART_DMACR 0x048
#define ROUNDS 100000
#define CHARACTER 0x5a

static struct machine_primecell uart;

static void *flood(void *argument)
{
    machine_primecell_flood(&uart, 0, PRIMECELL_SIZE, PRIMECELL_SIZE, ROUNDS,
                            *(const unsigned *)argument);
    return NULL;
}

static test_result_t hostile_uart(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    static const unsigned seeds[2] = {5, 6};
    pthread_t thread;
    unsigned failures = 0;
    uint32_t id = 0;
    uint64_t console = machine_console_address();
    if (!console)
        TSKIP("the console is no memory mapped UART");
    int count = machine_primecell_find(UART_PART, "ARMH0011", console, &uart, 1, error,
                                       sizeof(error));
    if (count < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the VM has no PL011 UART besides the console");
    if (pthread_create(&thread, NULL, flood, (void *)(uintptr_t)&seeds[1]))
        TINFRA("cannot start the second thread");
    flood((void *)(uintptr_t)&seeds[0]);
    pthread_join(thread, NULL);
    static const struct {
        unsigned offset;
        uint32_t value;
    } setup[] = {{UART_CR, 0},    {UART_IMSC, 0}, {UART_DMACR, 0}, {UART_LCRH, 0},
                 {UART_IBRD, 1},  {UART_FBRD, 0}, {UART_LCRH, 0x70}, {UART_RSR, 0},
                 {UART_ICR, 0x7ff}};
    for (size_t i = 0; i < sizeof(setup) / sizeof(setup[0]); ++i)
        machine_primecell_write(&uart, setup[i].offset, setup[i].value);
    for (unsigned i = 0; i < 64 && !(machine_primecell_read(&uart, UART_FR) & FR_RXFE); ++i)
        (void)machine_primecell_read(&uart, UART_DR);
    machine_primecell_write(&uart, UART_CR, CR_LOOPBACK);
    machine_primecell_write(&uart, UART_DR, CHARACTER);
    for (unsigned i = 0; i < 100 && (machine_primecell_read(&uart, UART_FR) & FR_RXFE); ++i)
        usleep(1000);
    uint32_t value = machine_primecell_read(&uart, UART_DR) & 0xff;
    machine_primecell_write(&uart, UART_CR, 0);
    for (unsigned i = 0; i < 4; ++i)
        id |= (machine_primecell_read(&uart, PRIMECELL_PERIPHERAL_ID + 4 * i) & 0xff) << (8 * i);
    if (value != CHARACTER)
        MACHINE_REPORT(failures, "the character 0x%02x loops back as 0x%02" PRIx32, CHARACTER,
                       value);
    if (id != uart.id)
        MACHINE_REPORT(failures, "the peripheral ID changed from 0x%08" PRIx32 " to 0x%08" PRIx32,
                       uart.id, id);
    machine_primecell_release(&uart, 1);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PL0006, hostile_uart, "Hostile PL011 accesses leave the UART usable",
                      MACHINE_PL011, "3.2");
