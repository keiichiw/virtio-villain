/* SPDX-License-Identifier: Apache-2.0 */
/*
 * PL0004: Hostile PL061 accesses leave the GPIO usable.
 *
 * The Arm PL061 manual DDI 0190 reserves offsets 424h to FCFh in section 3.2
 * and defines registers of 8 bits. Two vCPUs access the whole range with 1,
 * 2, 4 and 8 bytes and with random and extreme values, so directions, levels
 * and interrupt masks change at random. The VMM must survive, the
 * identification registers must not change and an output pin must hold its
 * value again.
 */
#include <inttypes.h>
#include <pthread.h>
#include "machine/guest.h"
#include "machine/primecell.h"

#define GPIO_PART 0x061
#define GPIO_DATA_ALL 0x3fc
#define GPIO_DIR 0x400
#define GPIO_IC 0x41c
#define GPIO_AFSEL 0x420
#define ROUNDS 100000

static struct machine_primecell gpio;

static void *flood(void *argument)
{
    machine_primecell_flood(&gpio, 0, PRIMECELL_SIZE, PRIMECELL_SIZE, ROUNDS,
                            *(const unsigned *)argument);
    return NULL;
}

static test_result_t hostile_gpio(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    static const unsigned seeds[2] = {3, 4};
    pthread_t thread;
    unsigned failures = 0;
    uint32_t id = 0;
    int count = machine_primecell_find(GPIO_PART, "ARMH0061", 0, &gpio, 1, error, sizeof(error));
    if (count < 0)
        TINFRA("%s", error);
    if (!count)
        TSKIP("the VM has no PL061 GPIO controller");
    if (pthread_create(&thread, NULL, flood, (void *)(uintptr_t)&seeds[1]))
        TINFRA("cannot start the second thread");
    flood((void *)(uintptr_t)&seeds[0]);
    pthread_join(thread, NULL);
    for (unsigned offset = GPIO_DIR; offset <= GPIO_AFSEL; offset += 4)
        machine_primecell_write(&gpio, offset, offset == GPIO_IC ? 0xff : 0);
    machine_primecell_write(&gpio, GPIO_DIR, 0xff);
    machine_primecell_write(&gpio, GPIO_DATA_ALL, 0x96);
    uint32_t value = machine_primecell_read(&gpio, GPIO_DATA_ALL);
    machine_primecell_write(&gpio, GPIO_DATA_ALL, 0);
    machine_primecell_write(&gpio, GPIO_DIR, 0);
    for (unsigned i = 0; i < 4; ++i)
        id |= (machine_primecell_read(&gpio, PRIMECELL_PERIPHERAL_ID + 4 * i) & 0xff) << (8 * i);
    if (value != 0x96)
        MACHINE_REPORT(failures, "the output pins read 0x%02" PRIx32 " after a write of 0x96",
                       value);
    if (id != gpio.id)
        MACHINE_REPORT(failures, "the peripheral ID changed from 0x%08" PRIx32 " to 0x%08" PRIx32,
                       gpio.id, id);
    machine_primecell_release(&gpio, 1);
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(PL0004, hostile_gpio, "Hostile PL061 accesses leave the GPIO usable",
                      MACHINE_PL061, "3.2");
