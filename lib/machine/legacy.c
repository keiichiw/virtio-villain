/* SPDX-License-Identifier: Apache-2.0 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#if defined(__x86_64__)
#include <sys/io.h>
#endif
#include "machine/legacy.h"

/* Linux maps the ISA interrupts to these vectors in arch/x86/include/asm/irq_vectors.h. */
#define LINUX_VECTOR1 0x30
#define LINUX_VECTOR2 0x38

int machine_ports_enable(uint16_t first, unsigned count, char *error, size_t error_size)
{
#if defined(__x86_64__)
    if (ioperm(first, count, 1) < 0) {
        snprintf(error, error_size, "cannot access ports from 0x%x: %s", first, strerror(errno));
        return -1;
    }
    return 1;
#else
    (void)first;
    (void)count;
    (void)error;
    (void)error_size;
    return 0;
#endif
}

uint8_t machine_in8(uint16_t port)
{
#if defined(__x86_64__)
    return inb(port);
#else
    (void)port;
    return 0xff;
#endif
}

void machine_out8(uint16_t port, uint8_t value)
{
#if defined(__x86_64__)
    outb(value, port);
#else
    (void)port;
    (void)value;
#endif
}

int64_t machine_now_ns(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec;
}

struct machine_pic_masks machine_pic_masks(void)
{
    return (struct machine_pic_masks){machine_in8(PIC1_DATA), machine_in8(PIC2_DATA)};
}

int machine_pic_open(char *error, size_t error_size)
{
    int first = machine_ports_enable(PIC1_COMMAND, 2, error, error_size);
    int second = first > 0 ? machine_ports_enable(PIC2_COMMAND, 2, error, error_size) : first;
    if (second <= 0)
        return second;
    uint8_t original = machine_in8(PIC2_DATA);
    machine_out8(PIC2_DATA, 0xf7);
    int present = machine_in8(PIC2_DATA) == 0xf7;
    machine_out8(PIC2_DATA, 0xff);
    present &= machine_in8(PIC2_DATA) == 0xff;
    machine_out8(PIC2_DATA, original);
    return present;
}

void machine_pic_setup(struct machine_pic_masks masks)
{
    machine_out8(PIC1_COMMAND, PIC_ICW1);
    machine_out8(PIC1_DATA, LINUX_VECTOR1);
    machine_out8(PIC1_DATA, 1u << 2);
    machine_out8(PIC1_DATA, PIC_ICW4_8086);
    machine_out8(PIC2_COMMAND, PIC_ICW1);
    machine_out8(PIC2_DATA, LINUX_VECTOR2);
    machine_out8(PIC2_DATA, 2);
    machine_out8(PIC2_DATA, PIC_ICW4_8086);
    machine_out8(PIC1_DATA, masks.first);
    machine_out8(PIC2_DATA, masks.second);
}

uint8_t machine_pit_status(unsigned counter)
{
    machine_out8(PIT_CONTROL, (uint8_t)(0xe0 | 2u << counter));
    return machine_in8((uint16_t)(PIT_COUNTER0 + counter));
}

uint16_t machine_pit_count(unsigned counter)
{
    machine_out8(PIT_CONTROL, (uint8_t)(counter << 6));
    uint8_t low = machine_in8((uint16_t)(PIT_COUNTER0 + counter));
    uint8_t high = machine_in8((uint16_t)(PIT_COUNTER0 + counter));
    return (uint16_t)(low | high << 8);
}

void machine_pit_program(unsigned counter, unsigned mode, uint16_t count)
{
    machine_out8(PIT_CONTROL, (uint8_t)(counter << 6 | 0x30 | mode << 1));
    machine_out8((uint16_t)(PIT_COUNTER0 + counter), (uint8_t)count);
    machine_out8((uint16_t)(PIT_COUNTER0 + counter), (uint8_t)(count >> 8));
}

int machine_pit_open(char *error, size_t error_size)
{
    int ports = machine_ports_enable(PIT_COUNTER0, 4, error, error_size);
    if (ports > 0)
        ports = machine_ports_enable(PIT_PORTB, 1, error, error_size);
    if (ports <= 0)
        return ports;
    machine_pit_program(2, 2, 0x1234);
    return (machine_pit_status(2) & 0x3f) == 0x34;
}

double machine_pit_rate(unsigned mode, unsigned milliseconds)
{
    /* Mode 3 counts down by two and wraps after 27 ms. */
    const int64_t longest = 20000000;
    machine_pit_program(2, mode, 0);
    usleep(1000);
    int64_t before = machine_now_ns();
    uint16_t previous = machine_pit_count(2);
    int64_t after = machine_now_ns(), last = before + (after - before) / 2;
    uint64_t clocks = 0;
    int64_t covered = 0;
    while (covered < milliseconds * INT64_C(1000000)) {
        usleep(1000);
        before = machine_now_ns();
        uint16_t count = machine_pit_count(2);
        after = machine_now_ns();
        int64_t now = before + (after - before) / 2;
        if (now - last < longest && after - before < 200000) {
            clocks += (uint16_t)(previous - count);
            covered += now - last;
        }
        previous = count;
        last = now;
    }
    return (double)clocks * 1e9 / (double)covered;
}

void machine_pit_shutdown(void)
{
    machine_pit_program(0, 0, 0);
}
