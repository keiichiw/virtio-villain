/* SPDX-License-Identifier: Apache-2.0 */
/*
 * LEGACY0003: Hostile 8259A and 8254 programming leaves both usable.
 *
 * The datasheets leave incomplete initialization sequences, a count of 1 in
 * mode 2 and mixed read and write formats undefined. The test starts
 * initializations and abandons them after each word, sends random command
 * words to both controllers and floods all counters with control words,
 * read-back commands and one byte of two byte counts from two vCPUs. Counter
 * 0 runs with the shortest periods, so its interrupts arrive meanwhile. The
 * VMM has to survive. After a full initialization the masks must hold their
 * values and counter 2 must count at its rate again.
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>
#include "machine/guest.h"
#include "machine/legacy.h"
#include "machine/pci.h"

#define FLOOD_NS 500000000LL

struct flood {
    unsigned cpu;
    int pic, pit;
    uint32_t seed;
    unsigned long writes;
};

static uint32_t next(uint32_t *seed)
{
    *seed ^= *seed << 13;
    *seed ^= *seed >> 17;
    *seed ^= *seed << 5;
    return *seed;
}

static void *flood_run(void *argument)
{
    struct flood *flood = argument;
    static const uint16_t pic_ports[] = {PIC1_COMMAND, PIC1_DATA, PIC2_COMMAND, PIC2_DATA};
    static const uint16_t pit_ports[] = {0x40, 0x41, 0x42, 0x43};
    char error[MACHINE_ERROR_SIZE];
    /* ioperm() rights belong to the thread that asked for them. */
    if (machine_pin_cpu(flood->cpu, error, sizeof(error)) < 0 ||
        machine_ports_enable(PIC1_COMMAND, 2, error, sizeof(error)) < 0 ||
        machine_ports_enable(PIC2_COMMAND, 2, error, sizeof(error)) < 0 ||
        machine_ports_enable(PIT_COUNTER0, 4, error, sizeof(error)) < 0)
        return NULL;
    for (int64_t start = machine_now_ns(); machine_now_ns() - start < FLOOD_NS;) {
        for (unsigned i = 0; i < 64; ++i) {
            uint32_t random = next(&flood->seed);
            if (flood->pic) {
                machine_out8(pic_ports[random & 3], (uint8_t)(random >> 8));
                (void)machine_in8(pic_ports[random >> 2 & 3]);
            }
            if (flood->pit) {
                machine_out8(pit_ports[random >> 4 & 3], (uint8_t)(random >> 16));
                (void)machine_in8(pit_ports[random >> 6 & 3]);
            }
            flood->writes += (unsigned)(flood->pic + flood->pit);
        }
    }
    return NULL;
}

static void abandon_initializations(void)
{
    static const uint8_t words[] = {0x11, 0x13, 0x19, 0x1b, 0x10, 0x1f};
    static const uint16_t ports[] = {PIC1_COMMAND, PIC2_COMMAND};
    for (unsigned p = 0; p < 2; ++p)
        for (unsigned w = 0; w < sizeof(words); ++w)
            for (unsigned length = 0; length < 4; ++length) {
                machine_out8(ports[p], words[w]);
                for (unsigned i = 0; i < length; ++i)
                    machine_out8((uint16_t)(ports[p] + 1), 0xff);
                (void)machine_in8(ports[p]);
                (void)machine_in8((uint16_t)(ports[p] + 1));
                machine_out8(ports[p], PIC_POLL);
                (void)machine_in8(ports[p]);
            }
}

static void shortest_periods(void)
{
    for (unsigned mode = 0; mode < 8; ++mode)
        for (unsigned count = 0; count < 4; ++count) {
            machine_pit_program(0, mode, (uint16_t)count);
            usleep(5000);
            (void)machine_pit_status(0);
            (void)machine_pit_count(0);
        }
}

static test_result_t hostile_pic_pit(void *context)
{
    (void)context;
    char error[MACHINE_ERROR_SIZE];
    int pic = machine_pic_open(error, sizeof(error));
    int pit = pic < 0 ? -1 : machine_pit_open(error, sizeof(error));
    if (pit < 0)
        TINFRA("%s", error);
    if (!pic && !pit)
        TSKIP("the VM has neither 8259A controllers nor an 8254 timer");
    struct machine_pic_masks masks = machine_pic_masks();
    uint8_t portb = pit ? machine_in8(PIT_PORTB) : 0;
    if (pic)
        abandon_initializations();
    if (pit)
        shortest_periods();
    struct flood floods[2] = {{.cpu = 0, .pic = pic, .pit = pit, .seed = 0x12345678},
                              {.cpu = 1, .pic = pic, .pit = pit, .seed = 0x9abcdef1}};
    pthread_t threads[2];
    unsigned running = 0;
    while (running < 2 && !pthread_create(&threads[running], NULL, flood_run, &floods[running]))
        ++running;
    for (unsigned i = 0; i < running; ++i)
        pthread_join(threads[i], NULL);
    unsigned failures = 0;
    printf(RIG_TAG "-note %lu random writes\n", floods[0].writes + floods[1].writes);
    if (pic) {
        machine_pic_setup((struct machine_pic_masks){0xa5, 0x5a});
        struct machine_pic_masks now = machine_pic_masks();
        if (now.first != 0xa5 || now.second != 0x5a)
            MACHINE_REPORT(failures, "the masks read 0x%02x and 0x%02x instead of 0xa5 and 0x5a"
                           " after the flood", now.first, now.second);
        machine_pic_setup(masks);
    }
    if (pit) {
        machine_out8(PIT_PORTB, PIT_PORTB_GATE2);
        /* LEGACY0002 checks that a control word drops old latches. Read them here. */
        machine_pit_program(2, 2, 0);
        for (unsigned i = 0; i < 6; ++i)
            (void)machine_in8(PIT_COUNTER2);
        double rate = machine_pit_rate(2, 50);
        if (rate < PIT_HZ * 0.95 || rate > PIT_HZ * 1.05)
            MACHINE_REPORT(failures, "counter 2 counts at %.0f Hz after the flood", rate);
        machine_pit_program(2, 0, 0);
        machine_out8(PIT_PORTB, portb & 0x0f);
        machine_pit_shutdown();
    }
    return failures ? TEST_FAIL : TEST_PASS;
}

REGISTER_MACHINE_TEST(LEGACY0003, hostile_pic_pit,
                      "Hostile 8259A and 8254 programming leaves both usable", MACHINE_8259A,
                      "Programming the 8259A");
