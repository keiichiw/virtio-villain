/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_LEGACY_H
#define MACHINE_LEGACY_H

#include <stddef.h>
#include <stdint.h>

/* Intel 8259A, at the addresses of the PC */
#define PIC1_COMMAND 0x20
#define PIC1_DATA 0x21
#define PIC2_COMMAND 0xa0
#define PIC2_DATA 0xa1
#define PIC_ICW1 0x11
#define PIC_ICW4_8086 0x01
#define PIC_READ_IRR 0x0a
#define PIC_READ_ISR 0x0b
#define PIC_POLL 0x0c
#define PIC_EOI 0x20

/* Intel 8254. Port 61h holds the gate and the output of counter 2. */
#define PIT_COUNTER0 0x40
#define PIT_COUNTER2 0x42
#define PIT_CONTROL 0x43
#define PIT_PORTB 0x61
#define PIT_PORTB_GATE2 0x01
#define PIT_PORTB_SPEAKER 0x02
#define PIT_PORTB_OUT2 0x20
#define PIT_HZ 1193182.0

/* Motorola MC146818A */
#define RTC_INDEX 0x70
#define RTC_DATA 0x71

/*
 * Gain access to count ports from first. Return 1, 0 on architectures without
 * I/O ports and -1 on error.
 */
int machine_ports_enable(uint16_t first, unsigned count, char *error, size_t error_size);
uint8_t machine_in8(uint16_t port);
void machine_out8(uint16_t port, uint8_t value);
int64_t machine_now_ns(void);

/* Access the PIC ports and return 1 when both controllers keep mask values, 0 when not. */
int machine_pic_open(char *error, size_t error_size);
struct machine_pic_masks {
    uint8_t first, second;
};
struct machine_pic_masks machine_pic_masks(void);
/* Initialize both controllers as Linux does and set their masks. */
void machine_pic_setup(struct machine_pic_masks masks);

/* Access the PIT ports and return 1 when counter 2 answers a read-back command, 0 when not. */
int machine_pit_open(char *error, size_t error_size);
/* Status byte of a counter through the read-back command. */
uint8_t machine_pit_status(unsigned counter);
/* Latch a counter that uses two byte counts and read it. */
uint16_t machine_pit_count(unsigned counter);
void machine_pit_program(unsigned counter, unsigned mode, uint16_t count);
/*
 * Counts per second of counter 2 in a mode with a reload value of 65536.
 * Samples that lie so far apart that the count may have wrapped are left out.
 */
double machine_pit_rate(unsigned mode, unsigned milliseconds);
/* Stop counter 0 as Linux does when another clock event device is active. */
void machine_pit_shutdown(void);

#endif
