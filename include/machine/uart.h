/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MACHINE_UART_H
#define MACHINE_UART_H

#include <stddef.h>
#include <stdint.h>
#include "machine/legacy.h"

/* TI PC16550D Table 2 */
#define UART_DATA 0
#define UART_IER 1
#define UART_IIR 2
#define UART_FCR 2
#define UART_LCR 3
#define UART_MCR 4
#define UART_LSR 5
#define UART_MSR 6
#define UART_SCR 7
#define UART_LCR_8N1 0x03
#define UART_LCR_DLAB 0x80
#define UART_MCR_LOOP 0x10
#define UART_LSR_DR 0x01
#define UART_LSR_OE 0x02
#define UART_LSR_THRE 0x20
#define UART_LSR_TEMT 0x40

/*
 * Find a UART at COM2 to COM4 of the PC, because COM1 carries the test
 * protocol. Return 1 and its port, 0 when none answers and -1 on error.
 */
int machine_uart_find(uint16_t *base, char *error, size_t error_size);
/* Program 8N1 with the shortest divisor, loopback and empty FIFOs. */
void machine_uart_loopback(uint16_t base, uint8_t fifo);
/* Wait up to 100 ms for the bits of LSR. LSR reads clear its error bits, which errors keeps. */
int machine_uart_wait(uint16_t base, uint8_t bits, uint8_t *errors);

#endif
